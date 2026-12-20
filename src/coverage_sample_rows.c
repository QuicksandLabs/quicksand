#include "coverage_samples.h"
#include "type_labels.h"
#include <inttypes.h>
#include <stdlib.h>

typedef struct {
    QValue samples, frequencies;
} Distribution;

typedef struct {
    const char *minimum, *maximum, *direction, *best, *threshold;
    Instance *witness;
    QValue reached;
} Range;

static const char *dimension(Type t) {
    if (t == BOOL) return "frequency";
    if (sequence(t) || table_type(t)) return "length";
    Record *r = record(t);
    if (r) return r->tuple ? "joint" : "tag";
    return "range";
}

static const char *numeric_label(Type t, uint64_t value) {
    if (floating(t)) {
        uint64_t magnitude = value & INT64_MAX;
        if (magnitude > UINT64_C(0x7ff0000000000000)) return "NaN";
        if (magnitude == UINT64_C(0x7ff0000000000000)) return value >> 63 ? "-Infinity" : "+Infinity";
        if (!magnitude) return "0";
        return format(unqualified(t) == F32 ? "%.9g" : "%.17g", real_bits(value));
    }
    if (integer(t) && !unsigned_type(t)) return format("%" PRId64, signed_bits(value));
    return format("%" PRIu64, value);
}

static unsigned alternative(Record *r, uint64_t value) {
    if (!r) {
        if (value > 1) fatal("invalid boolean observation");
        return (unsigned)value;
    }
    for (int j = 0; j < r->count; ++j)
        if (normalize(r->tag_type, r->fields[j].tag) == normalize(r->tag_type, value)) return (unsigned)j;
    fatal("invalid tag observation");
}

static const char *tag_name(Record *r, unsigned index) {
    return r ? r->fields[index].name->text : index ? "true" : "false";
}

static const char *sample_label(Type t, const uint64_t **cursor) {
    t = unqualified(t);
    Record *r = record(t);
    if (r && r->tuple) {
        Buffer text = {0};
        q_write(&text, "(");
        for (int j = 0; j < r->count; ++j) {
            if (j) q_write(&text, ", ");
            q_write(&text, sample_label(r->fields[j].type, cursor));
        }
        q_write(&text, ")");
        return q_finish(&text);
    }
    uint64_t bits = *(*cursor)++;
    if (t == BOOL || (r && r->tag_type)) return tag_name(r, alternative(r, bits));
    return numeric_label(t, bits);
}

static int compare_bin(const void *left, const void *right) {
    const SampleBin *a = *(SampleBin *const *)left, *b = *(SampleBin *const *)right;
    if (a->rank != b->rank) return a->rank < b->rank ? -1 : 1;
    return strcmp(a->label, b->label);
}

static SampleBin **sorted(SampleBin *head, unsigned count, Type type, unsigned offset, SampleOrder order) {
    if (!count) return NULL;
    SampleBin **bins = allocate(count * sizeof(SampleBin *));
    unsigned n = 0;
    for (SampleBin *bin = head; bin; bin = bin->next) {
        const uint64_t *at = bin->values + offset;
        if (order != UNORDERED_SAMPLE) bin->rank = sample_key(order, *at);
        bin->label = sample_label(type, &at);
        bins[n++] = bin;
    }
    qsort(bins, count, sizeof(SampleBin *), compare_bin);
    return bins;
}

static Distribution distribution(Projection *p, SampleGroup *group, unsigned offset, bool available) {
    Record *r = record(p->source);
    unsigned total = p->source == BOOL ? 2 : r && r->tag_type ? (unsigned)r->count : 0;
    unsigned n = available ? total ? total : group->count : 0;
    QList *labels = q_array(n), *counts = q_array(n);
    if (n && total) {
        for (unsigned j = 0; j < total; ++j) {
            labels->items[j] = q_text(tag_name(r, j));
            counts->items[j] = q_int(0);
        }
        for (SampleBin *bin = group->bins; bin; bin = bin->next) {
            unsigned index = alternative(r, bin->values[offset]);
            counts->items[index].data.integer += (int64_t)bin->count;
        }
    } else if (n) {
        SampleBin **bins = sorted(group->bins, n, p->source, offset, p->order);
        for (unsigned j = 0; j < n; ++j) {
            labels->items[j] = q_text(bins[j]->label);
            counts->items[j] = q_int((int64_t)bins[j]->count);
        }
    }
    return (Distribution){q_list(labels), q_list(counts)};
}

static Range extremes(Projection *p, SampleGroup *group, bool complete) {
    SampleStats stats = group->stats;
    Range range = {.witness = group->first};
    uint64_t low = sample_bits(p->order, ~stats.inverted), high = sample_bits(p->order, stats.maximum);
    if (stats.finite) {
        range.minimum = numeric_label(p->source, low);
        range.maximum = numeric_label(p->source, high);
    }
    if (p->mode == SAMPLE_TRACK) return range;
    bool min = p->mode == SAMPLE_MIN;
    range.direction = min ? "min" : "max";
    uint64_t best;
    if (stats.negative && (min || !(stats.finite || stats.positive))) {
        range.witness = group->negative;
        best = UINT64_C(0xfff0000000000000);
    } else if (stats.positive && (!min || !stats.finite)) {
        range.witness = group->positive;
        best = UINT64_C(0x7ff0000000000000);
    } else {
        range.witness = min ? group->minimum : group->maximum;
        best = min ? low : high;
    }
    if (range.witness) range.best = numeric_label(p->source, best);
    if (p->bounded) {
        uint64_t limit = p->limit;
        if (p->order == REAL_SAMPLE && !(limit << 1)) limit = 0;
        range.threshold = numeric_label(p->source, limit);
        uint64_t actual = sample_key(p->order, best);
        uint64_t threshold = sample_key(p->order, limit);
        bool reached = range.witness && (min ? actual <= threshold : actual >= threshold);
        if (complete || reached) range.reached = q_bool(reached);
    }
    return range;
}

static const char *test_symbol(Coverage *all, Instance *test) {
    if (!test) return NULL;
    CoverPlan *plan = cover_plan(all, test);
    const char *symbol = plan->owner->symbol;
    return *plan->context ? format("%s [%s]", symbol, plan->context) : symbol;
}

static QValue count_if(bool valid, uint64_t value) {
    return valid ? q_int((int64_t)value) : q_null();
}

static void write_row(QTable *rows, CoverPlan *plan, QLocation where, SampleSite *site, SampleBin *key) {
    Coverage *all = plan->all;
    Projection *p = site->projection;
    SampleGroup *group = key ? key->group : &site->summary;
    SampleStats stats = group->stats;
    bool available = all && !plan->skipped;
    uint64_t visits = available ? all->cases[p->counter].hits : 0;
    uint64_t hits = key ? stats.hits : visits;
    uint64_t lost = hits - group->represented;
    bool classified = available && !key && p->keys;
    uint64_t missing = p->keys ? visits - site->classified : 0;
    bool complete = available && stats.hits == hits;
    bool real = complete && p->order == REAL_SAMPLE;
    const char *status = !available ? "unavailable" : !hits ? "unexplored" :
                         lost || missing ? "partial" : "exercised";
    Distribution dist = distribution(p, group, key ? p->keys : 0, available);
    Range range = extremes(p, group, complete && !(key && missing));
    Q_ROW(rows, q_text(plan->owner->name), q_text(p->mode == SAMPLE_TRACK ? "track" : "target"),
          q_text(all ? all->suite : NULL), q_text(all ? all->build : NULL), q_text(plan->key), q_text(plan->context),
          q_text(fixed_label(p->source, p->shape)), q_text(dimension(p->source)),
          q_text(p->keys ? type_string(p->grouping) : NULL), q_text(key ? key->label : NULL),
          q_text(range.direction), q_text(range.threshold), range.reached, q_text(range.best),
          q_text(range.minimum), q_text(range.maximum), count_if(available, hits),
          count_if(complete && p->order != UNORDERED_SAMPLE, stats.finite),
          count_if(real, stats.nan), count_if(real, stats.positive), count_if(real, stats.negative),
          count_if(available, lost), count_if(classified, missing), dist.samples, dist.frequencies,
          q_text(status), q_text(test_symbol(all, range.witness)), q_text(plan->owner->symbol), q_text(plan->identity),
          Q_AT(where));
}

void sample_rows(QTable *rows, Coverage *all, QFacts *facts) {
    for (unsigned j = 0; j < all->sample_count; ++j) {
        SampleSite *site = all->samples->sites + j;
        Projection *p = site->projection;
        CoverPlan *plan = cover_plan(all, all->cases[p->counter].owner);
        QLocation where = q_location(facts, p->site);
        write_row(rows, plan, where, site, NULL);
        SampleBin **groups = sorted(site->groups, site->count, p->grouping, 0, UNORDERED_SAMPLE);
        for (unsigned k = 0; k < site->count; ++k) write_row(rows, plan, where, site, groups[k]);
    }
}

void sample_placeholders(QTable *rows, Instance *i, QFunction *fn, QFacts *facts, QValue key, QValue context) {
    CoverPlan plan = {.owner = fn, .key = key.data.text, .context = context.data.text,
                      .identity = cover_identity(i, fn->symbol, context.data.text)};
    for (Projection *p = i->projections; p; p = p->next) {
        SampleSite site = {.projection = p};
        write_row(rows, &plan, q_location(facts, p->site), &site, NULL);
    }
}

static QValue field(const QTable *rows, unsigned row, const char *name) {
    return q_get(rows, row, q_column(rows, name));
}

void sample_text(QTable *rows) {
    static const char *const names[] = {
        "by_key", "hits", "minimum", "maximum", "nan_count", "negative_infinity", "positive_infinity",
        "direction", "best", "threshold", "reached", "lost_samples", "missing_groups", "witness"
    };
    puts("Measurements");
    for (unsigned i = 0; i < rows->count; ++i) {
        printf("%s:%" PRId64 ":%" PRId64 " %s %s %s", field(rows, i, "file").data.text,
               field(rows, i, "line").data.integer, field(rows, i, "column").data.integer,
               field(rows, i, "kind").data.text, field(rows, i, "type").data.text,
               field(rows, i, "observation").data.text);
        for (unsigned j = 0; j < sizeof(names) / sizeof(*names); ++j) {
            QValue value = field(rows, i, names[j]);
            if (!value.type) continue;
            printf(" %s=", names[j]);
            if (value.type == QT_TEXT) fputs(value.data.text, stdout);
            else if (value.type == QT_BOOL) fputs(value.data.integer ? "true" : "false", stdout);
            else printf("%" PRId64, value.data.integer);
        }
        const QList *labels = field(rows, i, "samples").data.list;
        const QList *counts = field(rows, i, "frequencies").data.list;
        for (unsigned j = 0; j < labels->count; ++j)
            printf(" %s=%" PRId64, labels->items[j].data.text, counts->items[j].data.integer);
        putchar('\n');
    }
}
