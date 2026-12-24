#ifndef M0_COMPAT_H
#define M0_COMPAT_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* newlib on Vita does not declare sincos/sincosf (glibc/bionic do).
 * math-neon provides sincosf; sincos falls back to our stub table. */
void sincos(double x, double *s, double *c);
void sincosf(float x, float *s, float *c);

/* glibc extensions referenced by the boilerplate's dynlib table */
void *memmem(const void *haystack, size_t haystacklen,
             const void *needle, size_t needlelen);
char *basename(char *path);
int vasprintf(char **strp, const char *fmt, __builtin_va_list ap);
void *memrchr(const void *s, int c, size_t n);
char *strcasestr(const char *h, const char *n);
char *stpcpy(char *d, const char *s);

#ifdef __cplusplus
}
#endif

#endif
