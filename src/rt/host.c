/* The host side for Linux and macOS: standard input and output, the seed
 * from the operating system, and the options every PPMP program takes. Used
 * by `ppmp run` and by compiled programs. */
#include "host.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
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
    uint64_t seed;
    /* An old Linux may not have it, but the place of the stack also changes each time. */
    if (getentropy(&seed, sizeof seed)) seed = (uint64_t)(uintptr_t)&seed * 0x9e3779b97f4a7c15ull;
    return seed;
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

/* Is this the option `name`? Then *value is what comes after it, or NULL with an error,
 * and *i moves past it. */
PPMP_FN bool ppmp_host_value(int argc, char **argv, int *i, const char *prog, const char *name, const char **value) {
    const char *arg = argv[*i];
    const size_t n = strlen(name);
    if (strncmp(arg, name, n) != 0 || (arg[n] && arg[n] != '=')) return false;
    *value = arg[n] ? arg + n + 1 : *i + 1 < argc ? argv[++*i] : NULL;
    if (!*value) fprintf(stderr, "%s: %s needs a value\n", prog, name);
    return true;
}

/* Reads --seed and --max-memory, each as `--name value` or `--name=value`.
 * argv[*i] is the argument to look at. Returns 1 if it was one of the two
 * (and moves *i past its value), 0 if it was something else, and -1 if the
 * value was missing or wrong, after printing why. */
PPMP_FN int ppmp_host_option(int argc, char **argv, int *i, const char *prog,
                             uint64_t *seed, bool *have_seed, size_t *limit) {
    const char *value;
    if (ppmp_host_value(argc, argv, i, prog, "--seed", &value)) {
        if (!value) return -1;
        *have_seed = true;
        if (ppmp_host_parse_seed(value, seed)) return 1;
        fprintf(stderr, "%s: the seed must be a whole number from 0 to 18446744073709551615, not '%s'\n", prog, value);
        return -1;
    }
    if (ppmp_host_value(argc, argv, i, prog, "--max-memory", &value)) {
        if (!value) return -1;
        if (ppmp_host_parse_size(value, limit)) return 1;
        fprintf(stderr, "%s: the memory limit must be a size such as 512M, not '%s'\n", prog, value);
        return -1;
    }
    return 0;
}
/* The same for --threads. */
PPMP_FN int ppmp_host_threads(int argc, char **argv, int *i, const char *prog, int *threads) {
    const char *value;
    uint64_t n;
    if (!ppmp_host_value(argc, argv, i, prog, "--threads", &value)) return 0;
    if (!value) return -1;
    if (!ppmp_host_parse_seed(value, &n) || !n || n > 256) {
        fprintf(stderr, "%s: the number of threads must be from 1 to 256, not '%s'\n", prog, value);
        return -1;
    }
    *threads = (int)n;
    return 1;
}
