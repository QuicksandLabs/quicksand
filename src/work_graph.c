#include "work_tree.h"
#include "query_data.h"

static const char *kind(WorkMember *member) {
    return member->kind == MEMBER_APP ? "application" : member->kind == MEMBER_LIBRARY ? "library" : "dune";
}

static void location(Buffer *out, const char *path, Token *site) {
    q_write(out, "\"file\":");
    q_json_string(out, path);
    q_write(out, format(",\"line\":%u,\"column\":%u", site->line, site->column));
}

static void json_graph(WorkTree *tree) {
    Buffer out = {0};
    q_write(&out, "{\"members\":[");
    for (size_t i = 0; i < tree->projects; ++i) {
        WorkMember *member = tree->members + i;
        if (i) append(&out, ",", 1);
        q_write(&out, "{\"name\":");
        q_json_string(&out, member->name);
        q_write(&out, ",\"kind\":");
        q_json_string(&out, kind(member));
        q_write(&out, ",\"entry\":");
        q_json_string(&out, member->entry->name);
        append(&out, "}", 1);
    }
    q_write(&out, "],\"imports\":[");
    for (size_t i = 0; i < tree->imports; ++i) {
        WorkEdge *edge = tree->edges[i];
        if (i) append(&out, ",", 1);
        q_write(&out, "{\"from\":");
        q_json_string(&out, edge->from->name);
        q_write(&out, ",\"to\":");
        q_json_string(&out, edge->to->name);
        append(&out, ",", 1);
        location(&out, edge->file->name, edge->site);
        append(&out, "}", 1);
    }
    q_write(&out, tree->services ? "],\"service_calls\":null,\"unresolved_http\":[" :
                                  "],\"service_calls\":[],\"unresolved_http\":[");
    for (size_t i = 0; i < tree->services; ++i) {
        Token *site = tree->http[i];
        if (i) append(&out, ",", 1);
        append(&out, "{", 1);
        location(&out, work_relative(tree, site->source->path), site);
        append(&out, "}", 1);
    }
    q_write(&out, "]}\n");
    if (fwrite(out.data, 1, out.size, stdout) != out.size) fatal("cannot write workspace graph");
}

static void text_graph(WorkTree *tree) {
    puts("Members");
    for (size_t i = 0; i < tree->projects; ++i) {
        WorkMember *member = tree->members + i;
        printf("  %s  %s  %s\n", member->name, kind(member), member->entry->name);
    }
    puts("Imports");
    if (!tree->imports) puts("  none");
    for (size_t i = 0; i < tree->imports; ++i) {
        WorkEdge *edge = tree->edges[i];
        printf("  %s -> %s  %s:%u:%u\n", edge->from->name, edge->to->name,
               edge->file->name, edge->site->line, edge->site->column);
    }
    puts("Service calls");
    if (!tree->services) puts("  none");
    for (size_t i = 0; i < tree->services; ++i) {
        Token *site = tree->http[i];
        printf("  typed HTTP analysis unavailable  %s:%u:%u\n",
               work_relative(tree, site->source->path), site->line, site->column);
    }
}

int work_graph(Program *program, int argc, char **argv) {
    if (argc < 3 || strcmp(argv[2], "graph")) fatal("expected qs work graph");
    WorkOptions options = {0};
    const char *mode = NULL;
    for (int i = 3; i < argc; ++i) {
        if (work_option(program, &options, argc, argv, &i)) {
            if (options.since || options.affected) fatal("graph does not select affected members");
            continue;
        }
        const char *arg = argv[i];
        if (!strcmp(arg, "--format") || !strncmp(arg, "--format=", 9)) {
            if (mode) fatal("duplicate workspace graph format");
            mode = arg[8] ? arg + 9 : ++i < argc ? argv[i] : NULL;
            if (!mode || (strcmp(mode, "text") && strcmp(mode, "json"))) fatal("expected text or json");
        } else fatal("unsupported workspace graph option '%s'", arg);
    }
    WorkTree *tree = work_tree(program->work_root ? program->work_root : work_default(NULL));
    work_imports(tree);
    if (mode && !strcmp(mode, "json")) json_graph(tree);
    else text_graph(tree);
    if (fflush(stdout)) fatal("cannot write workspace graph");
    return 0;
}
