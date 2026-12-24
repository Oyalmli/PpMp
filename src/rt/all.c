/* The whole runtime, which `make` compiles for each kind of cell. The results are
 * put into ppmp, and `ppmp build` links programs with them. */
#include "mem.c"
#include "ntt.c"
#include "big.c"
#include "far.c"
#include "tape.c"
#include "map.c"
#include "io.c"
#include "ops.c"
#include "system.c"
#include "host.c"
#include "show.c"
#include "start.c"
