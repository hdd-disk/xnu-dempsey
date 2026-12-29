/*
 * Minimal UART diagnostics for the XNU loader.
 *
 * BLSP1 UART3 (qcom,msm-uartdm-v1.4) at 0xf991f000 is the Qualcomm debug
 * UART of this SoC and the same UART that "serial=3" selects in the kernel.
 * lk2nd leaves it configured, so the loader can talk to the same console the
 * kernel will use.
 *
 * The register offsets are the ones the Linux msm_serial driver uses:
 * 32 bit accesses at the byte offsets below.
 */
#ifndef _XNU_LOADER_UART_H_
#define _XNU_LOADER_UART_H_

#include <stdint.h>

#define XNU_UART_BASE		0xf991f000U
#define XNU_UART_SR		0x08U
#define XNU_UART_NCF_TX		0x40U
#define XNU_UART_TF		0x70U
#define XNU_UART_SR_TX_READY	0x04U

static inline void xnu_uart_putc(char c)
{
	volatile uint32_t *uart = (volatile uint32_t *)(uintptr_t)XNU_UART_BASE;

	uart[XNU_UART_NCF_TX / 4] = 1;
	(void)uart[XNU_UART_NCF_TX / 4];
	while (!(uart[XNU_UART_SR / 4] & XNU_UART_SR_TX_READY))
		;
	uart[XNU_UART_TF / 4] = (uint32_t)(unsigned char)c;
}

static inline void xnu_uart_puts(const char *s)
{
	while (*s)
		xnu_uart_putc(*s++);
}

static inline void xnu_uart_hex(uint32_t v)
{
	static const char digits[] = "0123456789abcdef";
	int i;

	xnu_uart_puts("0x");
	for (i = 7; i >= 0; i--)
		xnu_uart_putc(digits[(v >> (i * 4)) & 0xf]);
}

#endif /* _XNU_LOADER_UART_H_ */
