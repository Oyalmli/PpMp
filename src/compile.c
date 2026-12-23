/* `ppmp build`: has src/emit.c translate the program to C, and runs the C
 * compiler on the result.
 *
 * Most of that time would go to the runtime, which is the same for all programs.
 * So ppmp carries it with it in compiled form, and mostly the C compiler only
 * gets the program itself. The runtime is compiled along with the program where
 * someone wants to see the C or picks the compiler or its options, and where the
 * other way does not work, as with a compiler for another processor. */
#include "compile.h"

#include "load.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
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

/* A small loop can be a third slower if it begins at an unlucky address, and
 * where it does changes with everything before it. So all of them begin at a good one. */
#define ALIGN_LOOPS "-falign-loops=32"
#define OPTIONS "-O2 " ALIGN_LOOPS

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
#ifdef __linux__
    argv[n++] = "-ldl"; /* for `I`, in older versions of its library */
#endif
    argv[n++] = "-o";
    argv[n++] = (char *)output;
    argv[n] = NULL;
    return run_command(argv, object != NULL);
}

/* cc is the system's own compiler, which is clang or gcc. */
static const char *const compilers[] = {"cc", "clang", "gcc", NULL};

/* Links the program with the runtime that ppmp has. False if that did not work,
 * for whatever reason. */
static bool build_apart(const Program *p, const char *output, const Start *start) {
    char c_path[PATH_SIZE], object_path[PATH_SIZE];
    FILE *c = temporary(c_path);
    if (!c) return false;
    const RuntimeObject *object = compile_to_c(p, c, C_APART, start);
    bool good = finish(c) && object;
    FILE *o = good ? temporary(object_path) : NULL;
    if (o) {
        fwrite(object->bytes, 1, object->size, o);
        good = finish(o);
        int code = 127;
        for (int k = 0; good && compilers[k] && code == 127; k++)
            code = run_compiler(compilers[k], OPTIONS, c_path, object_path, output);
        good &= code == 0;
        unlink(object_path);
    }
    unlink(c_path);
    return good && o;
}

/* ------------------------------------------------------------------ */
/* For ppmp run                                                        */
/* ------------------------------------------------------------------ */

#if CAN_LOAD
extern char **environ;

/* The compiler itself. /usr/bin/cc only looks for it, which takes 10 ms, and opens a
 * window that offers to install it if it is not there. */
static const char *find_clang(void) {
    static const char *const places[] = {"/var/db/xcode_select_link/Toolchains/XcodeDefault.xctoolchain/usr/bin/clang",
                                         "/var/db/xcode_select_link/usr/bin/clang", "/Library/Developer/CommandLineTools/usr/bin/clang",
                                         "/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/clang"};
    for (size_t i = 0; i < sizeof places / sizeof *places; i++)
        if (access(places[i], X_OK) == 0) return places[i];
    return NULL;
}

static volatile pid_t working; /* the C compiler, while it runs */
static void stop_working(void) {
    if (working) kill(working, SIGTERM);
}

/* Compiles the C in one file to an object in the other. Neither has a name, so
 * nothing is left behind if the program ends before this does. */
static bool compile_object(const char *clang, int c, int object) {
    char *const argv[] = {"clang", "-O2", ALIGN_LOOPS, "-w", "-x", "c", "-", "-c", "-o", "-", NULL};
    posix_spawn_file_actions_t files;
    pid_t pid;
    int status = -1;
    if (lseek(c, 0, SEEK_SET) || posix_spawn_file_actions_init(&files)) return false;
    posix_spawn_file_actions_adddup2(&files, c, 0);
    posix_spawn_file_actions_adddup2(&files, object, 1);
    posix_spawn_file_actions_addopen(&files, 2, "/dev/null", O_WRONLY, 0);
    atexit(stop_working);
    if (posix_spawn(&pid, clang, &files, NULL, argv, environ) == 0) {
        working = pid;
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        working = 0;
    }
    posix_spawn_file_actions_destroy(&files);
    return status == 0;
}

static char *read_all(int fd, size_t *size) {
    off_t end = lseek(fd, 0, SEEK_END);
    char *bytes = end > 0 ? malloc((size_t)end) : NULL;
    for (*size = 0; bytes && *size < (size_t)end;) {
        ssize_t k = pread(fd, bytes + *size, (size_t)end - *size, (off_t)*size);
        if (k > 0) *size += (size_t)k;
        else if (k == 0 || errno != EINTR) free(bytes), bytes = NULL;
    }
    return bytes;
}

void (*compile_in_memory(const Program *p))(const PpmpTakeover *) {
    void (*result)(const PpmpTakeover *) = NULL;
    const char *clang = find_clang();
    FILE *c = clang ? tmpfile() : NULL, *o = c ? tmpfile() : NULL;
    if (o) {
        const RuntimeObject *runtime = compile_to_c(p, c, C_TAKEOVER, NULL);
        ObjectFile files[2] = {{NULL, 0}, {runtime ? runtime->bytes : NULL, runtime ? runtime->size : 0}};
        if (runtime && fflush(c) == 0 && compile_object(clang, fileno(c), fileno(o))) files[0].bytes = read_all(fileno(o), &files[0].size);
        if (files[0].bytes) *(void **)&result = load_objects(files, 2, "_ppmp_take_over");
        free((char *)files[0].bytes);
        fclose(o);
    }
    if (c) fclose(c);
    return result;
}
#else
void (*compile_in_memory(const Program *p))(const PpmpTakeover *) {
    (void)p;
    return NULL;
}
#endif

int compile_build(const Program *p, const char *output, const char *keep_c, const Start *start) {
    /* These replace the compiler and its -O2. */
    const char *compiler = getenv("PPMP_CC"), *options = getenv("PPMP_CFLAGS");
    if (compiler && !*compiler) compiler = NULL;
    if (!keep_c && !compiler && !options && build_apart(p, output, start)) return 0;

    /* Write the C source to a temporary file, or to keep_c if asked. */
    char tmp_path[PATH_SIZE];
    const char *c_path = keep_c ? keep_c : tmp_path;
    FILE *out = keep_c ? fopen(keep_c, "w") : temporary(tmp_path);
    if (!out) {
        fprintf(stderr, "ppmp: cannot write %s: %s\n", c_path, strerror(errno));
        return 2;
    }
    compile_to_c(p, out, C_WHOLE, start);
    if (!finish(out)) {
        fprintf(stderr, "ppmp: cannot write %s: %s\n", c_path, strerror(errno));
        if (!keep_c) unlink(c_path);
        return 2;
    }

    if (!options) options = OPTIONS;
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
