#include "lean_model.h"
#include "quartz.h"
#include <inttypes.h>

static void number(Buffer *b, __int128_t n) {
    char digits[42];
    unsigned first = sizeof(digits);
    bool negative = n < 0;
    do {
        int d = (int)(n % 10);
        digits[--first] = (char)('0' + (d < 0 ? -d : d));
        n /= 10;
    } while (n);
    if (negative) digits[--first] = '-';
    append(b, digits + first, sizeof(digits) - first);
}

static void constraint(Buffer *b, const LinearBound *fact, unsigned variables) {
    bool first = true;
    for (unsigned j = 0; j < variables; ++j) {
        int64_t coefficient = fact->coefficient[j];
        if (!coefficient) continue;
        if (!first) lean_write(b, " + ");
        if (coefficient != 1) lean_write(b, "(%" PRId64 ") * ", coefficient);
        lean_write(b, "x%u", j);
        first = false;
    }
    if (first) lean_write(b, "(0 : Int)");
    lean_write(b, " ≤ ");
    number(b, fact->limit);
}

void quartz_lean(Buffer *b, const char *name, const QuartzClause *clause) {
    unsigned ordinal = 0;
    for (const QuartzWitness *w = clause->proof; w; w = w->next) {
        lean_write(b, "theorem %s_arithmetic_%u", name, ++ordinal);
        bool used[LINEAR_CAPACITY] = {0};
        used[w->result] = true;
        for (unsigned j = 0; j < w->steps; ++j)
            used[w->rules[j].left] = used[w->rules[j].right] = true;
        bool first = true;
        for (unsigned j = 0; j < w->variables; ++j) {
            for (unsigned k = 0; k < w->inputs; ++k) {
                if (!used[k] || !w->facts[k].coefficient[j]) continue;
                lean_write(b, "%sx%u", first ? " (" : " ", j);
                first = false;
                break;
            }
        }
        if (!first) lean_write(b, " : Int)");
        for (unsigned j = 0; j < w->inputs; ++j) {
            if (!used[j]) continue;
            lean_write(b, "\n    (h%u : ", j);
            constraint(b, &w->facts[j], w->variables);
            lean_write(b, ")");
        }
        lean_write(b, " : False := by\n");
        for (unsigned j = 0; j < w->steps; ++j) {
            LinearRule rule = w->rules[j];
            lean_write(b, "  have h%u : ", w->inputs + j);
            constraint(b, &w->facts[w->inputs + j], w->variables);
            lean_write(b, " := by\n    apply linearCut h%u h%u %" PRIu64 " %" PRIu64 " %" PRIu64 " <;> omega\n",
                       rule.left, rule.right, rule.p, rule.q, rule.divisor);
        }
        lean_write(b, "  exact (by decide : ¬ ");
        constraint(b, &w->facts[w->result], w->variables);
        lean_write(b, ") h%u\n\n", w->result);
    }
}
