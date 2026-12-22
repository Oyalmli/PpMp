/* `ppmp build`: has src/emit.c translate the program to C, and runs the C
 * compiler on the result. */
#include "compile.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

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
