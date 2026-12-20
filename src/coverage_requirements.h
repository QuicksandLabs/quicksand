#ifndef QS_COVERAGE_REQUIREMENTS_H
#define QS_COVERAGE_REQUIREMENTS_H

#include "check.h"

typedef struct CoverageMember {
    Token *name;
    Record *domain;
    int index;
    bool matched;
} CoverageMember;

typedef struct RequirementGroup RequirementGroup;

typedef struct CoverageRequirement {
    Token *site, *member;
    Instruction *begin;
    RequirementGroup *group;
    bool excluded;
} CoverageRequirement;

struct RequirementGroup {
    CoverageRequirement *requirement;
    unsigned counter;
    bool excluded, exercised;
};

static inline CoverageRequirement *requirement(Instruction *op) {
    return op->op == IF_FALSE ? op->requirement : NULL;
}

bool coverage_statement(Check *s, Node *value);
Ref coverage_comparison(Check *s, Node *n);
void validate_requirements(Program *p);
void group_requirements(Program *p);
const char *required_message(RequirementGroup *group);

#endif
