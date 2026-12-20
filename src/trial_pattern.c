#include "trial_check.h"
#include "regex_tree.h"
#include "unicode.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    Token *token;
    unsigned limit;
    Buffer rules, ranges;
} PatternBuilder;

typedef struct {
    unsigned low, high;
} Interval;

static int compare_interval(const void *x, const void *y) {
    const Interval *a = x, *b = y;
    return (a->low > b->low) - (a->low < b->low);
}

static unsigned add_range(PatternBuilder *builder, unsigned low, unsigned high, unsigned count) {
    if (low > high || low > builder->limit) return count;
    if (high > builder->limit) high = builder->limit;
    if (low <= 0xdfff && high >= 0xd800) {
        count = add_range(builder, low, 0xd7ff, count);
        return add_range(builder, 0xe000, high, count);
    }
    TrialRange range = {low - count, count + high - low + 1};
    append(&builder->ranges, &range, sizeof(range));
    if (builder->ranges.size > TRIAL_DRAWS * sizeof(range))
        error(builder->token, "regular expression contains too many character ranges");
    return range.limit;
}

static unsigned add_set(PatternBuilder *builder, CharacterSet *set) {
    unsigned count = 0, classes = 0;
    for (Range *r = set->ranges; r; r = r->next) {
        if (r->category) classes |= 1u << r->category;
        else ++count;
    }
    Interval *parts = allocate((count + (classes ? 128 : 0)) * sizeof(Interval));
    unsigned n = 0;
    for (Range *r = set->ranges; r; r = r->next)
        if (!r->category) parts[n++] = (Interval){r->lo, r->hi};
    for (unsigned c = 0; classes && c < 128; ++c) {
        for (unsigned bits = classes; bits; bits &= bits - 1) {
            if (!regex_category((unsigned)__builtin_ctz(bits), c)) continue;
            parts[n++] = (Interval){c, c};
            break;
        }
    }
    if (n > 1) qsort(parts, n, sizeof(Interval), compare_interval);
    unsigned total = 0, first = 0;
    for (unsigned j = 0; j < n;) {
        Interval item = parts[j++];
        while (j < n && parts[j].low <= item.high + 1) {
            if (parts[j].high > item.high) item.high = parts[j].high;
            ++j;
        }
        if (!set->negate) total = add_range(builder, item.low, item.high, total);
        else if (first < item.low) total = add_range(builder, first, item.low - 1, total);
        first = item.high + 1;
    }
    if (set->negate) total = add_range(builder, first, builder->limit, total);
    return total;
}

static unsigned minimum(PatternBuilder *builder, unsigned index) {
    return ((TrialRule *)builder->rules.data)[index].minimum;
}

static unsigned emit_rule(PatternBuilder *builder, RxNode *node, unsigned depth, bool head, bool tail) {
    if (depth >= TRIAL_PATTERN_DEPTH) error(builder->token, "matching pattern exceeds nesting limit");
    TrialRule rule = {0};
    switch (node->op) {
    case RX_HEAD:
    case RX_TAIL:
        if (node->op == RX_HEAD ? !head : !tail)
            error(builder->token, "matching requires anchors at the edge of each alternative");
        break;
    case RX_EMPTY: break;
    case RX_GROUP: return emit_rule(builder, node->first, depth + 1, head, tail);
    case RX_CHAR:
    case RX_SET:
    case RX_ANY: {
        rule.kind = RULE_GLYPH;
        rule.left = (unsigned)(builder->ranges.size / sizeof(TrialRange));
        unsigned count = node->op == RX_ANY ? add_range(builder, 0, builder->limit, 0) :
                         node->op == RX_CHAR ? add_range(builder, node->code, node->code, 0) :
                         add_set(builder, node->set);
        if (!count) error(builder->token, "impossible character class in matching pattern");
        rule.right = (unsigned)(builder->ranges.size / sizeof(TrialRange)) - 1;
        rule.high = count - 1;
        rule.minimum = 1;
        break;
    }
    case RX_SEQUENCE:
    case RX_SPLIT: {
        bool choice = node->op == RX_SPLIT;
        rule.left = emit_rule(builder, node->first, depth + 1, head, choice && tail);
        rule.right = emit_rule(builder, node->second, depth + 1, choice && head, tail);
        unsigned a = minimum(builder, rule.left), b = minimum(builder, rule.right);
        if (choice) {
            rule.kind = RULE_SPLIT;
            rule.minimum = 1 + (a < b ? a : b);
            rule.high = 1;
        } else {
            rule.kind = RULE_SEQUENCE;
            rule.minimum = a + b;
        }
        break;
    }
    case RX_REPEAT: {
        rule.left = emit_rule(builder, node->first, depth + 1, false, false);
        unsigned cost = minimum(builder, rule.left);
        if (!cost || !node->upper) break;
        rule.kind = RULE_REPEAT;
        rule.low = node->lower;
        rule.high = node->upper;
        if (rule.low >= (TRIAL_DRAWS - 1) / cost + 1)
            error(builder->token, "matching pattern exceeds the property choice limit");
        rule.minimum = 1 + rule.low * cost;
        break;
    }
    default: fatal("invalid matching pattern");
    }
    if (rule.minimum >= TRIAL_DRAWS) error(builder->token, "matching pattern exceeds the property choice limit");
    unsigned index = (unsigned)(builder->rules.size / sizeof(rule));
    append(&builder->rules, &rule, sizeof(rule));
    return index;
}

Ref trial_pattern(Check *s, Node *n) {
    Node *arg = n->a->b;
    if (!arg || arg->next || arg->name || arg->a->kind != LITERAL || arg->a->token->kind != STRING)
        error(n->name, "matching expects one literal regular expression");
    Type type = n->type ? n->type : STR;
    if (!string(type) || (type & TAINT)) error(n->name, "matching requires an ordinary string type");
    Token *token = arg->a->token;
    if (token->length > 16384) error(token, "matching pattern too long");
    for (size_t index = 0; index < token->length;) {
        const unsigned char *at = (const unsigned char *)token->text + index;
        size_t width = scalar_width(at, token->length - index);
        if (!width || !*at) error(token, "matching requires UTF-8 without NUL bytes");
        index += width;
    }
    PatternBuilder builder = {.token = token, .limit = type == ASCII ? 127 : 0x10ffff};
    emit_rule(&builder, regex_tree(token->text), 0, true, true);
    TrialPattern pattern = {type, (uint32_t)(builder.rules.size / sizeof(TrialRule)),
                            (uint32_t)(builder.ranges.size / sizeof(TrialRange))};
    unsigned char *data = allocate(trial_pattern_bytes(pattern));
    memcpy(data, &pattern, sizeof(pattern));
    memcpy(data + sizeof(pattern), builder.rules.data, builder.rules.size);
    if (builder.ranges.size) memcpy(data + sizeof(pattern) + builder.rules.size, builder.ranges.data, builder.ranges.size);
    int dst = slots(s, n->name, 2);
    TrialSite *site = trial_site(s, n, DRAW_PATTERN, type, dst, 0, 0);
    site->pattern = (TrialPattern *)data;
    return reference(dst, type);
}
