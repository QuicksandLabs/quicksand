#include "coverage_data.h"
#include "context.h"
#include "notebook.h"
#include "proof.h"
#include "coverage_requirements.h"
#include "coverage_samples.h"
#include "trial_internal.h"
#include <inttypes.h>
#include <stdlib.h>

typedef struct {
    const char *file, *kind, *outcome;
    unsigned line, column;
    uint64_t hits;
    bool available;
} SourceCount;

typedef struct {
    unsigned lines, hit_lines, branches, hit_branches;
} Totals;

static const char *build_identity(Program *p, Digest source) {
    Hash hash = hash_start();
    hash_bytes(&hash, &source, sizeof(source));
    hash_string(&hash, compiler_identity(p, true));
    hash_string(&hash, p->coverage->suite);
    return digest_hex(hash_end(&hash));
}

static void identify(Coverage *all, QFacts *facts, Instance *i) {
    CoverPlan *plan = cover_plan(all, i);
    Function *f = i->function;
    plan->owner = q_find_function(facts, f);
    if (!plan->owner) fatal("unknown coverage declaration");
    plan->context = context_key(i);
    plan->identity = cover_identity(i, plan->owner->symbol, plan->context);
    plan->types = q_list(q_parameter_types(f, i));
    if (!f->implicit) {
        NotebookCell *cell = notebook_cell(f->name->source, f->name->start);
        if (cell) plan->cell = q_text(cell->name);
    }
    Hash hash = hash_start();
    hash_string(&hash, all->build);
    hash_string(&hash, plan->identity);
    plan->key = digest_hex(hash_end(&hash));
    if (f->test && !i->reachable) plan->skipped = true;
}

static QValue references(Coverage *all, Observation *item) {
    QList *witnesses = q_array(item->count);
    unsigned n = 0;
    for (Witness *it = item->witnesses; it; it = it->next) {
        CoverPlan *plan = cover_plan(all, it->test);
        const char *symbol = plan->owner->symbol;
        if (*plan->context) symbol = format("%s [%s]", symbol, plan->context);
        if (it->input) symbol = format("%s %s", symbol, it->input);
        witnesses->items[n++] = q_text(symbol);
    }
    return q_list(witnesses);
}

static const char *status(bool available, uint64_t hits) {
    return !available ? "unavailable" : hits ? "exercised" : "unexplored";
}

static void populate(QTable *rows, Coverage *all, QFacts *facts, Observation *item) {
    CoverPlan *plan = cover_plan(all, item->owner);
    QFunction *owner = plan->owner;
    QLocation where = q_same(item->kind, "instance") ? owner->where :
        q_same(item->kind, "call") ? q_call_location(facts, item->site) : q_location(facts, item->site);
    QValue witnesses = references(all, item);
    QValue witness = item->count ? witnesses.data.list->items[0] : q_null();
    const char *label = status(!plan->skipped, item->hits);
    QValue hits = plan->skipped ? q_null() : q_int((int64_t)item->hits);
    QValue exclusion = item->group && item->group->excluded ? q_text("unreachable") : q_null();
    Q_ROW(rows, q_text(owner->name), q_text(item->kind), q_text(all->suite), q_text(all->build),
          q_text(plan->key), q_text(plan->context), hits, q_text(label), exclusion, q_text("unmeasured"),
          q_bool(item->required), witness, plan->cell, q_text(item->outcome), witnesses, q_text(owner->symbol),
          plan->types, q_text(plan->identity), Q_AT(where));
}

static void proof(QTable *rows, Coverage *all, CoverPlan *plan, QLocation where,
                  const char *outcome, const char *result) {
    Q_ROW(rows, q_text(plan->owner->name), q_text("proof"), q_text(all->suite), q_text(all->build),
          q_text(plan->key), q_text(plan->context), q_null(), q_text("unavailable"), q_text(result),
          q_text("unmeasured"), q_bool(false), q_null(), plan->cell, q_text(outcome), q_list(q_array(0)),
          q_text(plan->owner->symbol), plan->types, q_text(plan->identity), Q_AT(where));
}

static void proofs(QTable *rows, Coverage *all, QFacts *facts, Instance *i) {
    CoverPlan *plan = cover_plan(all, i);
    for (Obligation *g = i->proofs; g; g = g->next) {
        QLocation where = q_expression_span(facts, g->clause->a);
        proof(rows, all, plan, where, proof_kind(g->reason), proof_state(g->state));
    }
    for (Instruction *op = i->first; op; op = op->next) {
        if (op->inactive || !op->discharged) continue;
        QLocation where = q_location(facts, op->token);
        for (unsigned mask = op->discharged; mask; mask &= mask - 1) {
            Reason reason = (Reason)__builtin_ctz(mask);
            const char *name = reason == R_ABSENT ? "none" : reason_name(reason);
            proof(rows, all, plan, where, name, proof_state(RANGE_CHECKED));
        }
    }
}

static int order(const void *lhs, const void *rhs) {
    const SourceCount *a = lhs, *b = rhs;
    int diff = strcmp(a->file, b->file);
    if (diff) return diff;
    if (a->line != b->line) return a->line < b->line ? -1 : 1;
    if (a->column != b->column) return a->column < b->column ? -1 : 1;
    diff = strcmp(a->kind, b->kind);
    if (diff) return diff;
    return strcmp(a->outcome, b->outcome);
}

static QTable *summarize(QTable *rows, Totals *totals) {
    unsigned file = q_column(rows, "file"), line = q_column(rows, "line"), column = q_column(rows, "column");
    unsigned kind = q_column(rows, "kind"), outcome = q_column(rows, "outcome");
    unsigned hits = q_column(rows, "hits");
    SourceCount *items = allocate(rows->count * sizeof(SourceCount));
    unsigned n = 0;
    for (unsigned j = 0; j < rows->count; ++j) {
        const char *name = q_get(rows, j, kind).data.text;
        bool source = q_same(name, "line");
        if (!source && !q_same(name, "branch")) continue;
        QValue count = q_get(rows, j, hits);
        items[n++] = (SourceCount){
            .file = q_get(rows, j, file).data.text,
            .kind = name, .outcome = q_get(rows, j, outcome).data.text,
            .line = (unsigned)q_get(rows, j, line).data.integer,
            .column = source ? 1 : (unsigned)q_get(rows, j, column).data.integer,
            .hits = count.type ? (uint64_t)count.data.integer : 0, .available = count.type != QT_NULL
        };
    }
    qsort(items, n, sizeof(SourceCount), order);
    static QColumn columns[] = {
        {"file", QT_TEXT, QT_NULL}, {"line", QT_INT, QT_NULL}, {"column", QT_INT, QT_NULL},
        {"kind", QT_TEXT, QT_NULL}, {"outcome", QT_TEXT, QT_NULL}, {"hits", QT_INT, QT_NULL},
        {"observation", QT_TEXT, QT_NULL}
    };
    QTable *result = q_table("source", sizeof(columns) / sizeof(*columns));
    memcpy(result->columns, columns, sizeof(columns));
    for (unsigned at = 0; at < n;) {
        SourceCount item = items[at++];
        while (at < n && order(&item, items + at) == 0) {
            if (items[at].hits > INT64_MAX - item.hits) fatal("coverage count overflow");
            item.hits += items[at].hits;
            item.available |= items[at++].available;
        }
        if (item.available) {
            if (q_same(item.kind, "line")) {
                ++totals->lines;
                totals->hit_lines += item.hits != 0;
            } else {
                ++totals->branches;
                totals->hit_branches += item.hits != 0;
            }
        }
        Q_ROW(result, q_text(item.file), q_int(item.line), q_int(item.column), q_text(item.kind),
              q_text(item.outcome), item.available ? q_int((int64_t)item.hits) : q_null(),
              q_text(status(item.available, item.hits)));
    }
    return result;
}

static void text_rows(const QTable *rows, bool details) {
    unsigned file = q_column(rows, "file"), line = q_column(rows, "line"), column = q_column(rows, "column");
    unsigned kind = q_column(rows, "kind"), outcome = q_column(rows, "outcome");
    unsigned hits = q_column(rows, "hits"), evidence = q_column(rows, "observation");
    unsigned name = details ? q_column(rows, "name") : 0, context = details ? q_column(rows, "context") : 0;
    unsigned types = details ? q_column(rows, "types") : 0, witness = details ? q_column(rows, "witness") : 0;
    unsigned checked = details ? q_column(rows, "proof") : 0;
    for (unsigned j = 0; j < rows->count; ++j) {
        printf("%s:%" PRId64 ":%" PRId64 " ", q_get(rows, j, file).data.text,
               q_get(rows, j, line).data.integer, q_get(rows, j, column).data.integer);
        if (details) {
            printf("%s(", q_get(rows, j, name).data.text);
            QList *args = q_get(rows, j, types).data.list;
            for (unsigned k = 0; k < args->count; ++k) printf("%s%s", k ? ", " : "", args->items[k].data.text);
            const char *label = q_get(rows, j, context).data.text;
            printf(")%s%s ", *label ? " " : "", label);
        }
        printf("%s", q_get(rows, j, kind).data.text);
        const char *result = q_get(rows, j, outcome).data.text;
        if (*result) printf(" %s", result);
        QValue count = q_get(rows, j, hits);
        if (count.type) printf(" %" PRId64, count.data.integer);
        if (details && q_get(rows, j, checked).type) printf(" %s", q_get(rows, j, checked).data.text);
        else printf(" %s", q_get(rows, j, evidence).data.text);
        if (details && q_get(rows, j, witness).type) printf(" %s", q_get(rows, j, witness).data.text);
        putchar('\n');
    }
}

void cover_report(Program *p, bool json) {
    Coverage *all = p->coverage;
    QFacts facts = {.index = q_empty_index()};
    q_collect_files(&facts, p);
    Digest inputs = cover_sources(p, facts.index);
    all->build = build_identity(p, inputs);
    for (Instance *i = p->instances; i; i = i->next) identify(all, &facts, i);
    QueryIndex *evidence = q_empty_index();
    QTable *rows = &evidence->tables[QT_COVERAGE];
    QTable *measurements = &evidence->tables[QT_MEASUREMENTS];
    for (unsigned j = 1; j < all->count; ++j) populate(rows, all, &facts, all->cases + j);
    for (Instance *i = p->instances; i; i = i->next) proofs(rows, all, &facts, i);
    if (all->samples) sample_rows(measurements, all, &facts);
    Totals totals = {0};
    QTable *source = summarize(rows, &totals);
    unsigned tests = trial_count(p);
    if (json) {
        Buffer out = {0};
        q_write(&out, format("{\"suite\":\"%s\",\"build\":\"%s\",\"tests\":%u,\"skipped\":%u,"
                             "\"lines\":{\"exercised\":%u,\"total\":%u},"
                             "\"branches\":{\"exercised\":%u,\"total\":%u},\"source\":",
                             all->suite, all->build, tests, all->launched - tests,
                             totals.hit_lines, totals.lines, totals.hit_branches, totals.branches));
        q_json_table(&out, source);
        if (p->trials) q_write(&out, format(",\"cases\":%u", all->admitted));
        if (p->trials && p->trials->search) trial_search_json(p, &out);
        q_write(&out, ",\"coverage\":");
        q_json_table(&out, rows);
        if (measurements->count) {
            q_write(&out, ",\"measurements\":");
            q_json_table(&out, measurements);
        }
        q_write(&out, "}\n");
        if (fwrite(out.data, 1, out.size, stdout) != out.size) fatal("cannot write coverage report");
    } else {
        printf("Coverage %s   %u tests   %u skipped\n", all->suite, tests, all->launched - tests);
        if (p->trials) printf("%u admitted cases\n", all->admitted);
        printf("%u of %u lines exercised   %u of %u branch outcomes exercised\n",
               totals.hit_lines, totals.lines, totals.hit_branches, totals.branches);
        puts("Source");
        text_rows(source, false);
        puts("Instances and outcomes");
        text_rows(rows, true);
        if (measurements->count) sample_text(measurements);
    }
    if (fflush(stdout)) fatal("cannot write coverage report");
    cover_publish(p, evidence, inputs);
}
