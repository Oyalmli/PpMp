/* The host side for Linux and macOS: standard input and output, the seed
 * from the operating system, and the options every PPMP program takes. Used
 * by `ppmp run` and by compiled programs. */
#include "host.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

PPMP_FN void ppmp_host_write(void *ctx, const uint8_t *p, size_t n) {
    (void)ctx;
    while (n) {
        ssize_t k = write(1, p, n);
        if (k < 0) {
            if (errno == EINTR) continue;
            _exit(1); /* nobody is reading any more */
        }
        p += k;
        n -= (size_t)k;
    }
}

/* Flushes the output, then waits for more input or notes that it has ended. */
PPMP_FN void ppmp_host_read(Rt *rt) {
    static uint8_t buf[65536];
    ssize_t k;
    ppmp_flush(rt);
    do k = read(0, buf, sizeof buf);
    while (k < 0 && errno == EINTR);
    if (k > 0) ppmp_feed(rt, buf, (size_t)k);
    else ppmp_feed_eof(rt);
}

PPMP_FN uint64_t ppmp_host_seed(void) {
    uint64_t seed = 0;
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0) {
        ssize_t k = read(fd, &seed, sizeof seed);
        close(fd);
        if (k == (ssize_t)sizeof seed) return seed;
    }
    return (uint64_t)time(NULL) * 0x9e3779b97f4a7c15ull ^ (uint64_t)getpid();
}

/* A seed is a whole number from 0 to 2^64 - 1. */
PPMP_FN bool ppmp_host_parse_seed(const char *s, uint64_t *out) {
    uint64_t v = 0;
    if (!*s) return false;
    for (; *s; s++) {
        if (*s < '0' || *s > '9') return false;
        uint64_t digit = (uint64_t)(*s - '0');
        if (v > (UINT64_MAX - digit) / 10) return false;
        v = v * 10 + digit;
    }
    *out = v;
    return true;
}

/* A size in bytes, or with K, M or G for powers of 1024, as in 512M. */
PPMP_FN bool ppmp_host_parse_size(const char *s, size_t *out) {
    uint64_t v = 0;
    if (*s < '0' || *s > '9') return false;
    for (; *s >= '0' && *s <= '9'; s++) {
        uint64_t digit = (uint64_t)(*s - '0');
        if (v > (UINT64_MAX - digit) / 10) return false;
        v = v * 10 + digit;
    }
    int shift = 0;
    switch (*s) {
    case 'k': case 'K': shift = 10; s++; break;
    case 'm': case 'M': shift = 20; s++; break;
    case 'g': case 'G': shift = 30; s++; break;
    }
    if (*s == 'b' || *s == 'B') s++;
    if (*s || v == 0 || v > (SIZE_MAX >> shift)) return false;
    *out = (size_t)(v << shift);
    return true;
}

PPMP_FN void ppmp_host_error(const char *file, uint32_t line, uint32_t col,
                             const char *msg) {
    fprintf(stderr, "%s:%u:%u: error: %s\n", file, (unsigned)line,
            (unsigned)col, msg);
}

/* Reads --seed and --max-memory, each as `--name value` or `--name=value`.
 * args[*i] is the argument to look at. Returns 1 if it was one of the two
 * (and moves *i past its value), 0 if it was something else, and -1 if the
 * value was missing or wrong, after printing why. */
PPMP_FN int ppmp_host_option(int argc, char **argv, int *i, const char *prog,
                             uint64_t *seed, bool *have_seed, size_t *limit) {
    static const char *const names[] = {"--seed", "--max-memory"};
    for (int k = 0; k < 2; k++) {
        size_t n = strlen(names[k]);
        const char *arg = argv[*i], *value;
        if (strncmp(arg, names[k], n) != 0) continue;
        if (arg[n] == '=') {
            value = arg + n + 1;
        } else if (arg[n] == 0) {
            if (*i + 1 >= argc) {
                fprintf(stderr, "%s: %s needs a value\n", prog, names[k]);
                return -1;
            }
            value = argv[++*i];
        } else {
            continue;
        }
        bool ok = k == 0 ? ppmp_host_parse_seed(value, seed)
                         : ppmp_host_parse_size(value, limit);
        if (!ok) {
            fprintf(stderr, k == 0
                    ? "%s: the seed must be a whole number from 0 to 18446744073709551615, not '%s'\n"
                    : "%s: the memory limit must be a size such as 512M, not '%s'\n",
                    prog, value);
            return -1;
        }
        if (k == 0) *have_seed = true;
        return 1;
    }
    return 0;
}
