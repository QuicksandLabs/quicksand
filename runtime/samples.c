#include "runtime.h"
#include "sample_layout.h"

#define CATEGORY_BIT (UINT32_C(1) << 31)

static void sample_maximize(uint64_t *where, uint64_t value) {
    uint64_t previous = __atomic_load_n(where, __ATOMIC_RELAXED);
    while (previous < value &&
           !__atomic_compare_exchange_n(where, &previous, value, true, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
}

static uint64_t sample_count(uint64_t *where) {
    return __atomic_fetch_add(where, 1, __ATOMIC_RELAXED);
}

static void sample_add(SampleStats *stats, SampleOrder order, uint64_t value) {
    if (order == UNORDERED_SAMPLE) return;
    if (order == REAL_SAMPLE) {
        uint64_t magnitude = value & INT64_MAX;
        if (magnitude > UINT64_C(0x7ff0000000000000)) {
            sample_count(&stats->nan);
            return;
        }
        if (magnitude == UINT64_C(0x7ff0000000000000)) {
            sample_count(value >> 63 ? &stats->negative : &stats->positive);
            return;
        }
    }
    sample_count(&stats->finite);
    uint64_t key = sample_key(order, value);
    sample_maximize(&stats->maximum, key);
    sample_maximize(&stats->inverted, ~key);
}

static bool sample_claim(uint64_t *word, uint64_t *seen) {
    *seen = __atomic_load_n(word, __ATOMIC_ACQUIRE);
    if (!*seen && __atomic_compare_exchange_n(word, seen, UINT64_MAX, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE))
        return true;
    while (*seen == UINT64_MAX) {
        __builtin_ia32_pause();
        *seen = __atomic_load_n(word, __ATOMIC_ACQUIRE);
    }
    return false;
}

static void sample_publish(uint64_t *heads, unsigned index, uint64_t *word, uint64_t id) {
    uint64_t previous = __atomic_exchange_n(heads + (id >> 16), index + 1, __ATOMIC_RELAXED);
    __atomic_store_n(word, (previous << 32) | id, __ATOMIC_RELEASE);
}

static void sample_category(uint64_t *heads, SampleCategory *entries, unsigned offset, unsigned size,
                     uint64_t id, uint64_t value) {
    for (unsigned i = offset; i < offset + size; ++i) {
        SampleCategory *entry = entries + i;
        uint64_t seen;
        if (sample_claim(&entry->id, &seen)) {
            entry->value = value;
            sample_publish(heads, CATEGORY_BIT | i, &entry->id, id);
        } else if (entry->value != value) continue;
        sample_count(&entry->hits);
        return;
    }
}

static SamplePacket *sample_cell(uint64_t *heads, SamplePacket *table, unsigned mask, uint64_t id,
                          const uint64_t *values, unsigned n) {
    uint64_t hash = id;
    for (unsigned j = 0; j < n; ++j) hash = (hash ^ values[j]) * UINT64_C(0x9e3779b97f4a7c15);
    hash ^= hash >> 33;
    hash *= UINT64_C(0xc4ceb9fe1a85ec53);
    hash ^= hash >> 33;
    for (unsigned step = 0; step < SAMPLE_PROBES; ++step) {
        unsigned index = (unsigned)(hash + step) & mask;
        SamplePacket *entry = table + index;
        uint64_t seen;
        if (sample_claim(&entry->id, &seen)) {
            for (unsigned j = 0; j < n; ++j) entry->values[j] = values[j];
            sample_publish(heads, index, &entry->id, id);
            return entry;
        }
        if ((uint32_t)seen != id) continue;
        unsigned j = 0;
        while (j < n && entry->values[j] == values[j]) ++j;
        if (j == n) return entry;
    }
    return NULL;
}

void rt_cover_sample(State *s, const uint64_t *values, uint64_t schema, uint64_t layout, uint64_t shifts) {
    unsigned ordinal = (uint16_t)schema;
    unsigned samples = (schema >> 16) & 15;
    unsigned keys = (schema >> 20) & 15;
    SampleOrder order = (SampleOrder)((schema >> 24) & 255);
    unsigned reals = (schema >> 32) & 255;
    unsigned categories = (schema >> 40) & 127;
    unsigned sites = (uint16_t)(layout >> 32);
    unsigned mask = (unsigned)(layout >> 48);
    uint64_t *heads = s->targets + (uint32_t)layout + 1;
    SamplePacket *summary = (SamplePacket *)(void *)(heads + SAMPLE_ROLES);
    SamplePacket *table = summary + sites;
    uint64_t data[SAMPLE_FIELDS];
    for (unsigned j = 0; j < samples + keys; ++j) {
        uint64_t bits = values[j] >> ((shifts >> (8 * j)) & 63);
        if (reals & (1u << j)) {
            if (!(bits << 1)) bits = 0;
            if ((bits & INT64_MAX) > UINT64_C(0x7ff0000000000000)) bits = UINT64_C(0x7ff8000000000000);
        }
        data[j < samples ? j + keys : j - samples] = bits;
    }
    SamplePacket *site = summary + ordinal;
    if (!sample_count(&site->stats.hits)) sample_publish(heads, ordinal, &site->id, sample_id(ordinal, SAMPLE_GLOBAL));
    sample_add(&site->stats, order, data[keys]);
    uint64_t id = sample_id(ordinal, SAMPLE_FREQUENCY);
    if (categories) {
        SampleCategory *entries = (SampleCategory *)(void *)(table + mask + 1);
        sample_category(heads, entries, (unsigned)(schema >> 47), categories, id, data[0]);
        return;
    }
    SamplePacket *frequency = sample_cell(heads, table, mask, id, data + keys, samples);
    if (frequency) sample_count(&frequency->stats.hits);
    if (!keys) return;
    SamplePacket *group = sample_cell(heads, table, mask, sample_id(ordinal, SAMPLE_GROUP), data, keys);
    if (!group) return;
    sample_count(&group->stats.hits);
    sample_add(&group->stats, order, data[keys]);
    frequency = sample_cell(heads, table, mask, sample_id(ordinal, SAMPLE_GROUP_FREQUENCY), data, samples + keys);
    if (frequency) sample_count(&frequency->stats.hits);
}

int record_samples(uint64_t *base, uint64_t layout, int fd) {
    unsigned sites = (uint16_t)(layout >> 32);
    unsigned capacity = (unsigned)(layout >> 48) + 1;
    uint64_t *written = base + (uint32_t)layout;
    uint64_t *heads = written + 1;
    SamplePacket *summary = (SamplePacket *)(void *)(heads + SAMPLE_ROLES);
    SampleCategory *categories = (SampleCategory *)(void *)(summary + sites + capacity);
    SamplePacket batch[16];
    static const SamplePacket empty_packet = {0};
    unsigned n = 0;
    for (unsigned role = 0; role < SAMPLE_ROLES; ++role) {
        SamplePacket *items = role ? summary + sites : summary;
        unsigned next = (unsigned)heads[role];
        heads[role] = 0;
        while (next) {
            unsigned index = next - 1;
            SamplePacket *packet = batch + n;
            if (index & CATEGORY_BIT) {
                SampleCategory *entry = categories + (index & ~CATEGORY_BIT);
                move_bytes(packet, &empty_packet, sizeof(*packet));
                packet->id = entry->id;
                packet->values[0] = entry->value;
                packet->stats.hits = entry->hits;
                *entry = (SampleCategory){0};
            } else {
                SamplePacket *entry = items + index;
                move_bytes(packet, entry, sizeof(*packet));
                move_bytes(entry, &empty_packet, sizeof(*entry));
            }
            next = (unsigned)(packet->id >> 32);
            packet->id &= UINT32_MAX;
            if (*written < SAMPLE_RECORDS) {
                ++*written;
                if (++n == 16) {
                    if (!write_all(fd, bytes(batch, sizeof(batch)))) return 125;
                    n = 0;
                }
            }
        }
    }
    batch[n].id = 0;
    batch[n].values[0] = 0;
    return write_all(fd, bytes(batch, (int64_t)(n * sizeof(*batch) + 16))) ? 0 : 125;
}
