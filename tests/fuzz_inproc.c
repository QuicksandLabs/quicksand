// Test-only in-process driver. One compiler process compiles case after case,
// clearing compiler state between them; fuzz.py confirms any failure in a
// fresh process before reporting it.
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int compile_command(int argc, char **argv);
void release_all(void);
void reset_compiler(void);

static char *target;

static int compile_case(int home, const char *folder) {
    if (fchdir(home) || chdir(folder) || !freopen("/dev/null", "r", stdin) ||
        !freopen("/dev/null", "w", stdout) || !freopen("../.fuzz-diagnostics", "w", stderr))
        return 125;
    alarm(8);
    char name[] = "qs", command[] = "build", option[] = "--no-cache";
    char *args[] = {name, command, option, target, NULL};
    int result = compile_command(target ? 4 : 3, args);
    alarm(0);
    if (fflush(stdout) || fflush(stderr)) result = 125;
    reset_compiler();
    return result;
}

int main(int argc, char **argv) {
    if (argc > 2 || (argc == 2 && strncmp(argv[1], "--target=", 9))) return 125;
    target = argc == 2 ? argv[1] : NULL;
    if (atexit(release_all)) return 125;
    int home = open(".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    int source = dup(STDIN_FILENO), channel = dup(STDOUT_FILENO);
    FILE *input = source < 0 ? NULL : fdopen(source, "r");
    FILE *report = channel < 0 ? NULL : fdopen(channel, "w");
    if (home < 0 || !input || !report) return 125;
    char folder[PATH_MAX + 2];
    while (fgets(folder, sizeof(folder), input)) {
        char *end = strchr(folder, '\n');
        if (!end || end == folder) return 125;
        *end = 0;
        int result = compile_case(home, folder);
        if (fprintf(report, "%d\n", result) < 0 || fflush(report)) return 125;
        if (result == 125) return 125;
    }
    return ferror(input) ? 125 : 0;
}
