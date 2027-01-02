/* MSM8226 (Microsoft Lumia 640, "dempsey") HS-USB ADB logcat gadget.
 *
 * Drives the MSM8226 ChipIdea HS-USB OTG controller (qcom,ci-hdrc at
 * 0xf9a55000, GIC SPI 134 = IRQ 166) in device mode, exposes a standard
 * Android ADB interface (class 0xFF, subclass 0x42, protocol 0x01, bulk
 * IN 0x81 / OUT 0x01), and streams the kernel log ring buffer over the
 * ADB transport protocol so `adb devices` and `adb logcat` work directly
 * against the XNU kernel — including early boot logs and panic dumps.
 *
 * Register map verified against MSM8226 device tree (qcom-msm8226.dtsi),
 * GCC clock definitions (gcc-msm8226 / msm8974 family) and ChipIdea CI13xxx
 * device controller specification.
 *
 * Strictly non-blocking and lockless so it can run safely from IRQ context,
 * timer ticks and the panic spin loop. Never calls printf/kprintf.
 */
#if defined(BOARD_CONFIG_MSM8226_DEMPSEY)

#include <mach/mach_types.h>
#include <pexpert/pexpert.h>
#include <machine/machine_routines.h>
#include <string.h>

#include "msm8226_dempsey.h"
#include "msm8226_dempsey_usb.h"

extern addr64_t kvtophys(vm_offset_t addr);
extern void Dempsey_early_puts(const char *s);

/* ------------------------------------------------------------------ */
/* MSM8226 GCC clock/reset registers (base 0xfc400000)                 */
/* ------------------------------------------------------------------ */

#define GCC_USB_HS_BCR			0x0480U
#define GCC_USB_HS_SYSTEM_CBCR		0x0484U
#define GCC_USB_HS_AHB_CBCR		0x0488U
#define GCC_CBCR_CLK_ENABLE		(1U << 0)
#define GCC_CBCR_CLK_OFF		(1U << 31)

/* ------------------------------------------------------------------ */
/* ChipIdea HS-USB device-mode registers (base 0xf9a55000)             */
/* ------------------------------------------------------------------ */

#define USB_ID				0x0000U
#define USB_AHBMODE			0x0098U
#define USB_GENCONFIG			0x009CU
#define USB_GENCONFIG_2			0x00A0U
#define USB_USBCMD			0x0140U
#define USB_USBSTS			0x0144U
#define USB_USBINTR			0x0148U
#define USB_DEVICEADDR			0x0154U
#define USB_ENDPOINTLISTADDR		0x0158U
#define USB_ULPI_VIEWPORT		0x0170U
#define USB_PORTSC			0x0184U
#define USB_OTGSC			0x01A4U
#define USB_USBMODE			0x01A8U
#define USB_ENDPTSETUPSTAT		0x01ACU
#define USB_ENDPTPRIME			0x01B0U
#define USB_ENDPTFLUSH			0x01B4U
#define USB_ENDPTSTAT			0x01B8U
#define USB_ENDPTCOMPLETE		0x01BCU
#define USB_ENDPTCTRL(n)		(0x01C0U + 4U * (n))

#define GENCFG2_SESS_VLD_CTRL_EN	(1U << 7)
#define GENCFG2_ULPI_TX_PKT_EN_CLR_FIX	(1U << 19)
#define USBCMD_SESS_VLD_CTRL		(1U << 25)

#define ULPI_WU				(1U << 31)
#define ULPI_RUN			(1U << 30)
#define ULPI_RW				(1U << 29)
#define ULPI_ADDR_SHIFT			16
#define ULPI_DATRD_SHIFT		8

#define ULPI_VID_LO			0x00U
#define ULPI_FUNC_CTRL			0x04U
#define ULPI_FUNC_CTRL_SET		0x05U
#define ULPI_FUNC_CTRL_CLR		0x06U
#define ULPI_OTG_CTRL			0x0AU
#define ULPI_OTG_CTRL_SET		0x0BU
#define ULPI_OTG_CTRL_CLR		0x0CU
#define ULPI_MISC_A			0x96U
#define ULPI_MISC_A_SET			0x97U
#define ULPI_MISC_A_CLR			0x98U
#define ULPI_MISC_A_VBUSVLDEXT		(1U << 0)
#define ULPI_MISC_A_VBUSVLDEXTSEL	(1U << 1)

#define PORTSC_PTS_MASK			(3U << 30)
#define PORTSC_PTS_ULPI			(2U << 30)

#define USBCMD_RS			(1U << 0)
#define USBCMD_RST			(1U << 1)
#define USBCMD_SUTW			(1U << 13)
#define USBCMD_ATDTW			(1U << 14)

#define USBSTS_UI			(1U << 0)
#define USBSTS_UEI			(1U << 1)
#define USBSTS_PCI			(1U << 2)
#define USBSTS_URI			(1U << 6)
#define USBSTS_SLI			(1U << 8)
#define USBSTS_INTR_MASK		(USBSTS_UI | USBSTS_UEI | USBSTS_PCI | USBSTS_URI | USBSTS_SLI)

#define PORTSC_PR			(1U << 8)
#define PORTSC_PSPD_SHIFT		26
#define PORTSC_PSPD_MASK		(3U << PORTSC_PSPD_SHIFT)
#define PORTSC_PSPD_HS			2U

#define USBMODE_CM_DEVICE		0x02U
#define USBMODE_SLOM			(1U << 3)

#define ENDPTCTRL_RXT_BULK		(2U << 2)
#define ENDPTCTRL_RXR			(1U << 6)
#define ENDPTCTRL_RXE			(1U << 7)
#define ENDPTCTRL_RXS			(1U << 0)
#define ENDPTCTRL_TXT_BULK		(2U << 18)
#define ENDPTCTRL_TXR			(1U << 22)
#define ENDPTCTRL_TXE			(1U << 23)
#define ENDPTCTRL_TXS			(1U << 16)

/* Endpoint prime/complete/flush bitmasks */
#define EP_BIT_OUT(n)			(1U << (n))
#define EP_BIT_IN(n)			(1U << ((n) + 16U))

/* dQH indices: 2*ep + dir (0=OUT, 1=IN) */
#define DQH_EP0_OUT			0
#define DQH_EP0_IN			1
#define DQH_EP1_OUT			2
#define DQH_EP1_IN			3
#define DQH_COUNT			32

/* dTD token bits */
#define DTD_TERMINATE			1U
#define DTD_ACTIVE			(1U << 7)
#define DTD_HALTED			(1U << 6)
#define DTD_BUF_ERR			(1U << 5)
#define DTD_TX_ERR			(1U << 3)
#define DTD_ERR_MASK			(DTD_HALTED | DTD_BUF_ERR | DTD_TX_ERR)
#define DTD_IOC				(1U << 15)
#define DTD_TOTAL_BYTES(t)		(((t) >> 16) & 0x7FFFU)

/* ------------------------------------------------------------------ */
/* USB standard descriptors (ADB interface)                            */
/* ------------------------------------------------------------------ */

#define USB_REQ_DIR_IN			0x80U
#define USB_REQ_TYPE_MASK		0x60U
#define USB_REQ_TYPE_STD		0x00U
#define USB_REQ_RECP_MASK		0x1FU
#define USB_REQ_RECP_DEV		0x00U
#define USB_REQ_RECP_IFACE		0x01U
#define USB_REQ_RECP_EP			0x02U

#define USB_REQ_GET_STATUS		0x00U
#define USB_REQ_CLEAR_FEATURE		0x01U
#define USB_REQ_SET_FEATURE		0x03U
#define USB_REQ_SET_ADDRESS		0x05U
#define USB_REQ_GET_DESCRIPTOR		0x06U
#define USB_REQ_GET_CONFIGURATION	0x08U
#define USB_REQ_SET_CONFIGURATION	0x09U
#define USB_REQ_GET_INTERFACE		0x0AU
#define USB_REQ_SET_INTERFACE		0x0BU

#define USB_DESC_DEVICE			0x01U
#define USB_DESC_CONFIG			0x02U
#define USB_DESC_STRING			0x03U
#define USB_DESC_DEV_QUALIFIER		0x06U

static const uint8_t usb_dev_desc[18] = {
	18,		/* bLength */
	0x01,		/* bDescriptorType: Device */
	0x00, 0x02,	/* bcdUSB: 2.00 */
	0x00,		/* bDeviceClass */
	0x00,		/* bDeviceSubClass */
	0x00,		/* bDeviceProtocol */
	64,		/* bMaxPacketSize0 */
	0xD1, 0x18,	/* idVendor:  0x18D1 (Google) */
	0xE7, 0x4E,	/* idProduct: 0x4EE7 (Android ADB) */
	0x00, 0x01,	/* bcdDevice: 1.00 */
	1,		/* iManufacturer */
	2,		/* iProduct */
	3,		/* iSerialNumber */
	1,		/* bNumConfigurations */
};

static const uint8_t usb_dev_qual_desc[10] = {
	10,		/* bLength */
	0x06,		/* bDescriptorType: Device Qualifier */
	0x00, 0x02,	/* bcdUSB: 2.00 */
	0x00, 0x00, 0x00,
	64,		/* bMaxPacketSize0 */
	1,		/* bNumConfigurations */
	0,		/* bReserved */
};

/* Mutated at runtime with 512 (HS) or 64 (FS) wMaxPacketSize. */
static uint8_t usb_cfg_desc[32] = {
	/* Configuration Descriptor (9) */
	9, 0x02, 32, 0x00, 1, 1, 0, 0x80, 250,
	/* Interface Descriptor (9): ADB (0xFF / 0x42 / 0x01) */
	9, 0x04, 0, 0, 2, 0xFF, 0x42, 0x01, 4,
	/* Endpoint 1 OUT (7): Bulk */
	7, 0x05, 0x01, 0x02, 0x00, 0x02, 0,
	/* Endpoint 1 IN (7): Bulk */
	7, 0x05, 0x81, 0x02, 0x00, 0x02, 0,
};

static const char *const usb_strings[5] = {
	NULL,
	"Microsoft",
	"Lumia 640 (XNU)",
	"dempsey-xnu",
	"ADB Interface",
};

/* ------------------------------------------------------------------ */
/* ADB wire protocol                                                   */
/* ------------------------------------------------------------------ */

#define ADB_A_CNXN			0x4E584E43U
#define ADB_A_OPEN			0x4E45504FU
#define ADB_A_OKAY			0x59414B4FU
#define ADB_A_WRTE			0x45545257U
#define ADB_A_CLSE			0x45534C43U

#define ADB_VERSION			0x01000000U
#define ADB_MAXDATA			4096U
#define ADB_RX_MAX			1024U
#define ADB_CTRL_Q_SIZE			8
#define ADB_MAX_STREAMS			4

#define ADB_BANNER \
	"device::ro.product.name=dempsey;ro.product.model=Lumia 640;ro.product.device=dempsey;"

struct adb_msg {
	uint32_t command;
	uint32_t arg0;
	uint32_t arg1;
	uint32_t data_length;
	uint32_t data_check;
	uint32_t magic;
};

struct adb_ctrl_pkt {
	struct adb_msg msg;
	uint8_t data[128];
};

struct adb_stream {
	int active;
	int tx_ready;
	uint32_t local_id;
	uint32_t remote_id;
	uint32_t log_rd;
};

/* ------------------------------------------------------------------ */
/* Kernel log ring buffer (128 KiB, populated from boot line 1)        */
/* ------------------------------------------------------------------ */

#define DEMPSEY_LOG_BUF_SIZE		(128U * 1024U)
#define DEMPSEY_LOG_BUF_MASK		(DEMPSEY_LOG_BUF_SIZE - 1U)

static uint8_t dempsey_log_buf[DEMPSEY_LOG_BUF_SIZE];
static volatile uint32_t dempsey_log_wr;
static volatile uint32_t dempsey_log_total;

void dempsey_usb_log_putc(char c)
{
	uint32_t idx;

	if (c == '\0')
		return;
	idx = dempsey_log_wr & DEMPSEY_LOG_BUF_MASK;
	dempsey_log_buf[idx] = (uint8_t)c;
	__asm__ volatile("" ::: "memory");
	dempsey_log_wr = idx + 1U;
	dempsey_log_total++;
}

static uint32_t log_tail_pos(void)
{
	uint32_t total = dempsey_log_total;

	if (total > DEMPSEY_LOG_BUF_SIZE)
		return total - DEMPSEY_LOG_BUF_SIZE;
	return 0;
}

/* ------------------------------------------------------------------ */
/* DMA structures (64-byte cache-line aligned)                         */
/* ------------------------------------------------------------------ */

struct ci_dqh {
	uint32_t config;
	uint32_t current;
	uint32_t next;
	uint32_t token;
	uint32_t buf[5];
	uint32_t reserved;
	uint8_t setup[8];
	uint32_t pad[4];
} __attribute__((aligned(64)));

struct ci_dtd {
	uint32_t next;
	uint32_t token;
	uint32_t buf[5];
	uint32_t pad[9];
} __attribute__((aligned(64)));

struct usb_setup {
	uint8_t bmRequestType;
	uint8_t bRequest;
	uint16_t wValue;
	uint16_t wIndex;
	uint16_t wLength;
} __attribute__((packed));

static struct ci_dqh dqh_list[DQH_COUNT] __attribute__((aligned(2048)));
static struct ci_dtd dtd_ep0_in __attribute__((aligned(64)));
static struct ci_dtd dtd_ep0_out __attribute__((aligned(64)));
static struct ci_dtd dtd_ep1_in __attribute__((aligned(64)));
static struct ci_dtd dtd_ep1_out __attribute__((aligned(64)));

static uint8_t ep0_tx_buf[256] __attribute__((aligned(64)));
static uint8_t ep0_rx_buf[64] __attribute__((aligned(64)));
static uint8_t ep1_tx_buf[ADB_MAXDATA] __attribute__((aligned(64)));
static uint8_t ep1_rx_buf[512] __attribute__((aligned(64)));

/* ------------------------------------------------------------------ */
/* Driver state                                                        */
/* ------------------------------------------------------------------ */

static vm_offset_t usb_base;
static int usb_initialized;
static volatile int usb_in_poll;
static uint32_t dcache_line_size = 64U;

static uint8_t usb_config;
static uint16_t ep1_max_pkt = 512U;
static int ep0_in_busy;
static int ep0_out_busy;
static int ep1_in_busy;
static int ep1_out_busy;
static int ep0_in_needs_zlp;
static int ep0_expect_status_out;

/* ADB transport state */
static int adb_connected;
static uint32_t adb_peer_maxdata = ADB_MAXDATA;
static uint32_t adb_next_local_id = 1U;
static struct adb_stream adb_streams[ADB_MAX_STREAMS];

/* ADB RX reassembly state */
enum adb_rx_state {
	ADB_RX_HDR = 0,
	ADB_RX_DATA = 1,
};

static enum adb_rx_state rx_state;
static struct adb_msg rx_hdr;
static uint32_t rx_hdr_got;
static uint8_t rx_data[ADB_RX_MAX];
static uint32_t rx_data_got;
static uint32_t rx_data_rem;

/* ADB TX state */
enum adb_tx_state {
	ADB_TX_IDLE = 0,
	ADB_TX_HDR = 1,
	ADB_TX_DATA = 2,
	ADB_TX_ZLP = 3,
};

static enum adb_tx_state tx_state;
static struct adb_msg tx_hdr __attribute__((aligned(64)));
static uint32_t tx_data_len;
static struct adb_ctrl_pkt ctrl_q[ADB_CTRL_Q_SIZE];
static uint32_t ctrl_q_rd;
static uint32_t ctrl_q_wr;

/* ------------------------------------------------------------------ */
/* Register and cache helpers                                          */
/* ------------------------------------------------------------------ */

static inline uint32_t usb_read(uint32_t off)
{
	return *(volatile uint32_t *)(usb_base + off);
}

static inline void usb_write(uint32_t off, uint32_t val)
{
	*(volatile uint32_t *)(usb_base + off) = val;
}

static void dcache_detect_line(void)
{
	uint32_t ctr;

	__asm__ volatile("mrc p15, 0, %0, c0, c0, 1" : "=r"(ctr));
	dcache_line_size = 4U << ((ctr >> 16) & 0xFU);
	if (dcache_line_size < 32U || dcache_line_size > 128U)
		dcache_line_size = 64U;
}

static void dcache_clean(const void *addr, uint32_t len)
{
	uint32_t line = dcache_line_size;
	uint32_t start = (uint32_t)(uintptr_t)addr & ~(line - 1U);
	uint32_t end = ((uint32_t)(uintptr_t)addr + len + line - 1U) & ~(line - 1U);
	uint32_t p;

	__asm__ volatile("dsb sy" ::: "memory");
	for (p = start; p < end; p += line)
		__asm__ volatile("mcr p15, 0, %0, c7, c10, 1" :: "r"(p) : "memory");
	__asm__ volatile("dsb sy" ::: "memory");
}

static void dcache_inval(const void *addr, uint32_t len)
{
	uint32_t line = dcache_line_size;
	uint32_t start = (uint32_t)(uintptr_t)addr & ~(line - 1U);
	uint32_t end = ((uint32_t)(uintptr_t)addr + len + line - 1U) & ~(line - 1U);
	uint32_t p;

	__asm__ volatile("dsb sy" ::: "memory");
	for (p = start; p < end; p += line)
		__asm__ volatile("mcr p15, 0, %0, c7, c6, 1" :: "r"(p) : "memory");
	__asm__ volatile("dsb sy" ::: "memory");
}

static inline uint32_t usb_pa(const void *va)
{
	return (uint32_t)kvtophys((vm_offset_t)(uintptr_t)va);
}

static void dtd_fill_bufs(struct ci_dtd *dtd, uint32_t pa, uint32_t len)
{
	uint32_t i;
	uint32_t page = pa & ~0xFFFU;

	dtd->buf[0] = pa;
	for (i = 1; i < 5; i++) {
		page += 0x1000U;
		dtd->buf[i] = (len > 0U) ? page : 0U;
	}
}

static void ep_prime(int dqh_idx, struct ci_dtd *dtd, uint32_t pa,
		     uint32_t len, uint32_t prime_bit)
{
	struct ci_dqh *qh = &dqh_list[dqh_idx];
	uint32_t dtd_pa = usb_pa(dtd);

	dtd->next = DTD_TERMINATE;
	dtd->token = (len << 16) | DTD_IOC | DTD_ACTIVE;
	dtd_fill_bufs(dtd, pa, len);
	dcache_clean(dtd, sizeof(*dtd));

	qh->next = dtd_pa;
	qh->token &= ~(DTD_ACTIVE | DTD_HALTED);
	dcache_clean(qh, sizeof(*qh));

	usb_write(USB_ENDPTPRIME, prime_bit);
	__asm__ volatile("dsb sy" ::: "memory");
}

static void ep_stall(uint32_t ep, int is_in)
{
	uint32_t reg = USB_ENDPTCTRL(ep);
	uint32_t val = usb_read(reg);

	val |= is_in ? ENDPTCTRL_TXS : ENDPTCTRL_RXS;
	usb_write(reg, val);
}

static void ep_clear_stall(uint32_t ep, int is_in)
{
	uint32_t reg = USB_ENDPTCTRL(ep);
	uint32_t val = usb_read(reg);

	if (is_in) {
		val &= ~ENDPTCTRL_TXS;
		val |= ENDPTCTRL_TXR;
	} else {
		val &= ~ENDPTCTRL_RXS;
		val |= ENDPTCTRL_RXR;
	}
	usb_write(reg, val);
}

static void ep0_send(const void *data, uint32_t len, uint16_t wLength)
{
	if (len > sizeof(ep0_tx_buf))
		len = sizeof(ep0_tx_buf);
	ep0_in_needs_zlp = (len < wLength && len > 0U && (len % 64U) == 0U);
	ep0_expect_status_out = 1;
	if (len > 0U && data) {
		memcpy(ep0_tx_buf, data, len);
		dcache_clean(ep0_tx_buf, len);
	}
	ep0_in_busy = 1;
	ep_prime(DQH_EP0_IN, &dtd_ep0_in, usb_pa(ep0_tx_buf), len, EP_BIT_IN(0));
}

static void ep0_send_zlp(int expect_status_out)
{
	ep0_in_needs_zlp = 0;
	ep0_expect_status_out = expect_status_out;
	ep0_in_busy = 1;
	ep_prime(DQH_EP0_IN, &dtd_ep0_in, usb_pa(ep0_tx_buf), 0, EP_BIT_IN(0));
}

static void ep0_recv_status(void)
{
	ep0_out_busy = 1;
	ep_prime(DQH_EP0_OUT, &dtd_ep0_out, usb_pa(ep0_rx_buf), 0, EP_BIT_OUT(0));
}

static void ep1_arm_rx(void)
{
	if (ep1_out_busy || !usb_config)
		return;
	dcache_inval(ep1_rx_buf, sizeof(ep1_rx_buf));
	ep1_out_busy = 1;
	ep_prime(DQH_EP1_OUT, &dtd_ep1_out, usb_pa(ep1_rx_buf),
		 sizeof(ep1_rx_buf), EP_BIT_OUT(1));
}

static void update_speed(void)
{
	uint32_t pspd = (usb_read(USB_PORTSC) & PORTSC_PSPD_MASK) >> PORTSC_PSPD_SHIFT;

	ep1_max_pkt = (pspd == PORTSC_PSPD_HS) ? 512U : 64U;
	usb_cfg_desc[22] = (uint8_t)(ep1_max_pkt & 0xFFU);
	usb_cfg_desc[23] = (uint8_t)((ep1_max_pkt >> 8) & 0xFFU);
	usb_cfg_desc[29] = (uint8_t)(ep1_max_pkt & 0xFFU);
	usb_cfg_desc[30] = (uint8_t)((ep1_max_pkt >> 8) & 0xFFU);

	dqh_list[DQH_EP1_OUT].config = ((uint32_t)ep1_max_pkt << 16);
	dqh_list[DQH_EP1_IN].config = ((uint32_t)ep1_max_pkt << 16) | (1U << 29);
	dcache_clean(&dqh_list[DQH_EP1_OUT], sizeof(struct ci_dqh) * 2U);
}

static void configure_ep1(void)
{
	update_speed();
	dqh_list[DQH_EP1_OUT].next = DTD_TERMINATE;
	dqh_list[DQH_EP1_IN].next = DTD_TERMINATE;
	dcache_clean(&dqh_list[DQH_EP1_OUT], sizeof(struct ci_dqh) * 2U);

	usb_write(USB_ENDPTCTRL(1),
		  ENDPTCTRL_RXT_BULK | ENDPTCTRL_RXR | ENDPTCTRL_RXE |
		  ENDPTCTRL_TXT_BULK | ENDPTCTRL_TXR | ENDPTCTRL_TXE);
}

/* ------------------------------------------------------------------ */
/* ADB protocol state machine                                          */
/* ------------------------------------------------------------------ */

static uint32_t adb_checksum(const uint8_t *data, uint32_t len)
{
	uint32_t sum = 0;
	uint32_t i;

	for (i = 0; i < len; i++)
		sum += data[i];
	return sum;
}

static void adb_reset_state(void)
{
	uint32_t i;

	adb_connected = 0;
	adb_peer_maxdata = ADB_MAXDATA;
	rx_state = ADB_RX_HDR;
	rx_hdr_got = 0;
	rx_data_got = 0;
	rx_data_rem = 0;
	tx_state = ADB_TX_IDLE;
	ctrl_q_rd = 0;
	ctrl_q_wr = 0;
	for (i = 0; i < ADB_MAX_STREAMS; i++) {
		adb_streams[i].active = 0;
		adb_streams[i].tx_ready = 0;
	}
}

static void adb_queue_ctrl(uint32_t cmd, uint32_t arg0, uint32_t arg1,
			   const void *data, uint32_t len)
{
	struct adb_ctrl_pkt *pkt;
	uint32_t next_wr = (ctrl_q_wr + 1U) % ADB_CTRL_Q_SIZE;

	if (next_wr == ctrl_q_rd)
		return;
	if (len > sizeof(pkt->data))
		len = sizeof(pkt->data);
	pkt = &ctrl_q[ctrl_q_wr];
	pkt->msg.command = cmd;
	pkt->msg.arg0 = arg0;
	pkt->msg.arg1 = arg1;
	pkt->msg.data_length = len;
	pkt->msg.data_check = len ? adb_checksum((const uint8_t *)data, len) : 0U;
	pkt->msg.magic = cmd ^ 0xFFFFFFFFU;
	if (len && data)
		memcpy(pkt->data, data, len);
	ctrl_q_wr = next_wr;
}

static struct adb_stream *adb_find_stream(uint32_t local_id)
{
	uint32_t i;

	for (i = 0; i < ADB_MAX_STREAMS; i++) {
		if (adb_streams[i].active && adb_streams[i].local_id == local_id)
			return &adb_streams[i];
	}
	return NULL;
}

static struct adb_stream *adb_alloc_stream(uint32_t remote_id)
{
	uint32_t i;

	for (i = 0; i < ADB_MAX_STREAMS; i++) {
		if (!adb_streams[i].active) {
			struct adb_stream *st = &adb_streams[i];

			st->active = 1;
			st->tx_ready = 1;
			st->local_id = adb_next_local_id++;
			if (adb_next_local_id == 0U)
				adb_next_local_id = 1U;
			st->remote_id = remote_id;
			st->log_rd = log_tail_pos();
			return st;
		}
	}
	return NULL;
}

static int str_starts_with(const char *s, const char *prefix)
{
	while (*prefix) {
		if (*s++ != *prefix++)
			return 0;
	}
	return 1;
}

static void adb_handle_msg(const struct adb_msg *msg, const uint8_t *data,
			   uint32_t len)
{
	struct adb_stream *st;

	switch (msg->command) {
	case ADB_A_CNXN:
		adb_reset_state();
		adb_connected = 1;
		adb_peer_maxdata = (msg->arg1 && msg->arg1 < ADB_MAXDATA) ?
		    msg->arg1 : ADB_MAXDATA;
		adb_queue_ctrl(ADB_A_CNXN, ADB_VERSION, ADB_MAXDATA,
			       ADB_BANNER, (uint32_t)(sizeof(ADB_BANNER) - 1U));
		break;

	case ADB_A_OPEN: {
		char svc[ADB_RX_MAX + 1U];
		uint32_t slen = (len < ADB_RX_MAX) ? len : ADB_RX_MAX;

		if (slen && data)
			memcpy(svc, data, slen);
		svc[slen] = '\0';

		/*
		 * Accept logcat / shell / exec / dmesg requests from `adb logcat`
		 * and `adb shell`. Everything else gets A_CLSE so host tools do
		 * not hang waiting for unsupported services.
		 */
		if (str_starts_with(svc, "shell:") ||
		    str_starts_with(svc, "shell,") ||
		    str_starts_with(svc, "exec:") ||
		    str_starts_with(svc, "logcat")) {
			st = adb_alloc_stream(msg->arg0);
			if (st) {
				adb_queue_ctrl(ADB_A_OKAY, st->local_id,
					       st->remote_id, NULL, 0);
			} else {
				adb_queue_ctrl(ADB_A_CLSE, 0, msg->arg0, NULL, 0);
			}
		} else {
			adb_queue_ctrl(ADB_A_CLSE, 0, msg->arg0, NULL, 0);
		}
		break;
	}

	case ADB_A_OKAY:
		st = adb_find_stream(msg->arg1);
		if (st)
			st->tx_ready = 1;
		break;

	case ADB_A_WRTE:
		st = adb_find_stream(msg->arg1);
		if (st)
			adb_queue_ctrl(ADB_A_OKAY, st->local_id, st->remote_id, NULL, 0);
		else
			adb_queue_ctrl(ADB_A_CLSE, msg->arg1, msg->arg0, NULL, 0);
		break;

	case ADB_A_CLSE:
		st = adb_find_stream(msg->arg1);
		if (st) {
			st->active = 0;
			st->tx_ready = 0;
			adb_queue_ctrl(ADB_A_CLSE, st->local_id, st->remote_id, NULL, 0);
		}
		break;

	default:
		break;
	}
}

static void adb_rx_bytes(const uint8_t *buf, uint32_t len)
{
	while (len > 0U) {
		if (rx_state == ADB_RX_HDR) {
			uint32_t need = (uint32_t)sizeof(rx_hdr) - rx_hdr_got;
			uint32_t take = (len < need) ? len : need;

			memcpy((uint8_t *)&rx_hdr + rx_hdr_got, buf, take);
			rx_hdr_got += take;
			buf += take;
			len -= take;

			if (rx_hdr_got == sizeof(rx_hdr)) {
				rx_hdr_got = 0;
				if (rx_hdr.magic != (rx_hdr.command ^ 0xFFFFFFFFU))
					continue;
				if (rx_hdr.data_length == 0U) {
					adb_handle_msg(&rx_hdr, NULL, 0);
				} else {
					rx_data_got = 0;
					rx_data_rem = rx_hdr.data_length;
					rx_state = ADB_RX_DATA;
				}
			}
		} else {
			uint32_t take = (len < rx_data_rem) ? len : rx_data_rem;
			uint32_t space = (rx_data_got < ADB_RX_MAX) ?
			    (ADB_RX_MAX - rx_data_got) : 0U;
			uint32_t copy = (take < space) ? take : space;

			if (copy > 0U)
				memcpy(rx_data + rx_data_got, buf, copy);
			rx_data_got += copy;
			rx_data_rem -= take;
			buf += take;
			len -= take;

			if (rx_data_rem == 0U) {
				rx_state = ADB_RX_HDR;
				adb_handle_msg(&rx_hdr, rx_data, rx_data_got);
			}
		}
	}
}

static void adb_start_tx_hdr(const struct adb_msg *msg, const uint8_t *data,
			     uint32_t len)
{
	tx_hdr = *msg;
	tx_data_len = len;
	if (len > 0U && data)
		memcpy(ep1_tx_buf, data, len);

	tx_state = ADB_TX_HDR;
	ep1_in_busy = 1;
	dcache_clean(&tx_hdr, sizeof(tx_hdr));
	ep_prime(DQH_EP1_IN, &dtd_ep1_in, usb_pa(&tx_hdr),
		 sizeof(tx_hdr), EP_BIT_IN(1));
}

static void adb_tx_kick(void)
{
	uint32_t i;

	if (!usb_config || ep1_in_busy || tx_state != ADB_TX_IDLE)
		return;

	/* Prioritize protocol control packets (CNXN / OKAY / CLSE). */
	if (ctrl_q_rd != ctrl_q_wr) {
		struct adb_ctrl_pkt *pkt = &ctrl_q[ctrl_q_rd];

		ctrl_q_rd = (ctrl_q_rd + 1U) % ADB_CTRL_Q_SIZE;
		adb_start_tx_hdr(&pkt->msg, pkt->data, pkt->msg.data_length);
		return;
	}

	if (!adb_connected)
		return;

	/* Stream pending kernel log bytes to any ready stream. */
	for (i = 0; i < ADB_MAX_STREAMS; i++) {
		struct adb_stream *st = &adb_streams[i];
		uint32_t total, tail, avail, n;
		struct adb_msg msg;

		if (!st->active || !st->tx_ready)
			continue;

		total = dempsey_log_total;
		tail = log_tail_pos();
		if (st->log_rd < tail)
			st->log_rd = tail;
		if (st->log_rd >= total)
			continue;

		avail = total - st->log_rd;
		if (avail > adb_peer_maxdata)
			avail = adb_peer_maxdata;
		if (avail > 1500U)
			avail = 1500U;
		if (ep1_max_pkt && (avail % ep1_max_pkt) == 0U && avail > 1U)
			avail--;

		for (n = 0; n < avail; n++)
			ep1_tx_buf[n] = dempsey_log_buf[(st->log_rd + n) & DEMPSEY_LOG_BUF_MASK];
		st->log_rd += avail;
		st->tx_ready = 0;

		msg.command = ADB_A_WRTE;
		msg.arg0 = st->local_id;
		msg.arg1 = st->remote_id;
		msg.data_length = avail;
		msg.data_check = adb_checksum(ep1_tx_buf, avail);
		msg.magic = ADB_A_WRTE ^ 0xFFFFFFFFU;

		adb_start_tx_hdr(&msg, NULL, avail);
		return;
	}
}

/* ------------------------------------------------------------------ */
/* EP0 SETUP handling                                                  */
/* ------------------------------------------------------------------ */

static void handle_get_descriptor(const struct usb_setup *s)
{
	uint8_t type = (uint8_t)(s->wValue >> 8);
	uint8_t idx = (uint8_t)(s->wValue & 0xFFU);

	switch (type) {
	case USB_DESC_DEVICE:
		ep0_send(usb_dev_desc, (s->wLength < sizeof(usb_dev_desc)) ?
			 s->wLength : sizeof(usb_dev_desc), s->wLength);
		return;

	case USB_DESC_DEV_QUALIFIER:
		ep0_send(usb_dev_qual_desc,
			 (s->wLength < sizeof(usb_dev_qual_desc)) ?
			 s->wLength : sizeof(usb_dev_qual_desc), s->wLength);
		return;

	case USB_DESC_CONFIG:
		update_speed();
		ep0_send(usb_cfg_desc, (s->wLength < sizeof(usb_cfg_desc)) ?
			 s->wLength : sizeof(usb_cfg_desc), s->wLength);
		return;

	case USB_DESC_STRING: {
		uint8_t desc[128];
		uint32_t len, i;

		if (idx == 0U) {
			desc[0] = 4;
			desc[1] = USB_DESC_STRING;
			desc[2] = 0x09;
			desc[3] = 0x04;
			len = 4;
		} else if (idx < (sizeof(usb_strings) / sizeof(usb_strings[0])) &&
			   usb_strings[idx]) {
			const char *str = usb_strings[idx];

			desc[1] = USB_DESC_STRING;
			for (i = 0; str[i] && (2U + i * 2U + 1U) < sizeof(desc); i++) {
				desc[2U + i * 2U] = (uint8_t)str[i];
				desc[2U + i * 2U + 1U] = 0;
			}
			len = 2U + i * 2U;
			desc[0] = (uint8_t)len;
		} else {
			ep_stall(0, 1);
			return;
		}
		ep0_send(desc, (s->wLength < len) ? s->wLength : len, s->wLength);
		return;
	}

	default:
		ep_stall(0, 1);
		return;
	}
}

static void handle_setup(void)
{
	struct usb_setup s;
	uint32_t cmd;
	uint32_t tries;

	/* Clear setup status bit before reading per ChipIdea SUTW procedure. */
	usb_write(USB_ENDPTSETUPSTAT, 1U);
	for (tries = 0; tries < 10000U && (usb_read(USB_ENDPTSETUPSTAT) & 1U); tries++)
		;
	do {
		cmd = usb_read(USB_USBCMD);
		usb_write(USB_USBCMD, cmd | USBCMD_SUTW);
		dcache_inval(&dqh_list[DQH_EP0_OUT], sizeof(struct ci_dqh));
		memcpy(&s, dqh_list[DQH_EP0_OUT].setup, sizeof(s));
	} while (!(usb_read(USB_USBCMD) & USBCMD_SUTW));
	usb_write(USB_USBCMD, usb_read(USB_USBCMD) & ~USBCMD_SUTW);
	__asm__ volatile("dsb sy" ::: "memory");

	/* Flush any pending/stale EP0 transfer (hardware or software state). */
	{
		uint32_t mask = EP_BIT_OUT(0) | EP_BIT_IN(0);

		if (ep0_in_busy || ep0_out_busy ||
		    ((usb_read(USB_ENDPTSTAT) | usb_read(USB_ENDPTPRIME)) & mask)) {
			usb_write(USB_ENDPTFLUSH, mask);
			for (tries = 0; tries < 50000U && (usb_read(USB_ENDPTFLUSH) & mask); tries++)
				;
			usb_write(USB_ENDPTCOMPLETE, mask);
			ep0_in_busy = 0;
			ep0_out_busy = 0;
			ep0_in_needs_zlp = 0;
			ep0_expect_status_out = 0;
		}
	}

	if ((s.bmRequestType & USB_REQ_TYPE_MASK) != USB_REQ_TYPE_STD) {
		ep_stall(0, 1);
		return;
	}

	switch (s.bRequest) {
	case USB_REQ_GET_DESCRIPTOR:
		handle_get_descriptor(&s);
		break;

	case USB_REQ_SET_ADDRESS:
		usb_write(USB_DEVICEADDR, ((uint32_t)(s.wValue & 0x7FU) << 25) | (1U << 24));
		ep0_send_zlp(0);
		break;

	case USB_REQ_SET_CONFIGURATION:
		usb_config = (uint8_t)(s.wValue & 0xFFU);
		if (usb_config) {
			configure_ep1();
			ep1_out_busy = 0;
			ep1_in_busy = 0;
			adb_reset_state();
			ep1_arm_rx();
		} else {
			adb_reset_state();
		}
		ep0_send_zlp(0);
		break;

	case USB_REQ_GET_CONFIGURATION:
		ep0_send(&usb_config, 1, s.wLength);
		break;

	case USB_REQ_GET_STATUS: {
		uint16_t st = 0;

		ep0_send(&st, 2, s.wLength);
		break;
	}

	case USB_REQ_GET_INTERFACE: {
		uint8_t alt = 0;

		ep0_send(&alt, 1, s.wLength);
		break;
	}

	case USB_REQ_SET_INTERFACE:
		if (usb_config) {
			configure_ep1();
			ep1_out_busy = 0;
			ep1_in_busy = 0;
			ep1_arm_rx();
		}
		ep0_send_zlp(0);
		break;

	case USB_REQ_CLEAR_FEATURE:
		if ((s.bmRequestType & USB_REQ_RECP_MASK) == USB_REQ_RECP_EP &&
		    s.wValue == 0U) {
			uint32_t ep = s.wIndex & 0x0FU;
			int is_in = (s.wIndex & 0x80U) != 0U;

			if (ep > 0U && ep < 2U)
				ep_clear_stall(ep, is_in);
		}
		ep0_send_zlp(0);
		break;

	case USB_REQ_SET_FEATURE:
		ep0_send_zlp(0);
		break;

	default:
		ep_stall(0, 1);
		break;
	}
}

/* ------------------------------------------------------------------ */
/* Bus reset and interrupt polling                                     */
/* ------------------------------------------------------------------ */

static int dbg_once_poll;
static int dbg_once_rst;
static int dbg_once_stp;

static void usb_dbg_line(const char *tag, const char *k1, uint32_t v1,
			 const char *k2, uint32_t v2)
{
	static const char hex[] = "0123456789abcdef";
	char buf[48];
	uint32_t p = 0;
	int i;

	while (*tag && p < sizeof(buf) - 2U)
		buf[p++] = *tag++;
	while (*k1 && p < sizeof(buf) - 2U)
		buf[p++] = *k1++;
	for (i = 28; i >= 0 && p < sizeof(buf) - 2U; i -= 4)
		buf[p++] = hex[(v1 >> i) & 0xFU];
	if (p < sizeof(buf) - 2U)
		buf[p++] = ' ';
	while (*k2 && p < sizeof(buf) - 2U)
		buf[p++] = *k2++;
	for (i = 28; i >= 0 && p < sizeof(buf) - 2U; i -= 4)
		buf[p++] = hex[(v2 >> i) & 0xFU];
	buf[p++] = '\n';
	buf[p] = '\0';
	Dempsey_early_puts(buf);
}

static void handle_bus_reset(void)
{
	uint32_t tries;
	uint32_t portsc = usb_read(USB_PORTSC);

	usb_write(USB_DEVICEADDR, 0);
	/*
	 * Do not wipe a post-reset SETUP packet (e.g., GET_DESCRIPTOR) if the
	 * bus reset already ended before this poll ran and we were unconfigured.
	 */
	if ((portsc & PORTSC_PR) || usb_config != 0U)
		usb_write(USB_ENDPTSETUPSTAT, usb_read(USB_ENDPTSETUPSTAT));
	usb_write(USB_ENDPTCOMPLETE, usb_read(USB_ENDPTCOMPLETE));
	for (tries = 0; tries < 50000U && usb_read(USB_ENDPTPRIME); tries++)
		;
	usb_write(USB_ENDPTFLUSH, 0xFFFFFFFFU);
	for (tries = 0; tries < 50000U && usb_read(USB_ENDPTFLUSH); tries++)
		;
	dqh_list[DQH_EP0_OUT].next = DTD_TERMINATE;
	dqh_list[DQH_EP0_OUT].token = 0;
	dqh_list[DQH_EP0_IN].next = DTD_TERMINATE;
	dqh_list[DQH_EP0_IN].token = 0;
	dcache_clean(&dqh_list[DQH_EP0_OUT], sizeof(struct ci_dqh) * 2U);
	usb_config = 0;
	ep0_in_busy = 0;
	ep0_out_busy = 0;
	ep0_in_needs_zlp = 0;
	ep0_expect_status_out = 0;
	ep1_in_busy = 0;
	ep1_out_busy = 0;
	usb_write(USB_ENDPTCTRL(0), ENDPTCTRL_RXE | ENDPTCTRL_TXE);
	adb_reset_state();
}

static void handle_ep_complete(uint32_t complete)
{
	if (complete & EP_BIT_IN(0)) {
		ep0_in_busy = 0;
		if (ep0_in_needs_zlp) {
			ep0_send_zlp(1);
		} else if (ep0_expect_status_out) {
			ep0_expect_status_out = 0;
			ep0_recv_status();
		}
	}
	if (complete & EP_BIT_OUT(0)) {
		ep0_out_busy = 0;
	}
	if (complete & EP_BIT_IN(1)) {
		ep1_in_busy = 0;
		if (tx_state == ADB_TX_HDR) {
			if (tx_data_len > 0U) {
				tx_state = ADB_TX_DATA;
				ep1_in_busy = 1;
				dcache_clean(ep1_tx_buf, tx_data_len);
				ep_prime(DQH_EP1_IN, &dtd_ep1_in, usb_pa(ep1_tx_buf),
					 tx_data_len, EP_BIT_IN(1));
			} else {
				tx_state = ADB_TX_IDLE;
			}
		} else if (tx_state == ADB_TX_DATA) {
			if (ep1_max_pkt && (tx_data_len % ep1_max_pkt) == 0U) {
				tx_state = ADB_TX_ZLP;
				ep1_in_busy = 1;
				ep_prime(DQH_EP1_IN, &dtd_ep1_in, usb_pa(ep1_tx_buf),
					 0, EP_BIT_IN(1));
			} else {
				tx_state = ADB_TX_IDLE;
			}
		} else {
			tx_state = ADB_TX_IDLE;
		}
	}
	if (complete & EP_BIT_OUT(1)) {
		uint32_t rem, got;

		ep1_out_busy = 0;
		dcache_inval(&dtd_ep1_out, sizeof(dtd_ep1_out));
		rem = DTD_TOTAL_BYTES(dtd_ep1_out.token);
		got = (rem <= sizeof(ep1_rx_buf)) ? (sizeof(ep1_rx_buf) - rem) : 0U;
		if (!(dtd_ep1_out.token & DTD_ERR_MASK) && got > 0U) {
			dcache_inval(ep1_rx_buf, got);
			adb_rx_bytes(ep1_rx_buf, got);
		}
		ep1_arm_rx();
	}
}

void dempsey_usb_poll(void)
{
	uint32_t sts, setup_stat, complete;

	if (!usb_initialized || usb_in_poll)
		return;
	usb_in_poll = 1;

	sts = usb_read(USB_USBSTS);
	if (sts)
		usb_write(USB_USBSTS, sts);

	if (sts & USBSTS_URI)
		handle_bus_reset();
	if (sts & USBSTS_PCI)
		update_speed();

	setup_stat = usb_read(USB_ENDPTSETUPSTAT);
	if (setup_stat & 1U)
		handle_setup();

	complete = usb_read(USB_ENDPTCOMPLETE);
	if (complete) {
		usb_write(USB_ENDPTCOMPLETE, complete);
		handle_ep_complete(complete);
	}

	adb_tx_kick();

	if (!dbg_once_poll) {
		dbg_once_poll = 1;
		usb_dbg_line("usb: p ", "sts=", sts, "otg=", usb_read(USB_OTGSC));
	}
	if ((sts & USBSTS_URI) && !dbg_once_rst) {
		dbg_once_rst = 1;
		usb_dbg_line("usb: r ", "psc=", usb_read(USB_PORTSC), "sts=", sts);
	}
	if ((setup_stat & 1U) && !dbg_once_stp) {
		uint32_t s0 = 0, s1 = 0;

		dbg_once_stp = 1;
		memcpy(&s0, dqh_list[DQH_EP0_OUT].setup, 4);
		memcpy(&s1, dqh_list[DQH_EP0_OUT].setup + 4, 4);
		usb_dbg_line("usb: s ", "s0=", s0, "s1=", s1);
	}

	usb_in_poll = 0;
}

int dempsey_usb_ready(void)
{
	return usb_initialized;
}

/* ------------------------------------------------------------------ */
/* Clock check and controller init                                     */
/* ------------------------------------------------------------------ */

static void dempsey_usb_enable_clocks(void)
{
	vm_offset_t gcc = ml_io_map(DEMPSEY_GCC_PA, DEMPSEY_GCC_MAP_BYTES);
	volatile uint32_t *ahb;
	volatile uint32_t *sys;
	uint32_t tries;

	if (!gcc)
		return;
	ahb = (volatile uint32_t *)(gcc + GCC_USB_HS_AHB_CBCR);
	sys = (volatile uint32_t *)(gcc + GCC_USB_HS_SYSTEM_CBCR);

	/*
	 * If lk2nd handed off from fastboot, the USB HS clocks and PHY rails
	 * are already running; only enable branch clocks if CLK_OFF is set.
	 */
	if (*ahb & GCC_CBCR_CLK_OFF) {
		*ahb |= GCC_CBCR_CLK_ENABLE;
		for (tries = 0; tries < 10000U && (*ahb & GCC_CBCR_CLK_OFF); tries++)
			;
	}
	if (*sys & GCC_CBCR_CLK_OFF) {
		*sys |= GCC_CBCR_CLK_ENABLE;
		for (tries = 0; tries < 10000U && (*sys & GCC_CBCR_CLK_OFF); tries++)
			;
	}
	__asm__ volatile("dsb sy" ::: "memory");
}

static int ulpi_read(uint8_t addr, uint8_t *out)
{
	uint32_t tries;
	uint32_t val;

	usb_write(USB_ULPI_VIEWPORT, ULPI_RUN | ((uint32_t)addr << ULPI_ADDR_SHIFT));
	for (tries = 0; tries < 50000U; tries++) {
		val = usb_read(USB_ULPI_VIEWPORT);
		if (!(val & ULPI_RUN)) {
			*out = (uint8_t)((val >> ULPI_DATRD_SHIFT) & 0xFFU);
			return 1;
		}
	}
	return 0;
}

static int ulpi_write(uint8_t addr, uint8_t data)
{
	uint32_t tries;

	usb_write(USB_ULPI_VIEWPORT,
		  ULPI_RUN | ULPI_RW | ((uint32_t)addr << ULPI_ADDR_SHIFT) | data);
	for (tries = 0; tries < 50000U; tries++) {
		if (!(usb_read(USB_ULPI_VIEWPORT) & ULPI_RUN))
			return 1;
	}
	return 0;
}

static void dempsey_usb_phy_wake(uint8_t *vid, uint8_t *fc_old, uint8_t *oc_old)
{
	uint32_t tries;
	uint8_t v = 0, fc = 0, oc = 0;

	/* Select ULPI transceiver in PORTSC (bits 31:30 = 2). */
	usb_write(USB_PORTSC, (usb_read(USB_PORTSC) & ~PORTSC_PTS_MASK) | PORTSC_PTS_ULPI);

	/* Wake ULPI PHY if suspended (required after lk2nd udc_stop). */
	usb_write(USB_ULPI_VIEWPORT, ULPI_WU);
	for (tries = 0; tries < 50000U && (usb_read(USB_ULPI_VIEWPORT) & ULPI_WU); tries++)
		;

	if (ulpi_read(ULPI_VID_LO, &v))
		*vid = v;
	if (ulpi_read(ULPI_FUNC_CTRL, &fc))
		*fc_old = fc;
	if (ulpi_read(ULPI_OTG_CTRL, &oc))
		*oc_old = oc;

	/*
	 * Force VBUS session-valid in the MSM ULPI PHY (OTGSC.BSV was 0 /
	 * BSE was 1 after lk2nd handoff, preventing D+ pull-up).
	 */
	(void)ulpi_write(ULPI_MISC_A_SET,
			 ULPI_MISC_A_VBUSVLDEXTSEL | ULPI_MISC_A_VBUSVLDEXT);

	/* Clear DP_PULLDOWN (bit 1) and DM_PULLDOWN (bit 2) for device mode. */
	(void)ulpi_write(ULPI_OTG_CTRL_CLR, 0x06U);

	/* Active (SUSPENDM=1), normal opmode (00), FS attach (TERMSELECT=1, XCVR=01). */
	(void)ulpi_write(ULPI_FUNC_CTRL_CLR, 0x3AU);
	(void)ulpi_write(ULPI_FUNC_CTRL_SET, 0x45U);

	for (tries = 0; tries < 50000U; tries++)
		__asm__ volatile("nop");
}

void dempsey_usb_init(void)
{
	uint32_t tries;
	uint32_t i;
	uint8_t vid = 0xFF, fc_old = 0xFF, oc_old = 0xFF;

	if (usb_initialized)
		return;

	dcache_detect_line();
	dempsey_usb_enable_clocks();

	usb_base = ml_io_map(DEMPSEY_USB_OTG_PA, DEMPSEY_USB_OTG_MAP_BYTES);
	if (!usb_base)
		return;

	/* Clean disconnect and core reset (preserves ULPI PHY state from lk2nd). */
	usb_write(USB_USBCMD, 0);
	for (tries = 0; tries < 100000U && (usb_read(USB_USBCMD) & USBCMD_RS); tries++)
		;

	usb_write(USB_USBCMD, USBCMD_RST);
	for (tries = 0; tries < 200000U && (usb_read(USB_USBCMD) & USBCMD_RST); tries++)
		;

	/* Select ULPI PHY, wake it if suspended, clear pulldowns. */
	dempsey_usb_phy_wake(&vid, &fc_old, &oc_old);

	/*
	 * Configure the MSM HS-USB wrapper (per ci_hdrc_msm.c):
	 * disable AHB burst quirks, apply ULPI TX fix, and assert software
	 * session-valid control so the core sees BSV=1 and enters B_PERIPHERAL.
	 */
	usb_write(USB_AHBMODE, 0);
	{
		uint32_t gc2 = usb_read(USB_GENCONFIG_2);

		gc2 &= ~GENCFG2_ULPI_TX_PKT_EN_CLR_FIX;
		gc2 |= GENCFG2_SESS_VLD_CTRL_EN;
		usb_write(USB_GENCONFIG_2, gc2);
	}

	/* Switch to device mode with setup lockout disabled (SLOM). */
	usb_write(USB_USBMODE, USBMODE_CM_DEVICE | USBMODE_SLOM);

	/* Initialise endpoint queue heads. */
	memset(dqh_list, 0, sizeof(dqh_list));
	for (i = 0; i < DQH_COUNT; i++)
		dqh_list[i].next = DTD_TERMINATE;
	dqh_list[DQH_EP0_OUT].config = (64U << 16) | (1U << 15); /* IOS */
	dqh_list[DQH_EP0_IN].config = (64U << 16) | (1U << 29);  /* ZLT */
	dqh_list[DQH_EP1_OUT].config = (512U << 16);
	dqh_list[DQH_EP1_IN].config = (512U << 16) | (1U << 29); /* ZLT */
	dcache_clean(dqh_list, sizeof(dqh_list));

	usb_write(USB_ENDPOINTLISTADDR, usb_pa(dqh_list));
	usb_write(USB_DEVICEADDR, 0);
	usb_write(USB_ENDPTCTRL(0), ENDPTCTRL_RXE | ENDPTCTRL_TXE);
	/*
	 * Assert SESS_VLD_CTRL first so BSV=1 settles in the link/OTG core
	 * before clearing status flags and pulling up D+ (RS=1).
	 */
	usb_write(USB_USBCMD, USBCMD_SESS_VLD_CTRL);
	__asm__ volatile("dsb sy" ::: "memory");
	for (tries = 0; tries < 100000U; tries++)
		__asm__ volatile("nop");

	usb_write(USB_USBSTS, usb_read(USB_USBSTS));
	usb_write(USB_ENDPTSETUPSTAT, usb_read(USB_ENDPTSETUPSTAT));
	usb_write(USB_ENDPTCOMPLETE, usb_read(USB_ENDPTCOMPLETE));
	usb_write(USB_USBINTR, USBSTS_INTR_MASK);

	/* Pull up D+ (RS=1) while keeping SESS_VLD_CTRL asserted. */
	usb_write(USB_USBCMD, USBCMD_RS | USBCMD_SESS_VLD_CTRL);
	__asm__ volatile("dsb sy" ::: "memory");
	for (tries = 0; tries < 100000U; tries++)
		__asm__ volatile("nop");
	usb_dbg_line("usb: i ", "psc=", usb_read(USB_PORTSC), "otg=", usb_read(USB_OTGSC));

	usb_initialized = 1;
}

#endif /* BOARD_CONFIG_MSM8226_DEMPSEY */
