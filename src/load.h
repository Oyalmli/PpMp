/* Puts compiled code into the memory of this process. */
#ifndef PPMP_LOAD_H
#define PPMP_LOAD_H

#include <stddef.h>

#if defined(__APPLE__) && defined(__aarch64__)
#define CAN_LOAD 1
#else
#define CAN_LOAD 0
#endif

/* An object file, as the C compiler makes it with -c. */
typedef struct {
    const char *bytes;
    size_t size;
} ObjectFile;

/* Links n object files with each other and with the C library, and returns the
 * address of the function `name`, or NULL if there is anything in them that this
 * does not know. The files can go afterwards. The code stays for good.
 *
 * dlopen would do the same, but macOS takes 0.15 seconds to look at a new library
 * the first time that it is opened. */
void *load_objects(const ObjectFile *files, int n, const char *name);

#endif
