#include "header_list_api.h"
#include "text_join_copy.h"
#include "scalar_cell.h"
#include "unicode.h"
#include "slice_layout.h"

/* A homogeneous owning text list has one pointer to the existing text
 * header per element. The compiler transfers freshly owned elements here;
 * null denotes the normal empty owning string. The cell has no value
 * descriptor, length, width or ownership tag. No element is shared. */
#include "header_list_cells.h"

void release_unique_header_list(PackedList list) {
    for (size_t j = 0; j < list.length; ++j)
        release_unique_whole_text(header_cell(list, j));
    release_unique_packed(list);
}

/* This list still has exactly two native words. Its compiler-proved
 * literal position is a constant at the destruction site, not a bit
 * stored beside an element. The ordinary length also bounds partial
 * construction on a failed allocation. */
void release_header_list_except(PackedList list, unsigned literal) {
    size_t before = list.length < literal ? list.length : literal;
    for (size_t j=0; j<before; ++j)
        release_unique_whole_text(header_cell(list,j));
    for (size_t j=(size_t)literal+1; j<list.length; ++j)
        release_unique_whole_text(header_cell(list,j));
    release_unique_packed(list);
}

void rt_drop_header_list_except(PackedList *list, unsigned literal) {
    release_header_list_except(*list,literal);
    *list=(PackedList){0};
}

void rt_move_header_list_except(PackedList *dst, PackedList *src, unsigned literal) {
    if (dst==src) return;
    release_header_list_except(*dst,literal);
    *dst=*src;
    *src=(PackedList){0};
}

int rt_new_header_list_except(State *s, PackedList *dst, unsigned capacity, unsigned literal) {
    if (capacity>MAX_LENGTH) return failure(s,E_MEMORY);
    Allocation *array=capacity ? acquire_unique(s,capacity*sizeof(unsigned char *)) : NULL;
    if (capacity && !array) return failure(s,E_MEMORY);
    release_header_list_except(*dst,literal);
    *dst=(PackedList){.allocation=array};
    return OK;
}

void rt_drop_header_list(PackedList *list) {
    release_unique_header_list(*list);
    *list = (PackedList){0};
}

void rt_move_header_list(PackedList *dst, PackedList *src) {
    if (dst == src) return;
    release_unique_header_list(*dst);
    *dst = *src;
    *src = (PackedList){0};
}

void rt_release_header_list_frame(const void *slots, size_t count) {
    const PackedList *lists = slots;
    for (size_t j = 0; j < count; ++j) release_unique_header_list(lists[j]);
}

static inline __attribute__((always_inline)) int new_header_list(State *s, PackedList *dst, unsigned capacity, bool static_cells) {
    if (capacity > MAX_LENGTH) return failure(s, E_MEMORY);
    Allocation *array = capacity ? acquire_unique(s, capacity * sizeof(unsigned char *)) : NULL;
    if (capacity && !array) return failure(s, E_MEMORY);
    if (static_cells) release_unique_packed(*dst);
    else release_unique_header_list(*dst);
    *dst = (PackedList){.allocation = array};
    return OK;
}

int rt_new_header_list(State *s, PackedList *dst, unsigned capacity) {
    return new_header_list(s, dst, capacity, false);
}

int rt_new_static_header_list(State *s, PackedList *dst, unsigned capacity) {
    return new_header_list(s, dst, capacity, true);
}

int rt_clone_header_list(State *s, PackedList *dst, const PackedList *src, unsigned width) {
    PackedList copy = {0};
    if (rt_new_header_list(s, &copy, (unsigned)src->length)) return ERROR;
    for (size_t j = 0; j < src->length; ++j) {
        unsigned char *header = header_cell(*src, j), *fresh = NULL;
        if (header) {
            size_t bytes;
            if (!checked_text_storage(whole_text_length(header), width, &bytes)) {
                release_unique_header_list(copy);
                return failure(s, E_MEMORY);
            }
            Allocation *owner = acquire_unique(s, bytes);
            if (!owner) {
                release_unique_header_list(copy);
                return failure(s, E_MEMORY);
            }
            fresh = owner->data;
            copy_join_piece(fresh, header, bytes);
        }
        header_cells(copy)[copy.length++] = fresh;
    }
    release_unique_header_list(*dst);
    *dst = copy;
    return OK;
}

/* A contiguous value snapshot owns its outer pointer array. Literal
 * headers remain immutable and shared; every selected dynamic header is
 * independently allocated. The two literal positions below are
 * compile-time arguments, never fields of the list or its elements. */
int rt_snapshot_static_headers(State *s, PackedList *dst, const PackedList *src,
                               const int64_t *bounds, unsigned flags) {
    SliceWindow range;
    Reason reason=contiguous_window((uint32_t)src->length,bounds[0],bounds[1],flags,&range);
    if (reason!=R_OK) return failure(s,reason);
    PackedList copy={0};
    if (rt_new_static_header_list(s,&copy,range.length)) return ERROR;
    if (range.length) move_bytes(header_cells(copy),header_cells(*src)+range.first,
                                 range.length*sizeof(HeaderCell));
    copy.length=range.length;
    release_unique_packed(*dst);
    *dst=copy;
    return OK;
}

static bool clone_header_range(State *s, PackedList *dst, const PackedList *src,
                               size_t start,size_t end,unsigned width) {
    for (size_t j=start;j<end;++j) {
        unsigned char *header=header_cell(*src,j), *fresh=NULL;
        if (header) {
            size_t bytes;
            if (!checked_text_storage(whole_text_length(header),width,&bytes)) return false;
            Allocation *owner=acquire_unique(s,bytes);
            if (!owner) return false;
            fresh=owner->data;
            copy_join_piece(fresh,header,bytes);
        }
        header_cells(*dst)[dst->length++]=fresh;
    }
    return true;
}

int rt_snapshot_owned_headers(State *s, PackedList *dst, const PackedList *src,
                              const int64_t *bounds,unsigned flags,unsigned literals) {
    SliceWindow range;
    Reason reason=contiguous_window((uint32_t)src->length,bounds[0],bounds[1],flags,&range);
    if (reason!=R_OK) return failure(s,reason);
    unsigned source_position=literals&255u,result_position=literals>>8;
    unsigned source_literal=source_position ? source_position-1u : UINT32_MAX;
    unsigned result_literal=result_position ? result_position-1u : UINT32_MAX;
    size_t first=range.first,end=first+range.length;
    bool include=source_literal>=first && source_literal<end;
    unsigned width=text_width(element(instruction_type(flags)));
    PackedList copy={0};
    if (rt_new_header_list(s,&copy,range.length)) return ERROR;
    size_t split=include ? source_literal : end;
    if (!clone_header_range(s,&copy,src,first,split,width)) {
        release_unique_header_list(copy);
        return failure(s,E_MEMORY);
    }
    if (include) {
        header_cells(copy)[copy.length++]=header_cell(*src,split);
        if (!clone_header_range(s,&copy,src,split+1,end,width)) {
            release_header_list_except(copy,(unsigned)(split-first));
            return failure(s,E_MEMORY);
        }
    }
    if (result_literal==UINT32_MAX) release_unique_header_list(*dst);
    else release_header_list_except(*dst,result_literal);
    *dst=copy;
    return OK;
}

int rt_push_static_header_list(State *s, PackedList *dst, unsigned char *source) {
    if (reserve_unique_packed(s, dst, 1, sizeof(source))) return ERROR;
    header_cells(*dst)[dst->length] = source;
    ++dst->length;
    return OK;
}

int rt_push_header_list(State *s, PackedList *dst, unsigned char **source) {
    if (reserve_unique_packed(s, dst, 1, sizeof(*source))) return ERROR;
    header_cells(*dst)[dst->length] = *source;
    ++dst->length;
    *source = NULL;
    return OK;
}

int rt_set_header_list(State *s, PackedList *dst, unsigned char **source, uint64_t index, unsigned flags) {
    uint32_t position;
    if (!scalar_mutation_index((uint32_t)dst->length, index, flags & RELATIVE, false, &position))
        return failure(s, P_INDEX);
    HeaderCell *cell = header_cells(*dst) + position;
    release_unique_whole_text(*cell);
    *cell = *source;
    *source = NULL;
    return OK;
}

static inline __attribute__((always_inline)) int join_headers(State *s, unsigned char **dst,
       const PackedList *list, const unsigned char *separator, size_t separator_length, size_t width, bool unique) {
    size_t length = 0;
    for (size_t j = 0; j < list->length; ++j) {
        if (j && !checked_text_length(length, separator_length, &length)) return failure(s, E_MEMORY);
        if (!checked_text_length(length, whole_text_length(header_cell(*list, j)), &length))
            return failure(s, E_MEMORY);
    }
    size_t bytes;
    if (!checked_text_storage(length, width, &bytes)) return failure(s, E_MEMORY);
    Allocation *fresh = unique ? acquire_unique(s, bytes) : acquire(s, bytes);
    if (!fresh) return failure(s, E_MEMORY);
    unsigned char *out = fresh->data, *p = whole_text_chars(out);
    for (size_t j = 0; j < list->length; ++j) {
        if (j && separator_length) {
            copy_join_piece(p, separator, separator_length * width);
            p += separator_length * width;
        }
        unsigned char *header = header_cell(*list, j);
        size_t n = whole_text_length(header) * width;
        if (n) copy_join_piece(p, whole_text_chars(header), n);
        p += n;
    }
    __builtin_memcpy(out, &length, TEXT_PREFIX);
    if (width == 2) store_unit16(p, 0);
    else *p = 0;
    release_whole_text_selected(*dst, unique);
    *dst = out;
    return OK;
}

#define HEADER_JOIN(name, width, unique) \
int name(State *s, unsigned char **dst, const PackedList *list, const unsigned char *separator, size_t length) { \
    return join_headers(s, dst, list, separator, length, width, unique); \
}
HEADER_JOIN(rt_join_header_list, 1, false)
HEADER_JOIN(rt_join_header_list16, 2, false)
HEADER_JOIN(rt_join_unique_header_list, 1, true)
HEADER_JOIN(rt_join_unique_header_list16, 2, true)


/* Native simulation/formatting consumes a read-only header packet and
 * allocates only the final rendered string, including its punctuation. */
static inline __attribute__((always_inline)) int format_headers(State *s,unsigned char **dst,const PackedList *list,bool wide) {
    size_t length=2;
    for (size_t j=0;j<list->length;++j) {
        unsigned char *header=header_cell(*list,j);
        size_t n=whole_text_length(header);
        if (wide) {
            n=from_utf16(NULL,whole_text_chars(header),n,false);
            if (n==SIZE_MAX) return failure(s,E_ENCODING);
        }
        if (j && !checked_text_length(length,2,&length)) return failure(s,E_MEMORY);
        if (!checked_text_length(length,n,&length)) return failure(s,E_MEMORY);
    }
    size_t bytes;
    if (!checked_text_storage(length,1,&bytes)) return failure(s,E_MEMORY);
    Allocation *fresh=acquire_unique(s,bytes);
    if (!fresh) return failure(s,E_MEMORY);
    unsigned char *header=fresh->data,*out=whole_text_chars(header);
    *out++='[';
    for (size_t j=0;j<list->length;++j) {
        if (j) {*out++=',';*out++=' ';}
        unsigned char *part=header_cell(*list,j);
        size_t n=whole_text_length(part);
        if (wide) out+=from_utf16(out,whole_text_chars(part),n,false);
        else if (n) {copy_join_piece(out,whole_text_chars(part),n); out+=n;}
    }
    *out++=']';*out=0;
    __builtin_memcpy(header,&length,TEXT_PREFIX);
    release_unique_whole_text(*dst);
    *dst=header;
    return OK;
}
int rt_format_unique_header_list(State *s,unsigned char **dst,const PackedList *list) {
    return format_headers(s,dst,list,false);
}
int rt_format_unique_header_list16(State *s,unsigned char **dst,const PackedList *list) {
    return format_headers(s,dst,list,true);
}
