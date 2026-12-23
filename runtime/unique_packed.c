#include "pages.h"

void release_unique_packed(PackedList list) {
    Allocation *owner = list.allocation;
    if (!owner || (owner->extent & STACK_ALLOCATION)) return;
    Region *region = allocation_region(owner);
    if (region) region->drop(region, owner);
    else reclaim_local(owner);
}

void rt_drop_unique_packed(PackedList *list) {
    release_unique_packed(*list);
    *list = (PackedList){0};
}

void rt_move_unique_packed(PackedList *dst, PackedList *src) {
    if (dst == src) return;
    release_unique_packed(*dst);
    *dst = *src;
    *src = (PackedList){0};
}

void rt_release_unique_packed_frame(const void *slots, size_t count) {
    const unsigned char *p = slots;
    for (size_t i = 0; i < count; ++i, p += sizeof(PackedList)) {
        Allocation *owner;
        __builtin_memcpy(&owner, p, sizeof(owner));
        release_unique_packed((PackedList){.allocation = owner});
    }
}
