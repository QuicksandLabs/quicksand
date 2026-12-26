#include "pages.h"
#ifdef QS_ASAN
#include <sanitizer/asan_interface.h>
#endif

_Static_assert(sizeof(Segment) <= METADATA, "segment metadata size");
_Static_assert(sizeof(Direct) == DIRECT_PREFIX, "direct allocation prefix");
_Static_assert(SEGMENT_BYTES <= SEGMENT_SIZE, "segment bounds");

size_t block_bytes(size_t payload) {
    return heap_block_bytes(payload);
}

unsigned char *map_memory(size_t size) {
    long result = linux_call(9, 0, (long)size, 3, 34, -1, 0);
#ifdef QS_ASAN
    if (result >= 0) __asan_unpoison_memory_region((void *)(uintptr_t)result, size);
#endif
    return result < 0 ? NULL : (unsigned char *)(uintptr_t)result;
}

void unmap_memory(void *base, size_t size) {
    if (!size) return;
#ifdef QS_ASAN
    __asan_unpoison_memory_region(base, size);
#endif
    linux_call(11, (long)(uintptr_t)base, (long)size, 0, 0, 0, 0);
}

bool reserve_mapping(State *s, size_t size) {
    size_t limit = 2 * (size_t)MAX_HEAP;
#ifdef QS_THREADS
    State *root = heap_root(s);
    size_t total = __atomic_load_n(&root->team_mapped, __ATOMIC_RELAXED);
    do {
        if (size > limit - total) return false;
    } while (!__atomic_compare_exchange_n(&root->team_mapped, &total, total + size, true,
                                           __ATOMIC_RELAXED, __ATOMIC_RELAXED));
    __atomic_fetch_add(&s->mapped, size, __ATOMIC_RELAXED);
#else
    if (size > limit - s->mapped) return false;
    s->mapped += size;
#endif
    return true;
}

void return_mapping(State *s, size_t size) {
#ifdef QS_THREADS
    __atomic_fetch_sub(&s->mapped, size, __ATOMIC_RELAXED);
    __atomic_fetch_sub(&heap_root(s)->team_mapped, size, __ATOMIC_RELAXED);
#else
    s->mapped -= size;
#endif
}

static bool create_segment(State *s, PageCache *cache) {
    if (!reserve_mapping(s, SEGMENT_BYTES)) return false;
    unsigned char *memory = map_memory(SEGMENT_SIZE * 2);
    if (!memory) {
        return_mapping(s, SEGMENT_BYTES);
        return false;
    }
    size_t prefix = -(uintptr_t)memory & (SEGMENT_SIZE - 1);
    unsigned char *aligned = memory + prefix;
    unmap_memory(memory, prefix);
    unmap_memory(aligned + SEGMENT_BYTES, 2 * SEGMENT_SIZE - SEGMENT_BYTES - prefix);
#ifdef QS_NUMA
    if (cache->policy && !place_mapping(aligned, SEGMENT_BYTES, cache->policy)) {
        unmap_memory(aligned, SEGMENT_BYTES);
        return_mapping(s, SEGMENT_BYTES);
        return false;
    }
#endif
    linux_call(28, (long)(uintptr_t)aligned, SEGMENT_BYTES, 14, 0, 0, 0);
    Segment *seg = (Segment *)(void *)aligned;
#ifdef QS_NUMA
    seg->origin = cache;
#endif
    seg->next = s->segments;
    seg->state = s;
    s->segments = seg;
#ifdef QS_ASAN
    __asan_poison_memory_region(aligned + METADATA, SEGMENT_BYTES - METADATA);
#endif
    for (unsigned i = PAGES; i > 0; --i) {
        Page *page = &seg->pages[i - 1];
        page->base = aligned + METADATA + (i - 1) * PAGE_SIZE;
        page->next = cache->pool;
        cache->pool = page;
    }
    return true;
}

Page *pop_page(State *root, PageCache *cache) {
#ifdef QS_NUMA
    unsigned policy = cache->policy;
    if (!policy && !root->pages.local_only) policy = local_policy();
    if (policy) {
        Reason reason = E_MEMORY;
        PageCache *zone = node_cache(root, policy, &reason);
        if (!zone && cache->policy) return NULL;
        if (!zone && reason == E_DENIED) root->pages.local_only = true;
        cache = zone ? zone : &root->pages;
    } else cache = &root->pages;
#else
    (void)cache;
    cache = &root->pages;
#endif
    if (!cache->pool && !create_segment(root, cache)) return NULL;
    Page *page = cache->pool;
    cache->pool = page->next;
    return page;
}

static void unlink_page(PageCache *s, Page *page) {
    if (page->prev) page->prev->next = page->next;
    else s->available[page->index] = page->next;
    if (page->next) page->next->prev = page->prev;
    page->next = page->prev = NULL;
}

void link_page(PageCache *s, Page *page) {
    Page **head = &s->available[page->index];
    if (*head) (*head)->prev = page;
    page->next = *head;
    *head = page;
}

static Page *new_page(State *s, PageCache *zone, unsigned index) {
    Page **cache = zone->vacant[index];
    Page *page = cache[0];
    if (page) {
        cache[0] = cache[1];
        cache[1] = NULL;
    } else {
#ifdef QS_THREADS
        page = take_page(s, zone);
#else
        page = pop_page(s, zone);
#endif
        if (!page) return NULL;
#ifdef QS_NUMA
        page->cache = zone;
#endif
        page->block = class_bytes(index);
        page->index = index;
    }
    link_page(zone, page);
    return page;
}

static Allocation *small_block(State *s, unsigned index) {
    PageCache *zone = current_cache(s);
#ifdef QS_THREADS
    if (!zone->available[index] && __atomic_load_n(&s->ready[index], __ATOMIC_RELAXED)) drain_class(s, index);
#endif
    Page *page = zone->available[index];
    if (!page) page = new_page(s, zone, index);
    if (!page) return NULL;
    Allocation *block = page->free;
    if (!block) {
        block = (Allocation *)(void *)(page->base + ALLOCATION_ALIGNMENT - sizeof(Allocation) + page->used);
        page->used += page->block;
    }
#ifdef QS_ASAN
    __asan_unpoison_memory_region(block, page->block);
#endif
    if (page->free) move_bytes(&page->free, block, sizeof(page->free));
    ++page->live;
    if (full_page(page)) unlink_page(zone, page);
    return block;
}

static Allocation *direct(State *s, unsigned char *base, size_t size) {
    Direct *block = (Direct *)(void *)base;
    block->owner = s;
    Allocation *p = (Allocation *)(void *)(base + DIRECT_PREFIX);
    p->extent = (uint32_t)(size - DIRECT_PREFIX - sizeof(Allocation));
    return p;
}

Allocation *acquire_unique(State *s, size_t bytes) {
    if (bytes > MAX_HEAP) return NULL;
    if (s->region) return s->region->take(s, bytes);
    size_t size = block_bytes(bytes);
#ifdef QS_THREADS
    if (size > DIRECT_THRESHOLD || s->heap > s->limit || size > s->limit - s->heap) drain_heap(s);
#endif
    if (s->heap > s->limit || size > s->limit - s->heap || size > MAX_HEAP) {
#ifdef QS_THREADS
        if (!s->share || !share_refill(s, size)) return NULL;
#else
        return NULL;
#endif
    }
    Allocation *p;
    if (size > DIRECT_THRESHOLD) {
        if (!reserve_mapping(s, size)) return NULL;
        unsigned char *base = map_memory(size);
        if (!base) {
            return_mapping(s, size);
            return NULL;
        }
#ifdef QS_NUMA
        unsigned policy = current_cache(s)->policy;
        if (policy && !place_mapping(base, size, policy)) {
            unmap_memory(base, size);
            return_mapping(s, size);
            return NULL;
        }
        if (!policy && !s->local_direct) {
            unsigned local = local_policy();
            if (local && !place_mapping(base, size, local)) s->local_direct = true;
        }
#endif
        if (size >= 2u << 20) linux_call(28, (long)(uintptr_t)base, (long)size, 14, 0, 0, 0);
        p = direct(s, base, size);
#ifdef QS_THREADS
        Direct *block = direct_header(p);
        block->next = s->direct;
        attach_direct(s, block);
#endif
    } else {
        p = small_block(s, class_index(size));
        if (!p) return NULL;
        p->extent = (uint32_t)(size - sizeof(Allocation));
    }
    s->heap += size;
    return p;
}

/* Only the legacy shared-allocation boundary initializes reference state.
 * Native statically owned callers neither read nor write that word. */
Allocation *acquire(State *s, size_t bytes) {
    Allocation *p = acquire_unique(s, bytes);
    if (p) p->references = 1;
    return p;
}

Allocation *grow_unique_direct(State *s, Allocation *p, size_t bytes) {
    if (s->region || !direct_block(p) || direct_header(p)->owner != s) return NULL;
    size_t old = allocated_bytes(p);
    size_t size = block_bytes(bytes);
    if (size <= old) return p;
    size_t extra = size - old;
#ifdef QS_THREADS
    if (s->heap > s->limit || extra > s->limit - s->heap) drain_heap(s);
#endif
    if (size > MAX_HEAP) return NULL;
#ifdef QS_THREADS
    if ((s->heap > s->limit || extra > s->limit - s->heap) && (!s->share || !share_refill(s, extra))) return NULL;
#else
    if (s->heap > s->limit || extra > s->limit - s->heap) return NULL;
#endif
    if (!reserve_mapping(s, extra)) return NULL;
    uint32_t managed = p->extent & MANAGED_LIST;
    uintptr_t original = (uintptr_t)direct_header(p);
    long result = linux_call(25, (long)original, (long)old, (long)size, 1, 0, 0);
    if (result < 0) {
        return_mapping(s, extra);
        return NULL;
    }
    unsigned char *base = (unsigned char *)(uintptr_t)result;
#ifdef QS_ASAN
    __asan_unpoison_memory_region(base, size);
#endif
    s->heap += extra;
    p = direct(s, base, size);
#ifdef QS_THREADS
    attach_direct(s, direct_header(p));
#endif
    p->extent |= managed;
    return p;
}

Allocation *grow_direct(State *s, Allocation *p, size_t bytes) {
    if (s->region || !direct_block(p) || !exclusive_owner(p)) return NULL;
    return grow_unique_direct(s, p, bytes);
}

void reclaim(Allocation *p) {
    if (p->extent & STACK_ALLOCATION) return;
    Region *r = allocation_region(p);
    if (r) {
        r->drop(r, p);
        return;
    }
#ifdef QS_THREADS
    if (reference_count(p) == SHARED_REFERENCES) {
        delay_reclaim(p);
        return;
    }
#endif
    reclaim_local(p);
}

void reclaim_local(Allocation *p) {
    if (p->extent & STACK_ALLOCATION) return;
    if (direct_block(p)) {
        Direct *block = direct_header(p);
        State *s = block->owner;
        size_t bytes = allocated_bytes(p);
#ifdef QS_THREADS
        detach_direct(s, block);
#endif
        s->heap -= bytes;
#ifdef QS_THREADS
        if (s->share) share_excess(s);
#endif
        return_mapping(s, bytes);
        unmap_memory(block, bytes);
        return;
    }
    Page *page = page_of(p);
#ifdef QS_THREADS
    State *s = page->owner;
#else
    Segment *seg = (Segment *)((uintptr_t)p & ~(uintptr_t)(SEGMENT_SIZE - 1));
    State *s = seg->state;
#endif
    s->heap -= page->block;
#ifdef QS_THREADS
    if (s->share) share_excess(s);
#endif
#ifdef QS_NUMA
    PageCache *zone = page->cache;
#if defined(QS_THREADS)
    if (!zone) {
#ifdef QS_ASAN
        __asan_poison_memory_region(p, page->block);
#endif
        if (!--page->live) {
            page->used = 0;
            page->free = NULL;
            return_page(s, page);
        }
        return;
    }
#endif
#else
    PageCache *zone = &s->pages;
#endif
    bool full = full_page(page);
    if (--page->live) {
        if (full) link_page(zone, page);
        move_bytes(p, &page->free, sizeof(page->free));
        page->free = p;
    } else {
        if (!full) unlink_page(zone, page);
        page->used = 0;
        page->free = NULL;
        Page **cache = zone->vacant[page->index];
        if (!cache[1]) {
            cache[1] = cache[0];
            cache[0] = page;
        } else {
            if (linux_call(28, (long)(uintptr_t)page->base, PAGE_SIZE, 8, 0, 0, 0) < 0)
                linux_call(28, (long)(uintptr_t)page->base, PAGE_SIZE, 4, 0, 0, 0);
#ifdef QS_THREADS
#ifdef QS_ASAN
            __asan_poison_memory_region(p, page->block);
#endif
            return_page(s, page);
            return;
#else
            recycle(s, page);
#endif
        }
    }
#ifdef QS_ASAN
    __asan_poison_memory_region(p, page->block);
#endif
}

void shutdown_heap(State *s) {
#ifdef QS_THREADS
    drain_heap(s);
    s->owned = NULL;
#endif
    while (s->segments) {
        Segment *next = s->segments->next;
        unmap_memory(s->segments, SEGMENT_BYTES);
        return_mapping(s, SEGMENT_BYTES);
        s->segments = next;
    }
#ifdef QS_NUMA
    close_caches(s);
#endif
    __builtin_memset(&s->pages, 0, sizeof(s->pages));
}
