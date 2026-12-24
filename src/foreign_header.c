#include "compiler.h"
#include "foreign.h"
#include "outcome_layout.h"
#include "unit.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static void write_text(Buffer *b, const char *s) {
    append(b, s, strlen(s));
}

static char *upper(const char *input) {
    char *name = slice(input, strlen(input));
    for (char *p = name; *p; ++p) *p = (char)toupper((unsigned char)*p);
    return name;
}

static char *snake_text(const char *name) {
    char *result = allocate(strlen(name) * 2 + 1);
    size_t n = 0;
    for (size_t i = 0; name[i]; ++i) {
        if (i && isupper((unsigned char)name[i])) result[n++] = '_';
        result[n++] = (char)tolower((unsigned char)name[i]);
    }
    return result;
}

static void check_name(Token *t) {
    static const char *const keywords[] = {
        "auto", "break", "case", "char", "const", "continue", "default", "do",
        "double", "else", "enum", "extern", "float", "for", "goto", "if", "inline",
        "int", "long", "register", "restrict", "return", "short", "signed", "sizeof",
        "static", "struct", "switch", "typedef", "union", "unsigned", "void", "volatile",
        "while", "int8_t", "int16_t", "int32_t", "int64_t", "uint8_t", "uint16_t",
        "uint32_t", "uint64_t", "intptr_t", "uintptr_t", "intmax_t", "uintmax_t",
        "bool", "true", "false", "size_t", "NULL", "SIZE_MAX", "PTRDIFF_MIN", "PTRDIFF_MAX",
        "INTPTR_MIN", "INTPTR_MAX", "UINTPTR_MAX", "INTMAX_MAX", "INTMAX_MIN", "UINTMAX_MAX",
        "INTMAX_C", "UINTMAX_C", "SIG_ATOMIC_MIN", "SIG_ATOMIC_MAX", "WCHAR_MIN", "WCHAR_MAX",
        "WINT_MIN", "WINT_MAX", NULL
    };
    for (size_t i = 0; keywords[i]; ++i) {
        if (is(t, keywords[i])) error(t, "reserved C name '%s'", t->text);
    }
    const char *p = t->text + (*t->text == 'U' || *t->text == 'u');
    if (!strncmp(p, "int_fast", 8) || !strncmp(p, "int_least", 9) ||
        (!strncmp(p, "INT", 3) && (isdigit((unsigned char)p[3]) || !strncmp(p + 3, "_FAST", 5) ||
                                  !strncmp(p + 3, "_LEAST", 6))))
        error(t, "reserved C name '%s'", t->text);
    for (p = t->text; *p; ++p)
        if (*p != '_' && !isalnum((unsigned char)*p)) error(t, "invalid C name '%s'", t->text);
}

typedef struct {
    const char *name;
    Token *site;
    bool member, macro;
} Symbol;

typedef struct {
    Buffer types, signatures, symbols;
    const char **declared;
} Header;

static void symbol(Header *h, const char *name, Token *site, bool member, bool macro) {
    Symbol item = {name, site, member, macro};
    append(&h->symbols, &item, sizeof(item));
}

static int order_symbols(const void *a, const void *b) {
    const Symbol *x = a, *y = b;
    int order = strcmp(x->name, y->name);
    return order ? order : (int)x->member - (int)y->member;
}

static void check_symbols(Header *h) {
    Symbol *items = (Symbol *)(void *)h->symbols.data;
    size_t count = h->symbols.size / sizeof(*items);
    qsort(items, count, sizeof(*items), order_symbols);
    for (size_t j = 1; j < count; ++j) {
        Symbol a = items[j - 1], b = items[j];
        if (strcmp(a.name, b.name) || (b.member && !a.macro)) continue;
        const char *name = *b.name == '@' ? b.name + 1 : b.name;
        error(b.site ? b.site : a.site, "C header name collision with '%s'", name);
    }
}

static const char *field_name(Field f, int j) {
    return f.name ? f.name->text : format("out%d", j);
}

static const char *c_type(Header *h, Type type, const char *tuple) {
    type = unit_storage(type);
    static const char *const names[] = {
        NULL, "void", "_Bool", "int8_t", "uint8_t", "int16_t", "uint16_t", "int32_t", "uint32_t",
        "int64_t", "uint64_t", "float", "double"
    };
    Type t = unqualified(type) & ~WRAP;
    if (t >= VOID && t <= F64) return names[t];
    Record *r = record(type);
    unsigned id = (r->type >> 8) - 1;
    if (h->declared[id]) return h->declared[id];
    if (!r->tuple) check_name(r->name);
    const char *name = r->tuple ? tuple : r->name->text;
    symbol(h, name, r->name, false, false);
    h->declared[id] = name;
    Buffer body = {0};
    for (int j = 0; j < r->count; ++j) {
        Field f = r->fields[j];
        if (f.name) check_name(f.name);
        const char *field = field_name(f, j);
        symbol(h, field, f.name ? f.name : r->name, true, false);
        const char *kind = c_type(h, f.type, format("%s_field%d", name, j));
        write_text(&body, format("    %s %s;\n", kind, field));
    }
    write_text(&h->types, "\ntypedef struct {\n");
    append(&h->types, body.data, body.size);
    write_text(&h->types, format("} %s;\n", name));
    return name;
}

static const char *c_value(Header *h, Type type, const char *tuple) {
    const char *name = c_type(h, type, tuple);
    Record *r = record(type);
    if (!r || !r->tuple || !strcmp(name, tuple)) return name;
    symbol(h, tuple, r->name, false, false);
    write_text(&h->types, format("typedef %s %s;\n", name, tuple));
    return tuple;
}

static void define(Header *h, Token *site, const char *name, const char *number) {
    symbol(h, name, site, false, true);
    write_text(&h->signatures, format("#define %s %s\n", name, number));
}

static const char *outcome_type(Header *h, Function *f, const char *type, bool split) {
    unsigned outcomes = export_outcomes(f);
    if (!outcomes) return type;
    Token *site = f->name;
    const char *prefix = upper(site->text);
    const char *name = format("%s_%s", site->text, split ? "failure" : "result");
    symbol(h, name, site, false, false);
    define(h, site, format("%s_OK", prefix), "0");
    if (outcomes & NONE) define(h, site, format("%s_NONE", prefix), outcomes == NONE ? "1" : "0x4000");
    Buffer payloads = {0};
    const char *indent = split ? "    " : "        ";
    for (size_t j = 0; j < f->outcome_row.count; ++j) {
        OutcomeAlternative item = f->outcome_row.items[j];
        bool panic = item.family == PANIC;
        uint16_t tag;
        if (!outcome_row_tag(f->outcome_row, item, &tag)) fatal("invalid declared C outcome type");
        Record *r = item.payload ? record(item.payload) : NULL;
        const char *field = snake_text(r ? r->name->text : reason_name(item.builtin));
        const char *macro = format("%s_%s_%s", prefix, panic ? "PANIC" : "ERR", upper(field));
        define(h, site, macro, format("0x%04X", tag));
        if (r) {
            // A payload-free nominal record has only its declared tag.
            if (!r->count) continue;
            if (!strcmp(field, "ok")) error(site, "C outcome payload name collides with success");
            const char *kind = c_value(h, item.payload, format("%s_%s", site->text, field));
            write_text(&payloads, format("%s%s %s;\n", indent, kind, field));
        } else write_text(&payloads, format("%sstruct { uint32_t line; } %s;\n", indent, field));
    }
    if (f->single_thread) {
        define(h, site, format("%s_PANIC_WRONG_THREAD", prefix), format("0x%04X", wrong_thread_tag(f)));
        write_text(&payloads, format("%sstruct { uint32_t line; } wrong_thread;\n", indent));
    }
    Buffer *b = &h->signatures;
    if (split) write_text(b, "typedef union {\n");
    else {
        write_text(b, format("typedef struct {\n    %s tag;\n    union {\n", outcomes == NONE ? "uint8_t" : "uint16_t"));
        write_text(b, format("        %s ok;\n", f->result == VOID ? "uint8_t" : type));
    }
    if (payloads.size) append(b, payloads.data, payloads.size);
    if (!split) write_text(b, "    } value;\n");
    write_text(b, format("} %s;\n", name));
    return split ? "uint16_t" : name;
}

static void split_parameters(Header *h, Instance *i, const char *result, bool inplace) {
    Buffer *b = &h->signatures;
    Record *r = record(i->result);
    const char *fn = i->function->name->text;
    const char *failure = "failure";
    if (r->tuple) {
        int suffix = 0;
        for (int j = 0; j < r->count; ++j) {
            if (r->fields[j].name && is(r->fields[j].name, failure)) {
                failure = format("failure%d", ++suffix);
                j = -1;
            }
        }
        for (int j = 0; j < r->count; ++j) {
            Field f = r->fields[j];
            if (f.name) check_name(f.name);
            const char *name = field_name(f, j);
            symbol(h, name, f.name ? f.name : r->name, true, false);
            const char *type = c_value(h, f.type, format("%s_value%d", fn, j));
            write_text(b, format("%s *restrict %s, ", type, name));
        }
    } else write_text(b, format("%s *%sout, ", result, inplace ? "" : "restrict "));
    write_text(b, format("%s_failure *restrict %s", fn, failure));
}

static void declare(Header *h, Instance *i, ForeignExport *code) {
    Function *f = i->function;
    check_name(f->name);
    const char *name = f->name->text;
    symbol(h, name, f->name, false, false);
    symbol(h, format("@%s", upper(name)), f->name, false, false);
    Buffer *b = &h->signatures;
    write_text(b, "\n");
    bool split = code->plan && code->plan->split;
    const char *result = split && record(i->result)->tuple ? NULL : c_value(h, i->result, format("%s_value", name));
    const char *type = outcome_type(h, f, result, split);
    if (!type) fatal("C export result has no declared type");
    write_text(b, format("%s %s(", type, name));
    if (split) split_parameters(h, i, result, code->inplace);
    if (!split && !f->count) write_text(b, "void");
    for (int j = 0; j < f->count; ++j) {
        if (split || j) write_text(b, ", ");
        const char *arg = c_value(h, i->args[j], format("%s_arg%d", name, j));
        write_text(b, layout_size(i->args[j], false) > 16 ? format("const %s *", arg) : arg);
    }
    write_text(b, ");\n");
}

Buffer library_header(Program *program, const char *output) {
    size_t peak = foreign_exports(program);
    const char *name = strrchr(output, '/');
    name = name ? name + 1 : output;
    if (!strncmp(name, "lib", 3) && name[3] != '.') name += 3;
    char *prefix = upper(slice(name, strcspn(name, ".")));
    if (!*prefix || !isalpha((unsigned char)*prefix)) prefix = format("QS_%s", prefix);
    for (char *p = prefix; *p; ++p) {
        if (!isalnum((unsigned char)*p)) *p = '_';
    }
    unsigned count;
    record_types(&count);
    Header h = {.declared = allocate((size_t)count * sizeof(*h.declared))};
    Buffer b = {0};
    symbol(&h, format("%s_H", prefix), NULL, false, true);
    write_text(&b, format("#ifndef %s_H\n#define %s_H\n\n#include <stdint.h>\n\n", prefix, prefix));
    define(&h, NULL, format("%s_PANIC_ABORT", prefix), "0");
    define(&h, NULL, format("%s_UNVERIFIED", prefix), "1");
    define(&h, NULL, format("%s_STACK_MAX", prefix), format("%zu", peak));
    define(&h, NULL, format("%s_STACK_ENTRY_MIN", prefix), format("%zu", peak));
    append(&b, h.signatures.data, h.signatures.size);
    h.signatures.size = 0;
    for (Record *r = program->root->records; r; r = r->next) {
        if (private_name(r->name)) continue;
        if (!r->count) {
            bool marker = false;
            for (Instance *i = program->instances; i && !marker; i = i->next) {
                if (!i->exported) continue;
                for (size_t j = 0; j < i->function->outcome_row.count; ++j)
                    if (i->function->outcome_row.items[j].payload == r->type) marker = true;
            }
            if (marker) continue; // A zero-payload alternative exports its tag only.
        }
        foreign_record(r);
        c_type(&h, r->type, NULL);
    }
    for (Instance *i = program->instances; i; i = i->next)
        if (i->exported) declare(&h, i, program->exports + i->ordinal);
    check_symbols(&h);
    if (h.types.size) append(&b, h.types.data, h.types.size);
    append(&b, h.signatures.data, h.signatures.size);
    write_text(&b, "\n#endif\n");
    return b;
}
