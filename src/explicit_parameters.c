#include "explicit_data.h"
#include "generic.h"
#include <stdlib.h>

typedef struct {
    Type values[MAX_ARGS];
} Combination;

typedef struct {
    int index, group;
    size_t count;
    const char *rule, *formal;
} Inferred;

static bool inferred(Function *function, int index) {
    if (function->params[index].type || function->params[index].shape || function->params[index].rest) return false;
    if (!function->scheme) return true;
    TypePattern pattern = function->scheme->parameters[index];
    return !pattern.rule && !pattern.variable && !pattern.application;
}

static int compare_combinations(const void *a, const void *b) {
    return memcmp(a, b, sizeof(Combination));
}

static int compare_names(const void *a, const void *b) {
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static const char *observed(ExplicitScope *scope, Combination *rows, int column, size_t count, size_t *distinct) {
    const char **types = allocate(count * sizeof(const char *));
    for (size_t i = 0; i < count; ++i) {
        const char *name = explicit_type(scope, rows[i].values[column]);
        if (!name) return NULL;
        types[i] = name;
    }
    qsort(types, count, sizeof(const char *), compare_names);
    Buffer result = {0};
    size_t n = 0;
    for (size_t i = 0; i < count; ++i) {
        if (i && !strcmp(types[i], types[i - 1])) continue;
        if (n++) append(&result, " | ", 3);
        append(&result, types[i], strlen(types[i]));
    }
    *distinct = n;
    append(&result, "", 1);
    return n == 1 ? types[0] : format("(%s)", result.data);
}

static void observations(ExplicitScope *scope, Inferred *params, int count) {
    Function *f = scope->function;
    size_t n = 0;
    for (Instance *i = f->specializations; i; i = i->sibling) ++n;
    if (!n) error(f->name, "no observed calls to '%s' for the selected build", f->name->text);
    Combination *rows = allocate(n * sizeof(Combination));
    size_t at = 0;
    for (Instance *i = f->specializations; i; i = i->sibling, ++at) {
        for (int j = 0; j < count; ++j) rows[at].values[j] = i->args[params[j].index];
        int fixed = count;
        for (int j = 0; j < f->count; ++j)
            if (!inferred(f, j)) rows[at].values[fixed++] = i->args[j];
    }
    qsort(rows, n, sizeof(Combination), compare_combinations);
    size_t total = 0;
    for (size_t j = 0; j < n; ++j)
        if (!j || compare_combinations(rows + j, rows + j - 1)) rows[total++] = rows[j];
    size_t product = 1;
    for (int j = 0; j < count; ++j) {
        Inferred *column = params + j;
        column->rule = observed(scope, rows, j, total, &column->count);
        if (!column->rule) error(f->params[column->index].name, "observed type has no faithful source spelling");
        if (column->count < 2) continue;
        for (int k = 0; k < j; ++k) {
            if (params[k].count != column->count) continue;
            size_t row = 0;
            while (row < total && rows[row].values[j] == rows[row].values[k]) ++row;
            if (row == total) {
                column->group = params[k].group;
                break;
            }
        }
        if (column->group == j)
            product = column->count <= total / product ? product * column->count : total + 1;
    }
    size_t fixed = 1;
    if (count < f->count) {
        for (size_t j = 0; j < total; ++j) memset(rows[j].values, 0, (size_t)count * sizeof(Type));
        qsort(rows, total, sizeof(Combination), compare_combinations);
        for (size_t j = 1; j < total; ++j) fixed += compare_combinations(rows + j, rows + j - 1) != 0;
    }
    if (product * fixed != total)
        error(f->name, "cannot express the observed type relationships of '%s' exactly", f->name->text);
}

static const char *formal_name(ExplicitScope *scope, unsigned *index) {
    Tokens tokens = scope->file->module->tokens;
    while (*index < 4096) {
        unsigned id = (*index)++;
        const char *name = id ? format("T%u", id) : "T";
        bool present = false;
        for (size_t i = 0; i < tokens.count; ++i)
            if (is(tokens.data + i, name)) {
                present = true;
                break;
            }
        if (!present) return name;
    }
    error(scope->function->name, "cannot name a fresh generic parameter");
}

static void install(ExplicitScope *scope, Inferred *params, int count) {
    Function *f = scope->function;
    Buffer header = {0};
    unsigned serial = 0;
    for (int j = 0; j < count; ++j) {
        Inferred *param = params + j;
        if (param->group != j) continue;
        bool shared = false;
        for (int k = j + 1; k < count; ++k) shared |= params[k].group == j;
        if (!shared) continue;
        param->formal = formal_name(scope, &serial);
        if (header.size) append(&header, ", ", 2);
        append(&header, param->formal, strlen(param->formal));
        if (param->rule) {
            append(&header, " = ", 3);
            append(&header, param->rule, strlen(param->rule));
        }
    }
    if (header.size) {
        append(&header, "", 1);
        if (is(f->start, "generic"))
            explicit_insert(scope->file, f->start->end, 0, format(" %s,", header.data));
        else {
            const char *source = scope->file->source;
            unsigned start = f->start->start;
            while (start && source[start - 1] != '\n') --start;
            if (start + strspn(source + start, " \t") != f->start->start)
                error(f->name, "shared type parameters require a separate declaration line");
            const char *end = strchr(source + start, '\n');
            const char *newline = end && end > source && end[-1] == '\r' ? "\r\n" : "\n";
            explicit_insert(scope->file, f->start->start, 0,
                            format("generic %s%s%.*s", header.data, newline, (int)(f->start->start - start), source + start));
        }
    }
    for (int j = 0; j < count; ++j) {
        Inferred *group = params + params[j].group;
        const char *type = group->formal ? group->formal : group->rule;
        if (!type) {
            scope->open = true;
            continue;
        }
        int index = params[j].index;
        Token *site = f->params[index].name;
        Instance *first = f->specializations;
        if (first && string(first->args[index]) && !group->formal && params[j].count < 2) {
            unsigned access = f->params[index].copy ? TEXT_GROW :
                              first->text_access ? first->text_access[index] : TEXT_READ;
            if (access && !strcmp(type, type_string(first->args[index])))
                type = access_type(first->args[index], access);
        }
        explicit_insert(scope->file, site->start, 1, format("%s ", type));
    }
}

void explicit_parameters(ExplicitScope *scope) {
    Function *f = scope->function;
    Inferred params[MAX_ARGS] = {0};
    int count = 0;
    for (int j = 0; j < f->count; ++j) {
        if (!inferred(f, j)) continue;
        params[count] = (Inferred){.index = j, .group = count};
        ++count;
    }
    if (!count) return;
    if (scope->notes || scope->project->options.policy == INFER_OPEN) {
        scope->open = true;
        return;
    }
    if (scope->project->options.policy == INFER_OBSERVED) observations(scope, params, count);
    else {
        for (int j = 0; j < count; ++j) {
            Inferred *param = params + j;
            param->rule = explicit_requirement(scope, param->index);
            for (int k = 0; k < j; ++k) {
                if (!explicit_shared(scope, params[k].index, param->index)) continue;
                Inferred *root = params + params[k].group;
                if (param->rule && root->rule && strcmp(root->rule, param->rule)) continue;
                if (!root->rule) root->rule = param->rule;
                param->group = params[k].group;
                break;
            }
        }
    }
    install(scope, params, count);
}
