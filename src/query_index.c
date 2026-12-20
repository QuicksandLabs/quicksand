#include "query_data.h"

#define TEXT_FIELD(name) {#name, QT_TEXT, QT_NULL}
#define INT_FIELD(name) {#name, QT_INT, QT_NULL}
#define BOOL_FIELD(name) {#name, QT_BOOL, QT_NULL}
#define LIST_FIELD(name) {#name, QT_LIST, QT_TEXT}
#define LOCATION TEXT_FIELD(file), INT_FIELD(line), INT_FIELD(column), TEXT_FIELD(dep), TEXT_FIELD(span), TEXT_FIELD(hash)
#define INSTANCE TEXT_FIELD(instance), TEXT_FIELD(context)

static const QColumn files[] = {
    TEXT_FIELD(path), INT_FIELD(lines), INT_FIELD(bytes), LOCATION
};

static const QColumn functions[] = {
    TEXT_FIELD(name), TEXT_FIELD(signature), BOOL_FIELD(unsafe), BOOL_FIELD(generic), BOOL_FIELD(tested),
    BOOL_FIELD(exported), BOOL_FIELD(reachable), TEXT_FIELD(receiver), TEXT_FIELD(result),
    LIST_FIELD(parameters), LIST_FIELD(types), TEXT_FIELD(symbol), BOOL_FIELD(generated), LOCATION
};

static const QColumn instances[] = {
    TEXT_FIELD(function), LIST_FIELD(types), TEXT_FIELD(key), TEXT_FIELD(context), TEXT_FIELD(result),
    TEXT_FIELD(signature), BOOL_FIELD(reachable), INT_FIELD(frame_bytes), INT_FIELD(stack_bound),
    TEXT_FIELD(symbol), LOCATION
};

static const QColumn types[] = {
    TEXT_FIELD(name), TEXT_FIELD(kind), LIST_FIELD(fields), TEXT_FIELD(base), TEXT_FIELD(symbol),
    INT_FIELD(bytes), INT_FIELD(alignment), LOCATION
};

static const QColumn calls[] = {
    TEXT_FIELD(caller), TEXT_FIELD(callee), TEXT_FIELD(caller_symbol), TEXT_FIELD(callee_symbol),
    BOOL_FIELD(dynamic), TEXT_FIELD(caller_instance), TEXT_FIELD(callee_instance),
    TEXT_FIELD(caller_context), TEXT_FIELD(callee_context), BOOL_FIELD(active), LOCATION
};

static const QColumn unsafe_blocks[] = {
    TEXT_FIELD(kind), TEXT_FIELD(function), LOCATION
};

static const QColumn diagnostics[] = {
    TEXT_FIELD(kind), TEXT_FIELD(message), LOCATION
};

static const QColumn dependencies[] = {
    TEXT_FIELD(name), TEXT_FIELD(version), TEXT_FIELD(checksum), TEXT_FIELD(signer), LOCATION
};

static const QColumn tests[] = {
    TEXT_FIELD(name), LIST_FIELD(covers), TEXT_FIELD(symbol), TEXT_FIELD(cell),
    TEXT_FIELD(kind), TEXT_FIELD(example_for), LOCATION
};

static const QColumn coverage[] = {
    TEXT_FIELD(name), TEXT_FIELD(kind), TEXT_FIELD(suite), TEXT_FIELD(build), INSTANCE,
    INT_FIELD(hits), TEXT_FIELD(observation), TEXT_FIELD(proof), TEXT_FIELD(stability),
    BOOL_FIELD(required), TEXT_FIELD(witness), TEXT_FIELD(cell), TEXT_FIELD(outcome), LIST_FIELD(witnesses),
    TEXT_FIELD(symbol), LIST_FIELD(types), TEXT_FIELD(identity), LOCATION
};

static const QColumn measurements[] = {
    TEXT_FIELD(name), TEXT_FIELD(kind), TEXT_FIELD(suite), TEXT_FIELD(build), INSTANCE,
    TEXT_FIELD(type), TEXT_FIELD(dimension), TEXT_FIELD(group_type), TEXT_FIELD(by_key),
    TEXT_FIELD(direction), TEXT_FIELD(threshold), BOOL_FIELD(reached), TEXT_FIELD(best),
    TEXT_FIELD(minimum), TEXT_FIELD(maximum), INT_FIELD(hits), INT_FIELD(finite), INT_FIELD(nan_count),
    INT_FIELD(positive_infinity), INT_FIELD(negative_infinity), INT_FIELD(lost_samples), INT_FIELD(missing_groups),
    LIST_FIELD(samples), {"frequencies", QT_LIST, QT_INT}, TEXT_FIELD(observation), TEXT_FIELD(witness),
    TEXT_FIELD(symbol), TEXT_FIELD(identity), LOCATION
};

static const QColumn refs[] = {
    TEXT_FIELD(name), TEXT_FIELD(function), TEXT_FIELD(kind), TEXT_FIELD(type), TEXT_FIELD(symbol),
    TEXT_FIELD(declaration), INSTANCE, LOCATION
};

static const QColumn fields[] = {
    TEXT_FIELD(name), TEXT_FIELD(owner), TEXT_FIELD(type), TEXT_FIELD(symbol), BOOL_FIELD(private),
    INT_FIELD(byte_offset), LOCATION
};

static const QColumn bindings[] = {
    TEXT_FIELD(name), TEXT_FIELD(function), TEXT_FIELD(kind), TEXT_FIELD(type), TEXT_FIELD(symbol),
    TEXT_FIELD(scope), INSTANCE, LOCATION
};

static const QColumn exprs[] = {
    TEXT_FIELD(function), TEXT_FIELD(kind), TEXT_FIELD(type), INT_FIELD(slot), INSTANCE, LOCATION
};

static const QColumn effects[] = {
    TEXT_FIELD(function), TEXT_FIELD(effect), TEXT_FIELD(kind), TEXT_FIELD(via), BOOL_FIELD(direct), TEXT_FIELD(symbol),
    INSTANCE, LOCATION
};

static const QColumn flows[] = {
    TEXT_FIELD(function), TEXT_FIELD(kind), INT_FIELD(from_slot), INT_FIELD(to_slot), INSTANCE, LOCATION
};

static const QColumn contracts[] = {
    TEXT_FIELD(function), TEXT_FIELD(kind), BOOL_FIELD(proof_only), TEXT_FIELD(symbol), LOCATION
};

static const QColumn proofs[] = {
    TEXT_FIELD(function), BOOL_FIELD(lemma), TEXT_FIELD(kind), TEXT_FIELD(expression), TEXT_FIELD(status),
    BOOL_FIELD(pending), TEXT_FIELD(tactic), INT_FIELD(certificates), INT_FIELD(steps), INT_FIELD(cases),
    INSTANCE, LOCATION
};

static const QColumn checks[] = {
    TEXT_FIELD(function), TEXT_FIELD(kind), BOOL_FIELD(handled), INSTANCE, BOOL_FIELD(active), LOCATION
};

static const QColumn service_calls[] = {
    TEXT_FIELD(layout), TEXT_FIELD(caller), TEXT_FIELD(callee), TEXT_FIELD(caller_group),
    TEXT_FIELD(callee_group), TEXT_FIELD(binding), TEXT_FIELD(target), TEXT_FIELD(schema),
    BOOL_FIELD(direct), LOCATION
};

static const QColumn db_routes[] = {
    TEXT_FIELD(function), INSTANCE, TEXT_FIELD(transaction), TEXT_FIELD(kind), TEXT_FIELD(target),
    TEXT_FIELD(owner), INT_FIELD(participants), LIST_FIELD(path), TEXT_FIELD(symbol), LOCATION
};

static const QColumn cells[] = {
    TEXT_FIELD(name), INT_FIELD(ordinal), INT_FIELD(lines), INT_FIELD(bytes), TEXT_FIELD(content_hash), LOCATION
};

static const QColumn sources[] = {
    TEXT_FIELD(path), TEXT_FIELD(content), TEXT_FIELD(absolute)
};

typedef struct {
    const char *name;
    const QColumn *columns;
    unsigned width;
} Schema;

#define SCHEMA(table) {#table, table, sizeof(table) / sizeof(QColumn)}

static const Schema schemas[] = {
    [QT_FILES] = SCHEMA(files),
    [QT_FUNCTIONS] = SCHEMA(functions),
    [QT_INSTANCES] = SCHEMA(instances),
    [QT_TYPES] = SCHEMA(types),
    [QT_CALLS] = SCHEMA(calls),
    [QT_UNSAFE] = SCHEMA(unsafe_blocks),
    [QT_DIAGNOSTICS] = SCHEMA(diagnostics),
    [QT_DEPENDENCIES] = SCHEMA(dependencies),
    [QT_TESTS] = SCHEMA(tests),
    [QT_COVERAGE] = SCHEMA(coverage),
    [QT_REFS] = SCHEMA(refs),
    [QT_EXPRS] = SCHEMA(exprs),
    [QT_EFFECTS] = SCHEMA(effects),
    [QT_FLOWS] = SCHEMA(flows),
    [QT_CONTRACTS] = SCHEMA(contracts),
    [QT_CHECKS] = SCHEMA(checks),
    [QT_SERVICE_CALLS] = SCHEMA(service_calls),
    [QT_DB_ROUTES] = SCHEMA(db_routes),
    [QT_CELLS] = SCHEMA(cells),
    [QT_FIELDS] = SCHEMA(fields),
    [QT_BINDINGS] = SCHEMA(bindings),
    [QT_MEASUREMENTS] = SCHEMA(measurements),
    [QT_PROOFS] = SCHEMA(proofs),
    [QT_SOURCES] = SCHEMA(sources)
};

_Static_assert(sizeof(schemas) / sizeof(Schema) == QT_COUNT, "query schema count");

unsigned q_schema_bit(const char *name) {
    _Static_assert(QT_SOURCES <= 32, "query table mask");
    for (unsigned i = 0; i < QT_SOURCES; ++i)
        if (q_same(schemas[i].name, name)) return 1u << i;
    return 0;
}

QueryIndex *q_empty_index(void) {
    QueryIndex *index = allocate(sizeof(QueryIndex));
    for (unsigned i = 0; i < QT_COUNT; ++i) {
        const Schema *s = schemas + i;
        QTable *t = &index->tables[i];
        t->name = s->name;
        t->width = s->width;
        t->columns = allocate(t->width * sizeof(QColumn));
        memcpy(t->columns, s->columns, t->width * sizeof(QColumn));
    }
    return index;
}

void query_diagnostic(QueryIndex *index, const char *kind, const char *message,
                      const char *file, unsigned line, unsigned column) {
    QTable *t = &index->tables[QT_DIAGNOSTICS];
    if (index->restored) {
        t->count = 0;
        index->restored = false;
    }
    QTable *source = &index->tables[QT_SOURCES];
    for (unsigned i = 0; file && i < source->count; ++i) {
        if (q_same(file, q_get(source, i, 2).data.text)) {
            file = q_get(source, i, 0).data.text;
            break;
        }
    }
    Q_ROW(t, q_text(kind), q_text(message), q_text(file), q_int(line), q_int(column),
          q_text(""), file ? q_text(format("%s:%u:%u", file, line, column)) : q_null(), q_null());
}
