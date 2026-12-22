/* The host side for Linux and macOS. See host.c. */
#ifndef PPMP_HOST_H
#define PPMP_HOST_H

#include "ppmp.h"

PPMP_FN void ppmp_host_write(void *ctx, const uint8_t *p, size_t n);
PPMP_FN void ppmp_host_read(Rt *rt);
PPMP_FN uint64_t ppmp_host_seed(void);
PPMP_FN bool ppmp_host_parse_seed(const char *s, uint64_t *out);
PPMP_FN bool ppmp_host_parse_size(const char *s, size_t *out);
PPMP_FN void ppmp_host_error(const char *file, uint32_t line, uint32_t col,
                             const char *msg);
PPMP_FN int ppmp_host_option(int argc, char **argv, int *i, const char *prog,
                             uint64_t *seed, bool *have_seed, size_t *limit);

#endif
