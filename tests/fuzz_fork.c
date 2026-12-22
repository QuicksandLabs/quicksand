// Test-only fork driver. Every case still runs in a new process, with a clean
// compiler state and fresh directory; only sanitizer startup is amortized.
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

int qs_compiler_main(int argc, char **argv);

static _Noreturn void compile_case(const char *folder) {
    if (chdir(folder) || !freopen("/dev/null", "r", stdin) ||
        !freopen("/dev/null", "w", stdout) || !freopen("../.fuzz-diagnostics", "w", stderr))
        _exit(125);
    alarm(8);
    char *args[] = {"qs", "build", "--no-cache", NULL};
    exit(qs_compiler_main(3, args)); // run compiler and sanitizer atexit handlers
}

int main(void) {
    char folder[PATH_MAX + 2];
    while (fgets(folder, sizeof(folder), stdin)) {
        char *end = strchr(folder, '\n');
        if (!end || end == folder) return 125;
        *end = 0;
        pid_t child = fork();
        if (child < 0) return 125;
        if (!child) compile_case(folder);
        int status;
        pid_t waited;
        do waited = waitpid(child, &status, 0); while (waited < 0 && errno == EINTR);
        if (waited != child) return 125;
        int result = WIFEXITED(status) ? WEXITSTATUS(status) :
                     WIFSIGNALED(status) ? -WTERMSIG(status) : 125;
        if (printf("%d\n", result) < 0 || fflush(stdout)) return 125;
    }
    return ferror(stdin) ? 125 : 0;
}
