#ifndef QS_INTERLEAVE_H
#define QS_INTERLEAVE_H

#include "compiler.h"

enum {
    MODEL_ACTORS = 256, MODEL_SLOTS = 262144, MODEL_FRAMES = 16384, MODEL_EVENTS = 65536,
    MODEL_TRACE = 16, MODEL_STEPS = 1000000, MODEL_WORK = 128000000
};

typedef struct {
    uint64_t bits;
    const char *text;
} ModelValue;

typedef struct ModelFrame {
    struct ModelFrame *parent;
    Instance *body;
    Instruction *pc, *call;
    ModelValue *slots;
} ModelFrame;

typedef struct {
    ModelFrame *frame;
    ModelValue *result;
    ModelValue message;
    Reason reason;
    Token *failure;
    unsigned id, parent, group, scheduler, lanes, front, back, results;
    bool joined, task, waiting;
} ModelActor;

typedef struct {
    Instruction *op;
    ModelValue *cell;
    uint64_t bits;
    unsigned next, lifetime, issued;
} ModelStore;

typedef struct {
    unsigned actor;
    Token *site;
    uint64_t bits;
    const char *action;
} ModelEvent;

typedef struct {
    uint16_t selected, count;
} ModelChoice;

typedef struct {
    Instruction **code;
    size_t count;
} ModelBody;

typedef struct {
    ModelBody *bodies;
    ModelValue *initial;
    unsigned globals;
    ModelValue *slots;
    ModelFrame *frames;
    ModelStore *writes;
    unsigned lifetime[MODEL_SLOTS];
    ModelActor actors[MODEL_ACTORS];
    ModelChoice choices[MODEL_EVENTS];
    ModelEvent trace[MODEL_TRACE];
    Token *entry;
    unsigned used, entered, stores, workers, groups, events, steps;
    unsigned explored, depth, prefix, work;
} Model;

static inline bool model_done(ModelActor *a) {
    return !a->frame && !a->front;
}

static inline bool delayed_store(Instruction *op) {
    return ((op->imm >> 8) & 255) == ATOM_STORE && ((op->imm >> 16) & 255) != SEQUENTIAL;
}

void model_start(Model *m, Instance *root);
bool model_ready(Model *m, ModelActor *a);
void model_outcome(Model *m, ModelActor *a, Instruction *op, Reason reason, Token *site);
_Noreturn void model_error(Model *m, Token *where, const char *message);

#endif
