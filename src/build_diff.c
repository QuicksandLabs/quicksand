#include "build_diff_data.h"
#include "incremental.h"
#include "pipeline.h"
#include "revisions.h"
#include <stdlib.h>
#include <unistd.h>

static Workspace workspace;

static void cleanup(void) {
    workspace_free(&workspace);
}

bool build_range(const char *range) {
    const char *split = strstr(range, "..");
    return split && split != range && split[-1] != '/' && split[2] && split[2] != '/';
}

void print_build_record(Program *program) {
    BuildReport report;
    if (!read_build_report(program->build_record, &report) || !report.emitted) fatal("invalid build record");
    if (report.full) fatal("build record exceeds the reporting limit");
    Buffer output = {0};
    q_write(&output, "[");
    size_t total = 0;
    for (unsigned i = 0; i < report.count; ++i) {
        BuildFact *fact = report.facts + i;
        q_write(&output, i ? ",\n{\"subject\":" : "{\"subject\":");
        q_json_string(&output, fact->subject);
        q_write(&output, ",\"field\":");
        q_json_string(&output, fact->field);
        q_write(&output, ",\"value\":");
        q_json_string(&output, fact->value);
        q_write(&output, ",\"file\":");
        q_json_string(&output, fact->file);
        char location[96];
        snprintf(location, sizeof(location), ",\"line\":%u,\"column\":%u,\"native\":%s}",
                 fact->line, fact->column, fact->native ? "true" : "false");
        q_write(&output, location);
        total += output.size;
        if (total > (128u << 20)) fatal("expanded build record exceeds the reporting limit");
        if (fwrite(output.data, 1, output.size, stdout) != output.size) fatal("cannot write build record");
        output.size = 0;
    }
    if (fputs("]\n", stdout) == EOF || fflush(stdout)) fatal("cannot write build record");
}

static void print_text(const char *value) {
    size_t length = strlen(value);
    for (size_t i = 0; i < length;) {
        const unsigned char *at = (const unsigned char *)value + i;
        size_t width = scalar_width(at, length - i);
        if (!width || *at < 32 || *at == 127) {
            printf("\\x%02x", *at);
            ++i;
        } else {
            fwrite(at, 1, width, stdout);
            i += width;
        }
    }
}

static int fact_key(const BuildFact *left, const BuildFact *right) {
    int order = strcmp(left->subject, right->subject);
    return order ? order : strcmp(left->field, right->field);
}

static int compare(const void *a, const void *b) {
    const BuildFact *left = a, *right = b;
    int order = fact_key(left, right);
    if (!order) order = strcmp(left->value, right->value);
    if (!order) order = strcmp(left->file, right->file);
    if (!order && left->line != right->line) order = left->line < right->line ? -1 : 1;
    if (!order && left->column != right->column) order = left->column < right->column ? -1 : 1;
    return order;
}

static void sort(BuildReport *report, bool native) {
    if (!report->count) return;
    if (!native) {
        unsigned count = 0;
        for (unsigned i = 0; i < report->count; ++i)
            if (!report->facts[i].native) report->facts[count++] = report->facts[i];
        report->count = count;
    }
    qsort(report->facts, report->count, sizeof(BuildFact), compare);
}

static void change(BuildFact *old, BuildFact *next) {
    BuildFact *fact = next ? next : old;
    fputs(!old ? "  + " : !next ? "  - " : "    ", stdout);
    print_text(fact->subject);
    fputs("  ", stdout);
    print_text(fact->field);
    fputs("  ", stdout);
    if (old) print_text(old->value);
    if (old && next) fputs(" -> ", stdout);
    if (next) print_text(next->value);
    if (fact->line && *fact->file) {
        fputs("  at ", stdout);
        print_text(fact->file);
        printf(":%u:%u", fact->line, fact->column);
    }
    putchar('\n');
}

static void report_changes(BuildReport old, BuildReport current) {
    if (old.full || current.full) fatal("build outcomes exceed the comparison record limit");
    bool native = old.emitted && current.emitted;
    sort(&old, native);
    sort(&current, native);
    unsigned i = 0, j = 0, changes = 0;
    while (i < old.count || j < current.count) {
        BuildFact *before = i < old.count ? old.facts + i : NULL;
        BuildFact *after = j < current.count ? current.facts + j : NULL;
        int order = !before ? 1 : !after ? -1 : fact_key(before, after);
        if (order < 0) {
            change(before, NULL);
            ++i;
        } else if (order > 0) {
            change(NULL, after);
            ++j;
        } else {
            ++i;
            ++j;
            if (!strcmp(before->value, after->value)) continue;
            change(before, after);
        }
        ++changes;
    }
    if (!changes) puts("  No changes in compared build outcomes");
    if (!native) puts("  Image measurements require matching successful builds");
}

static BuildReport decode(Buffer bytes) {
    BuildReport report;
    if (!read_build_report(bytes, &report)) fatal("invalid or incompatible build record");
    return report;
}

static BuildReport measured(BuildReport analysis, BuildHistory history) {
    Buffer candidates[] = {history.last, history.previous};
    for (unsigned i = 0; i < 2; ++i) {
        Buffer bytes = candidates[i];
        if (!build_matches(bytes, analysis.input)) continue;
        BuildReport saved = decode(bytes);
        if (saved.emitted && !saved.full) return saved;
    }
    return analysis;
}

static Buffer review_local(Program *program, const char *path, const void *options) {
    bool shared = *(const bool *)options;
    program->recording = true;
    uint64_t started = nanos();
    begin_incremental(program);
    program->root = parse(program, (char *)path, NULL);
    program->parsing_ns = nanos() - started;
    started = nanos();
    analyze(program);
    program->analysis_ns = nanos() - started;
    if (!program->library && !program->main) fatal("no main function or executable top-level statements");
    build_capture(program, (Buffer){0}, (Buffer){0}, shared);
    return program->build_record;
}

static const char *review_entry(const char *path) {
    char directory[PATH_MAX], canonical[PATH_MAX];
    if (!getcwd(directory, sizeof(directory))) fatal("cannot resolve working directory");
    size_t length = strlen(directory);
    bool external = (*path == '/' && (strncmp(path, directory, length) || (length > 1 && path[length] != '/'))) ||
                    !strncmp(path, "../", 3);
    if (external && realpath(path, canonical) &&
        (strncmp(directory, canonical, length) || (length > 1 && canonical[length] != '/'))) {
        const char *base = strrchr(canonical, '/');
        if (!base) fatal("cannot resolve build workspace");
        size_t prefix = base == canonical ? 1 : (size_t)(base - canonical);
        memcpy(directory, canonical, prefix);
        directory[prefix] = 0;
        path = slice(canonical, strlen(canonical));
    }
    if (!workspace_root(&workspace, directory)) fatal("cannot resolve build workspace");
    return path;
}

void build_diff(Program *program, const char *path, bool shared, const char *range) {
    bool cached = !strcmp(range, "previous..last");
    const char *split = strstr(range, "..");
    if (*range && (!build_range(range) || strstr(split + 2, ".."))) fatal("expected a build comparison REV..REV");
    if (atexit(cleanup)) fatal("cannot register comparison cleanup");
    workspace.readonly = true;
    if (*range && !cached) {
        revision_root(&workspace);
        path = revision_entry(&workspace, path);
    } else path = review_entry(path);
    workspace_enter(&workspace);
    cache_open(program, path, program->library ? "review-library" : "executable");
    BuildHistory history = build_history(program, path);
    BuildReport before = {0}, after;
    if (cached) {
        if (!history.last.size || !history.previous.size)
            fatal("previous..last requires two distinct cached successful builds");
        before = decode(history.previous);
        after = decode(history.last);
        puts("Build outcomes  previous -> last");
    } else if (*range) {
        const char *from = slice(range, (size_t)(split - range)), *to = split + 2;
        const char *first = revision_commit(&workspace, from);
        const char *second = !strcmp(from, to) ? first : revision_commit(&workspace, to);
        before = measured(decode(revision_read(&workspace, program, path, first, BUILD_RECORD_BYTES,
                                               review_local, &shared)), history);
        after = !strcmp(first, second) ? before :
                measured(decode(revision_read(&workspace, program, path, second, BUILD_RECORD_BYTES,
                                              review_local, &shared)), history);
        printf("Build outcomes  %s -> %s\n", from, to);
    } else {
        after = measured(decode(review_local(program, path, &shared)), history);
        if (history.last.size) {
            before = decode(history.last);
            puts("Build outcomes  last -> working tree");
        } else puts("Build outcomes  no earlier authenticated build record");
    }
    report_changes(before, after);
    if (fflush(stdout) || ferror(stdout)) fatal("cannot write build comparison");
}
