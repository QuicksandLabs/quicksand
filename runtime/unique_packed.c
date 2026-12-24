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

void release_unique_whole_text(unsigned char *header) {
    release_unique_packed((PackedList){.allocation = whole_text_owner(header)});
}

void rt_drop_unique_whole_text(unsigned char **header) {
    release_unique_whole_text(*header);
    *header = NULL;
}

void rt_move_unique_whole_text(unsigned char **dst, unsigned char **src) {
    if (dst == src) return;
    release_unique_whole_text(*dst);
    *dst = *src;
    *src = NULL;
}

void rt_task_transfer_unique_text(void *out, uint64_t *packet) {
    unsigned char *header = (unsigned char *)(uintptr_t)*packet;
    if (out) rt_move_unique_whole_text(out, &header);
    else release_unique_whole_text(header);
    *packet = 0;
}

void rt_release_unique_whole_frame(const void *slots, size_t count) {
    const unsigned char *p = slots;
    for (size_t i = 0; i < count; ++i, p += sizeof(unsigned char *)) {
        unsigned char *header;
        __builtin_memcpy(&header, p, sizeof(header));
        release_unique_whole_text(header);
    }
}
