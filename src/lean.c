#include "lean_model.h"
#include "lean.h"
#include "cache.h"
#include "effects.h"

static const unsigned char semantics[] = {
#include "lean_image.h"
};

bool lean_matches(Function *f, const char *selector) {
    const char *dot = strrchr(selector, '.');
    if (!dot) return !strcmp(f->name->text, selector);
    if (strcmp(f->name->text, dot + 1)) return false;
    size_t prefix = (size_t)(dot - selector);
    const char *file = f->module->source.path;
    const char *base = strrchr(file, '/');
    base = base ? base + 1 : file;
    if (f->receiver && strlen(f->receiver->name->text) == prefix &&
        !memcmp(f->receiver->name->text, selector, prefix)) return true;
    return strlen(base) == prefix + 2 && !memcmp(base, selector, prefix) && !strcmp(base + prefix, ".q");
}

static char *symbol(Instance *i, unsigned id) {
    char name[65];
    const unsigned char *s = (const unsigned char *)i->function->name->text;
    unsigned n = 0;
    for (; s[n] && n < sizeof(name) - 1; ++n) {
        unsigned char c = s[n];
        name[n] = (char)((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                         (c >= '0' && c <= '9') ? c : '_');
    }
    name[n] = 0;
    return format("fn_%s_%u", name, id);
}

static void include_instance(LeanModel *m, Instance *i) {
    if (m->ids[i->ordinal]) return;
    unsigned n = m->count++;
    m->ids[i->ordinal] = n + 1;
    m->routines[n] = (LeanRoutine){.instance = i, .name = symbol(i, n), .index = n};
}

static void discover(LeanModel *m, Instruction *op) {
    for (; op; op = op->next) {
        if (op->op == INVOKE && op->callee) include_instance(m, op->callee);
    }
}

static void select_routines(LeanModel *m, const char *selector) {
    Program *p = m->program;
    unsigned count = (unsigned)p->instance_count;
    for (Instance *i = p->lemmas; i; i = i->next) {
        if (count == MAX_INSTANCES) error(i->function->name, "too many Lean definitions");
        i->ordinal = count++;
    }
    size_t capacity = count;
    for (Instance *i = first_proof(p); i; i = next_proof(p, i))
        for (Obligation *g = i->proofs; g; g = g->next) ++capacity;
    m->ids = allocate(count * sizeof(unsigned));
    m->routines = allocate(capacity * sizeof(*m->routines));
    for (int n = 0; n < p->instance_count; ++n) {
        Instance *i = p->ordered[n];
        Function *f = i->function;
        bool root = i == p->main || i->exported || (f->test && !f->module->dependency && !f->example);
        if (p->conformance && i == p->conformance->runner) continue;
        if (selector ? lean_matches(f, selector) : root) include_instance(m, i);
    }
    if (!selector && !m->count) {
        for (int n = 0; n < p->instance_count; ++n)
            if (p->ordered[n]->function->module == p->root) include_instance(m, p->ordered[n]);
    }
    for (Instance *i = p->lemmas; i; i = i->next) {
        if (!selector || lean_matches(i->function, selector)) include_instance(m, i);
    }
    if (!m->count) {
        if (selector) fatal("no concrete function instance for '%s'", selector);
        fatal("no function instances to export");
    }
    m->roots = m->count;
    for (unsigned j = 0; j < m->count; ++j) {
        Instance *i = m->routines[j].instance;
        discover(m, i->first);
        for (Obligation *g = i->proofs; g; g = g->next) discover(m, g->first);
    }
    size_t total = m->count;
    for (unsigned j = 0; j < m->count; ++j) {
        Instance *i = m->routines[j].instance;
        for (Obligation *g = i->proofs; g; g = g->next) {
            if (total >= capacity || total >= MAX_INSTANCES) error(g->site, "Lean predicate limit reached");
            unsigned n = (unsigned)total++;
            m->routines[n] = (LeanRoutine){i, g, format("predicate_%u", n), n};
        }
    }
}

static void header(LeanModel *m) {
    static const char start[] = "import Std\n\n";
    if (memcmp(semantics, start, sizeof(start) - 1)) fatal("invalid Lean semantics image");
    Buffer *b = &m->code;
    lean_write(b, "%snamespace Quicksand\n\ndef instanceKeys : Array (String × String) := #[\n", start);
    for (unsigned j = 0; j < m->count; ++j) {
        Instance *i = m->routines[j].instance;
        lean_write(b, "  (");
        lean_string(b, i->function->name->text);
        lean_write(b, ", \"%s\")%s\n", digest_hex(i->key), j + 1 < m->count ? "," : "");
    }
    lean_write(b, "]\n\ndef compilerImage : String := \"%s\"\n", compiler_identity(m->program, true));
    lean_write(b, "def target : String := \"%s\"\n\nend Quicksand\n\n", target_label(m->program));
    append(b, semantics + sizeof(start) - 1, sizeof(semantics) - sizeof(start) + 1);
    lean_write(b, "\nnamespace Quicksand\n\n");
}

static void generate(LeanModel *m) {
    header(m);
    for (unsigned j = 0; j < m->count; ++j) lean_definition(m, &m->routines[j]);
    unsigned total = m->count + m->predicates;
    for (unsigned j = m->count; j < total; ++j) lean_definition(m, &m->routines[j]);
    Buffer *b = &m->code;
    lean_write(b, "def model : Program := #[\n");
    for (unsigned j = 0; j < total; ++j)
        lean_write(b, "  %s_body%s\n", m->routines[j].name, j + 1 < total ? "," : "");
    lean_write(b, "]\n\n");
    for (unsigned j = 0; j < m->count; ++j) {
        lean_write(b, "def %s (args : Array Value) (io : IOModel) (fuel : Nat) : Execution :=\n"
                      "  run model %u args io fuel\n\n", m->routines[j].name, j);
    }
    append(b, m->statements.data, m->statements.size);
    lean_write(b, "end Quicksand\n");
}

static void assumptions(LeanModel *m) {
    puts("Lean model  typed scalar instances, bounded evaluation, explicit output behavior");
    puts("Trusted  Lean 4 kernel, Std and model translation");
    puts("Outside this model  stack and heap exhaustion, platform behavior and binary preservation");
    for (unsigned j = 0; j < m->count; ++j) {
        Instance *i = m->routines[j].instance;
        printf("%s  %s", m->routines[j].name, digest_hex(i->key));
        for (unsigned e = 0; e < EFFECT_COUNT; ++e)
            if (i->effects & (1u << e)) printf("  %s", effect_name(e));
        putchar('\n');
    }
    printf("%u statements, %u conditional range proofs\n", m->goals, m->certificates);
    puts("Open obligations  operand bounds, remaining goals and translation correctness");
}

int lean_export(Program *program, const char *mode, const char *selector) {
    LeanModel model = {.program = program};
    select_routines(&model, selector);
    generate(&model);
    if (!strcmp(mode, "--assumptions")) {
        assumptions(&model);
        return 0;
    }
    if (!strcmp(mode, "--conform")) return lean_conform(&model);
    if (!strcmp(mode, "--vacuity")) return lean_vacuity(&model);
    Digest key = cache_key(program, selector ? format("lean/named/%s", selector) : "lean/all");
    Buffer source = model.code;
    if (!strcmp(mode, "--check")) {
        if (!program->cache) fatal("lean --check needs the model cache");
        Buffer prior = cache_load(program, key);
        if (!prior.data) fatal("no cached Lean model, run qs lean --export");
        if (prior.size != source.size || memcmp(prior.data, source.data, source.size))
            fatal("Lean model or statements are out of date");
        printf("Lean model matches %u instance%s and %u statement%s\n", model.count, model.count == 1 ? "" : "s",
               model.goals, model.goals == 1 ? "" : "s");
        return 0;
    }
    if (fwrite(source.data, 1, source.size, stdout) != source.size || fflush(stdout))
        fatal("cannot write Lean export");
    if (program->cache) cache_store(program, key, source);
    return 0;
}
