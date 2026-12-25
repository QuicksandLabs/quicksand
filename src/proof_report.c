#include "proof.h"
#include "quartz.h"
#include "numeric.h"
#include "amd64.h"
#include "cache.h"
#include "context.h"
#include "effects.h"
#include "failure_names.h"
#include "native_target.h"

const char *proof_state(ProofState state) {
    switch (state) {
    case TRUE_CONSTANT: return "discharged by constant evaluation";
    case RANGE_CHECKED: return "discharged by range analysis";
    case FALSE_GOAL: return "false";
    case UNDEFINED_GOAL: return "open, predicate may fail";
    case EXHAUSTED_GOAL: return "open, proof budget exhausted";
    case UNREACHED_GOAL: return "unreachable";
    case QUARTZ_CHECKED: return "discharged by Quartz";
    case QUARTZ_HOLE: return "open, proof hole";
    case QUARTZ_UNSUPPORTED: return "open, unsupported tactic input";
    case OPEN_GOAL: return "open";
    }
    fatal("invalid proof state");
}

const char *proof_kind(Reason reason) {
    switch (reason) {
    case P_PRE: return "requires";
    case P_POST: return "ensures";
    case P_INVARIANT: return "invariant";
    case P_ASSERT: return "assert";
    default: fatal("invalid proof-only clause");
    }
}

static void print_signature(Instance *i) {
    Function *f = i->function;
    if (f->lemma) printf("lemma ");
    if (f->receiver) printf("%s.", f->receiver->name->text);
    printf("%s(", f->name->text);
    for (int j = 0; j < f->count; ++j) {
        unsigned access = i->text_access ? i->text_access[j] : TEXT_READ;
        printf("%s%s", j ? ", " : "", access_type(i->args[j], access));
    }
    putchar(')');
    if (i->profile) printf(" [%s]", profile_text(i->profile));
    const char *context = context_key(i);
    if (*context) printf(" [%s]", context);
    putchar('\n');
}

static void counterexample(Instance *i, const uint64_t *args) {
    printf("    Counterexample");
    for (int j = 0; j < i->arguments; ++j) {
        printf(" %s=", i->function->params[j].name->text);
        if (unqualified(i->args[j]) == BOOL) printf("%s", args[j] ? "true" : "false");
        else if (unsigned_type(i->args[j])) printf("%ju", (uintmax_t)args[j]);
        else printf("%jd", (intmax_t)signed_bits(args[j]));
    }
    putchar('\n');
}

static void location(Token *site) {
    printf("  %s:%u:%u  ", site->source->path, site->line, site->column);
}

static const char *goal_text(Program *p, Obligation *goal) {
    for (Module *m = p->modules; m; m = m->next) {
        if (&m->source != goal->clause->token->source) continue;
        const char *text = clause_text(m, goal->clause);
        return text ? text : "(expression exceeds display limit)";
    }
    return "(source unavailable)";
}

static void print_effects(Instance *i) {
    printf("  Effects");
    if (!i->effects) printf("  pure");
    for (unsigned j = 0; j < EFFECT_COUNT; ++j)
        if (i->effects & (1u << j)) printf("  %s", effect_name(j));
    putchar('\n');
}

static void assumptions(Program *p, bool blocked) {
    printf("Compiler SHA-256  %s\n", compiler_identity(p, false));
    puts("Compiler proof  unverified, C refinement and host translation remain open");
    puts("Program proof  unverified, source semantics through execution remain open");
    puts("Independent replay  unavailable, no pinned proof kernel or release evidence");
    puts("Analysis  compiler type checks, constant evaluation and bounded range analysis");
    const char *abi = p->arch == ARCH_AMD64 ? "System V ABI" : p->arch == ARCH_AARCH64 ? "AAPCS64" : "LP64D ABI";
    printf("Platform  Linux %s ELF loader, %s, OS system calls and memory protection\n", platform_name(p->arch), abi);
    printf("Target  %s  CPU model %s  panic=result  proof budget %u  Quartz budget %u\n",
           target_label(p), machine_name(p->model), p->proof_budget, p->written_budget);
    if (p->numa_target) puts("Memory target  NUMA");
    if (!p->root || blocked || (!p->main && !p->library)) return;
    Buffer image;
    if (p->library) {
        bool shared = p->artifact.kind == SHARED_LIBRARY;
        library_header(p, shared ? "lib.so" : "lib.a");
        image = library_file(p, shared);
        puts("Native entry  C exports, caller supplies the declared stack and ABI");
    } else {
        image = executable(p);
        printf("Native entry  file offset 0x%zx\n", p->artifact.entry);
    }
    printf("Candidate SHA-256  %s\n", digest_hex(digest(image.data, image.size)));
    if (p->arch == ARCH_AMD64) print_required_features(p->footprint.features);
    puts("File checks  layout and permissions checked, instruction semantics remain open");
}

int show_proofs(Program *p, const char *mode, const char *selector) {
    if (!strcmp(mode, "--find")) return find_lemmas(p, selector);
    bool details = !strcmp(mode, "--show"), roots = !strcmp(mode, "--assumptions");
    bool blocked = false, matched = false;
    size_t closed = 0, open = 0, runtime = 0, inactive = 0;
    for (Instance *i = first_proof(p); i; i = next_proof(p, i)) {
        bool selected = !selector || !strcmp(selector, i->function->name->text);
        matched |= selected;
        bool printed = false;
        if (selected && (details || (roots && (selector || i == p->main || i->exported || i->external_variant)))) {
            print_signature(i);
            print_effects(i);
            printed = true;
        }
        for (Obligation *g = i->proofs; g; g = g->next) {
            bool pending = proof_open(g->state);
            blocked |= pending;
            if (!selected) continue;
            if (pending) ++open;
            else if (g->state == UNREACHED_GOAL) ++inactive;
            else ++closed;
            if (roots && !pending) continue;
            if (!printed) print_signature(i);
            printed = true;
            location(g->site);
            printf("prove %s  %s", proof_kind(g->reason), proof_state(g->state));
            if (g->quartz && g->quartz->cases)
                printf("  by %s, exhausted all %u input%s", g->quartz->method->text, g->quartz->cases,
                       g->quartz->cases == 1 ? "" : "s");
            else if (g->quartz)
                printf("  by %s, %u certificate%s, %u kernel step%s", g->quartz->method->text,
                       g->quartz->witnesses, g->quartz->witnesses == 1 ? "" : "s",
                       g->quartz->steps, g->quartz->steps == 1 ? "" : "s");
            putchar('\n');
            if (details || pending) {
                if (g->quartz && g->quartz->counterexample) counterexample(i, g->quartz->counterexample);
                Token *where = g->clause->token;
                printf("    %s:%u:%u  %s\n", where->source->path, where->line, where->column, goal_text(p, g));
            }
        }
        if (!selected) continue;
        for (Instruction *op = i->first; op; op = op->next) {
            Failures failures = operation_failures(op);
            for (size_t j = 0; j < failures.types.count; ++j) {
                OutcomeAlternative failure = failures.types.items[j];
                if (op->inactive) ++inactive;
                else ++runtime;
                if (roots) continue;
                if (!printed) print_signature(i);
                printed = true;
                location(op->token);
                printf("%s  %s\n", type_string(failure.payload), op->inactive ? "unreachable" :
                       failure_escapes(i, op, failure) ? "runtime" : "runtime, handled");
            }
            for (unsigned mask = failures.reasons | op->discharged; mask; mask &= mask - 1) {
                unsigned bit = mask & (0u - mask);
                Reason reason = (Reason)__builtin_ctz(mask);
                const char *state;
                if (op->inactive) {
                    state = "unreachable";
                    ++inactive;
                } else if (op->discharged & bit) {
                    state = "discharged by range analysis";
                    ++closed;
                } else {
                    state = op->handled & bit ? "runtime, handled" : "runtime";
                    ++runtime;
                }
                if (roots) continue;
                if (!printed) print_signature(i);
                printed = true;
                location(op->token);
                printf("%s  %s\n", reason == R_ABSENT ? "none" : reason_name(reason), state);
            }
        }
    }
    if (selector && !matched) fatal("no checked instance named '%s'", selector);
    if (roots) assumptions(p, blocked);
    if (p->root) printf("Discharged %zu   Runtime %zu   Open %zu   Unreachable %zu\n", closed, runtime, open, inactive);
    if (blocked) puts("Build blocked by unresolved proof-only obligations");
    return blocked;
}
