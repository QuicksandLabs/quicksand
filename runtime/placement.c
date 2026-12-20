#include "pages.h"

#ifdef QS_NUMA

enum {
    CACHE_MAPPING = 4096, MPOL_BIND = 2, MPOL_INTERLEAVE = 3, MPOL_F_MEMS_ALLOWED = 4,
    SYS_MBIND = 237, SYS_GET_MEMPOLICY = 239, SYS_GETCPU = 309
};

_Static_assert(sizeof(PageCache) <= CACHE_MAPPING, "node page cache size");
_Static_assert(NUMA_NODES % 64 == 0, "node mask size");

unsigned local_policy(void) {
    unsigned node = 0;
    return !linux_call(SYS_GETCPU, 0, (long)(uintptr_t)&node, 0, 0, 0, 0) && node < NUMA_NODES ?
           NUMA_BIND + node : NUMA_LOCAL;
}

bool place_mapping(void *base, size_t bytes, unsigned policy) {
    uint64_t mask[NUMA_NODES / 64] = {0};
    unsigned mode = MPOL_BIND;
    if (policy == NUMA_INTERLEAVE) {
        mode = MPOL_INTERLEAVE;
        if (linux_call(SYS_GET_MEMPOLICY, 0, (long)(uintptr_t)mask, NUMA_NODES + 1, 0, MPOL_F_MEMS_ALLOWED, 0))
            return false;
    } else {
        unsigned node = policy - NUMA_BIND;
        if (node >= NUMA_NODES) return false;
        mask[node >> 6] = UINT64_C(1) << (node & 63);
    }
    return !linux_call(SYS_MBIND, (long)(uintptr_t)base, (long)bytes, mode, (long)(uintptr_t)mask, NUMA_NODES + 1, 0);
}

PageCache *node_cache(State *s, unsigned policy, Reason *error) {
    for (PageCache *c = &s->pages; c; c = c->next)
        if (c->policy == policy) return c;
    *error = E_MEMORY;
    if (!reserve_mapping(s, CACHE_MAPPING)) return NULL;
    unsigned char *memory = map_memory(CACHE_MAPPING);
    if (!memory || !place_mapping(memory, CACHE_MAPPING, policy)) {
        if (memory) {
            *error = E_DENIED;
            unmap_memory(memory, CACHE_MAPPING);
        }
        return_mapping(s, CACHE_MAPPING);
        return NULL;
    }
    PageCache *cache = (PageCache *)(void *)memory;
    cache->policy = policy;
    cache->next = s->pages.next;
    s->pages.next = cache;
    return cache;
}

void close_caches(State *s) {
    s->placement = NULL;
    while (s->pages.next) {
        PageCache *c = s->pages.next;
        s->pages.next = c->next;
        unmap_memory(c, CACHE_MAPPING);
        return_mapping(s, CACHE_MAPPING);
    }
}

static int restore_placement(State *s, Value *unused, Value *meta) {
    (void)unused;
    s->placement = (PageCache *)(uintptr_t)meta->bits;
    return OK;
}

PageCache *placement_cache(State *s, unsigned policy, Reason *error) {
    if (!policy) {
        *error = E_DENIED;
        return NULL;
    }
#ifdef QS_THREADS
    if (!s->root) lock_pool(s);
#endif
    PageCache *cache = node_cache(s, policy, error);
#ifdef QS_THREADS
    if (!s->root) unlock_pool(s);
#endif
    return cache;
}

int rt_numa_enter(State *s, Value *node, Value *arg, Value *meta, unsigned kind) {
    if (s->region || s->request || s->authority || (kind == SCOPE_NODE && arg->bits >= NUMA_NODES))
        return failure(s, E_DENIED);
    unsigned policy = kind == SCOPE_NODE ? NUMA_BIND + (unsigned)arg->bits : NUMA_INTERLEAVE;
    Reason reason;
    PageCache *cache = placement_cache(s, policy, &reason);
    if (!cache) return failure(s, reason);
    *meta = number((uintptr_t)s->placement);
    s->placement = cache;
    rt_track(s, node, meta, restore_placement);
    return OK;
}

#endif
