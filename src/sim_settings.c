#include "sim_settings.h"
#include "check.h"
#include "time_units.h"

SimSettings *sim_settings(Function *f) {
    if (!f->trial) f->trial = allocate(sizeof(TrialSettings));
    if (!f->trial->simulation) f->trial->simulation = allocate(sizeof(SimSettings));
    return f->trial->simulation;
}

static void require(Token **at, const char *symbol) {
    if (!is(*at, symbol)) error(*at, "expected '%s' in simulation settings", symbol);
    ++*at;
}

static uint64_t number(Token **at) {
    if ((*at)->kind != NUMBER) error(*at, "expected an unsigned integer setting");
    Node literal = {.kind = LITERAL, .token = (*at)++};
    return parse_literal(&literal, U64, UNKNOWN).bits;
}

static void scheduler(SimSettings *settings, Token **at) {
    require(at, "Sim");
    require(at, "(");
    while (!is(*at, ")")) {
        Token *key = *at;
        if (key->kind != NAME) error(key, "expected a Sim scheduler setting");
        ++*at;
        require(at, "=");
        if (is(key, "threads")) {
            if (settings->threads) error(key, "duplicate simulated thread count");
            uint64_t n = number(at);
            if (!n || n > THREAD_CORES) error(key, "simulated threads must be between 1 and %u", THREAD_CORES);
            settings->threads = (unsigned)n;
        } else if (is(key, "interleave")) {
            if (settings->atomics) error(key, "duplicate interleave setting");
            require(at, "atomics");
            settings->atomics = true;
        } else error(key, "unknown Sim scheduler setting '%s'", key->text);
        if (!is(*at, ",")) break;
        ++*at;
    }
    require(at, ")");
}

static void parse_setting(TrialSettings *trial, SimSettings *settings, Token *key, Token **at) {
    require(at, "=");
    if (is(key, "sched")) {
        if (settings->scheduler) error(key, "duplicate simulated scheduler");
        settings->scheduler = key;
        scheduler(settings, at);
    } else if (is(key, "clock")) {
        if (settings->clock) error(key, "duplicate simulation clock");
        settings->clock = key;
        require(at, "FakeClock");
        require(at, "(");
        require(at, ")");
    } else if (is(key, "faults")) {
        if (settings->faults) error(key, "duplicate simulation faults");
        settings->faults = key;
        require(at, "chaos");
    } else if (is(key, "seed")) {
        if (settings->seeded) error(key, "duplicate simulation seed");
        settings->seed = number(at);
        settings->seeded = true;
    } else if (is(key, "runs")) {
        if (trial->cases) error(key, "duplicate simulation run count");
        uint64_t n = number(at);
        if (!n || n > TRIAL_CASES) error(key, "simulation runs must be between 1 and %u", TRIAL_CASES);
        trial->cases = (unsigned)n;
    } else if (is(key, "budget")) {
        if (trial->duration) error(key, "duplicate simulation budget");
        uint64_t n = number(at);
        uint64_t scale = duration_unit(*at);
        if (!n || !scale || n > INT64_MAX / scale) error(key, "expected a positive simulation budget");
        trial->duration = n * scale;
        ++*at;
    } else if (is(key, "search")) {
        if (settings->search) error(key, "duplicate simulation search");
        settings->search = key;
        settings->guided = is(*at, "guided");
        if (!settings->guided && !is(*at, "random")) error(*at, "expected guided or random search");
        ++*at;
    } else error(key, "unknown simulation setting '%s'", key->text);
}

bool sim_setting(Function *f, Token *slot, Token **at) {
    bool sim = sim_block(f);
    if (is(slot, "sched")) {
        if (!sim && (!is(*at, "=") || !is(*at + 1, "Sim"))) return false;
    } else if (!is(slot, "clock") && !is(slot, "faults") &&
               !(sim && (is(slot, "seed") || is(slot, "runs") || is(slot, "budget") || is(slot, "search")))) return false;
    SimSettings *settings = sim_settings(f);
    parse_setting(f->trial, settings, slot, at);
    return true;
}

void sim_options(TrialOptions *options, const char *input) {
    if (options->overrides) fatal("expected one simulation settings tuple");
    Source *source = allocate(sizeof(Source));
    *source = (Source){.path = "<settings>", .bytes = (char *)input, .length = strlen(input)};
    Tokens tokens = lex(source);
    Token *at = tokens.data;
    require(&at, "(");
    TrialSettings trial = {0};
    SimSettings *settings = options->overrides = allocate(sizeof(SimSettings));
    while (!is(at, ")")) {
        if (at->kind != NAME) error(at, "expected a simulation setting");
        Token *key = at++;
        parse_setting(&trial, settings, key, &at);
        if (!is(at, ",")) break;
        ++at;
    }
    require(&at, ")");
    if (at->kind != END) error(at, "unexpected text after simulation settings");
    if (options->replay) fatal("cannot change simulation settings during --replay");
    if (settings->seeded) {
        if (options->seeded) fatal("expected one simulation seed");
        options->seed = settings->seed;
        options->seeded = true;
    }
    if (settings->search) {
        if (options->search_set) fatal("duplicate simulation search");
        options->search_set = true;
        options->guided = settings->guided;
    }
    if (trial.cases) {
        if (options->cases) fatal("duplicate simulation run count");
        options->cases = trial.cases;
    }
    if (trial.duration) {
        if (options->duration) fatal("duplicate simulation budget");
        options->duration = trial.duration;
    }
}

void sim_configure(Program *p, Function *f) {
    if (!f->trial || !f->trial->simulation) return;
    SimSettings *settings = f->trial->simulation;
    SimSettings *changes = p->trial_options ? p->trial_options->overrides : NULL;
    if (changes && settings->block) {
        if (changes->scheduler) {
            if (!settings->scheduler) settings->scheduler = f->name;
            settings->atomics = changes->atomics;
            settings->threads = changes->threads;
        }
        if (changes->clock) settings->clock = f->name;
        if (changes->faults) settings->faults = f->name;
    }
    Constraint *options = constraint(p, f);
    if (!options->settings) {
        options->settings = new_scope(p, f->module, f->name);
        options->settings->test = true;
    }
    Scope *scope = options->settings;
    Token *slot = settings->scheduler ? settings->scheduler : f->name;
    Binding *b = allocate(sizeof(Binding));
    *b = (Binding){.slot = slot, .kind = SCHED_SLOT, .simulated_threads = settings->threads ? settings->threads : 1,
                   .interleave_atomics = settings->atomics, .concurrent = true, .runtime = true, .next = scope->bindings};
    scope->bindings = b;
    f->trial->draws = true;
}

void sim_replay(Program *p, unsigned threads, bool atomics) {
    TrialOptions *options = p->trial_options;
    if (!options->sim) return;
    if (!threads || threads > THREAD_CORES) fatal("invalid replay scheduler");
    for (Module *m = p->modules; m; m = m->next) {
        if (strcmp(m->source.path, options->owner)) continue;
        for (Function *f = m->functions; f; f = f->next) {
            if (!sim_block(f) || strcmp(f->name->text, options->name)) continue;
            SimSettings *settings = f->trial->simulation;
            settings->threads = threads;
            settings->atomics = atomics;
            for (Binding *b = f->constraint->settings->bindings; b; b = b->next) {
                if (!b->simulated_threads) continue;
                b->simulated_threads = threads;
                b->interleave_atomics = atomics;
                return;
            }
            error(f->name, "missing simulation binding");
        }
    }
}
