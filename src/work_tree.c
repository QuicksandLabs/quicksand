#include "work_tree.h"
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

enum { WORK_BYTES = 96 << 20 };

void *work_expand(void *items, size_t *capacity, size_t width, size_t limit) {
    if (*capacity >= limit) fatal("workspace exceeds discovery limits");
    size_t n = *capacity ? *capacity * 2 : 32;
    if (n > limit) n = limit;
    size_t bytes = width * *capacity;
    *capacity = n;
    return resize_array(items, bytes, bytes, width * n);
}

const char *work_relative(WorkTree *tree, const char *path) {
    if (!work_inside(tree->root, path)) fatal("source outside the workspace");
    const char *name = path + strlen(tree->root);
    if (*name == '/') ++name;
    return *name ? name : ".";
}

static bool ends(const char *name, const char *suffix) {
    size_t n = strlen(name), length = strlen(suffix);
    return n >= length && !memcmp(name + n - length, suffix, length);
}

static bool ignored(const char *leaf) {
    return *leaf == '.' || ends(leaf, ".o") || ends(leaf, ".pyc") || ends(leaf, ".a") ||
           ends(leaf, ".so") || ends(leaf, ".out") || ends(leaf, ".gen.q") || ends(leaf, ".generated.q");
}

static WorkFile *add_file(WorkTree *tree, const char *path, const char *leaf, bool link) {
    if (ignored(leaf)) return NULL;
    size_t length = strlen(path);
    if (length >= PATH_MAX) fatal("invalid workspace path");
    for (size_t i = 0; i < length;) {
        unsigned char c = (unsigned char)path[i];
        size_t width = scalar_width((const unsigned char *)path + i, length - i);
        if (!width || c < 32 || c == 127) fatal("invalid workspace path");
        i += width;
    }
    if (tree->count == tree->file_capacity)
        tree->files = work_expand(tree->files, &tree->file_capacity, sizeof(WorkFile), WORK_ENTRIES);
    WorkFile *file = tree->files + tree->count++;
    *file = (WorkFile){.source.path = (char *)path, .name = work_relative(tree, path), .link = link};
    return file;
}

static bool collect(void *context, const char *path, const char *leaf, bool link) {
    add_file(context, path, leaf, link);
    return false;
}

static int compare_files(const void *a, const void *b) {
    return strcmp(((const WorkFile *)a)->name, ((const WorkFile *)b)->name);
}

static int compare_members(const void *a, const void *b) {
    return strcmp(((const WorkMember *)a)->name, ((const WorkMember *)b)->name);
}

WorkFile *work_file(WorkTree *tree, const char *path) {
    WorkFile key = {.name = work_relative(tree, path)};
    return tree->count ? bsearch(&key, tree->files, tree->count, sizeof(WorkFile), compare_files) : NULL;
}

WorkMember *work_member(WorkTree *tree, const char *name) {
    WorkMember key = {.name = name};
    return tree->projects ? bsearch(&key, tree->members, tree->projects, sizeof(WorkMember), compare_members) : NULL;
}

static WorkMember *owner(WorkTree *tree, const char *name) {
    char path[PATH_MAX];
    size_t n = strlen(name);
    memcpy(path, name, n + 1);
    for (char *slash; (slash = strrchr(path, '/'));) {
        *slash = 0;
        WorkMember *member = work_member(tree, path);
        if (member) return member;
    }
    return work_member(tree, ".");
}

static void candidate(WorkTree *tree, WorkFile *file) {
    if (file->link) return;
    const char *leaf = strrchr(file->name, '/');
    leaf = leaf ? leaf + 1 : file->name;
    unsigned kind = !strcmp(leaf, "main.q") ? MEMBER_APP : !strcmp(leaf, "lib.q") ? MEMBER_LIBRARY : 0;
    const char *entry = leaf;
    if (!kind && (!strcmp(leaf, "page.q") || !strcmp(leaf, "route.q"))) {
        for (const char *segment = file->name; segment < leaf; segment = strchr(segment, '/') + 1) {
            if (!strncmp(segment, "app/", 4)) {
                kind = MEMBER_DUNE;
                entry = segment;
                break;
            }
        }
    }
    if (!kind) return;
    const char *name = entry == file->name ? "." : slice(file->name, (size_t)(entry - file->name - 1));
    if (tree->projects == tree->member_capacity)
        tree->members = work_expand(tree->members, &tree->member_capacity, sizeof(WorkMember), WORK_ENTRIES);
    tree->members[tree->projects++] = (WorkMember){.name = name, .entry = file, .kind = kind};
}

static void organize(WorkTree *tree) {
    if (tree->count) qsort(tree->files, tree->count, sizeof(WorkFile), compare_files);
    for (size_t i = 0; i < tree->count; ++i) candidate(tree, tree->files + i);
    if (tree->projects) qsort(tree->members, tree->projects, sizeof(WorkMember), compare_members);
    size_t projects = 0;
    for (size_t i = 0; i < tree->projects; ++i) {
        WorkMember *member = tree->members + i;
        if (projects && !strcmp(member->name, tree->members[projects - 1].name)) {
            WorkMember *last = tree->members + projects - 1;
            if (last->kind != MEMBER_DUNE || member->kind != MEMBER_DUNE)
                fatal("conflicting entry points in workspace member '%s'", member->name);
            if (strcmp(last->entry->name, member->entry->name) > 0) last->entry = member->entry;
        } else tree->members[projects++] = *member;
    }
    tree->projects = projects;
    if (projects > WORK_PROJECTS) fatal("too many workspace projects");
    for (size_t i = 0; i < tree->count; ++i) {
        WorkFile *file = tree->files + i;
        file->owner = owner(tree, file->name);
    }
    tree->resolver.work_root = tree->root;
}

WorkTree *work_tree(const char *root) {
    WorkTree *tree = allocate(sizeof(WorkTree));
    tree->root = root;
    if (work_scan(root, collect, tree) != 0) fatal("cannot enumerate workspace '%s' safely", root);
    organize(tree);
    return tree;
}

Source *work_source(WorkTree *tree, WorkFile *file) {
    if (!file->source.bytes) {
        const char *path = file->source.path;
        if (tree->historical) fatal("missing source in workspace history");
        if (file->link) {
            char buffer[PATH_MAX];
            ssize_t n = readlink(path, buffer, sizeof(buffer));
            if (n < 0 || (size_t)n == sizeof(buffer)) fatal("cannot read workspace link '%s'", path);
            file->source.bytes = slice(buffer, (size_t)n);
            file->source.length = (size_t)n;
        } else {
            char resolved[PATH_MAX];
            if (!realpath(path, resolved) || strcmp(path, resolved)) fatal("workspace path changed: '%s'", path);
            file->source = read_source(path);
        }
        tree->bytes += file->source.length;
        if (tree->bytes > WORK_BYTES) fatal("workspace inputs exceed analysis budget");
    }
    return &file->source;
}

static void load_blobs(WorkTree *tree, Workspace *repository) {
    Buffer requests = {0};
    for (size_t i = 0; i < tree->count; ++i) {
        const char *id = tree->files[i].id;
        append(&requests, id, strlen(id));
        append(&requests, "\n", 1);
    }
    Buffer blobs = revision_blobs(repository, requests, WORK_BYTES + (32u << 20));
    Reader input = reader(blobs);
    for (size_t i = 0; i < tree->count; ++i) {
        WorkFile *file = tree->files + i;
        size_t n = strlen(file->id);
        const unsigned char *header = take_bytes(&input, n + 6);
        if (!header || memcmp(header, file->id, n) || memcmp(header + n, " blob ", 6))
            fatal("invalid workspace blob header");
        size_t length = 0;
        if (!input.left || *input.data < '0' || *input.data > '9') fatal("invalid workspace blob length");
        while (input.left && *input.data != '\n') {
            unsigned digit = (unsigned)(*input.data - '0');
            if (digit > 9 || length > (MAX_SOURCE - digit) / 10) fatal("invalid workspace blob length");
            length = length * 10 + digit;
            ++input.data;
            --input.left;
        }
        const unsigned char *bytes = take_bytes(&input, length + 2);
        if (!bytes || bytes[0] != '\n' || bytes[length + 1] != '\n') fatal("invalid workspace blob");
        file->source.bytes = (char *)bytes + 1;
        file->source.bytes[length] = 0;
        file->source.length = length;
        tree->bytes += length;
        if (tree->bytes > WORK_BYTES) fatal("workspace history exceeds analysis budget");
    }
    if (!finished(&input)) fatal("unexpected workspace history data");
}

WorkTree *work_snapshot(const char *root, Workspace *repository, const char *commit) {
    WorkTree *tree = allocate(sizeof(WorkTree));
    tree->root = root;
    tree->historical = true;
    if (!work_inside(repository->root, root)) fatal("workspace root outside the repository");
    const char *prefix = root + strlen(repository->root);
    if (*prefix == '/') ++prefix;
    size_t length = strlen(prefix);
    const char *paths[] = {prefix, NULL};
    Buffer listing = revision_listing(repository, commit, length ? paths : NULL);
    RevisionFile object;
    while (revision_next(&listing, &object)) {
        if (!object.file && !object.link) continue;
        if (length && (strncmp(prefix, object.path, length) || object.path[length] != '/')) continue;
        const char *name = object.path + length + !!length;
        const char *leaf = name;
        unsigned depth = 0;
        for (const char *slash; (slash = strchr(leaf, '/')); leaf = slash + 1) {
            size_t n = (size_t)(slash - leaf);
            if (work_skip(leaf, n)) break;
            if (n > NAME_MAX || ++depth > WORK_DEPTH) fatal("invalid historical workspace path");
        }
        if (strchr(leaf, '/')) continue;
        WorkFile *file = add_file(tree, work_join(root, name), leaf, object.link);
        if (file) file->id = object.id;
    }
    organize(tree);
    load_blobs(tree, repository);
    return tree;
}
