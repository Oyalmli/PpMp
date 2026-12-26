/* The ppmp command. */
#include "analyze.h"
#include "compile.h"
#include "fast.h"
#include "handover.h"
#include "interp.h"
#include "rt/host.h"
#include "tui.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { EXIT_RUNTIME = 1, EXIT_COMPILE = 2 };

static const char usage[] =
    "usage: ppmp [FILE] [--seed N] [--max-memory SIZE]\n"
    "       ppmp run FILE [--seed N] [--max-memory SIZE] [--threads N] [--trace FILE]\n"
    "       ppmp build FILE [-o NAME] [--precompute N] [--emit-c FILE]\n"
    "                       [--explain-memory] [--no-memory-warnings]\n"
    "\n"
    "  Without run or build, it opens the terminal view, on FILE if there is one.\n"
    "  run     runs a program in the interpreter\n"
    "  build   compiles a program with clang or gcc, to NAME or to the\n"
    "          name of FILE without .ppmp\n"
    "\n"
    "  --seed N            sets the random seed, from 0 to 2^64 - 1\n"
    "  --max-memory SIZE   stops the program if it uses more, as in 512M\n"
    "  --threads N         runs up to N threads of the program at the same time, once it\n"
    "                      is compiled. Without it that is one for each core\n"
    "  --trace FILE        writes one line of JSON to FILE for every step\n"
    "  --precompute N      runs the start of the program while building, for up to N\n"
    "                      steps, as in 100M, so that the result goes on from there\n"
    "  --emit-c FILE       also keeps the generated C source in FILE\n"
    "  --explain-memory    shows the memory analysis for every loop and block\n"
    "  --no-memory-warnings  hides memory warnings\n";

static void fatal_plain(const char *msg) {
    fprintf(stderr, "ppmp: %s\n", msg);
    exit(EXIT_RUNTIME);
}

/* Reads a whole file. Returns NULL after printing why it could not. */
static char *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "ppmp: cannot open %s: %s\n", path, strerror(errno));
        return NULL;
    }
    size_t cap = 65536, n = 0;
    char *buf = malloc(cap);
    for (;;) {
        if (!buf) fatal_plain("out of memory");
        size_t k = fread(buf + n, 1, cap - n, f);
        n += k;
        if (k == 0) break;
        if (n == cap) buf = realloc(buf, cap *= 2);
    }
    if (ferror(f)) {
        fprintf(stderr, "ppmp: cannot read %s: %s\n", path, strerror(errno));
        fclose(f);
        free(buf);
        return NULL;
    }
    fclose(f);
    *len = n;
    return buf;
}

/* Reads and parses a file. Returns 0, or the exit code after printing the
 * error. */
static int load(Program *prog, const char *path) {
    size_t len;
    char *src = read_file(path, &len);
    if (!src) return EXIT_COMPILE;
    Diag err;
    bool ok = program_parse(prog, path, src, len, &err);
    free(src);
    if (!ok) {
        ppmp_host_error(path, err.line, err.col, err.msg);
        return EXIT_COMPILE;
    }
    for (uint32_t i = 0; i < prog->nops; i++) {
        if (prog->ops[i].kind != OP_SYSTEM) continue;
        const Val text = prog->lits[prog->ops[i - 1].arg];
        uint8_t s[PPMP_SYSTEM_TEXT];
        PpmpSystem f;
        val_text_copy(text, s, 0, val_text_len(text));
        ppmp_system_parse(&f, s, val_text_len(text));
        if (ppmp_system_find(&f)) continue;
        snprintf(err.msg, sizeof err.msg, "the system has no function '%s'", f.name);
        ppmp_host_error(path, prog->ops[i - 1].line, prog->ops[i - 1].col, err.msg);
        return EXIT_COMPILE;
    }
    return 0;
}

static int bad_usage(const char *why, const char *what) {
    fprintf(stderr, "ppmp: %s%s\n\n%s", why, what ? what : "", usage);
    return EXIT_COMPILE;
}

/* ------------------------------------------------------------------ */
/* ppmp run                                                            */
/* ------------------------------------------------------------------ */

static Program run_prog;
static Interp run_in;
static FILE *run_trace;

static void trace_write(void *ctx, const char *json, size_t len) {
    fwrite(json, 1, len, ctx);
}

/* An error in the middle of an operation, such as running out of memory. */
static void run_fatal(const char *msg) {
    static bool again;
    if (again) _exit(EXIT_RUNTIME);
    again = true;
    ppmp_mem_set_limit(0);
    ppmp_flush(&run_in.rt);
    interp_trace_fatal(&run_in, msg);
    if (run_trace) fclose(run_trace);
    const Op *op = &run_prog.ops[run_in.pc];
    ppmp_host_error(run_prog.file, op->line, op->col, msg);
    exit(EXIT_RUNTIME);
}

static int cmd_run(int argc, char **argv) {
    const char *file = NULL, *trace_path = NULL;
    uint64_t seed = 0;
    bool have_seed = false;
    size_t limit = 0;
    int threads = 0;

    for (int i = 0; i < argc; i++) {
        int known = ppmp_host_option(argc, argv, &i, "ppmp", &seed, &have_seed, &limit);
        if (!known) known = ppmp_host_threads(argc, argv, &i, "ppmp", &threads);
        if (known < 0) return EXIT_COMPILE;
        if (known) continue;
        if (!strcmp(argv[i], "--trace")) {
            if (++i >= argc) return bad_usage("--trace needs a file name", NULL);
            trace_path = argv[i];
        } else if (!strncmp(argv[i], "--trace=", 8)) {
            trace_path = argv[i] + 8;
        } else if (argv[i][0] == '-' && argv[i][1]) {
            return bad_usage("unknown option ", argv[i]);
        } else if (file) {
            return bad_usage("more than one file given", NULL);
        } else {
            file = argv[i];
        }
    }
    if (!file) return bad_usage("run needs a file", NULL);

    int code = load(&run_prog, file);
    if (code) return code;
    if (!have_seed) seed = ppmp_host_seed();

    interp_init(&run_in, &run_prog, seed);
    tape_use_window(&run_in.rt.tape, CELLS_VAL);
    run_in.unseen = true;
    if (trace_path) {
        run_trace = fopen(trace_path, "w");
        if (!run_trace) {
            fprintf(stderr, "ppmp: cannot write %s: %s\n", trace_path, strerror(errno));
            return EXIT_COMPILE;
        }
        interp_trace(&run_in, trace_write, run_trace);
    }
    ppmp_set_fatal(run_fatal);
    ppmp_mem_set_limit(limit);

    int st;
    /* A compiled program can use less memory, so with a limit it could go on where
     * this one stops. */
    const char *when = getenv("PPMP_SWITCH");
    const bool hands_over = !run_trace && !limit && !(when && !strcmp(when, "off"));
    run_in.rt.out_fn = hands_over ? handover_write : ppmp_host_write;
    ppmp_show(&run_in.rt);
    if (hands_over) {
        handover_watch(&run_in);
        handover_threads(threads);
        if (when && *when >= '0' && *when <= '9') { /* after so many steps, for tests */
            uint64_t steps = strtoull(when, NULL, 10);
            for (;;) {
                st = interp_run(&run_in, run_in.steps < steps ? steps - run_in.steps : UINT64_MAX);
                if (st == INTERP_WAIT) handover_read(&run_in.rt);
                else if (st != INTERP_MORE) break;
                else handover_now(&run_in), fputs("ppmp: the program could not be compiled\n", stderr);
            }
        } else {
            handover_start(&run_in, when && !strcmp(when, "tell"));
            st = fast_run(&run_in, false, handover_read);
        }
    } else if (!run_trace) {
        st = fast_run(&run_in, limit != 0, ppmp_host_read);
    } else {
        while ((st = interp_run(&run_in, UINT64_MAX)) == INTERP_WAIT || st == INTERP_MORE)
            if (st == INTERP_WAIT) ppmp_host_read(&run_in.rt);
    }
    ppmp_flush(&run_in.rt);
    if (run_trace) fclose(run_trace);
    if (st == INTERP_ERROR) {
        const Op *op = &run_prog.ops[run_in.pc];
        ppmp_host_error(run_prog.file, op->line, op->col, run_in.rt.err);
        return EXIT_RUNTIME;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* ppmp build                                                          */
/* ------------------------------------------------------------------ */

/* "dir/fib.ppmp" gives "dir/fib". A file without .ppmp gets ".out" added,
 * so the program never overwrites its own source. */
static char *default_output(const char *file) {
    size_t n = strlen(file);
    char *out = malloc(n + 5);
    if (!out) fatal_plain("out of memory");
    memcpy(out, file, n + 1);
    if (n > 5 && !strcmp(file + n - 5, ".ppmp")) out[n - 5] = 0;
    else memcpy(out + n, ".out", 5);
    return out;
}

static int cmd_build(int argc, char **argv) {
    const char *file = NULL, *output = NULL, *emit_c = NULL;
    bool warnings = true, explain = false;
    size_t steps = 0;

    for (int i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "-o")) {
            if (++i >= argc) return bad_usage("-o needs a name", NULL);
            output = argv[i];
        } else if (!strcmp(argv[i], "--emit-c")) {
            if (++i >= argc) return bad_usage("--emit-c needs a file name", NULL);
            emit_c = argv[i];
        } else if (!strcmp(argv[i], "--precompute")) {
            if (++i >= argc || !ppmp_host_parse_size(argv[i], &steps))
                return bad_usage("--precompute needs a number of steps such as 100M", NULL);
        } else if (!strcmp(argv[i], "--explain-memory")) {
            explain = true;
        } else if (!strcmp(argv[i], "--no-memory-warnings")) {
            warnings = false;
        } else if (argv[i][0] == '-' && argv[i][1]) {
            return bad_usage("unknown option ", argv[i]);
        } else if (file) {
            return bad_usage("more than one file given", NULL);
        } else {
            file = argv[i];
        }
    }
    if (!file) return bad_usage("build needs a file", NULL);

    Program prog;
    int code = load(&prog, file);
    if (code) return code;
    /* Warnings do not stop the build. */
    if (warnings || explain) memory_check(&prog, stderr, warnings, explain);
    char *fallback = output ? NULL : default_output(file);
    Start start;
    const bool begun = steps && precompute(&prog, steps, &start);
    ppmp_set_fatal(fatal_plain);
    if (begun && start.at == prog.nops)
        fprintf(stderr, "ppmp: ran all of it while building, %llu steps\n", (unsigned long long)start.steps);
    else if (begun)
        fprintf(stderr, "ppmp: ran the start of it while building, %llu steps, up to %u:%u\n", (unsigned long long)start.steps,
                (unsigned)prog.ops[start.at].line, (unsigned)prog.ops[start.at].col);
    else if (steps)
        fprintf(stderr, "ppmp: could not run any of it while building\n");
    code = compile_build(&prog, output ? output : fallback, emit_c, begun ? &start : NULL);
    if (begun) precompute_free(&start);
    free(fallback);
    program_free(&prog);
    return code;
}

/* ------------------------------------------------------------------ */
/* ppmp and ppmp FILE                                                  */
/* ------------------------------------------------------------------ */

static int cmd_view(int argc, char **argv) {
    const char *file = NULL;
    uint64_t seed = 0;
    bool have_seed = false;
    size_t limit = 0;
    for (int i = 0; i < argc; i++) {
        int known = ppmp_host_option(argc, argv, &i, "ppmp", &seed, &have_seed, &limit);
        if (known < 0) return EXIT_COMPILE;
        if (known) continue;
        if (argv[i][0] == '-' && argv[i][1]) return bad_usage("unknown option ", argv[i]);
        if (file) return bad_usage("more than one file given", NULL);
        file = argv[i];
    }
    if (!have_seed) seed = ppmp_host_seed();
    return tui_main(file, seed, limit);
}

int main(int argc, char **argv) {
    ppmp_set_fatal(fatal_plain);
    if (argc >= 2 && !strcmp(argv[1], "run")) return cmd_run(argc - 2, argv + 2);
    if (argc >= 2 && !strcmp(argv[1], "build")) return cmd_build(argc - 2, argv + 2);
    if (argc >= 2 && (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h") ||
                      !strcmp(argv[1], "help"))) {
        fputs(usage, stdout);
        return 0;
    }
    return cmd_view(argc - 1, argv + 1);
}
