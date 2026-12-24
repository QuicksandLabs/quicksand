#ifndef QS_COVERAGE_DATA_H
#define QS_COVERAGE_DATA_H

#include "coverage.h"
#include "query_facts.h"

enum { COVER_COUNTERS = 1 << 19, COVER_EVIDENCE = 64 << 20 };

typedef struct Witness {
    Instance *test;
    const char *input;
    struct Witness *next;
} Witness;

typedef struct {
    Instance *owner;
    Token *site;
    const char *kind, *outcome;
    uint64_t hits, current;
    Witness *witnesses, *last;
    unsigned count;
    bool required;
    struct RequirementGroup *group;
} Observation;

typedef struct {
    uint16_t tag;
    unsigned counter;
} TypedProbe;

typedef struct {
    unsigned line, before, after, entering, reasons, first;
    unsigned relation;
    TypedProbe *typed;
    size_t typed_count;
    bool conditional;
} Probe;

typedef struct {
    Instruction *key;
    void *value;
    bool taken_only;
} ProbeSlot;

typedef struct {
    ProbeSlot *slots;
    unsigned count, capacity;
} ProbeMap;

typedef struct CoverExit {
    Label label, *destination;
    Probe *probe;
    unsigned taken;
    struct CoverExit *next;
} CoverExit;

struct CoverPlan {
    Coverage *all;
    ProbeMap copies;
    CoverExit *exits;
    unsigned entry;
    bool skipped;
    const char *key, *identity, *context;
    QValue types, cell;
    QFunction *owner;
};

struct Coverage {
    ProbeMap originals;
    CoverPlan *plans;
    Instance **tests;
    Observation *cases;
    unsigned count, capacity, offset, launched, admitted, trace_slot;
    uint64_t witness_count;
    int descriptor;
    const char *suite, *build;
    struct RequirementGroup *groups;
    unsigned group_count;
    struct SampleStore *samples;
    unsigned sample_count, categories;
    bool required_only;
};

Probe *cover_probe(CoverPlan *plan, Instruction *op);
bool cover_taken_only(CoverPlan *plan, Instruction *op);
void cover_report(Program *p, bool json);
const char *cover_identity(Instance *i, const char *symbol, const char *context);
Digest cover_sources(Program *p, const QueryIndex *index);
void cover_publish(Program *p, const QueryIndex *evidence, Digest sources);
void cover_join(Program *p, QueryIndex *index, Buffer evidence);

#endif
