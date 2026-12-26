/* Build tool: turns files into C strings.
 *
 *   embed NAME FILE...  >  out.c
 *
 * writes `const char NAME[]` holding the files one after another. Lines
 * that include another file of the runtime ("ppmp.h", "host.h") are left
 * out, because that file is already part of the string.
 *
 * Of the files between -heads and -whole, the functions that start with
 * PPMP_FN, PPMP_RARE or PPMP_LONG get no body, and system files are left out. A
 * program that is linked with the runtime needs no more of them.
 *
 *   embed -objects DIR/rt_BITS_SIGN.o... DIR/rt_threads.o  >  out.c
 *
 * writes a table of RuntimeObject, see src/compile.h.
 */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

static void put_text(const char *s) {
    if (!*s) return;
    fputs("    \"", stdout);
    for (; *s; s++) {
        switch (*s) {
        case '\\': fputs("\\\\", stdout); break;
        case '"': fputs("\\\"", stdout); break;
        case '\n': fputs("\\n", stdout); break;
        case '\t': fputs("\\t", stdout); break;
        case '?': fputs("\\?", stdout); break; /* no trigraphs */
        default: putchar(*s);
        }
    }
    fputs("\"\n", stdout);
}

static bool starts(const char *line, const char *with) { return !strncmp(line, with, strlen(with)); }

/* Is this the first line of a function that is compiled beforehand? */
static bool is_public(const char *line) {
    if (starts(line, "__attribute__((noinline)) ")) line += strlen("__attribute__((noinline)) ");
    return starts(line, "PPMP_FN ") || starts(line, "PPMP_RARE ") || starts(line, "PPMP_LONG ");
}

static int objects(int argc, char **argv) {
    printf("/* Made by tools/embed.c. Do not edit. */\n#include \"../src/compile.h\"\n");
    for (int i = 2; i < argc; i++) {
        FILE *f = fopen(argv[i], "rb");
        if (!f) {
            perror(argv[i]);
            return 1;
        }
        /* src/load.c reads the tables in it where they are. */
        printf("__attribute__((aligned(8))) static const char object%d[] =", i);
        int c;
        for (long n = 0; (c = getc(f)) != EOF; n++) printf(n % 32 ? "\\%03o" : n ? "\"\n    \"\\%03o" : "\n    \"\\%03o", (unsigned)c);
        printf("\";\n");
        fclose(f);
    }
    printf("const RuntimeObject ppmp_runtime_objects[] = {\n");
    for (int i = 2; i < argc; i++) {
        const char *name = strrchr(argv[i], '/');
        int bits = 0, sign = 0;
        const bool threads = !strcmp(name ? name + 1 : argv[i], "rt_threads.o");
        if (!threads && sscanf(name ? name + 1 : argv[i], "rt_%d_%d", &bits, &sign) != 2) return 1;
        printf("    {%d, %d, %s, object%d, sizeof object%d - 1},\n", bits, sign, threads ? "true" : "false", i, i);
    }
    printf("    {0},\n};\n");
    return 0;
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: embed NAME FILE...\n");
        return 1;
    }
    if (!strcmp(argv[1], "-objects")) return objects(argc, argv);
    printf("/* Made by tools/embed.c. Do not edit. */\n");
    printf("const char %s[] =\n", argv[1]);
    bool heads = false;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "-heads") || !strcmp(argv[i], "-whole")) {
            heads = argv[i][1] == 'h';
            continue;
        }
        FILE *f = fopen(argv[i], "r");
        if (!f) {
            perror(argv[i]);
            return 1;
        }
        char line[4096];
        bool head = false, body = false;
        while (fgets(line, sizeof line, f)) {
            if (body) {
                body = strcmp(line, "}\n") != 0;
                continue;
            }
            if (!strncmp(line, "#include \"", 10) || (heads && starts(line, "#include <"))) continue;
            head |= heads && is_public(line);
            char *end = head ? strpbrk(line, "{;") : NULL;
            if (end && *end == '{') {
                body = line[strlen(line) - 2] != '}';
                strcpy(end, ";\n");
            }
            head &= !end;
            put_text(line);
        }
        fclose(f);
        if (head || body) {
            fprintf(stderr, "embed: a function in %s has no end\n", argv[i]);
            return 1;
        }
    }
    printf("    ;\n");
    return 0;
}
