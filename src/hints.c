#include "amd64.h"
#include "generic.h"
#include "context.h"
#include "native_placement.h"
#include "type_labels.h"
#include <stdlib.h>

static void signature(Instance *i) {
    Function *f = i->function;
    if (f->receiver) printf("%s.", f->receiver->name->text);
    printf("%s(", f->name->text);
    for (int j = 0; j < f->count; ++j) {
        printf("%s%s", j ? ", " : "", parameter_label(f, i, j, false));
    }
    printf(") -> %s", access_type(i->result, f->result_access));
    const char *providers = context_key(i);
    if (*providers) printf(" [%s]", providers);
    const char *placement = placement_text(f);
    if (placement) printf("   %s", placement);
}

static size_t retained(Instance *i) {
    return i->folded ? 0 : i->fragment->code.size + i->fragment->data.size;
}

static int largest(const void *x, const void *y) {
    Instance *a = *(Instance *const *)x, *b = *(Instance *const *)y;
    size_t left = retained(a), right = retained(b);
    if (left != right) return left > right ? -1 : 1;
    if (a->function->ordinal != b->function->ordinal) return a->function->ordinal < b->function->ordinal ? -1 : 1;
    if (a->address != b->address) return a->address < b->address ? -1 : 1;
    return 0;
}

static void inline_sizes(Program *p) {
    size_t *uses = NULL;
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->retained || i->folded || !i->lowered || !i->lowered->calls) continue;
        if (!uses) uses = allocate((size_t)p->instance_count * sizeof(*uses));
        for (InlineUse *use = i->lowered->calls; use; use = use->next) ++uses[use->callee->ordinal];
    }
    if (!uses) return;
    for (Instance *i = p->instances; i; i = i->next) {
        if (uses[i->ordinal] < 2) continue;
        Token *site = i->function->name;
        printf("%s:%u   ", site->source->path, site->line);
        signature(i);
        printf("   %zu inline copies. Try noinline and compare the executable size.\n", uses[i->ordinal]);
    }
}

static void size_hints(Program *p) {
    Footprint *size = &p->footprint;
    printf("Linux %s executable   %zu bytes\n", platform_name(p->arch), size->total);
    printf("ELF headers %zu   entry %zu   code %zu   data %zu   alignment %zu\n",
           size->headers, size->startup, size->instructions, size->data, size->padding);
    printf("Runtime code %zu   runtime constants %zu   merged bytes %zu\n",
           size->helpers, size->constants, size->merged);
    for (CodeSection *s = p->sections ? p->sections->first : NULL; s; s = s->next)
        printf("Section %s   offset 0x%zx   %zu bytes   alignment %zu\n", s->name, s->offset, s->size, s->alignment);
    if (size->direct) {
        printf("Direct entry   %zu bytes   main()\n", size->instructions);
        return;
    }
    if (p->risc) {
        puts("Retained bytes   code    data   instance");
        for (Instance *i = p->instances; i; i = i->next) {
            if (!i->retained) continue;
            RiscSize part = p->risc[i->ordinal];
            printf("%14zu %6zu %7zu   ", part.code + part.data, part.code, part.data);
            signature(i);
            if (!i->reachable) printf("   unused");
            putchar('\n');
        }
        inline_sizes(p);
        return;
    }
    Instance **order = allocate((size_t)p->instance_count * sizeof(*order));
    size_t n = 0;
    for (Instance *i = p->instances; i; i = i->next)
        if (i->retained) order[n++] = i;
    qsort(order, n, sizeof(*order), largest);
    puts("Retained bytes   code    data   instance");
    for (size_t j = 0; j < n; ++j) {
        Instance *i = order[j];
        printf("%14zu %6zu %7zu   ", retained(i), i->fragment->code.size, i->fragment->data.size);
        signature(i);
        if (!i->reachable) printf("   unused");
        if (i->folded) {
            printf("   shared with ");
            signature(i->folded);
        }
        putchar('\n');
    }
    for (Module *m = p->modules; m; m = m->next) {
        for (Function *f = m->functions; f; f = f->next) {
            unsigned count = 0, copies = 0;
            size_t bytes = 0;
            for (Instance *i = f->specializations; i; i = i->sibling) {
                if (!i->retained) continue;
                ++count;
                copies += !i->folded;
                bytes += retained(i);
            }
            if (count > 1) printf("%s   %u instances   %u retained   %zu bytes\n", f->name->text, count, copies, bytes);
        }
    }
    inline_sizes(p);
}

static void generator_hints(Node *node, Node *unswitched, unsigned depth) {
    if (depth > 4 * MAX_DEPTH) return;
    for (Node *n = node; n; n = n->next) {
        bool loop = n->kind == EACH && n != unswitched && !n->invariants && !n->unroll &&
                    !n->peel && !n->alignment && !n->interleave;
        bool comprehension = n->kind == COMPREHENSION || n->kind == GENERATOR;
        if ((loop || comprehension) && n->b->kind == COMPREHENSION && n->b->mode == BUILD_LIST) {
            Token *site = n->b->token;
            printf("%s:%u   List comprehension is consumed once here. Consider a generator to avoid the temporary list; check evaluation order.\n",
                   site->source->path, site->line);
        }
        Node *children[] = {n->a, n->b, n->c, n->d, n->bound, n->invariants};
        for (unsigned i = 0; i < sizeof(children) / sizeof(*children); ++i)
            if (children[i]) generator_hints(children[i], n->kind == UNSWITCH ? n->b : NULL, depth + 1);
    }
}

static void source_memory_hints(Program *p) {
    for (Module *m = p->modules; m; m = m->next) {
        if (m->dependency) continue;
        for (Function *f = m->functions; f; f = f->next)
            if (f->body && f->specializations) generator_hints(f->body, NULL, 0);
    }
}

static void memory_hints(Program *p) {
    const char *why = p->allocator_mode ? (p->threaded ? "explicit threaded=true" : "explicit threaded=false") :
                      p->spawns ? "reachable thread.spawn" :
                      p->library ? (p->threaded ? "multithreaded C exports" : "single_thread C exports") :
                      "no reachable thread.spawn";
    printf("lwmalloc %s   %s\n", p->threaded ? "multithreaded" : "single-threaded", why);
    if (p->placement) puts("NUMA placement   explicit allocator policy");
    else if (p->numa) puts("NUMA placement   local node for new mappings");
    else if (p->numa_target) puts("NUMA placement   omitted for a program without reachable allocations");
    stack_report(p);
    layout_hints(p);
    for (Module *m = p->modules; m; m = m->next) {
        for (Record *r = m->records; r; r = r->next) {
            if (generic_record(r)) continue;
            printf("%s   %zu bytes   alignment %zu", r->name->text, r->bytes, r->alignment);
            if (!r->tag_type && r->count) {
                size_t used = 0;
                for (int j = 0; j < r->count; ++j) used += field_bytes(r->fields[j], false);
                printf("   padding %zu", r->bytes - used);
            }
            putchar('\n');
        }
    }
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->reachable) continue;
        for (Instruction *op = i->first; op; op = op->next) {
            if (op->op == INVOKE || op->op == FAIL || !(op->reasons & (1u << E_MEMORY))) continue;
            printf("%s:%u   ", op->token->source->path, op->token->line);
            signature(i);
            printf("   possible allocation");
            if (op->op == NEW_LIST || op->op == APPEND) {
                Type type = element(instruction_type(op->imm));
                printf("   list(%s), %zu bytes per element", type_string(type), (size_t)element_bytes(type));
            }
            putchar('\n');
        }
    }
    puts("Peak and live heap usage depend on the input and have not been measured.");
}

void print_required_features(unsigned mask) {
    printf("Required extensions above x86-64-v1");
    if (!mask) printf("   none");
    if (mask & ISA_POPCNT) printf("   POPCNT");
    if (mask & ISA_LZCNT) printf("   LZCNT");
    if (mask & ISA_TZCNT) printf("   BMI1");
    if (mask & ISA_BMI2) printf("   BMI2");
    if (mask & ISA_AVX2) printf("   AVX2");
    else if (mask & (ISA_FMA | ISA_AVX)) printf("   AVX");
    if (mask & ISA_FMA) printf("   FMA");
    if (mask & ISA_AVX512F) printf("   AVX-512F");
    if (mask & ISA_AVX512BW) printf("   AVX-512BW");
    if (mask & ISA_AVX512VL) printf("   AVX-512VL");
    putchar('\n');
}

void hints(Program *p, const char *topic) {
    bool all = !topic;
    bool cpu = all || !strcmp(topic, "cpu");
    bool size = all || !strcmp(topic, "size");
    if (cpu || size) {
        if (p->main) executable(p);
        else if (size && !all) fatal("size hints require an executable entry point");
    }
    if (cpu) {
        cpu_hints(p);
        if (p->main && p->arch == ARCH_AMD64) print_required_features(p->footprint.features);
    }
    if (size && p->main) size_hints(p);
    if (all || !strcmp(topic, "mem")) {
        memory_hints(p);
        source_memory_hints(p);
    }
}
