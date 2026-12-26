#include "pages.h"

#ifdef QS_THREADS

bool publish_value(Value value) {
    Allocation *p = value.owner;
    if (!p) return true;
    if (p->extent & (STACK_ALLOCATION | SCOPED_ALLOCATION)) return false;
    if (reference_count(p) & SHARED_REFERENCES) return true;
    if (p->extent & MANAGED_LIST) {
        const RowLayout *layout = managed_layout(p);
        if (layout) {
            if (!publish_rows(p, layout)) return false;
        } else {
            Value *items = (Value *)(void *)(p->data + MANAGED_PREFIX);
            size_t count = managed_count(p);
            for (size_t j = 0; j < count; ++j)
                if (!publish_value(items[j])) return false;
        }
    }
    __atomic_fetch_or(&p->references, SHARED_REFERENCES, __ATOMIC_RELEASE);
    return true;
}

void stream_lock(unsigned *word) {
    unsigned expected = 0;
    if (__atomic_compare_exchange_n(word, &expected, 1, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
    while (__atomic_exchange_n(word, 2, __ATOMIC_ACQUIRE))
        linux_call(202, (long)(uintptr_t)word, 128, 2, 0, 0, 0);
}

void stream_unlock(unsigned *word) {
    if (__atomic_exchange_n(word, 0, __ATOMIC_RELEASE) == 2)
        linux_call(202, (long)(uintptr_t)word, 129, 1, 0, 0, 0);
}

void lock_pool(State *root) {
    while (__atomic_exchange_n(&root->pool_lock, 1, __ATOMIC_ACQUIRE))
        while (__atomic_load_n(&root->pool_lock, __ATOMIC_RELAXED)) __builtin_ia32_pause();
}

void unlock_pool(State *root) {
    __atomic_store_n(&root->pool_lock, 0, __ATOMIC_RELEASE);
}

static void own_page(State *s, Page *page) {
    page->owner = s;
    page->owned_prev = NULL;
    page->owned_next = s->owned;
    if (s->owned) s->owned->owned_prev = page;
    s->owned = page;
}

void return_page(State *s, Page *page) {
    if (page->owned_prev) page->owned_prev->owned_next = page->owned_next;
    else s->owned = page->owned_next;
    if (page->owned_next) page->owned_next->owned_prev = page->owned_prev;
    page->owner = NULL;
    State *root = heap_root(s);
    lock_pool(root);
    recycle(root, page);
    unlock_pool(root);
}

Page *take_page(State *s, PageCache *cache) {
    State *root = heap_root(s);
    lock_pool(root);
    Page *page = pop_page(root, cache);
    unlock_pool(root);
    if (page) own_page(s, page);
    return page;
}

static bool push_block(Allocation **queue, Allocation *p) {
    Allocation *previous = __atomic_load_n(queue, __ATOMIC_RELAXED);
    do {
        __builtin_memcpy(p->data, &previous, sizeof(previous));
    } while (!__atomic_compare_exchange_n(queue, &previous, p, true, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED));
    return !previous;
}

void delay_reclaim(Allocation *p) {
    if (direct_block(p)) {
        push_block(&direct_header(p)->owner->pending, p);
        return;
    }
    Page *page = page_of(p);
    if (!push_block(&page->remote, p)) return;
    Page **head = page->owner->ready + page->index;
    Page *previous = __atomic_load_n(head, __ATOMIC_RELAXED);
    do {
        page->ready_next = previous;
    } while (!__atomic_compare_exchange_n(head, &previous, page, true, __ATOMIC_RELEASE, __ATOMIC_RELAXED));
}

static void drain_blocks(Allocation **queue) {
    Allocation *block = __atomic_exchange_n(queue, NULL, __ATOMIC_ACQ_REL);
    while (block) {
        Allocation *next;
        __builtin_memcpy(&next, block->data, sizeof(next));
        reclaim_local(block);
        block = next;
    }
}

void drain_class(State *s, unsigned index) {
    Page *page = __atomic_exchange_n(&s->ready[index], NULL, __ATOMIC_ACQUIRE);
    while (page) {
        Page *next = page->ready_next;
        drain_blocks(&page->remote);
        page = next;
    }
}

void drain_heap(State *s) {
    if (__atomic_load_n(&s->pending, __ATOMIC_RELAXED)) drain_blocks(&s->pending);
    for (unsigned i = 0; i < CLASS_COUNT; ++i)
        if (__atomic_load_n(&s->ready[i], __ATOMIC_RELAXED)) drain_class(s, i);
}

static void transfer_pages(State *dst, State *src) {
    Page *idle = NULL;
    Page *page = src->owned;
    while (page) {
        Page *next = page->owned_next;
        page->prev = page->next = NULL;
        if (page->live) {
            own_page(dst, page);
            PageCache *zone = &dst->pages;
#ifdef QS_NUMA
            PageCache *origin = page_origin(dst, page);
            if (!dst->root) zone = origin;
            else while (zone && zone->policy != origin->policy) zone = zone->next;
            page->cache = zone;
#endif
            if (zone && !full_page(page)) link_page(zone, page);
        } else {
            page->owner = NULL;
            page->next = idle;
            idle = page;
        }
        page = next;
    }
    if (idle) {
        State *root = heap_root(dst);
        lock_pool(root);
        while (idle) {
            Page *next = idle->next;
            recycle(root, idle);
            idle = next;
        }
        unlock_pool(root);
    }
    src->owned = NULL;
#ifdef QS_NUMA
    close_caches(src);
#endif
    __builtin_memset(&src->pages, 0, sizeof(src->pages));
}

bool adopt_heap(State *dst, State *src) {
    if (src == dst || !src->root || src->root != heap_root(dst) || src->region) return false;
    drain_heap(src);
    drain_heap(dst);
    if (src->heap && (dst->region || src->heap > available_heap(dst)) &&
        (dst->region || !dst->share || !share_refill(dst, src->heap)))
        return false;
    transfer_pages(dst, src);
    while (src->direct) {
        Direct *block = src->direct;
        src->direct = block->next;
        block->owner = dst;
        block->prev = NULL;
        block->next = dst->direct;
        attach_direct(dst, block);
    }
    dst->heap += src->heap;
    __atomic_fetch_add(&dst->mapped, src->mapped, __ATOMIC_RELAXED);
    src->heap = src->mapped = 0;
    return true;
}


enum { SHARE_CHUNK = 4096 };

static bool share_take(LimitShare *share, size_t need) {
    stream_lock(&share->lock);
    bool ok = share->left >= need;
    if (ok) share->left -= need;
    else if (share->outer) {
        size_t extra = need - share->left;
        ok = share->drawn <= share->cap && extra <= share->cap - share->drawn && share_take(share->outer, extra);
        if (ok) {
            share->drawn += extra;
            share->left = 0;
        }
    }
    stream_unlock(&share->lock);
    return ok;
}

static void share_give(LimitShare *share, size_t bytes) {
    if (!bytes) return;
    stream_lock(&share->lock);
    share->left += bytes;
    stream_unlock(&share->lock);
}

static LimitShare *share_new(State *s, Frame *frame) {
    LimitShare *share = (LimitShare *)(void *)map_memory(PAGE_SIZE);
    if (share) *share = (LimitShare){.owner = s, .frame = frame};
    return share;
}

static size_t share_left(LimitShare *share) {
    stream_lock(&share->lock);
    size_t left = share->left;
    if (share->outer && share->drawn < share->cap) {
        size_t more = share_left(share->outer);
        left += more < share->cap - share->drawn ? more : share->cap - share->drawn;
    }
    stream_unlock(&share->lock);
    return left;
}

size_t shared_heap(State *s) {
    size_t room = available_heap(s);
    return s->share && !s->region ? room + share_left(s->share) : room;
}

LimitShare *share_open(State *s, Frame *frame) {
    LimitShare *share = share_new(s, frame);
    if (!share) return NULL;
    share->left = available_heap(s);
    if (s->limit > s->heap) s->limit = s->heap;
    s->share = share;
    return share;
}

bool share_child(State *s, size_t cap) {
    LimitShare *share = share_new(s, s->frame);
    if (!share) return false;
    share_return(s);
    share->cap = cap;
    share->outer = s->share;
    s->share = share;
    return true;
}

bool share_refill(State *s, size_t size) {
    size_t room = s->limit > s->heap ? s->limit - s->heap : 0, owed = s->heap > s->limit ? s->heap - s->limit : 0;
    if (size > MAX_HEAP) return false;
    size_t need = size - room + owed, chunk = (need + SHARE_CHUNK - 1) & ~(size_t)(SHARE_CHUNK - 1);
    if (share_take(s->share, chunk)) need = chunk;
    else if (!share_take(s->share, need)) return false;
    s->limit += need;
    return true;
}

void share_return(State *s) {
    if (s->limit <= s->heap) return;
    share_give(s->share, s->limit - s->heap);
    s->limit = s->heap;
}

void share_excess(State *s) {
    if (s->limit <= s->heap || s->limit - s->heap <= 2 * SHARE_CHUNK) return;
    share_give(s->share, s->limit - s->heap - SHARE_CHUNK);
    s->limit = s->heap + SHARE_CHUNK;
}

bool share_adopt(State *dst, State *src) {
    drain_heap(src);
    size_t held = src->heap;
    dst->limit += held;
    if (adopt_heap(dst, src)) return true;
    dst->limit -= held;
    return false;
}

void share_link(LimitShare *share, ShareLink *link, void (*finish)(State *, ShareLink *)) {
    link->finish = finish;
    link->prev = NULL;
    link->next = share->tasks;
    if (share->tasks) share->tasks->prev = link;
    share->tasks = link;
}

void share_unlink(LimitShare *share, ShareLink *link) {
    if (link->prev) link->prev->next = link->next;
    else share->tasks = link->next;
    if (link->next) link->next->prev = link->prev;
    link->prev = link->next = NULL;
    link->finish = NULL;
}

void share_leave(State *s) {
    LimitShare *share = s->share;
    while (share->tasks) share->tasks->finish(s, share->tasks);
    share_return(s);
    if (share->outer) {
        share_give(share->outer, share->left);
        s->frame->previous_heap = s->heap;
    }
    s->share = share->outer;
    unmap_memory(share, PAGE_SIZE);
}

#endif
