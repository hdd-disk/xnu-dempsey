/* MSM8226 (Lumia 640 / dempsey) interrupt controller and timebase.
 *
 * GICv2 (qcom,msm-qgic2) plus the ARMv7 architected generic timer, reached
 * through cp15 (CNTVCT/CNTV_TVAL/CNTV_CTL), the same view mainline Linux
 * uses on this SoC. The virtual timer interrupt is GIC PPI 4 (ID 20); the
 * non-secure physical timer PPI 3 (ID 19) is enabled as a fallback line.
 *
 * The register definitions follow the public mainline Linux device tree and
 * the ARM GICv2 and generic timer architecture. The paths are unverified on
 * a physical device.
 */
#ifndef _MSM8226_DEMPSEY_TIMER_H_
#define _MSM8226_DEMPSEY_TIMER_H_

#include <mach/mach_types.h>

/* These six signatures exactly match SocDeviceDispatch in arm/protos.h. */
void Dempsey_interrupt_init(void);
void Dempsey_timebase_init(void);
void Dempsey_handle_interrupt(void *context);
uint64_t Dempsey_get_timebase(void);
uint64_t Dempsey_timer_value(void);
void Dempsey_timer_enabled(int enable);

/* Diagnostic for the idle loop. */
void Dempsey_timer_debug(void);

extern uint64_t clock_decrementer;

#endif /* _MSM8226_DEMPSEY_TIMER_H_ */
