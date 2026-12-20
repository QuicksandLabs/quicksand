#include "work.h"
#include "server.h"
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static char *root_name(const char *name) {
    struct stat st;
    char root[PATH_MAX];
    if (!name || !*name || !realpath(name, root) || stat(root, &st) || !S_ISDIR(st.st_mode))
        fatal("expected an existing workspace directory");
    return slice(root, strlen(root));
}

bool work_option(Program *program, WorkOptions *options, int argc, char **argv, int *index) {
    const char *arg = argv[*index];
    if (!strcmp(arg, "--root") || !strncmp(arg, "--root=", 7)) {
        if (program->work_root) fatal("duplicate workspace root");
        const char *value = arg[6] ? arg + 7 : ++*index < argc ? argv[*index] : NULL;
        program->work_root = root_name(value);
    } else if (!strcmp(arg, "--affected")) {
        if (options->affected) fatal("duplicate --affected");
        options->affected = true;
    } else if (!strcmp(arg, "--since") || !strncmp(arg, "--since=", 8)) {
        if (options->since) fatal("duplicate --since");
        options->since = arg[7] ? arg + 8 : ++*index < argc ? argv[*index] : NULL;
        if (!options->since || !*options->since) fatal("expected a revision with --since");
    } else return false;
    return true;
}

static unsigned member_kind(const char *directory) {
    unsigned markers = work_markers(directory);
    if (markers & MEMBER_ERROR) fatal("cannot determine project ownership of '%s'", directory);
    unsigned kind = markers & (MEMBER_APP | MEMBER_LIBRARY | MEMBER_DUNE);
    if (kind & (kind - 1)) fatal("conflicting entry points in '%s'", directory);
    return kind;
}

static int selected(Program *program, char **path, const char *dir, unsigned kind,
                    const char *command, bool batch) {
    if (kind == MEMBER_DUNE) fatal("Dune builds are not supported by this compiler");
    bool library = kind == MEMBER_LIBRARY;
    if (program->library && !library) fatal("expected a library member with lib.q");
    const char *entry = library ? "lib.q" : "main.q";
    *path = dir ? work_join(dir, entry) : (char *)entry;
    if (library && !program->library) {
        if (!strcmp(command, "run")) fatal("a workspace library is not runnable");
        if (!strcmp(command, "build")) {
            if (!batch)
                fatal("a workspace library needs --lib shared or --lib archive to produce output");
            return WORK_CHECK;
        }
    }
    return WORK_SELECTED;
}

static bool plain_application(void) {
    struct stat st;
    return !lstat("main.q", &st) && S_ISREG(st.st_mode) &&
           lstat("lib.q", &st) && errno == ENOENT && lstat("app", &st) && errno == ENOENT;
}

int work_select(Program *program, WorkOptions *options, const char *command, char **path, bool batch) {
    if (options->affected || options->since) {
        if (!options->affected || !options->since || !batch || *path)
            fatal("use --affected --since REV with a workspace build, check, lint or test");
        const char *root = program->work_root ? program->work_root : work_default(NULL);
        return work_batch(program, root, command, options);
    }
    if (!*path && !program->work_root && !program->library && !watching() && plain_application()) {
        *path = "main.q";
        return WORK_SELECTED;
    }
    if (*path && !program->work_root) {
        struct stat current;
        if (stat(*path, &current) || !S_ISDIR(current.st_mode)) return WORK_SELECTED;
    }
    char cwd[PATH_MAX];
    if (!getcwd(cwd, sizeof(cwd))) fatal("cannot resolve invocation directory");
    const char *root = program->work_root ? program->work_root : work_default(NULL);
    bool inside = work_inside(root, cwd);
    if (*path) {
        if (program->work_root && **path != '/') *path = work_join(root, *path);
        char canonical[PATH_MAX];
        if (!realpath(*path, canonical)) return WORK_SELECTED;
        if (program->work_root && !work_inside(root, canonical)) fatal("source outside the workspace");
        struct stat st;
        if (stat(canonical, &st) || !S_ISDIR(st.st_mode)) return WORK_SELECTED;
        unsigned kind = member_kind(canonical);
        if (kind) return selected(program, path, canonical, kind, command, batch && !options->listing);
        if (batch && !strcmp(canonical, root)) return work_batch(program, root, command, options);
        fatal("no workspace entry point in '%s'", canonical);
    }
    for (const char *dir = inside ? cwd : root;; dir = work_parent(dir)) {
        unsigned kind = member_kind(dir);
        if (kind) return selected(program, path, !strcmp(cwd, dir) ? NULL : dir, kind, command, batch && !options->listing);
        if (!strcmp(dir, root)) break;
    }
    if (batch) return work_batch(program, root, command, options);
    if (!inside) *path = work_join(root, program->library ? "lib.q" : "main.q");
    return WORK_SELECTED;
}
