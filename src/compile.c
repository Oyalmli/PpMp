/* `ppmp build`: has src/emit.c translate the program to C, and runs the C
 * compiler on the result.
 *
 * Most of that time would go to the runtime, which is the same for all programs.
 * So ppmp carries it with it in compiled form, and mostly the C compiler only
 * gets the program itself. The runtime is compiled along with the program where
 * someone wants to see the C or picks the compiler or its options, and where the
 * other way does not work, as with a compiler for another processor. */
#include "compile.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* Runs a command and returns its exit code, or 127 if it does not exist. */
static int run_command(char *const argv[], bool quiet) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        int null = quiet ? open("/dev/null", O_WRONLY) : -1;
        if (null >= 0) dup2(null, 2);
        execvp(argv[0], argv);
        _exit(127);
    }
    int status;
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

#define PATH_SIZE 1024
static FILE *temporary(char path[PATH_SIZE]) {
    const char *dir = getenv("TMPDIR");
    if (!dir || !*dir) dir = "/tmp";
    snprintf(path, PATH_SIZE, "%s/ppmp-build-XXXXXX", dir);
    int fd = mkstemp(path);
    return fd < 0 ? NULL : fdopen(fd, "w");
}
static bool finish(FILE *f) {
    bool good = !ferror(f);
    return fclose(f) == 0 && good;
}

/* Compiles c_path, and links it with an object if there is one. */
static int run_compiler(const char *compiler, const char *options, const char *c_path, const char *object, const char *output) {
    char *argv[40], copy[512];
    int n = 0;
    snprintf(copy, sizeof copy, "%s", options);
    argv[n++] = (char *)compiler;
    for (char *f = strtok(copy, " "); f && n < 28; f = strtok(NULL, " ")) argv[n++] = f;
    argv[n++] = "-pthread";
    argv[n++] = "-w";
    argv[n++] = "-x";
    argv[n++] = "c";
    argv[n++] = (char *)c_path;
    if (object) {
        argv[n++] = "-x";
        argv[n++] = "none";
        argv[n++] = (char *)object;
        /* Leave out the functions that the program does not use. */
#ifdef __APPLE__
        argv[n++] = "-Wl,-dead_strip";
#else
        argv[n++] = "-Wl,--gc-sections";
#endif
    }
    argv[n++] = "-o";
    argv[n++] = (char *)output;
    argv[n] = NULL;
    return run_command(argv, object != NULL);
}

/* cc is the system's own compiler, which is clang or gcc. */
static const char *const compilers[] = {"cc", "clang", "gcc", NULL};

/* Links the program with the runtime that ppmp has. False if that did not work,
 * for whatever reason. */
static bool build_apart(const Program *p, const char *output) {
    char c_path[PATH_SIZE], object_path[PATH_SIZE];
    FILE *c = temporary(c_path);
    if (!c) return false;
    const RuntimeObject *object = compile_to_c(p, c, true);
    bool good = finish(c) && object;
    FILE *o = good ? temporary(object_path) : NULL;
    if (o) {
        fwrite(object->bytes, 1, object->size, o);
        good = finish(o);
        int code = 127;
        for (int k = 0; good && compilers[k] && code == 127; k++)
            code = run_compiler(compilers[k], "-O2", c_path, object_path, output);
        good &= code == 0;
        unlink(object_path);
    }
    unlink(c_path);
    return good && o;
}

int compile_build(const Program *p, const char *output, const char *keep_c) {
    /* These replace the compiler and its -O2. */
    const char *compiler = getenv("PPMP_CC"), *options = getenv("PPMP_CFLAGS");
    if (compiler && !*compiler) compiler = NULL;
    if (!keep_c && !compiler && !options && build_apart(p, output)) return 0;

    /* Write the C source to a temporary file, or to keep_c if asked. */
    char tmp_path[PATH_SIZE];
    const char *c_path = keep_c ? keep_c : tmp_path;
    FILE *out = keep_c ? fopen(keep_c, "w") : temporary(tmp_path);
    if (!out) {
        fprintf(stderr, "ppmp: cannot write %s: %s\n", c_path, strerror(errno));
        return 2;
    }
    compile_to_c(p, out, false);
    if (!finish(out)) {
        fprintf(stderr, "ppmp: cannot write %s: %s\n", c_path, strerror(errno));
        if (!keep_c) unlink(c_path);
        return 2;
    }

    if (!options) options = "-O2";
    int code = compiler ? run_compiler(compiler, options, c_path, NULL, output) : 127;
    for (int k = 0; !compiler && compilers[k] && code == 127; k++)
        code = run_compiler(compilers[k], options, c_path, NULL, output);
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
