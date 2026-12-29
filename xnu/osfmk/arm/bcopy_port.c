/*
 * Plain C versions of the block copy primitives.
 *
 * The tuned assembly versions in bcopy.s use addressing modes and
 * instruction forms that turned out to be unusable on the Cortex-A7 of the
 * Lumia 640 during the early boot: a copy through them ends up branching
 * into the data section, while a byte loop over the same buffers works.
 * Correctness comes long before speed on this port, so every copy is a
 * byte loop here.  The functions are marked no_stack_protector to avoid
 * stack canary checks that can fail on this platform during early boot.
 */
#include <string.h>

extern void bcopy(const void *src, void *dst, size_t len);

__attribute__((no_stack_protector))
void *
memcpy(void *dst, const void *src, size_t len)
{
	unsigned char *d = (unsigned char *)dst;
	const unsigned char *s = (const unsigned char *)src;

	while (len--)
		*d++ = *s++;

	return dst;
}

__attribute__((no_stack_protector))
void
bcopy(const void *src, void *dst, size_t len)
{
	unsigned char *d = (unsigned char *)dst;
	const unsigned char *s = (const unsigned char *)src;

	while (len--)
		*d++ = *s++;
}

__attribute__((no_stack_protector))
void *
memset(void *dst, int c, size_t len)
{
	unsigned char *d = (unsigned char *)dst;
	unsigned char val = (unsigned char)c;

	while (len--)
		*d++ = val;

	return dst;
}

__attribute__((no_stack_protector))
void
bzero(void *dst, size_t len)
{
	unsigned char *d = (unsigned char *)dst;

	while (len--)
		*d++ = 0;
}
