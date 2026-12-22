/* Build tool: joins source files into one C string.
 *
 *   embed NAME FILE...  >  out.c
 *
 * writes `const char NAME[]` holding the files one after another. Lines
 * that include another file of the runtime ("ppmp.h", "host.h") are left
 * out, because that file is already part of the string.
 */
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: embed NAME FILE...\n");
        return 1;
    }
    printf("/* Made by tools/embed.c. Do not edit. */\n");
    printf("const char %s[] =\n", argv[1]);
    for (int i = 2; i < argc; i++) {
        FILE *f = fopen(argv[i], "r");
        if (!f) {
            perror(argv[i]);
            return 1;
        }
        char line[4096];
        while (fgets(line, sizeof line, f)) {
            if (!strncmp(line, "#include \"", 10)) continue;
            fputs("    \"", stdout);
            for (const char *p = line; *p; p++) {
                switch (*p) {
                case '\\': fputs("\\\\", stdout); break;
                case '"': fputs("\\\"", stdout); break;
                case '\n': fputs("\\n", stdout); break;
                case '\t': fputs("\\t", stdout); break;
                case '?': fputs("\\?", stdout); break; /* no trigraphs */
                default: putchar(*p);
                }
            }
            fputs("\"\n", stdout);
        }
        fclose(f);
    }
    printf("    ;\n");
    return 0;
}
