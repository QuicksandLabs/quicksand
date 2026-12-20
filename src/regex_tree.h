#ifndef QS_REGEX_TREE_H
#define QS_REGEX_TREE_H

#include <stdbool.h>

typedef enum {
    RX_EMPTY, RX_CHAR, RX_ANY, RX_SET, RX_HEAD, RX_TAIL, RX_OPEN, RX_CLOSE,
    RX_SPLIT, RX_REPEAT, RX_GROUP, RX_SEQUENCE, RX_END
} RxOp;

typedef struct Range {
    unsigned lo, hi, category;
    struct Range *next;
} Range;

typedef struct {
    Range *ranges;
    bool negate;
} CharacterSet;

typedef struct RxNode {
    RxOp op;
    unsigned code, lower, upper;
    CharacterSet *set;
    struct RxNode *first, *second;
} RxNode;

RxNode *regex_tree(const char *text);
bool regex_category(unsigned kind, unsigned code);

#endif
