#include "notebook_plan.h"
#include "query_data.h"
#include "server_json.h"

static void append_name(Buffer *out, const char *name, bool json, bool *first) {
    if (!*first) q_write(out, json ? "," : ", ");
    *first = false;
    if (json) json_quote(out, name);
    else q_write(out, name);
}

static void effects(Buffer *out, unsigned mask, bool json) {
    bool first = true;
    if (json) append(out, "[", 1);
    for (unsigned i = 0; i < EFFECT_COUNT; ++i)
        if (mask & (1u << i)) append_name(out, effect_name(i), json, &first);
    if (json) append(out, "]", 1);
    else if (first) q_write(out, "none");
}

static void dependencies(Buffer *out, CellPlan *plan, unsigned index, bool json) {
    bool first = true;
    if (json) append(out, "[", 1);
    for (unsigned j = 0; j < index; ++j) {
        if (!notebook_depends(plan, index, j)) continue;
        append_name(out, plan->source->book->cells[j].name, json, &first);
    }
    if (json) append(out, "]", 1);
    else if (first) q_write(out, "none");
}

void notebook_report(CellPlan *plan, const char *identity, bool json) {
    Buffer out = {0};
    if (json) {
        q_write(&out, "{\"identity\":");
        json_quote(&out, identity);
        q_write(&out, ",\"required\":");
    } else q_write(&out, format("Notebook plan  %s\nRequired effects  ", identity));
    effects(&out, plan->required, json);
    q_write(&out, json ? ",\"cells\":[" : "\n");
    for (unsigned i = 0; i < plan->count; ++i) {
        CellState *state = plan->states + i;
        NotebookCell *cell = plan->source->book->cells + i;
        bool test = state->tests && (!plan->target || plan->target == cell);
        bool execute = state->executes && plan->selected[i];
        if (json) {
            if (i) append(&out, ",", 1);
            q_write(&out, "{\"name\":");
            json_quote(&out, cell->name);
            q_write(&out, format(",\"line\":%u,\"lines\":%u,\"run\":%s,\"test\":%s,\"writes\":%u,"
                                 "\"conservative\":%s,\"depends\":", cell->line, cell->lines,
                                 execute ? "true" : "false", test ? "true" : "false", state->changes,
                                 state->uncertain ? "true" : "false"));
        } else {
            const char *action = test && execute ? "test and run" : test ? "test" : execute ? "run" : "check";
            q_write(&out, format("%s  %s  line %u%s\n  depends on ", action, cell->name, cell->line,
                                 state->uncertain ? "  conservative" : ""));
        }
        dependencies(&out, plan, i, json);
        q_write(&out, json ? ",\"effects\":" : "\n  effects ");
        effects(&out, state->effects, json);
        q_write(&out, json ? ",\"test_effects\":" : "\n  test effects ");
        effects(&out, state->test_effects, json);
        q_write(&out, json ? "}" : "\n");
    }
    if (json) q_write(&out, "]}\n");
    if (fwrite(out.data, 1, out.size, stdout) != out.size || fflush(stdout)) fatal("cannot write notebook plan");
}
