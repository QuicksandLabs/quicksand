#include "trial_search.h"
#include "context.h"
#include "server_json.h"

static const char *const operations[] = {
    "comparison", "boundary", "neighbor", "copy", "fresh", "splice", "combined", "suffix"
};

static const char *policy(TrialSuite *suite, TrialReport *report) {
    if (suite->program->trial_options->replay) return "replay";
    if (report->fixed) return "fixed";
    return report->guided ? "guided" : "random";
}

void trial_search_end(TrialSuite *suite, TrialTest *test, int status) {
    TrialSearch *search = suite->search;
    TrialReport *report = test->report;
    TrialOptions *options = suite->program->trial_options;
    report->failed = status != 0;
    trial_write_corpus(search);
    FILE *out = suite->redirect ? stderr : stdout;
    fprintf(out, "  %s search, %u generated, %u replayed, %u discarded, %u distinct coverage profiles\n",
            policy(suite, report), report->generated, report->replayed, report->discarded, report->paths);
    if (options->focus) fprintf(out, "  target %s: %s\n", options->focus, report->focused ? "reached" : "unreached");
    if (report->first_failure)
        fprintf(out, "  first %sfailure after %u cases, %u shrinking attempts\n",
                report->confirmed ? "confirmed " : "", report->first_failure, report->shrinks);
    if (options->check_determinism) {
        for (unsigned j = 0; j < OBS_COUNT; ++j) {
            fprintf(out, "  determinism %s: ", trial_dimension(j));
            if (!report->comparisons[j]) fputs("unmeasured\n", out);
            else fprintf(out, "%llu matches in %llu comparisons\n", (unsigned long long)report->matches[j],
                         (unsigned long long)report->comparisons[j]);
        }
    }
    if (!options->report && !options->explain) return;
    if (options->sim)
        fprintf(out, "  simulated threads %u, %s, no weak memory or device model\n", sim_threads(test->instance),
                sim_atomics(test->instance) ? "sequentially consistent atomics" : "cooperative slots");
    fprintf(out, "  %u of %u reachable goals observed, %u cases without progress, %u improved objectives\n",
            report->observed, report->reachable, report->stalled, report->objectives);
    fprintf(out, "  %u prefixes reused, %u loaded from this build\n", report->reused, report->imported);
    for (unsigned j = 0; j < SEARCH_OPERATORS; ++j) {
        SearchScore score = report->operations[j];
        if (score.uses) fprintf(out, "  %s: %u attempts, %u gains\n", operations[j], score.uses, score.progress);
    }
    if (options->explain && search->focus && !report->focused) {
        bool connected = false;
        for (Instance *i = search->focus->specializations; i; i = i->sibling)
            if (search->visited[i->ordinal]) connected = true;
        fprintf(out, "  %s\n", connected ? "no explored path entered the target" :
                                          "no call path from this test to the target");
    }
}

static void milestones(Buffer *out, TrialReport *report) {
    q_write(out, ",\"coverage_over_time\":[");
    for (unsigned j = 0, step = 1; j < 4 && step <= report->steps; ++j, step *= 10) {
        if (j) q_write(out, ",");
        q_write(out, format("{\"case\":%u,\"goals\":%u}", step, report->milestones[j]));
    }
    q_write(out, "]");
}

void trial_search_json(Program *p, Buffer *out) {
    TrialSuite *suite = p->trials;
    q_write(out, ",\"search\":[");
    bool first = true;
    for (unsigned j = 0; j < suite->launched; ++j) {
        TrialTest *test = suite->tests + j;
        TrialReport *report = test->report;
        if (!report) continue;
        if (!first) q_write(out, ",");
        first = false;
        q_write(out, "{\"test\":");
        json_quote(out, test->name);
        if (p->trial_options->sim)
            q_write(out, format(",\"simulation\":{\"threads\":%u,\"interleave\":\"%s\","
                                "\"weak_memory\":false,\"devices\":false}", sim_threads(test->instance),
                                sim_atomics(test->instance) ? "atomics" : "slots"));
        if (p->trial_options->check_determinism) {
            q_write(out, ",\"determinism\":{");
            for (unsigned k = 0; k < OBS_COUNT; ++k) {
                const char *status = !report->comparisons[k] ? "unmeasured" :
                                     report->matches[k] == report->comparisons[k] ? "matched" : "diverged";
                q_write(out, format("%s\"%s\":{\"matches\":%llu,\"comparisons\":%llu,\"status\":\"%s\"}",
                                    k ? "," : "", trial_dimension(k), (unsigned long long)report->matches[k],
                                    (unsigned long long)report->comparisons[k], status));
            }
            q_write(out, "}");
        }
        q_write(out, format(",\"policy\":\"%s\",\"generated\":%u,\"replayed\":%u,\"pinned\":%u,"
                            "\"discarded\":%u,\"profiles\":%u,\"reused_prefixes\":%u,"
                            "\"loaded_prefixes\":%u,\"improved_objectives\":%u,"
                            "\"without_progress\":%u,\"observed_goals\":%u,\"reachable_goals\":%u,\"failed\":%s",
                            policy(suite, report), report->generated, report->replayed, report->pinned,
                            report->discarded, report->paths, report->reused, report->imported,
                            report->objectives, report->stalled, report->observed, report->reachable,
                            report->failed ? "true" : "false"));
        if (p->trial_options->focus) {
            q_write(out, ",\"target\":");
            json_quote(out, p->trial_options->focus);
            q_write(out, report->focused ? ",\"reached\":true" : ",\"reached\":false");
        }
        if (report->first_failure)
            q_write(out, format(",\"failure_after\":%u,\"confirmed\":%s,\"shrink_attempts\":%u",
                                report->first_failure, report->confirmed ? "true" : "false", report->shrinks));
        milestones(out, report);
        q_write(out, ",\"operators\":[");
        bool comma = false;
        for (unsigned k = 0; k < SEARCH_OPERATORS; ++k) {
            SearchScore score = report->operations[k];
            if (!score.uses) continue;
            if (comma) q_write(out, ",");
            comma = true;
            q_write(out, format("{\"name\":\"%s\",\"attempts\":%u,\"gains\":%u}",
                                operations[k], score.uses, score.progress));
        }
        q_write(out, "]}");
    }
    q_write(out, "]");
}
