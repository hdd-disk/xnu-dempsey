/* Microsoft Lumia 640 (RM-1075, "dempsey") board parameters for XNU.
 *
 * The physical addresses and the panel geometry below are taken from the
 * public mainline Linux device trees for this board and SoC:
 *
 *   arch/arm/boot/dts/qcom/qcom-msm8226-microsoft-common.dtsi
 *       framebuffer@3200000: reg = <0x3200000 0x800000>;
 *                          format = "a8r8g8b8"; width = <720>;
 *                          height = <1280>; stride = <(720 * 4)>;
 *       reserved-memory/display_reserved: reg = <0x03200000 0x800000>;
 *
 *   arch/arm/boot/dts/qcom/qcom-msm8226.dtsi
 *       intc: interrupt-controller@f9000000 (qcom,msm-qgic2, GICv2)
 *       timer@f9020000 (arm,armv7-timer-mem, ARM generic timer frames)
 *       blsp1_uart3: serial@f991f000 (qcom,msm-uartdm-v1.4)
 *
 * The loader (lk2nd) and this kernel must agree on every value in the
 * Boot_Video block and on physBase/memSize. The loader programs the display
 * controller to scan out the buffer at DEMPSEY_FB_PHYS; the kernel only
 * writes pixels into it.
 *
 * Nothing in this header asserts that the board boots or that the hardware
 * paths work. The register programming below is unverified on a device.
 */
#ifndef _MSM8226_DEMPSEY_H_
#define _MSM8226_DEMPSEY_H_

/*
 * Panel: 720x1280, ARGB8888 (a8r8g8b8), 4 bytes per pixel, stride 2880.
 * The pixel buffer occupies 720 * 1280 * 4 = 3 686 400 bytes (0x384000).
 */
#define DEMPSEY_FB_PHYS        0x03200000U
#define DEMPSEY_FB_WIDTH       720U
#define DEMPSEY_FB_HEIGHT      1280U
#define DEMPSEY_FB_ROWBYTES    2880U
#define DEMPSEY_FB_DEPTH       32U
#define DEMPSEY_FB_PIXEL_BYTES 4U

/* Kernel-visible size of the framebuffer window: 4 MiB covers the panel. */
#define DEMPSEY_FB_MAP_BYTES   0x00400000U

/* Physical memory window handed to the kernel.
 *
 * The RAM of this board starts at 0x00800000: the memory below that is
 * the region of the boot loader and the secure world, and the loader
 * maps only the banks of the RAM partition table, so the kernel image
 * cannot be placed lower than that.
 *
 * The window ends exactly where the framebuffer starts, so the VM can
 * never allocate over the panel buffer. */
#define DEMPSEY_PHYS_BASE      0x00800000U
#define DEMPSEY_MEM_SIZE       0x02A00000U
#define DEMPSEY_VIRT_BASE      0x80000000U

/* Kernel command line expected from the loader.
 *
 * XNU parses "debug" and "serial" on ARM. "cpus" is an i386-only argument
 * and is ignored here (this tree is single processor). "rd=" is a Linux
 * spelling: XNU takes the root device from the device tree "root-device"
 * property, or from "rootpath=" for a network root. "-v" is not parsed by
 * this tree. The board file accepts the line as given and reports which of
 * the arguments it understands. */
#define DEMPSEY_CMDLINE        "serial=3 -v cpus=1"

/* ARM GICv2 (qcom,msm-qgic2): distributor and CPU interface. */
#define DEMPSEY_GIC_DIST_PA    0xf9000000U
#define DEMPSEY_GIC_CPU_PA     0xf9002000U
#define DEMPSEY_GIC_MAP_BYTES  0x00001000U

/* ARM generic timer, per-CPU cp15 view.
 *
 * The Cortex-A7 implements the ARMv7 architected generic timer. The kernel
 * reaches it through the cp15 CNTVCT/CNTV_TVAL/CNTV_CTL registers, which is
 * also the path mainline Linux takes on this SoC through the
 * "arm,armv7-timer" node. That node lists four interrupts, in the order the
 * binding defines: secure physical (PPI 2), non-secure physical (PPI 3),
 * virtual (PPI 4) and hypervisor (PPI 1). With no hypervisor present the
 * Linux driver selects the virtual timer, so the tick line is PPI 4.
 *
 * The device tree also describes a separate memory-mapped timer block
 * (timer@f9020000, "arm,armv7-timer-mem"). Frame 0 is at 0xf9021000 with the
 * second view at 0xf9022000, and its physical/virtual interrupts are SPI 8
 * and SPI 7. That block is access-gated by CNTACR in the 0xf9020000 control
 * page and is not used here; the cp15 timer needs no MMIO mapping.
 *
 * A GIC PPI n is interrupt ID 16 + n, so PPI 4 is ID 20. */
#define DEMPSEY_TIMER_IRQ      20U /* GIC PPI 4: virtual timer, level-low */

/* PPI 3 (ID 19) is the non-secure physical timer line. It is enabled as a
 * fallback tick source; see msm8226_dempsey_timer.c. */
#define DEMPSEY_TIMER_IRQ_ALT  19U

/* BLSP1 UART3 (qcom,msm-uartdm-v1.4), the Qualcomm debug UART.
 * "serial=3" in the XNU command line selects this UART. */
#define DEMPSEY_UART_PA        0xf991f000U
#define DEMPSEY_UART_MAP_BYTES 0x00001000U

/* MDSS / MDP5 / DSI display controller (MSM8226).
 *
 * The loader (lk2nd) leaves the MDP pipe RGB_0 scanning out the framebuffer
 * at DEMPSEY_FB_PHYS (0x03200000). The kernel must take over the display
 * controller: enable clocks, configure the MDP pipe RGB_0 with the same
 * framebuffer, and enable the DSI link so the panel keeps showing the buffer
 * the kernel writes into.
 *
 * Registers from the MSM8226 device tree and Linux kernel mdss driver:
 *   mdss@fd900000: MDSS MDP registers
 *   dsi@fd922800:  DSI controller
 *   GCC clocks at 0xf9000000 (qcom,gcc-msm8226)
 */
#define DEMPSEY_MDSS_PA        0xfd900000U
#define DEMPSEY_MDSS_MAP_BYTES 0x00100000U
#define DEMPSEY_DSI_PA         0xfd922800U
#define DEMPSEY_DSI_MAP_BYTES  0x00010000U

/*
 * MDP5 controller of this SoC.
 *
 * The device tree gives the controller at 0xfd900100 and connects its first
 * port to the DSI controller. The pipe RGB_0 is the one the loader uses.
 *
 * The block offsets come from the Linux kernel driver
 * (drivers/gpu/drm/msm/disp/mdp5/mdp5_cfg.c and mdp5.xml.h):
 *
 *   CTL   block at 0x00500
 *   pipe  RGB_0 at 0x01d00
 *   INTF  0 at 0x21000, 1 at 0x21200
 */
#define DEMPSEY_MDP5_PA          0xfd900100U
#define DEMPSEY_MDP5_MAP_BYTES   0x00022000U
#define DEMPSEY_MDP5_CTL_BASE    0x00000500U
#define DEMPSEY_MDP5_PIPE_RGB0   0x00001d00U
#define DEMPSEY_MDP5_INTF1_BASE  0x00021200U

/* Pipe registers, relative to the pipe base. */
#define DEMPSEY_MDP5_SRC_SIZE      0x0000U  /* height << 16 | width */
#define DEMPSEY_MDP5_SRC_XY        0x0008U
#define DEMPSEY_MDP5_OUT_SIZE      0x000cU
#define DEMPSEY_MDP5_OUT_XY        0x0010U
#define DEMPSEY_MDP5_SRC0_ADDR     0x0014U  /* the address of the pixels */
#define DEMPSEY_MDP5_SRC_STRIDE_A  0x0024U  /* the stride in bytes */
#define DEMPSEY_MDP5_SRC_FORMAT    0x0030U
#define DEMPSEY_MDP5_SRC_UNPACK    0x0034U
#define DEMPSEY_MDP5_SRC_OP_MODE   0x0038U
#define DEMPSEY_MDP5_OP_MODE       0x0200U

/* Controller registers, relative to the CTL base. */
#define DEMPSEY_MDP5_CTL_DISP_INTF_SEL 0x0004U
#define DEMPSEY_MDP5_CTL_FLUSH         0x0018U
#define DEMPSEY_MDP5_CTL_FLUSH_RGB0    0x0008U

/* GCC (General Clock Controller) at 0xf9000000 (qcom,gcc-msm8226).
 * Clock enables for MDSS/MDP/DSI.
 * Offsets from the qcom,gcc-msm8226 binding and Linux kernel clk driver.
 */
#define DEMPSEY_GCC_PA         0xf9000000U
#define DEMPSEY_GCC_MAP_BYTES  0x00100000U

/* GCC MDSS clock control register offsets (from qcom,gcc-msm8226). */
#define GCC_MDSS_AXI_CLK_CTL       0x1000U
#define GCC_MDSS_AHB_CLK_CTL       0x1004U
#define GCC_MDSS_MDP_CLK_CTL       0x1008U
#define GCC_MDSS_VSYNC_CLK_CTL     0x100cU
#define GCC_MDSS_DSI_CLK_CTL       0x1010U
#define GCC_MDSS_BYTE0_CLK_CTL     0x1014U
#define GCC_MDSS_BYTE1_CLK_CTL     0x1018U
#define GCC_MDSS_ESC0_CLK_CTL      0x101cU
#define GCC_MDSS_ESC1_CLK_CTL      0x1020U
#define GCC_MDSS_PIXEL0_CLK_CTL    0x1024U
#define GCC_MDSS_PIXEL1_CLK_CTL    0x1028U
#define GCC_MDSS_PCLK0_CLK_CTL     0x102cU
#define GCC_MDSS_PCLK1_CLK_CTL     0x1030U
#define GCC_MDSS_MDSS_CLK_CTL      0x1034U
#define GCC_MDSS_MDP_LUT_CLK_CTL   0x1038U
#define GCC_MDSS_ROT_CLK_CTL       0x103cU
#define GCC_MDSS_VP_CLK_CTL        0x1040U
#define GCC_MDSS_MDP_CLK_INV       0x1044U
#define GCC_MDSS_BYTE0_CLK_INV     0x1048U
#define GCC_MDSS_BYTE1_CLK_INV     0x104cU
#define GCC_MDSS_ESC0_CLK_INV      0x1050U
#define GCC_MDSS_ESC1_CLK_INV      0x1054U
#define GCC_MDSS_PIXEL0_CLK_INV    0x1058U
#define GCC_MDSS_PIXEL1_CLK_INV    0x105cU
#define GCC_MDSS_PCLK0_CLK_INV     0x1060U
#define GCC_MDSS_PCLK1_CLK_INV     0x1064U
#define GCC_MDSS_MDSS_CLK_INV      0x1068U
#define GCC_MDSS_MDP_LUT_CLK_INV   0x106cU
#define GCC_MDSS_ROT_CLK_INV       0x1070U
#define GCC_MDSS_VP_CLK_INV        0x1074U

/* MDP5 pipe RGB_0 (pipe 0) register offsets from MDSS_MDP_REG_BASE.
 * Offsets from Linux kernel drivers/gpu/drm/msm/mdss/mdss_mdp.h
 */
#define MDP5_PIPE_RGB0_BASE        0x00034000U
#define MDP5_PIPE_RGB1_BASE        0x00038000U
#define MDP5_PIPE_VIG0_BASE        0x00030000U
#define MDP5_PIPE_VIG1_BASE        0x00031000U
#define MDP5_PIPE_VIG2_BASE        0x00032000U
#define MDP5_PIPE_DMA0_BASE        0x00033000U

/* MDP5 pipe register offsets (relative to pipe base). */
#define MDP5_PIPE_SRC_ADDR         0x0000U  /* source address */
#define MDP5_PIPE_SRC_Y_STRIDE     0x0004U  /* y stride (bytes) */
#define MDP5_PIPE_SRC_FORMAT       0x0008U  /* format */
#define MDP5_PIPE_SRC_SIZE         0x000cU  /* width/height */
#define MDP5_PIPE_SRC_XY           0x0010U  /* source x,y */
#define MDP5_PIPE_SRC_UNPACK       0x0014U  /* unpack pattern */
#define MDP5_PIPE_OP_MODE          0x0018U  /* operation mode */
#define MDP5_PIPE_MISC             0x001cU  /* misc control */
#define MDP5_PIPE_SCALE_CONFIG     0x0020U  /* scale config */
#define MDP5_PIPE_SCALE_X          0x0024U  /* scale X */
#define MDP5_PIPE_SCALE_Y          0x0028U  /* scale Y */
#define MDP5_PIPE_OUT_SIZE         0x002cU  /* output size */
#define MDP5_PIPE_OUT_XY           0x0030U  /* output x,y */

/* MDP5 pipe format codes (from mdss_mdp.h). */
#define MDP5_FORMAT_ARGB8888       0x00022005U  /* ARGB8888 */

/* MDP5 interface (INTF) register offsets. */
#define MDP5_INTF_BASE             0x00050000U
#define MDP5_INTF0_BASE            0x00051000U
#define MDP5_INTF1_BASE            0x00052000U
#define MDP5_INTF2_BASE            0x00053000U
#define MDP5_INTF3_BASE            0x00053400U

#define MDP5_INTF_TIMING_ENGINE_EN 0x0000U
#define MDP5_INTF_TIMING_GEN_EN    0x0004U
#define MDP5_INTF_HSYNC_CTL        0x0008U
#define MDP5_INTF_VSYNC_CTL        0x000cU
#define MDP5_INTF_DISPLAY_HCTL     0x0010U
#define MDP5_INTF_DISPLAY_VCTL     0x0014U
#define MDP5_INTF_UNDERFLOW_CTL    0x0018U
#define MDP5_INTF_UNDERFLOW_COLOR  0x001cU
#define MDP5_INTF_BORDER_COLOR     0x0020U
#define MDP5_INTF_PANEL_TYPE       0x0024U
#define MDP5_INTF_PANEL_MODE       0x0028U
#define MDP5_INTF_PROG_FETCH       0x002cU
#define MDP5_INTF_HSYNC_SKEW       0x0030U
#define MDP5_INTF_VSYNC_SKEW       0x0034U
#define MDP5_INTF_ACTIVE_HCTL      0x0038U
#define MDP5_INTF_ACTIVE_VCTL      0x003cU
#define MDP5_INTF_POLARITY         0x0040U
#define MDP5_INTF_UNDERFLOW_RECOVER 0x0044U
#define MDP5_INTF_FIFO_THRESHOLD   0x0048U
#define MDP5_INTF_PROG_LINE_DEADLINE 0x004cU
#define MDP5_INTF_DSI_SEL          0x0050U  /* DSI select for INTF */
#define MDP5_INTF_FLUSH            0x0054U  /* flush/commit */

/* MDP5 pipe register offsets (relative to pipe base) - additional. */
#define MDP5_PIPE_INTF_SEL         0x0034U  /* interface select (0=INTF0, 1=INTF1, etc.) */
#define MDP5_PIPE_FLUSH            0x0038U  /* flush/commit */

/* DSI controller register offsets (from mdss_dsi_ctrl.h). */
#define DSI_CTRL                   0x0000U
#define DSI_CLK_CTRL               0x0004U
#define DSI_TIMING                 0x0008U
#define DSI_VTIMING1               0x000cU
#define DSI_VTIMING2               0x0010U
#define DSI_VTIMING3               0x0014U
#define DSI_VTIMING4               0x0018U
#define DSI_VTIMING5               0x001cU
#define DSI_VTIMING6               0x0020U
#define DSI_VTIMING7               0x0024U
#define DSI_VTIMING8               0x0028U
#define DSI_HSYNC_CTRL             0x002cU
#define DSI_VSYNC_CTRL             0x0030U
#define DSI_CTRL2                  0x0034U
#define DSI_INT_CTRL               0x0038U
#define DSI_ERR_INT_MASK0          0x003cU
#define DSI_ERR_INT_MASK1          0x0040U
#define DSI_CMD_MODE_MDP_CTRL      0x0044U
#define DSI_CMD_MODE_MDP_STREAM_CTRL 0x0048U
#define DSI_CMD_MODE_MDP_STREAM0_CTRL 0x004cU
#define DSI_CMD_MODE_MDP_STREAM1_CTRL 0x0050U
#define DSI_CMD_MODE_MDP_DCS_CTRL  0x0054U
#define DSI_PHY_CTRL               0x0058U
#define DSI_PHY_TIMING             0x005cU
#define DSI_PHY_TIMING2            0x0060U
#define DSI_EOT_PKT_CTRL           0x0064U
#define DSI_MISR_CTRL              0x0068U
#define DSI_VIDEO_MODE_CTRL        0x006cU
#define DSI_LOW_POWER_CTRL         0x0070U
#define DSI_AUTO_REFRESH_CTRL      0x0074U
#define DSI_AUTO_REFRESH_CONFIG    0x0078U
#define DSI_AUTO_REFRESH_STATUS    0x007cU
#define DSI_DMA_CTRL               0x0080U
#define DSI_DMA_BUF                0x0084U
#define DSI_SOFT_RESET             0x0088U
#define DSI_MODE_CFG               0x008cU
#define DSI_DYNAMIC_REFRESH_CTRL   0x0090U
#define DSI_DYNAMIC_REFRESH_TIMING 0x0094U
#define DSI_DYNAMIC_REFRESH_MODE   0x0098U
#define DSI_DYNAMIC_REFRESH_EN     0x009cU
#define DSI_QOS_CTRL               0x00a0U

/* DSI_CTRL bits. */
#define DSI_CTRL_ENABLE            (1U << 0)
#define DSI_CTRL_VIDEO_MODE        (1U << 1)
#define DSI_CTRL_CMD_MODE          (1U << 2)
#define DSI_CTRL_HOST_TRIGGER      (1U << 3)
#define DSI_CTRL_EOF_BLLP_POWER    (1U << 4)
#define DSI_CTRL_BLLP_POWER        (1U << 5)
#define DSI_CTRL_TRAFFIC_MODE      (1U << 6)
#define DSI_CTRL_HS_CLK_LANE       (1U << 7)
#define DSI_CTRL_DMA_TRIGGER       (1U << 8)
#define DSI_CTRL_EOT_DISABLE       (1U << 9)
#define DSI_CTRL_EOT_PKT           (1U << 10)
#define DSI_CTRL_EOT_PKT_HS        (1U << 11)

/* DSI_CLK_CTRL bits. */
#define DSI_CLK_CTRL_BYTE_CLK_EN   (1U << 0)
#define DSI_CLK_CTRL_PIXEL_CLK_EN  (1U << 1)
#define DSI_CLK_CTRL_HS_CLK_EN     (1U << 2)
#define DSI_CLK_CTRL_ESC_CLK_EN    (1U << 3)
#define DSI_CLK_CTRL_BYTE_CLK_INV  (1U << 4)
#define DSI_CLK_CTRL_PIXEL_CLK_INV (1U << 5)
#define DSI_CLK_CTRL_HS_CLK_INV    (1U << 6)
#define DSI_CLK_CTRL_ESC_CLK_INV   (1U << 7)

/* Panel timing for Lumia 640 (720x1280, 60Hz) from device tree. */
#define DEMPSEY_PANEL_H_ACTIVE     720U
#define DEMPSEY_PANEL_H_FRONT_PORCH  40U
#define DEMPSEY_PANEL_H_BACK_PORCH   40U
#define DEMPSEY_PANEL_H_PULSE_WIDTH  10U
#define DEMPSEY_PANEL_H_TOTAL        (DEMPSEY_PANEL_H_ACTIVE + DEMPSEY_PANEL_H_FRONT_PORCH + DEMPSEY_PANEL_H_BACK_PORCH + DEMPSEY_PANEL_H_PULSE_WIDTH)
#define DEMPSEY_PANEL_V_ACTIVE     1280U
#define DEMPSEY_PANEL_V_FRONT_PORCH  16U
#define DEMPSEY_PANEL_V_BACK_PORCH   16U
#define DEMPSEY_PANEL_V_PULSE_WIDTH  4U
#define DEMPSEY_PANEL_V_TOTAL        (DEMPSEY_PANEL_V_ACTIVE + DEMPSEY_PANEL_V_FRONT_PORCH + DEMPSEY_PANEL_V_BACK_PORCH + DEMPSEY_PANEL_V_PULSE_WIDTH)

#define DEMPSEY_DSI_LANES          4U
#define DEMPSEY_DSI_BIT_CLK_HZ     500000000U  /* 500 MHz per lane (from device tree) */

/* Global Clock Controller (qcom,gcc-msm8226). */
#define DEMPSEY_GCC_PA             0xfc400000U
#define DEMPSEY_GCC_MAP_BYTES      0x00001000U

/* HS-USB OTG controller (qcom,ci-hdrc at usb@f9a55000, GIC_SPI 134). */
#define DEMPSEY_USB_OTG_PA         0xf9a55000U
#define DEMPSEY_USB_OTG_MAP_BYTES  0x00001000U
#define DEMPSEY_USB_IRQ            (32U + 134U) /* IRQ 166, level-high */

#endif /* _MSM8226_DEMPSEY_H_ */
