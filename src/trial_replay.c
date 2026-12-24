#include "trial_internal.h"
#include "work.h"
#include "sim_actions.h"
#include "sim_settings.h"
#include "context.h"
#include <string.h>

enum { TRACE_LIMIT = 8 << 20, REGRESSION_LIMIT = 64 << 20 };

Digest trial_outcome(TrialResult result, const unsigned char *text) {
    Hash hash = hash_start();
    const unsigned identity[] = {result.status, result.problem, result.line, result.flags, result.reason,
                                 result.secondary, result.secondary_problem, result.secondary_line,
                                 result.secondary_length};
    hash_bytes(&hash, identity, sizeof(identity));
    if (result.outcome) hash_bytes(&hash, &result.outcome, sizeof(result.outcome));
    if (result.reason || result.secondary_length) hash_field(&hash, text, result.reason + result.secondary_length);
    return hash_end(&hash);
}

static Hash trace_scope(Program *p, const char *role) {
    Hash h = hash_start();
    hash_string(&h, role);
    if (p->trial_options && p->trial_options->sim) hash_string(&h, "simulation");
    hash_string(&h, p->root->source.path);
    hash_string(&h, p->work_root ? p->work_root : work_default(p->root->source.path));
    return h;
}

static Digest trace_name(Program *p, const char *id) {
    Hash h = trace_scope(p, "quicksand.property.case");
    hash_string(&h, id);
    return hash_end(&h);
}

static Digest test_index(Program *p, TrialTest *test) {
    Hash h = trace_scope(p, "quicksand.property.regressions");
    hash_string(&h, test->instance->function->module->source.path);
    hash_string(&h, test->name);
    hash_bytes(&h, &test->instance->profile, sizeof(test->instance->profile));
    return hash_end(&h);
}

static Digest trace_digest(Reader *r) {
    Digest value = {0};
    const unsigned char *data = take_bytes(r, sizeof(value));
    if (data) memcpy(&value, data, sizeof(value));
    return value;
}

static bool trace_mark(Reader *r, const char *magic) {
    const unsigned char *mark = take_bytes(r, 4);
    return mark && !memcmp(mark, magic, 4) && read_number(r, TRIAL_VERSION) == TRIAL_VERSION;
}

static void identify(TrialSuite *suite) {
    if (suite->identified) return;
    Program *p = suite->program;
    Hash h = hash_start();
    const unsigned target[] = {p->cpu, p->model, p->explicit_target, p->numa_target};
    hash_bytes(&h, target, sizeof(target));
    suite->target = hash_end(&h);
    h = hash_start();
    hash_bytes(&h, &suite->target, sizeof(Digest));
    hash_string(&h, compiler_identity(p, true));
    hash_string(&h, cover_detailed(p) ? p->coverage->suite : "unit");
    hash_bytes(&h, &p->proof_budget, sizeof(p->proof_budget));
    hash_bytes(&h, &p->written_budget, sizeof(p->written_budget));
    for (Module *m = p->modules; m; m = m->next) {
        hash_string(&h, m->source.path);
        hash_bytes(&h, &m->fingerprint, sizeof(Digest));
    }
    suite->build = hash_end(&h);
    suite->identified = true;
}

static Digest schema(TrialSite *site) {
    if (site->identity) return *site->identity;
    Hash h = hash_start();
    hash_string(&h, site->name->source->path);
    hash_string(&h, site->owner->function->name->text);
    hash_string(&h, site->name->text);
    hash_string(&h, context_key(site->owner));
    for (int j = 0; j < site->owner->function->count; ++j)
        hash_string(&h, type_string(site->owner->args[j]));
    const unsigned description[] = {site->local, site->action, site->type, site->flags, site->alternatives};
    hash_bytes(&h, description, sizeof(description));
    if (site->action == DRAW_FAULT) hash_bytes(&h, &site->low, sizeof(site->low));
    if (site->sequence) hash_field(&h, site->sequence->alphabet, site->sequence->count);
    if (site->pattern) hash_field(&h, site->pattern, trial_pattern_bytes(*site->pattern));
    for (unsigned j = 0; j < site->alternatives; ++j) {
        if (record(site->type)) hash_string(&h, record(site->type)->fields[j].name->text);
        if (string(site->type)) hash_field(&h, site->texts[j]->text, site->texts[j]->length);
        else hash_bytes(&h, site->options + j, sizeof(uint64_t));
    }
    site->identity = allocate(sizeof(Digest));
    return *site->identity = hash_end(&h);
}

static TrialSite **identity_slot(TrialSite **entries, Digest identity) {
    unsigned mask = 2 * TRIAL_DRAWS - 1;
    unsigned index;
    memcpy(&index, identity.bytes, sizeof(index));
    index &= mask;
    while (entries[index] && !same_digest(schema(entries[index]), identity)) index = (index + 1) & mask;
    return entries + index;
}

static TrialSite *bind_choice(TrialSuite *suite, TrialTest *test, unsigned choice, Digest identity) {
    if (choice < test->choice_count && same_digest(identity, schema(test->choices[choice])))
        return test->choices[choice];
    if (!test->mapped) {
        size_t bytes = 2 * TRIAL_DRAWS * sizeof(TrialSite *);
        if (!suite->identities) suite->identities = allocate(bytes);
        else memset(suite->identities, 0, bytes);
        for (unsigned j = 0; j < test->choice_count; ++j) {
            TrialSite *site = test->choices[j];
            TrialSite **slot = identity_slot(suite->identities, schema(site));
            if (*slot) return NULL;
            *slot = site;
        }
        test->mapped = true;
    }
    return *identity_slot(suite->identities, identity);
}

static void read_index(Program *p, TrialTest *test) {
    if (test->indexed) return;
    test->indexed = true;
    Buffer index = cache_load(p, test_index(p, test));
    if (!index.size) return;
    Reader r = reader(index);
    if (!trace_mark(&r, "QSTR")) return;
    unsigned count = (unsigned)read_number(&r, TRIAL_REGRESSIONS);
    if (r.invalid || !count || r.left != count * sizeof(Digest)) return;
    test->regressions = allocate(r.left);
    memcpy(test->regressions, r.data, r.left);
    test->saved = count;
}

static Buffer load_trace(Program *p, const char *id) {
    Buffer data = cache_load(p, trace_name(p, id));
    if (!data.size || data.size > TRACE_LIMIT || strcmp(digest_hex(digest(data.data, data.size)), id))
        return (Buffer){0};
    return data;
}

void trial_replay_select(Program *p) {
    TrialOptions *options = p->trial_options;
    if (!options || !options->replay) return;
    options->trace = load_trace(p, options->replay);
    if (!options->trace.size) fatal("saved case unavailable for this project");
    Reader r = reader(options->trace);
    if (!trace_mark(&r, "QSTP")) fatal("incompatible saved case version");
    options->owner = read_string(&r);
    const char *name = read_string(&r);
    options->profile = (unsigned)read_number(&r, UINT8_MAX);
    unsigned threads = (unsigned)read_number(&r, THREAD_CORES);
    bool atomics = read_number(&r, 1) != 0;
    if (r.invalid || !*options->owner || (options->name && strcmp(options->name, name)))
        fatal("saved case does not match selected test");
    options->name = name;
    sim_replay(p, threads, atomics);
}

static int mismatch(TrialTest *test, const char *detail, unsigned choice) {
    fprintf(stderr, "qs: incompatible saved case for '%s': %s", test->name, detail);
    if (choice) fprintf(stderr, " at choice %u", choice);
    fputc('\n', stderr);
    return -1;
}

int trial_load(TrialSuite *suite, TrialTest *test, TrialReplay *saved) {
    Program *p = suite->program;
    if (!p->cache) return 0;
    TrialOptions *options = p->trial_options;
    Buffer data;
    const char *id;
    if (options->replay) {
        if (test->cursor++) return 0;
        data = options->trace;
        id = options->replay;
    } else {
        read_index(p, test);
        if (test->cursor >= test->saved) return 0;
        id = digest_hex(test->regressions[test->cursor++]);
        data = load_trace(p, id);
        if (!data.size) return mismatch(test, "trace unavailable", 0);
    }
    suite->loaded += data.size;
    if (suite->loaded > REGRESSION_LIMIT) fatal("saved cases exceed the regression replay limit");
    if (!trial_isolated(test->instance)) return mismatch(test, "uncontrolled effects", 0);
    identify(suite);
    Reader r = reader(data);
    Function *f = test->instance->function;
    if (!trace_mark(&r, "QSTP") || strcmp(read_string(&r), f->module->source.path) ||
        strcmp(read_string(&r), f->name->text) || read_number(&r, UINT8_MAX) != test->instance->profile || r.invalid)
        return mismatch(test, "test or schema version changed", 0);
    if (read_number(&r, THREAD_CORES) != sim_threads(test->instance) ||
        read_number(&r, 1) != sim_atomics(test->instance) || r.invalid)
        return mismatch(test, "simulation scheduler changed", 0);
    if (!same_digest(trace_digest(&r), suite->target)) return mismatch(test, "target changed", 0);
    *saved = (TrialReplay){.id = id, .exact = same_digest(trace_digest(&r), suite->build)};
    saved->seed = read_number(&r, UINT64_MAX);
    saved->failure = trace_digest(&r);
    TrialRequest *request = &saved->request;
    request->command = TRIAL_REPLAY;
    request->seed = read_number(&r, UINT64_MAX);
    request->size = (unsigned)read_number(&r, TRIAL_SIZE);
    request->ordinal = (unsigned)read_number(&r, UINT32_MAX);
    request->count = (unsigned)read_number(&r, TRIAL_DRAWS);
    if (r.invalid) return mismatch(test, "invalid case metadata", 0);
    for (unsigned j = 0; j < request->count; ++j) {
        unsigned choice = (unsigned)read_number(&r, TRIAL_DRAWS - 1);
        Digest identity = trace_digest(&r);
        TrialSite *site = r.invalid ? NULL : bind_choice(suite, test, choice, identity);
        if (!site) return mismatch(test, "generator changed", j + 1);
        TrialDraw *draw = suite->proposal + j;
        draw->site = site->ordinal;
        draw->flags = (unsigned)read_number(&r, UINT32_MAX);
        draw->low = read_number(&r, UINT64_MAX);
        draw->high = read_number(&r, UINT64_MAX);
        draw->value = read_number(&r, UINT64_MAX);
        if (r.invalid || !trial_draw_valid(test, draw)) return mismatch(test, "domain changed", j + 1);
    }
    if (!finished(&r)) return mismatch(test, "invalid case length", 0);
    return 1;
}

const char *trial_save(TrialSuite *suite, TrialTest *test, TrialCase *finding) {
    Program *p = suite->program;
    if (!p->cache) return NULL;
    identify(suite);
    Function *f = test->instance->function;
    Buffer trace = {0};
    append(&trace, "QSTP", 4);
    put_number(&trace, TRIAL_VERSION);
    put_string(&trace, f->module->source.path);
    put_string(&trace, f->name->text);
    put_number(&trace, test->instance->profile);
    put_number(&trace, sim_threads(test->instance));
    put_number(&trace, sim_atomics(test->instance));
    append(&trace, &suite->target, sizeof(Digest));
    append(&trace, &suite->build, sizeof(Digest));
    put_number(&trace, test->seed);
    Digest failure = trial_outcome(finding->result, finding->reason.data);
    append(&trace, &failure, sizeof(failure));
    put_number(&trace, finding->request.seed);
    put_number(&trace, finding->request.size);
    put_number(&trace, finding->request.ordinal);
    put_number(&trace, finding->request.count);
    for (unsigned j = 0; j < finding->request.count; ++j) {
        TrialDraw *draw = (TrialDraw *)finding->draws.data + j;
        TrialSite *site = test->sites[draw->site];
        put_number(&trace, site->choice);
        Digest identity = schema(site);
        append(&trace, &identity, sizeof(identity));
        put_number(&trace, draw->flags);
        put_number(&trace, draw->low);
        put_number(&trace, draw->high);
        put_number(&trace, draw->value);
    }
    if (trace.size > TRACE_LIMIT || suite->loaded > REGRESSION_LIMIT - trace.size) return NULL;
    suite->loaded += trace.size;
    Digest value = digest(trace.data, trace.size);
    const char *id = digest_hex(value);
    Digest key = trace_name(p, id);
    cache_store(p, key, trace);
    if (!cache_present(p, key)) return NULL;
    read_index(p, test);
    Digest entries[TRIAL_REGRESSIONS] = {value};
    unsigned count = 1;
    for (unsigned j = 0; j < test->saved && count < TRIAL_REGRESSIONS; ++j) {
        Digest previous = test->regressions[j];
        if (!same_digest(previous, value)) entries[count++] = previous;
    }
    Buffer index = {0};
    append(&index, "QSTR", 4);
    put_number(&index, TRIAL_VERSION);
    put_number(&index, count);
    append(&index, entries, count * sizeof(Digest));
    cache_store(p, test_index(p, test), index);
    return id;
}
