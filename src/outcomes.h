#ifndef QS_OUTCOMES_H
#define QS_OUTCOMES_H

#include "check.h"

typedef struct {
    Node *arm;
    Label *entry;
    Type payload;
    bool discard;
} OutcomeCase;

typedef struct {
    OutcomeCase *items;
    size_t count;
} OutcomeCases;

enum { SEEN_ERROR_TEXT = 1, SEEN_PANIC_TEXT = 2, SEEN_ERRORS = 4, SEEN_PANICS = 8, SEEN_OPEN = 16 };

void add_outcome_alternative(OutcomeRow *row, OutcomeAlternative item);
void add_outcome_pattern(OutcomeHandler *handler, Token *site, OutcomeAlternative pattern);
void check_outcome_payload(Token *site, Type payload);
Token *constructed_name(const Node *failure);
Type constructed_failure(Module *module, Token *name, unsigned family);
void merge_outcomes(OutcomeRow *row, OutcomeRow added);
bool note_typed_outcome(Check *s, Token *site, OutcomeAlternative item);
OutcomeRow call_outcomes(Instruction *op);
unsigned call_text_failures(Instruction *op);
unsigned worker_reasons(Program *p, Instance *worker);
uint8_t seen_reasons(unsigned text_failures);
bool failures_exceed(const Function *contract, unsigned reasons, OutcomeRow row);
void share_outcomes(Program *p);
bool outcomes_changed(Program *p, const Instance *i, Instruction *op);
void check_catch_all(Node *n, const OutcomeHandler *handler, Instruction *first, const Label *dispatch, unsigned covered);
void open_handler(Check *s, OutcomeHandler *handler, Label *dispatch, unsigned catches);
OutcomeCases outcome_cases(Check *s, Node *n, const OutcomeHandler *handler, Instruction *first,
                           struct StackUse *packs, const Label *dispatch, Label **entries);
void test_typed_case(Check *s, const OutcomeHandler *handler, const OutcomeCase *item);

#endif
