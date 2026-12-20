#include "quartz.h"
#include "query_plan.h"
#include <string.h>

static bool checked(Instance *i) {
    for (Obligation *g = i->proofs; g; g = g->next)
        if (g->state != QUARTZ_CHECKED) return false;
    return i->proofs != NULL;
}

static Token symbol(const char *name, TokenKind kind) {
    return (Token){.kind = kind, .text = (char *)name, .length = (uint32_t)strlen(name)};
}

static bool signature(QExecution *exec, Function *f, Tokens pattern) {
    Token tokens[LINEAR_VARIABLES * 2 + 5];
    unsigned n = 0;
    bool parens = is(pattern.data, "(");
    if (parens) tokens[n++] = symbol("(", SYMBOL);
    for (int j = 0; j < f->count; ++j) {
        const char *type = type_string(f->params[j].type);
        if (pattern.count == 2 && is(pattern.data, type)) return true;
        if (j) tokens[n++] = symbol(",", SYMBOL);
        tokens[n++] = symbol(type, NAME);
    }
    if (parens) tokens[n++] = symbol(")", SYMBOL);
    if (pattern.count >= 3 && is(pattern.data + pattern.count - 3, "->")) {
        tokens[n++] = symbol("->", SYMBOL);
        tokens[n++] = symbol("bool", NAME);
    }
    tokens[n++] = symbol("", END);
    return q_unifies(exec, (Tokens){.data = tokens, .count = n}, pattern, NULL, false);
}

static bool matches(QExecution *exec, Function *f, Tokens pattern) {
    if (pattern.count == 2 && pattern.data->kind == NAME && strstr(f->name->text, pattern.data->text)) return true;
    if (signature(exec, f, pattern)) return true;
    for (Node *n = f->contracts; n; n = n->next) {
        if (!is(n->token, "ensures")) continue;
        Tokens body = clause_tokens(f->module, n);
        if (body.count < 3) continue;
        ++body.data;
        --body.count;
        if (q_unifies(exec, body, pattern, f, true)) return true;
    }
    return false;
}

static void present(Function *f) {
    printf("%s  %s:%u\n", f->name->text, f->module->source.path, f->name->line);
    for (Node *n = f->contracts; n; n = n->next) {
        const char *text = clause_text(f->module, n);
        printf("  %s\n", text ? text : "(expression exceeds display limit)");
    }
    printf("  by %s(", f->name->text);
    for (int j = 0; j < f->count; ++j) printf("%s%s", j ? ", " : "", f->params[j].name->text);
    puts(")");
}

int find_lemmas(Program *p, const char *pattern) {
    Source source = {"<lemma search>", (char *)pattern, strlen(pattern), NULL};
    if (source.length > 16384) fatal("lemma search pattern exceeds size limit");
    Tokens tokens = lex(&source);
    if (tokens.count < 2) fatal("expected a lemma search pattern");
    QExecution exec = {.steps = 100000000};
    size_t hits = 0;
    for (Instance *i = p->lemmas; i; i = i->next) {
        Function *f = i->function;
        if (f->module != p->root && private_name(f->name)) continue;
        if (!checked(i) || !matches(&exec, f, tokens)) continue;
        present(f);
        ++hits;
    }
    if (!hits) puts("No matching proved lemmas");
    return 0;
}
