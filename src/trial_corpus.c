#include "trial_search.h"
#include "sim_settings.h"

enum { CORPUS_BYTES = 32 << 20, STORED_PREFIXES = 24, STORED_CHOICES = 256 };

static Digest corpus_key(TrialSearch *search) {
    Program *p = search->suite->program;
    Hash h = hash_start();
    Digest scope = cache_key(p, "quicksand.fuzz.corpus");
    hash_bytes(&h, &scope, sizeof(scope));
    for (Module *m = p->modules; m; m = m->next) {
        hash_string(&h, m->source.path);
        hash_bytes(&h, &m->fingerprint, sizeof(Digest));
    }
    hash_string(&h, search->test->instance->function->module->source.path);
    hash_string(&h, search->test->name);
    hash_string(&h, context_key(search->test->instance));
    hash_bytes(&h, &p->examples, sizeof(p->examples));
    if (p->trial_options->name) hash_string(&h, p->trial_options->name);
    return hash_end(&h);
}

static bool remember_prefixes(TrialSearch *search) {
    Program *p = search->suite->program;
    Function *f = search->test->instance->function;
    if (sim_block(f) && f->trial->simulation->seeded) return false;
    return p->cache && !p->trial_options->seeded && search->report->guided;
}

void trial_read_corpus(TrialSearch *search) {
    if (!remember_prefixes(search) || search->imported >= CORPUS_BYTES) return;
    Buffer data = cache_load(search->suite->program, corpus_key(search));
    search->imported += data.size;
    if (search->imported > CORPUS_BYTES || !data.size) return;
    Reader reader_data = reader(data);
    const unsigned char *magic = take_bytes(&reader_data, 4);
    if (!magic || memcmp(magic, "QSFC", 4) || read_number(&reader_data, TRIAL_VERSION) != TRIAL_VERSION) return;
    unsigned total = (unsigned)read_number(&reader_data, STORED_PREFIXES);
    for (unsigned j = 0; j < total; ++j) {
        unsigned count = (unsigned)read_number(&reader_data, STORED_CHOICES);
        uint64_t path = read_number(&reader_data, UINT64_MAX);
        const unsigned char *bytes = take_bytes(&reader_data, count * sizeof(TrialDraw));
        if (!count || !bytes || reader_data.invalid) return;
        SearchPrefix *prefix = search->prefixes + j;
        memcpy(prefix->draws, bytes, count * sizeof(TrialDraw));
        for (unsigned k = 0; k < count; ++k)
            if (!trial_draw_valid(search->test, prefix->draws + k)) return;
        prefix->count = count;
        prefix->weight = 1;
        prefix->reuse = 0;
        prefix->path = path;
    }
    if (finished(&reader_data)) search->prefix_count = search->report->imported = total;
}

void trial_write_corpus(TrialSearch *search) {
    if (!remember_prefixes(search) || !search->prefix_count || search->persisted >= CORPUS_BYTES) return;
    Buffer data = {0};
    append(&data, "QSFC", 4);
    put_number(&data, TRIAL_VERSION);
    unsigned total = search->prefix_count > STORED_PREFIXES ? STORED_PREFIXES : search->prefix_count;
    put_number(&data, total);
    for (unsigned j = 0; j < total; ++j) {
        SearchPrefix *prefix = search->prefixes + j;
        unsigned count = prefix->count > STORED_CHOICES ? STORED_CHOICES : prefix->count;
        put_number(&data, count);
        put_number(&data, prefix->path);
        append(&data, prefix->draws, count * sizeof(TrialDraw));
    }
    search->persisted += data.size;
    if (search->persisted <= CORPUS_BYTES) cache_store(search->suite->program, corpus_key(search), data);
}

static void reinforce(SearchPrefix *prefix, unsigned increment) {
    if (increment > UINT32_MAX - prefix->weight) prefix->weight = UINT32_MAX;
    else prefix->weight += increment;
}

void trial_grow_corpus(TrialSearch *search, unsigned reward, uint64_t path) {
    TrialRun *run = &search->suite->run;
    unsigned count = run->result.draws;
    if (count > SEARCH_CHOICES) count = SEARCH_CHOICES;
    if (!count) return;
    if (reward && search->parent) reinforce(search->parent, reward / 4 + 1);
    SearchPrefix *dest = NULL, *least = search->prefixes;
    for (unsigned j = 0; j < search->prefix_count; ++j) {
        SearchPrefix *old = search->prefixes + j;
        if (old->path == path) {
            if (old->count == count && !memcmp(old->draws, run->draws, count * sizeof(TrialDraw))) {
                reinforce(old, reward);
                return;
            }
            if (old->count > count || reward) dest = old;
            else return;
            break;
        }
        if ((uint64_t)old->weight * (least->reuse + 1) < (uint64_t)least->weight * (old->reuse + 1)) least = old;
    }
    if (!dest) {
        if (!reward && search->prefix_count) return;
        dest = search->prefix_count < SEARCH_PREFIXES ? search->prefixes + search->prefix_count++ : least;
    }
    dest->count = count;
    dest->path = path;
    dest->weight = 1 + reward;
    dest->reuse = 0;
    memcpy(dest->draws, run->draws, count * sizeof(TrialDraw));
}
