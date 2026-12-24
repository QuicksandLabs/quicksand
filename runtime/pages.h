#ifndef QS_PAGES_H
#define QS_PAGES_H

#include "runtime.h"

struct Page {
    Page *next, *prev;
    Allocation *free;
    unsigned char *base;
    unsigned used, live, block, index;
#ifdef QS_NUMA
    PageCache *cache;
#endif
#ifdef QS_THREADS
    State *owner;
    Page *owned_next, *owned_prev, *ready_next;
    Allocation *remote;
#endif
};

struct Segment {
    Segment *next;
    State *state;
#ifdef QS_NUMA
    PageCache *origin;
#endif
    Page pages[PAGES];
};

struct Direct {
    State *owner;
#ifdef QS_THREADS
    Direct *prev, *next;
#endif
};

static inline Page *page_of(const Allocation *p) {
    uintptr_t address = (uintptr_t)p;
    Segment *segment = (Segment *)(address & ~(uintptr_t)(SEGMENT_SIZE - 1));
    return segment->pages + ((address & (SEGMENT_SIZE - 1)) - METADATA) / PAGE_SIZE;
}

static inline Direct *direct_header(Allocation *p) {
    return (Direct *)(void *)((unsigned char *)(void *)p - DIRECT_PREFIX);
}

static inline bool full_page(Page *page) {
    return !page->free && page->used + page->block > PAGE_SIZE - ALLOCATION_ALIGNMENT;
}

static inline PageCache *current_cache(State *s) {
#ifdef QS_NUMA
    if (s->placement) return s->placement;
#endif
    return &s->pages;
}

static inline PageCache *page_origin(State *root, Page *page) {
#ifdef QS_NUMA
    (void)root;
    return ((Segment *)((uintptr_t)page->base & ~(uintptr_t)(SEGMENT_SIZE - 1)))->origin;
#else
    (void)page;
    return &root->pages;
#endif
}

static inline void recycle(State *root, Page *page) {
    PageCache *pool = page_origin(root, page);
#ifdef QS_NUMA
    page->cache = NULL;
#endif
    page->next = pool->pool;
    pool->pool = page;
}

unsigned char *map_memory(size_t size);
void unmap_memory(void *base, size_t size);
bool reserve_mapping(State *s, size_t size);
void return_mapping(State *s, size_t size);
Page *pop_page(State *root, PageCache *cache);
void link_page(PageCache *cache, Page *page);
void reclaim_local(Allocation *p);

/* An object placed at the start of an allocator payload needs no
 * separate owner/back-pointer. Used only by unique internal objects that
 * have a known allocation, not borrowed or interior pointers. */
static inline Allocation *allocation_of_payload(void *payload) {
    return (Allocation *)((unsigned char *)payload - offsetof(Allocation, data));
}


#ifdef QS_NUMA
int rt_numa_enter(State *s, Value *node, Value *arg, Value *meta, unsigned kind);
PageCache *node_cache(State *s, unsigned policy, Reason *error);
PageCache *placement_cache(State *s, unsigned policy, Reason *error);
unsigned local_policy(void);
bool place_mapping(void *base, size_t bytes, unsigned policy);
void close_caches(State *s);
#endif

#ifdef QS_THREADS
void lock_pool(State *root);
void unlock_pool(State *root);
Page *take_page(State *s, PageCache *cache);
void return_page(State *s, Page *page);
void drain_class(State *s, unsigned index);
void delay_reclaim(Allocation *p);

static inline void attach_direct(State *s, Direct *block) {
    if (block->next) block->next->prev = block;
    if (block->prev) block->prev->next = block;
    else s->direct = block;
}

static inline void detach_direct(State *s, Direct *block) {
    if (block->next) block->next->prev = block->prev;
    if (block->prev) block->prev->next = block->next;
    else s->direct = block->next;
}
#endif

#endif
