/* `ppmp build`: PPMP to C.
 *
 * The C file holds the whole runtime followed by the program. Every block
 * becomes a C function and every operation a call to the same runtime
 * function the interpreter uses, so a compiled program cannot drift away
 * from an interpreted one.
 */
#include "compile.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern const char ppmp_runtime_source[]; /* made by tools/embed.c */

/* The runtime function for each operation that is a plain call. */
static const char *const op_fn[OP_KINDS] = {
    [OP_ADD] = "ppmp_add", [OP_SUB] = "ppmp_sub", [OP_MUL] = "ppmp_mul",
    [OP_DIV] = "ppmp_div", [OP_MOD] = "ppmp_mod", [OP_NEG] = "ppmp_negate",
    [OP_XOR] = "ppmp_xor", [OP_EQ] = "ppmp_equal", [OP_LT] = "ppmp_less",
    [OP_GT] = "ppmp_greater", [OP_NOT] = "ppmp_not", [OP_RAND] = "ppmp_random",
    [OP_DUP] = "ppmp_dup", [OP_DROP] = "ppmp_drop", [OP_SWAP] = "ppmp_swap",
    [OP_OVER] = "ppmp_over", [OP_ROT] = "ppmp_rot",
    [OP_GET] = "ppmp_get", [OP_SET] = "ppmp_set", [OP_CLEAR] = "ppmp_clear",
    [OP_WHERE] = "ppmp_where", [OP_GOTO] = "ppmp_goto", [OP_UP] = "ppmp_up",
    [OP_DOWN] = "ppmp_down", [OP_MOVE] = "ppmp_move",
    [OP_MOVE_CELL] = "ppmp_move_cell",
    [OP_JOIN] = "ppmp_join", [OP_LENGTH] = "ppmp_length",
    [OP_TO_INT] = "ppmp_to_int", [OP_SPLIT] = "ppmp_split",
    [OP_CUT] = "ppmp_cut", [OP_FIRST] = "ppmp_first",
    [OP_PREPEND] = "ppmp_prepend",
    [OP_WRITE] = "ppmp_write", [OP_WRITE_CELL] = "ppmp_write_cell",
    [OP_PRINT] = "ppmp_print", [OP_PRINT_CELL] = "ppmp_print_cell",
    [OP_FIXED] = "ppmp_fixed",
    [OP_LINE] = "ppmp_line", [OP_LINE_CELL] = "ppmp_line_cell",
    [OP_NUMBER] = "ppmp_number", [OP_NUMBER_CELL] = "ppmp_number_cell",
};

static bool reads_input(uint8_t kind) {
    return kind == OP_LINE || kind == OP_LINE_CELL || kind == OP_NUMBER ||
           kind == OP_NUMBER_CELL;
}

static void indent(FILE *out, int depth) {
    for (int i = 0; i < depth; i++) fputs("    ", out);
}

static void c_string(FILE *out, const char *s) {
    fputc('"', out);
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') fprintf(out, "\\%c", c);
        else if (c < 0x20 || c >= 0x7f) fprintf(out, "\\%03o", c);
        else fputc(c, out);
    }
    fputc('"', out);
}

/* Writes the operations from..to-1 as C statements. Blocks inside the range
 * are only pushed here; their bodies become functions of their own. */
static void emit_range(const Program *p, FILE *out, uint32_t from, uint32_t to) {
    int depth = 1;
    for (uint32_t i = from; i < to; i++) {
        const Op *op = &p->ops[i];
        if (op->kind == OP_LOOP_END || op->kind == OP_MLOOP_END) depth--;
        indent(out, depth);
        switch ((OpKind)op->kind) {
        case OP_PUSH: {
            Val v = p->lits[op->arg];
            if (val_is_small(v))
                fprintf(out, "ppmp_push(&R, val_of_small(INT64_C(%lld)));", (long long)val_small(v));
            else
                fprintf(out, "ppmp_push(&R, val_keep(L[%u]));", (unsigned)op->arg);
            break;
        }
        case OP_BLOCK:
            fprintf(out, "ppmp_push(&R, val_of_small(%u));", (unsigned)op->arg);
            i = p->blocks[op->arg - 1].close;
            break;
        case OP_CALL:
        case OP_IF:
        case OP_IF_ELSE: {
            const char *fn = op->kind == OP_CALL ? "ppmp_call"
                           : op->kind == OP_IF   ? "ppmp_if" : "ppmp_if_else";
            bool tail = i + 1 < p->nops && p->ops[i + 1].kind == OP_RETURN;
            fprintf(out, "OP(%u, %s(&R, NBLOCKS, %s, &t)); ", (unsigned)i, fn,
                    tail ? "true" : "false");
            if (tail) fputs("return t;", out);
            else if (op->kind == OP_CALL) fputs("run_block(t);", out);
            else fputs("if (t) run_block(t);", out);
            break;
        }
        case OP_LOOP:
            fputs("for (;;) {", out);
            depth++;
            break;
        case OP_LOOP_END:
            fprintf(out, "    OP(%u, ppmp_loop_test(&R, &again)); if (!again) break; }",
                    (unsigned)i);
            break;
        case OP_MLOOP:
            fputs("do {", out);
            depth++;
            break;
        case OP_MLOOP_END:
            fputs("} while (ppmp_cell_test(&R));", out);
            break;
        case OP_RETURN:
        case OP_KINDS:
            break; /* a } is the end of a range, never inside one */
        default:
            fprintf(out, "%s(%u, %s(&R));", reads_input(op->kind) ? "READ" : "OP",
                    (unsigned)i, op_fn[op->kind]);
            break;
        }
        fprintf(out, " /* %u:%u */\n", (unsigned)op->line, (unsigned)op->col);
    }
}

static const char prelude[] =
    "\n"
    "/* ---- the program ---- */\n"
    "\n"
    "#include <pthread.h>\n"
    "\n"
    "static Rt R;\n"
    "\n"
    "static void ppmp_stop(const char *msg) {\n"
    "    ppmp_flush(&R);\n"
    "    ppmp_host_error(ppmp_file, ppmp_pos[R.at][0], ppmp_pos[R.at][1], msg);\n"
    "    exit(1);\n"
    "}\n"
    "\n"
    "static void ppmp_fatal_hook(const char *msg) {\n"
    "    static bool again;\n"
    "    if (again) _exit(1);\n"
    "    again = true;\n"
    "    ppmp_mem_set_limit(0);\n"
    "    ppmp_stop(msg);\n"
    "}\n"
    "\n"
    "/* Runs one operation and stops the program if it fails. */\n"
    "#define OP(i, call) do { R.at = (i); if (call) ppmp_stop(R.err); } while (0)\n"
    "/* The same for an operation that reads, which may have to wait for input. */\n"
    "#define READ(i, call) do { \\\n"
    "        int st_; \\\n"
    "        R.at = (i); \\\n"
    "        while ((st_ = (call)) == PPMP_WAIT) ppmp_host_read(&R); \\\n"
    "        if (st_) ppmp_stop(R.err); \\\n"
    "    } while (0)\n"
    "\n"
    "/* A block returns the block that its last operation calls, or 0. */\n"
    "typedef uint32_t (*Block)(void);\n"
    "static const Block blocks[];\n"
    "\n"
    "/* Runs block t, then every block handed on by a call in last place. */\n"
    "static void run_block(uint32_t t) {\n"
    "    do t = blocks[t - 1]();\n"
    "    while (t);\n"
    "    ppmp_leave(&R);\n"
    "}\n"
    "\n";

static const char postlude[] =
    "\n"
    "static void *ppmp_thread(void *arg) {\n"
    "    (void)arg;\n"
    "    program();\n"
    "    return NULL;\n"
    "}\n"
    "\n"
    "int main(int argc, char **argv) {\n"
    "    uint64_t seed = 0;\n"
    "    bool have_seed = false;\n"
    "    size_t limit = 0;\n"
    "    for (int i = 1; i < argc; i++) {\n"
    "        int known = ppmp_host_option(argc, argv, &i, argv[0], &seed, &have_seed, &limit);\n"
    "        if (known < 0) return 2;\n"
    "        if (!known) {\n"
    "            fprintf(stderr, \"%s: unknown argument %s\\nusage: %s [--seed N] [--max-memory SIZE]\\n\",\n"
    "                    argv[0], argv[i], argv[0]);\n"
    "            return 2;\n"
    "        }\n"
    "    }\n"
    "    if (!have_seed) seed = ppmp_host_seed();\n"
    "    ppmp_set_fatal(ppmp_fatal_hook);\n"
    "    ppmp_init(&R, seed);\n"
    "    R.out_fn = ppmp_host_write;\n"
    "    literals();\n"
    "    ppmp_mem_set_limit(limit);\n"
    "\n"
    "    /* Nested calls use the C stack, so the program runs on a thread with\n"
    "     * a stack large enough for PPMP_MAX_DEPTH of them. */\n"
    "    pthread_attr_t attr;\n"
    "    pthread_t thread;\n"
    "    if (pthread_attr_init(&attr) == 0 &&\n"
    "        pthread_attr_setstacksize(&attr, (size_t)256 << 20) == 0 &&\n"
    "        pthread_create(&thread, &attr, ppmp_thread, NULL) == 0)\n"
    "        pthread_join(thread, NULL);\n"
    "    else\n"
    "        program();\n"
    "\n"
    "    ppmp_flush(&R);\n"
    "    return 0;\n"
    "}\n";

void compile_to_c(const Program *p, FILE *out) {
    fputs("/* Made by ppmp build from ", out);
    for (const char *s = p->file; *s; s++) /* keep the comment closed */
        fputc(*s == '*' || *s == '/' || (unsigned char)*s < 0x20 ? '_' : *s, out);
    fputs(". */\n", out);
    fputs("#define PPMP_FN static __attribute__((unused))\n", out);
    fputs(ppmp_runtime_source, out);

    fputs("\nstatic const char ppmp_file[] = ", out);
    c_string(out, p->file);
    fputs(";\n\n/* The line and column of every operation, for error messages. */\n", out);
    fprintf(out, "static const uint32_t ppmp_pos[%u][2] = {", (unsigned)p->nops + 1);
    for (uint32_t i = 0; i < p->nops; i++)
        fprintf(out, "%s{%u, %u},", i % 8 ? " " : "\n    ", (unsigned)p->ops[i].line,
                (unsigned)p->ops[i].col);
    fputs("\n    {1, 1}\n};\n", out);
    fprintf(out, "\n#define NBLOCKS %u\n", (unsigned)p->nblocks);
    fputs(prelude, out);

    /* Numbers and texts too large for one word are built once at the start. */
    fprintf(out, "static Val L[%u];\n\n", (unsigned)p->nlits + 1);
    for (uint32_t i = 0; i < p->nlits; i++) {
        Val v = p->lits[i];
        if (val_is_small(v)) continue;
        uint64_t n = val_text_len(v);
        fprintf(out, "static const uint8_t lit%u[] = {", (unsigned)i);
        for (uint64_t k = 0; k < n; k++)
            fprintf(out, "%s%u,", k % 20 ? "" : "\n    ", (unsigned)val_text_byte(v, k));
        fputs("\n};\n", out);
    }
    fputs("\nstatic void literals(void) {\n", out);
    for (uint32_t i = 0; i < p->nlits; i++)
        if (!val_is_small(p->lits[i]))
            fprintf(out, "    L[%u] = val_from_bytes(lit%u, sizeof lit%u);\n",
                    (unsigned)i, (unsigned)i, (unsigned)i);
    fputs("}\n\n", out);

    for (uint32_t b = 0; b < p->nblocks; b++)
        fprintf(out, "static uint32_t b%u(void);\n", (unsigned)b + 1);
    fputs("static const Block blocks[] = {", out);
    for (uint32_t b = 0; b < p->nblocks; b++)
        fprintf(out, "%sb%u,", b % 10 ? " " : "\n    ", (unsigned)b + 1);
    fputs("\n    0\n};\n", out);

    for (uint32_t b = 0; b < p->nblocks; b++) {
        const Block *blk = &p->blocks[b];
        fprintf(out, "\n/* The block at %u:%u. */\n", (unsigned)p->ops[blk->open].line,
                (unsigned)p->ops[blk->open].col);
        fprintf(out, "static uint32_t b%u(void) {\n", (unsigned)b + 1);
        fputs("    uint32_t t = 0;\n    bool again = false;\n    (void)t;\n    (void)again;\n", out);
        emit_range(p, out, blk->open + 1, blk->close);
        fputs("    return 0;\n}\n", out);
    }

    fputs("\nstatic void program(void) {\n", out);
    fputs("    uint32_t t = 0;\n    bool again = false;\n    (void)t;\n    (void)again;\n", out);
    emit_range(p, out, 0, p->nops);
    fputs("}\n", out);
    fputs(postlude, out);
}

/* Runs a command and returns its exit code, or 127 if it does not exist. */
static int run_command(char *const argv[]) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        execvp(argv[0], argv);
        _exit(127);
    }
    int status;
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

int compile_build(const Program *p, const char *output, const char *keep_c) {
    /* Write the C source to a temporary file, or to keep_c if asked. */
    char tmp_path[1024];
    const char *c_path = keep_c;
    FILE *out;
    if (keep_c) {
        out = fopen(keep_c, "w");
    } else {
        const char *dir = getenv("TMPDIR");
        if (!dir || !*dir) dir = "/tmp";
        snprintf(tmp_path, sizeof tmp_path, "%s/ppmp-build-XXXXXX", dir);
        int fd = mkstemp(tmp_path);
        out = fd < 0 ? NULL : fdopen(fd, "w");
        c_path = tmp_path;
    }
    if (!out) {
        fprintf(stderr, "ppmp: cannot write %s: %s\n", c_path, strerror(errno));
        return 2;
    }
    compile_to_c(p, out);
    bool written = !ferror(out);
    if (fclose(out) != 0) written = false;
    if (!written) {
        fprintf(stderr, "ppmp: cannot write %s: %s\n", c_path, strerror(errno));
        if (!keep_c) unlink(c_path);
        return 2;
    }

    /* PPMP_CC and PPMP_CFLAGS replace the compiler and its -O2. */
    const char *env_cc = getenv("PPMP_CC");
    /* cc is the system's own compiler, which is clang or gcc. */
    const char *compilers[] = {env_cc && *env_cc ? env_cc : "cc", "clang", "gcc"};
    size_t ncompilers = env_cc && *env_cc ? 1 : 3;

    char flags[512];
    const char *env_flags = getenv("PPMP_CFLAGS");
    snprintf(flags, sizeof flags, "%s", env_flags ? env_flags : "-O2");
    char *argv[40];
    int code = 127;
    for (size_t k = 0; k < ncompilers && code == 127; k++) {
        int n = 0;
        char flags_copy[512];
        memcpy(flags_copy, flags, sizeof flags);
        argv[n++] = (char *)compilers[k];
        for (char *f = strtok(flags_copy, " "); f && n < 30; f = strtok(NULL, " "))
            argv[n++] = f;
        argv[n++] = "-pthread";
        argv[n++] = "-w";
        argv[n++] = "-x";
        argv[n++] = "c";
        argv[n++] = (char *)c_path;
        argv[n++] = "-o";
        argv[n++] = (char *)output;
        argv[n] = NULL;
        code = run_command(argv);
    }
    if (!keep_c) unlink(c_path);

    if (code == 127) {
        fprintf(stderr, "ppmp: build needs clang or gcc, and neither was found\n");
        return 2;
    }
    if (code != 0) {
        fprintf(stderr, "ppmp: the C compiler failed, which is a bug in ppmp and not in your program\n");
        return 2;
    }
    return 0;
}
