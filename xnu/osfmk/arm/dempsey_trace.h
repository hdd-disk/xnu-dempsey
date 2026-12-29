/*
 * Microsoft Lumia 640 ("dempsey") boot trace.
 *
 * The board console is the panel buffer, written directly through the
 * device mapping installed by arm_vm_init().  Unlike printf(), the writer
 * below does not touch preemption, locks or the console ring, so it is
 * safe to call from the scheduler, the context-switch path and the AST
 * path, including at splsched and inside thread_dispatch.
 *
 * Tracing is off until a caller turns it on with Dempsey_trace_enable().
 * The budget keeps the output bounded; the panel is slow, and only the
 * last few screens are visible when the boot stops.
 */
#ifndef _ARM_DEMPSEY_TRACE_H_
#define _ARM_DEMPSEY_TRACE_H_

#if defined(BOARD_CONFIG_MSM8226_DEMPSEY)

extern int dempsey_trace_enabled;
extern int dempsey_trace_budget;
extern void Dempsey_early_putc(char c);

static __inline__ void
dempsey_trace_hex(unsigned int v)
{
	static const char digits[] = "0123456789abcdef";
	int i;

	for (i = 28; i >= 0; i -= 4)
		Dempsey_early_putc(digits[(v >> i) & 0xf]);
}

/*
 * Record one event: an id and two payload words.  Each line is short
 * enough to fit in a single panel row.
 */
static __inline__ void
Dempsey_trace(unsigned int id, unsigned int a, unsigned int b)
{
	if (!dempsey_trace_enabled)
		return;
	if (dempsey_trace_budget-- <= 0) {
		dempsey_trace_enabled = 0;
		return;
	}

	Dempsey_early_putc('#');
	dempsey_trace_hex(id);
	Dempsey_early_putc(' ');
	dempsey_trace_hex(a);
	Dempsey_early_putc(' ');
	dempsey_trace_hex(b);
	Dempsey_early_putc('\n');
}

#define DEMPSEY_TRACE(id, a, b) \
	Dempsey_trace((unsigned int)(id), (unsigned int)(a), (unsigned int)(b))

#else /* !BOARD_CONFIG_MSM8226_DEMPSEY */

#define DEMPSEY_TRACE(id, a, b) do { } while (0)

#endif /* !BOARD_CONFIG_MSM8226_DEMPSEY */

#endif /* _ARM_DEMPSEY_TRACE_H_ */
