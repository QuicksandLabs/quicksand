#include "coverage_samples.h"

void prepare_samples(Program *p) {
    Coverage *all = p->coverage;
    if (!all->sample_count) return;
    SampleStore *store = all->samples = allocate(sizeof(SampleStore));
    store->sites = allocate(all->sample_count * sizeof(SampleSite));
    unsigned count = 0;
    for (Instance *i = p->instances; i; i = i->next) {
        for (Projection *projection = i->projections; projection; projection = projection->next) {
            if (!projection->counter) continue;
            if (projection->ordinal >= all->sample_count || store->sites[projection->ordinal].projection)
                fatal("invalid typed observation site");
            store->sites[projection->ordinal].projection = projection;
            ++count;
        }
    }
    if (count != all->sample_count) fatal("incomplete typed observation inventory");
}

static SampleBin **sample_slot(SampleStore *store, const SamplePacket *packet) {
    uint64_t hash = packet->id;
    for (unsigned j = 0; j < SAMPLE_FIELDS; ++j) {
        hash ^= packet->values[j] + UINT64_C(0x9e3779b97f4a7c15) + (hash << 6) + (hash >> 2);
        hash ^= hash >> 27;
        hash *= UINT64_C(0x94d049bb133111eb);
    }
    unsigned mask = store->capacity - 1;
    unsigned k = (unsigned)(hash ^ (hash >> 32)) & mask;
    while (store->entries[k]) {
        SampleBin *entry = store->entries[k];
        if (entry->id == packet->id && !memcmp(entry->values, packet->values, sizeof(entry->values))) break;
        k = (k + 1) & mask;
    }
    return store->entries + k;
}

static SampleBin *entry(SampleStore *store, const SamplePacket *packet, SampleBin **head, unsigned *count, bool finite) {
    if (2 * store->count >= store->capacity) {
        unsigned previous = store->capacity;
        SampleBin **old = store->entries;
        store->capacity = previous ? previous * 2 : 64;
        store->entries = allocate(store->capacity * sizeof(SampleBin *));
        for (unsigned j = 0; j < previous; ++j) {
            if (!old[j]) continue;
            SamplePacket copy = {.id = old[j]->id};
            memcpy(copy.values, old[j]->values, sizeof(copy.values));
            *sample_slot(store, &copy) = old[j];
        }
    }
    SampleBin **slot = sample_slot(store, packet);
    if (*slot) return *slot;
    if (store->count >= SAMPLE_RECORDS && !finite) return NULL;
    SampleBin *item = *slot = allocate(sizeof(SampleBin));
    item->id = packet->id;
    memcpy(item->values, packet->values, sizeof(item->values));
    item->next = *head;
    *head = item;
    ++*count;
    ++store->count;
    return item;
}

static bool valid_stats(SampleStats stats, SampleOrder order) {
    if (order == UNORDERED_SAMPLE)
        return !stats.finite && !stats.maximum && !stats.inverted && !stats.negative && !stats.positive && !stats.nan;
    uint64_t left = stats.hits;
    if (order == REAL_SAMPLE) {
        if (stats.nan > left) return false;
        left -= stats.nan;
        if (stats.negative > left) return false;
        left -= stats.negative;
        if (stats.positive > left) return false;
        left -= stats.positive;
    } else if (stats.nan || stats.negative || stats.positive) return false;
    if (stats.finite != left) return false;
    if (!stats.finite) return !stats.maximum && !stats.inverted;
    return ~stats.inverted <= stats.maximum;
}

static void merge(SampleGroup *group, SampleStats value, Instance *test, unsigned admission) {
    SampleStats *stats = &group->stats;
    if (!group->first) group->first = test;
    if (value.finite && (!stats->finite || value.inverted > stats->inverted)) {
        stats->inverted = value.inverted;
        group->minimum = test;
    }
    if (value.finite && (!stats->finite || value.maximum > stats->maximum)) {
        stats->maximum = value.maximum;
        group->maximum = test;
    }
    if (!stats->negative && value.negative) group->negative = test;
    if (!stats->positive && value.positive) group->positive = test;
    stats->finite += value.finite;
    stats->negative += value.negative;
    stats->positive += value.positive;
    stats->nan += value.nan;
    stats->hits += value.hits;
    if (group->admission != admission) {
        group->current = group->assigned = 0;
        group->admission = admission;
    }
    group->current += value.hits;
}

static void frequency(Coverage *all, SampleSite *site, const SamplePacket *packet, bool grouped) {
    SampleStore *store = all->samples;
    SampleGroup *parent = &site->summary;
    if (grouped) {
        Projection *p = site->projection;
        SamplePacket key = {.id = sample_id(p->ordinal, SAMPLE_GROUP)};
        memcpy(key.values, packet->values, p->keys * sizeof(uint64_t));
        SampleBin *item = store->capacity ? *sample_slot(store, &key) : NULL;
        if (!item && store->count >= SAMPLE_RECORDS) return;
        if (!item || !item->group || item->group->admission != all->admitted)
            fatal("unknown observation group");
        parent = item->group;
    }
    uint64_t hits = packet->stats.hits;
    if (hits > parent->current - parent->assigned) fatal("invalid observation frequency");
    bool finite = !grouped && site->projection->categories;
    if (finite && parent->count >= site->projection->categories && !*sample_slot(store, packet))
        fatal("invalid finite observation");
    SampleBin *bin = entry(store, packet, &parent->bins, &parent->count, finite);
    if (!bin) return;
    bin->count += hits;
    parent->assigned += hits;
    parent->represented += hits;
}

static void collect_packet(Coverage *all, Instance *test, const SamplePacket *packet, unsigned role) {
    unsigned ordinal = (uint16_t)packet->id - 1u;
    if (ordinal >= all->sample_count) fatal("unknown typed observation");
    SampleSite *site = all->samples->sites + ordinal;
    Projection *p = site->projection;
    uint64_t hits = packet->stats.hits, visits = all->cases[p->counter].current;
    if (!hits || hits > visits) fatal("invalid typed observation count");
    bool grouped = role == SAMPLE_GROUP || role == SAMPLE_GROUP_FREQUENCY;
    bool distribution = role == SAMPLE_FREQUENCY || role == SAMPLE_GROUP_FREQUENCY;
    if (grouped && !p->keys) fatal("unexpected observation group");
    unsigned width = (grouped ? p->keys : 0) + (distribution ? p->values : 0);
    for (unsigned j = width; j < SAMPLE_FIELDS; ++j)
        if (packet->values[j]) fatal("invalid typed observation width");
    if (!valid_stats(packet->stats, distribution ? UNORDERED_SAMPLE : p->order))
        fatal("invalid typed observation summary");
    if (role == SAMPLE_GLOBAL) {
        if (hits != visits || site->summary.admission == all->admitted)
            fatal("inconsistent typed observation summary");
        merge(&site->summary, packet->stats, test, all->admitted);
        site->current = 0;
        return;
    }
    if (site->summary.admission != all->admitted) fatal("missing typed observation summary");
    if (distribution) {
        frequency(all, site, packet, grouped);
        return;
    }
    if (hits > visits - site->current) fatal("invalid observation group count");
    site->current += hits;
    SampleBin *group = entry(all->samples, packet, &site->groups, &site->count, false);
    if (!group) return;
    site->classified += hits;
    if (!group->group) group->group = allocate(sizeof(SampleGroup));
    merge(group->group, packet->stats, test, all->admitted);
}

size_t collect_samples(Coverage *all, Instance *test, const uint64_t *data, size_t words) {
    if (!all->samples) return 0;
    all->samples->records = 0;
    size_t offset = 0;
    unsigned last = SAMPLE_GLOBAL;
    while (offset < words && data[offset]) {
        if (words - offset < 16 || ++all->samples->records > SAMPLE_RECORDS)
            fatal("invalid typed observation storage");
        SamplePacket packet;
        memcpy(&packet, data + offset, sizeof(packet));
        uint64_t role = packet.id >> 16;
        if (role < last || role > SAMPLE_GROUP_FREQUENCY) fatal("invalid typed observation order");
        last = (unsigned)role;
        collect_packet(all, test, &packet, last);
        offset += 16;
    }
    if (words - offset < 2 || data[offset + 1]) fatal("missing typed observation boundary");
    return offset + 2;
}
