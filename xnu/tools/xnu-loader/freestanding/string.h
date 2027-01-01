/*
 * Minimal freestanding <string.h> for the loader payload.
 *
 * The payload is built with clang for armv7-none-eabi, which ships no C
 * library, while common/xnu_fdt.h and common/xnu_macho.h include
 * <string.h> the way they would with arm-none-eabi-gcc and newlib. The
 * payload calls none of the functions below: mem_copy, mem_zero and
 * xnu_macho_copy are its own, and the link fails if one of these is ever
 * referenced, so the declarations exist only to keep the headers happy.
 */
#ifndef _XNU_LOADER_FREESTANDING_STRING_H_
#define _XNU_LOADER_FREESTANDING_STRING_H_

#include <stddef.h>

void *memcpy(void *dst, const void *src, size_t n);
void *memmove(void *dst, const void *src, size_t n);
void *memset(void *s, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t n);
char *strcpy(char *dst, const char *src);
char *strchr(const char *s, int c);

#endif /* _XNU_LOADER_FREESTANDING_STRING_H_ */
