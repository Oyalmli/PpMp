/* The terminal view: `ppmp` and `ppmp FILE`. */
#ifndef PPMP_TUI_H
#define PPMP_TUI_H

#include <stddef.h>
#include <stdint.h>

/* Returns the exit code. file may be NULL. */
int tui_main(const char *file, uint64_t seed, size_t limit);

#endif
