#include "trial_search.h"

static void add_literal(TrialSearch *search, Type type, uint64_t bits) {
    if (!integer(type) || search->literal_count == SEARCH_LITERALS) return;
    if (normalize(type, bits) != bits) return;
    for (unsigned j = 0; j < search->literal_count; ++j) {
        SearchLiteral other = search->literals[j];
        if (other.type == type && other.bits == bits) return;
    }
    search->literals[search->literal_count++] = (SearchLiteral){type, bits};
}

static void constants(TrialSearch *search, Instance *instance) {
    if (instance->slots > MAX_SLOTS || search->literal_count >= SEARCH_LITERALS) return;
    memset(search->known, 0, (size_t)instance->slots + 1);
    for (Instruction *op = instance->first; op; op = op->next) {
        if (op->inactive) continue;
        if (op->op == IF_COMPARE || op->op == COMPARE) {
            Type type = op->imm & 255;
            int operands[] = {op->a, op->b};
            for (unsigned j = 0; j < 2; ++j) {
                int slot = operands[j];
                if (slot > 0 && slot < instance->slots && search->known[slot])
                    add_literal(search, type, search->constants[slot]);
            }
        }
        if (op->dst > 0 && op->dst < instance->slots) {
            search->known[op->dst] = op->op == CONSTANT;
            search->constants[op->dst] = op->imm;
        }
    }
    for (Projection *p = instance->projections; p; p = p->next)
        if (p->bounded) add_literal(search, p->source, p->limit);
}

static bool objective(Observation *item) {
    return strcmp(item->kind, "line") && strcmp(item->kind, "result") && strcmp(item->kind, "call");
}

void trial_collect_goals(TrialSearch *search) {
    Program *p = search->suite->program;
    memset(search->visited, 0, (size_t)p->instance_count);
    unsigned head = 0, tail = 1;
    Instance *test = search->test->instance;
    search->queue[0] = test;
    search->visited[test->ordinal] = true;
    while (head < tail) {
        Instance *i = search->queue[head++];
        if (i->function == search->focus) constants(search, i);
        for (Instruction *op = i->first; op; op = op->next) {
            for (size_t n = 0; n < target_count(op); ++n) {
                Instance *child = target_at(op, n);
                if (search->visited[child->ordinal]) continue;
                search->visited[child->ordinal] = true;
                search->queue[tail++] = child;
            }
        }
    }
    for (unsigned j = 0; j < tail; ++j) {
        Instance *i = search->queue[j];
        if (i->function != search->focus) constants(search, i);
    }
    for (unsigned j = 1; j < p->coverage->count; ++j) {
        Observation *item = p->coverage->cases + j;
        if (search->visited[item->owner->ordinal] && objective(item)) ++search->report->reachable;
    }
}

static bool improve(TrialSearch *search, SamplePacket *packet) {
    unsigned ordinal = (uint16_t)packet->id - 1u;
    Coverage *all = search->suite->program->coverage;
    if (!all->samples || ordinal >= all->sample_count || !packet->stats.finite) return false;
    Projection *p = all->samples->sites[ordinal].projection;
    if (p->mode == SAMPLE_TRACK || (packet->id >> 16) > SAMPLE_GROUP) return false;
    uint64_t id = packet->id;
    for (unsigned j = 0; j < p->keys; ++j) id = trial_mix(id ^ packet->values[j]);
    id |= UINT64_C(1) << 63;
    uint64_t score = p->mode == SAMPLE_MAX ? packet->stats.maximum : packet->stats.inverted;
    unsigned slot = (unsigned)trial_mix(id) % SEARCH_GROUPS;
    for (unsigned j = 0; j < 8; ++j) {
        SearchGroup *group = search->groups + ((slot + j) % SEARCH_GROUPS);
        if (!group->identity) {
            *group = (SearchGroup){id, score};
            return false;
        }
        if (group->identity != id) continue;
        if (score <= group->score) return false;
        group->score = score;
        return true;
    }
    return false;
}

static bool novel_path(TrialSearch *search, uint64_t key) {
    key |= UINT64_C(1) << 63;
    unsigned slot = (unsigned)key % SEARCH_PATHS;
    for (unsigned j = 0; j < 16; ++j) {
        uint64_t *path = search->paths + ((slot + j) % SEARCH_PATHS);
        if (*path == key) return false;
        if (*path) continue;
        *path = key;
        ++search->report->paths;
        return true;
    }
    return false;
}

static unsigned progress(TrialSearch *search, bool admitted) {
    Coverage *all = search->suite->program->coverage;
    TrialRun *run = &search->suite->run;
    TrialReport *report = search->report;
    const uint64_t *words = (const uint64_t *)run->evidence.data;
    size_t n = run->evidence.size / sizeof(uint64_t), j = 0;
    unsigned reward = 0, rare = 0;
    uint64_t path = UINT64_C(0x73bd291ac4e1f047);
    for (; j + 1 < n && words[j]; j += 2) {
        unsigned id = (unsigned)words[j];
        Observation *item = all->cases + id;
        if (!objective(item)) continue;
        bool focused = item->owner->function == search->focus;
        if (focused) report->focused = true;
        unsigned previous = search->seen[id]++;
        unsigned bucket = 63u - (unsigned)__builtin_clzll(words[j + 1]);
        if (bucket > 15) bucket = 15;
        path = trial_mix(path ^ ((uint64_t)id << 8) ^ bucket);
        if (!previous) {
            ++report->observed;
            reward += item->required ? 128 : focused ? 64 : 16;
        } else if (previous < 4 && rare < 8) ++rare;
    }
    for (j += 2; j + 16 <= n && words[j]; j += 16) {
        SamplePacket packet;
        memcpy(&packet, words + j, sizeof(packet));
        if (improve(search, &packet)) {
            reward += 16;
            ++report->objectives;
        }
    }
    if (novel_path(search, path)) reward += 8;
    if (admitted && report->guided && run->result.draws)
        trial_grow_corpus(search, reward, path);
    if (!reward) {
        ++report->stalled;
        ++report->streak;
    } else report->streak = 0;
    return reward + rare;
}

void trial_feedback(TrialSuite *suite, TrialRequest request, bool admitted) {
    TrialSearch *search = suite->search;
    TrialReport *report = search->report;
    TrialResult result = suite->run.result;
    bool generated = request.command == TRIAL_GENERATE || request.command == TRIAL_MUTATE;
    if (request.command == TRIAL_PINNED) ++report->pinned;
    else if (request.command == TRIAL_REPLAY) ++report->replayed;
    else if (!report->fixed) ++report->generated;
    bool discarded = result.flags & (TRIAL_DECLINED | TRIAL_IMPOSSIBLE | TRIAL_DIVERGED);
    if (discarded) ++report->discarded;
    ++report->steps;
    unsigned reward = 0;
    if (!admitted && !discarded && result.status) report->first_failure = report->steps;
    if (admitted || report->first_failure) reward = progress(search, admitted);
    if (generated && !report->fixed) {
        SearchScore *score = &search->scores[search->context][search->operation];
        SearchScore *overall = &report->operations[search->operation];
        uint64_t work = 1 + result.draws / 8 + suite->run.evidence.size / 512;
        ++score->uses;
        ++overall->uses;
        score->cost += work;
        overall->cost += work;
        score->reward += reward;
        overall->reward += reward;
        if (reward >= 8) {
            ++score->progress;
            ++overall->progress;
        }
    }
    unsigned steps[] = {1, 10, 100, 1000};
    for (unsigned j = 0; j < 4; ++j)
        if (report->steps == steps[j]) report->milestones[j] = report->observed;
}
