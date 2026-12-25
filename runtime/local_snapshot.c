#include "local_snapshot.h"
#include "borrowed_layout.h"

/* Local scalar-list snapshots borrow the exact source data span selected
 * by compilation. The source's owner is not consulted or retained. */
int rt_view_borrowed_words(State *s, BorrowedSpan *dst, const unsigned char *data, size_t length,
                           const int64_t *bounds, unsigned flags) {
    unsigned width = element_bytes(element(instruction_type(flags)));
    BorrowedWindow window;
    Reason reason = borrowed_contiguous_window((uint32_t)length, bounds[0], bounds[1], flags,
                                                (int32_t)width, &window);
    if (reason != R_OK) return failure(s, reason);
    if (window.offset) data += window.offset;
    *dst = (BorrowedSpan){data, window.length};
    return OK;
}

/* Compilation selected an independent snapshot at slice formation.
 * Allocate one unique contiguous payload, never retain or relocate the
 * source owner. On failure the destination and source remain unchanged. */
int rt_snapshot_unique_span(State *s, PackedList *dst, const unsigned char *data, size_t length,
                             const int64_t *bounds, unsigned flags) {
    SliceWindow window;
    Reason reason = contiguous_window((uint32_t)length, bounds[0], bounds[1], flags, &window);
    if (reason != R_OK) return failure(s, reason);
    unsigned width = element_bytes(element(instruction_type(flags)));
    size_t bytes = (size_t)window.length * width;
    Allocation *owner = bytes ? acquire_unique(s, bytes) : NULL;
    if (bytes && !owner) return failure(s, E_MEMORY);
    if (bytes) move_bytes(owner->data, data + (size_t)window.first * width, bytes);
    release_unique_packed(*dst);
    *dst = (PackedList){owner, window.length};
    return OK;
}


/* The compiler proves that both homes are distinct unique owners and
 * that the source is dead on success. Validate before changing either
 * home; a failed range calculation leaves the original owners intact. */
int rt_take_unique_range(State *s, PackedList *dst, PackedList *src,
                         const int64_t *bounds, unsigned flags) {
    SliceWindow window;
    Reason reason=contiguous_window((uint32_t)src->length,bounds[0],bounds[1],flags,&window);
    if (reason!=R_OK) return failure(s,reason);
    unsigned width=element_bytes(element(instruction_type(flags)));
    Allocation *owner=src->allocation;
    if (window.length) {
        if (window.first)
            move_bytes(owner->data,owner->data+(size_t)window.first*width,(size_t)window.length*width);
    } else {
        release_unique_packed(*src);
        owner=NULL;
    }
    *src=(PackedList){0};
    release_unique_packed(*dst);
    *dst=(PackedList){owner,window.length};
    return OK;
}
