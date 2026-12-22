#ifndef PPMP_STDIO_H
#define PPMP_STDIO_H
#include <stddef.h>
/* Knows %s, %u, %d and %%. */
int snprintf(char *out, size_t cap, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
#endif
