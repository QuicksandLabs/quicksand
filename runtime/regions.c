#include "runtime.h"
#ifdef QS_ASAN
#include <sanitizer/asan_interface.h>
#endif

enum {
    MIN_ORDER = POOL_MIN_ORDER, MAX_ORDER = POOL_MAX_ORDER, MIN_BLOCK = 1 << MIN_ORDER,
    ARENA_CHUNK = 16384, REGION_DEPTH = 16
};

typedef struct Hole {
    struct Hole *next;
    uint32_t references, bytes;
    struct Hole *prev;
} Hole;

typedef struct {
    Region allocator;
    Region *parent;
    Allocation *storage, *chunks;
    unsigned char *area;
    size_t available, count;
    unsigned depth;
    bool pool, retired;
    Hole *bins[];
} Storage;

_Static_assert(sizeof(Storage) == REGION_HEADER, "region header size");
_Static_assert(sizeof(Hole) <= MIN_BLOCK, "free block linkage");
_Static_assert(offsetof(Hole, references) == sizeof(Region *), "free block tag");
_Static_assert(sizeof(Region *) + sizeof(Allocation) == ALLOCATION_ALIGNMENT, "allocation prefix");
_Static_assert((1u << MAX_ORDER) == MAX_HEAP, "pool ceiling");

static size_t rounded(size_t n) {
    return (n + ALLOCATION_ALIGNMENT - 1) & ~(size_t)(ALLOCATION_ALIGNMENT - 1);
}

static void link_hole(Storage *r, unsigned index, unsigned char *at) {
    Hole *hole = (Hole *)(void *)at;
    unsigned bytes = 1u << index;
#ifdef QS_ASAN
    __asan_unpoison_memory_region(at, sizeof(Hole));
    __asan_poison_memory_region(at + sizeof(Hole), bytes - sizeof(Hole));
#endif
    Hole **head = &r->bins[index - MIN_ORDER];
    *hole = (Hole){.next = *head, .bytes = bytes};
    if (*head) (*head)->prev = hole;
    *head = hole;
}

static void unlink_hole(Storage *r, unsigned index, Hole *hole) {
    if (hole->prev) hole->prev->next = hole->next;
    else r->bins[index - MIN_ORDER] = hole->next;
    if (hole->next) hole->next->prev = hole->prev;
}

static void seed_pool(Storage *r) {
    for (unsigned i = 0; i <= MAX_ORDER - MIN_ORDER; ++i) r->bins[i] = NULL;
    size_t offset = 0;
    for (unsigned i = MAX_ORDER; i >= MIN_ORDER; --i) {
        if (r->available & (1u << i)) {
            link_hole(r, i, r->area + offset);
            offset += 1u << i;
        }
    }
}

static unsigned char *take_pool(Storage *r, unsigned index) {
    unsigned i = index;
    while (i <= MAX_ORDER && !r->bins[i - MIN_ORDER]) ++i;
    if (i > MAX_ORDER) return NULL;
    Hole *hole = r->bins[i - MIN_ORDER];
    unlink_hole(r, i, hole);
    unsigned char *base = (unsigned char *)(void *)hole;
    while (i > index) {
        --i;
        link_hole(r, i, base + (1u << i));
    }
    return base;
}

static void give_pool(Storage *r, Allocation *p) {
    size_t bytes = allocated_bytes(p);
    r->allocator.used -= bytes;
    size_t offset = (size_t)((unsigned char *)(void *)p - sizeof(Region *) - r->area);
    unsigned i = pool_order(bytes);
    while (i < MAX_ORDER) {
        size_t sibling = offset ^ bytes;
        if (sibling + bytes > r->available) break;
        unsigned char *base = r->area + sibling;
        uint32_t marker[2];
        move_bytes(marker, base + sizeof(Region *), sizeof(marker));
        if (marker[0] || marker[1] != bytes) break;
        unlink_hole(r, i, (Hole *)(void *)base);
        if (sibling < offset) offset = sibling;
        bytes *= 2;
        ++i;
    }
    link_hole(r, i, r->area + offset);
}

static size_t reservation(Region *parent, size_t payload) {
    if (!parent) return block_bytes(payload);
    if (((Storage *)parent)->pool) return (size_t)1 << pool_order(payload + ALLOCATION_ALIGNMENT);
    return rounded(payload) + ALLOCATION_ALIGNMENT;
}

static bool extend_arena(State *s, Storage *r, size_t needed) {
    size_t room = available_heap(s);
    if (r->available > room) return false;
    room -= r->available;
    size_t minimum = needed + ALLOCATION_ALIGNMENT;
    size_t wanted = ARENA_CHUNK - sizeof(Allocation);
    if (wanted < minimum) wanted = minimum;
    Allocation *block = NULL;
    s->region = r->parent;
    while (!block) {
        if (reservation(r->parent, wanted) <= room) block = acquire(s, wanted);
        if (wanted == minimum) break;
        wanted = minimum;
    }
    s->region = &r->allocator;
    if (!block) return false;
    move_bytes(block->data, &r->chunks, sizeof(r->chunks));
    r->chunks = block;
    r->area = block->data + ALLOCATION_ALIGNMENT;
    size_t span = (payload_bytes(block) - ALLOCATION_ALIGNMENT) & ~(size_t)(ALLOCATION_ALIGNMENT - 1);
    r->allocator.used += r->available + allocated_bytes(block) - span;
    r->available = span;
#ifdef QS_ASAN
    __asan_poison_memory_region(r->area, span);
#endif
    return true;
}

static Allocation *take_region(State *s, size_t payload) {
    if (payload > MAX_HEAP - ALLOCATION_ALIGNMENT) return NULL;
    Storage *r = (Storage *)s->region;
    size_t bytes = reservation(s->region, payload);
    if (bytes > available_heap(s)) return NULL;
    unsigned char *base;
    if (r->pool) {
        base = take_pool(r, pool_order(bytes));
        if (!base) return NULL;
    } else {
        if (bytes > r->available && !extend_arena(s, r, bytes)) return NULL;
        base = r->area;
        r->area += bytes;
        r->available -= bytes;
    }
#ifdef QS_ASAN
    __asan_unpoison_memory_region(base, bytes);
#endif
    move_bytes(base, &s->region, sizeof(s->region));
    r->allocator.used += bytes;
    ++r->count;
    Allocation *p = (Allocation *)(void *)(base + sizeof(Region *));
    p->references = 1;
    p->extent = (uint32_t)(bytes - ALLOCATION_ALIGNMENT) | SCOPED_ALLOCATION;
    return p;
}

static void free_region(Storage *r) {
    while (r->chunks) {
        Allocation *block = r->chunks;
        move_bytes(&r->chunks, block->data, sizeof(r->chunks));
        reclaim(block);
    }
    reclaim(r->storage);
}

static void drop_region(Region *region, Allocation *p) {
    Storage *r = (Storage *)region;
    if (r->pool) give_pool(r, p);
#ifdef QS_ASAN
    else __asan_poison_memory_region((unsigned char *)(void *)p - sizeof(Region *), allocated_bytes(p));
#endif
    if (!--r->count && r->retired) free_region(r);
}

static int finish_region(State *s, Value *unused, Value *meta) {
    (void)unused;
    Storage *r = (Storage *)(uintptr_t)meta->bits;
    s->region = r->parent;
    r->retired = true;
    if (!r->count) free_region(r);
    return OK;
}

int enter_region(State *s, Value *node, Value *meta, unsigned kind, uint64_t capacity) {
    unsigned depth = s->region ? ((Storage *)s->region)->depth + 1 : 1;
    if (depth > REGION_DEPTH || capacity > MAX_HEAP) return failure(s, E_MEMORY);
    bool pool = kind == SCOPE_POOL;
    size_t prefix = pool ? pool_prefix() : rounded(sizeof(Storage));
    Allocation *storage = acquire(s, prefix + (pool ? (size_t)capacity : 0));
    if (!storage) return failure(s, E_MEMORY);
    Storage *r = (Storage *)(void *)storage->data;
    *r = (Storage){.allocator = {0, pool ? capacity : MAX_HEAP, take_region, drop_region},
                   .parent = s->region, .depth = depth, .pool = pool, .storage = storage};
    if (pool) {
        r->area = storage->data + prefix;
        r->available = (size_t)capacity & ~(size_t)(MIN_BLOCK - 1);
        seed_pool(r);
    }
    *meta = number((uintptr_t)r);
    s->region = &r->allocator;
    rt_track(s, node, meta, finish_region);
    return OK;
}
