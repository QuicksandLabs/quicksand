#define QS_INLINE_HEAP_QUERY
#include "runtime.h"

/* A selected header column has a fixed owning range, possibly split
 * around one statically proved immutable literal. Every other column
 * is plain data. The allocation itself has no dynamic ownership map. */
static size_t header_range_end(const RowLeaf *leaf, size_t length) {
    size_t index=leaf->shape & NATIVE_ROW_HEADER_LITERAL_MASK;
    return index && index-1<length ? index-1 : length;
}
static unsigned char *header_address(PackedList list,const RowLayout *layout,size_t capacity,
                                     size_t row,const RowLeaf *leaf) {
    return list.allocation->data+plain_row_column(layout,capacity,row,leaf->column)+leaf->offset;
}
static unsigned char *read_header(PackedList list,const RowLayout *layout,size_t capacity,
                                  size_t row,const RowLeaf *leaf) {
    unsigned char *header;
    __builtin_memcpy(&header,header_address(list,layout,capacity,row,leaf),sizeof(header));
    return header;
}
static void write_header(PackedList list,const RowLayout *layout,size_t capacity,
                         size_t row,const RowLeaf *leaf,unsigned char *header) {
    __builtin_memcpy(header_address(list,layout,capacity,row,leaf),&header,sizeof(header));
}
void release_native_header_rows(PackedList list,const RowLayout *layout) {
    if (!list.allocation) return;
    size_t capacity=plain_row_capacity(layout,payload_bytes(list.allocation));
    const RowLeaf *leaves=row_leaves(layout);
    for (unsigned j=0;j<layout->slots;++j) {
        const RowLeaf *leaf=leaves+j;
        if (!(leaf->shape & NATIVE_ROW_HEADER_OWNER)) continue;
        size_t end=header_range_end(leaf,list.length);
        for (size_t k=0;k<end;++k)
            release_unique_whole_text(read_header(list,layout,capacity,k,leaf));
        for (size_t k=end<list.length ? end+1 : end;k<list.length;++k)
            release_unique_whole_text(read_header(list,layout,capacity,k,leaf));
    }
    release_unique_packed(list);
}
void rt_drop_native_header_rows(PackedList *list,const RowLayout *layout) {
    release_native_header_rows(*list,layout);
    *list=(PackedList){0};
}
void rt_move_native_header_rows(PackedList *dst,PackedList *src,const RowLayout *layout) {
    if (dst==src) return;
    release_native_header_rows(*dst,layout);
    *dst=*src;
    *src=(PackedList){0};
}
int rt_new_native_header_rows(State *s,PackedList *dst,const RowLayout *layout,size_t capacity) {
    PackedList fresh={0};
    if (rt_new_unique_rows(s,&fresh,layout,capacity)) return ERROR;
    rt_move_native_header_rows(dst,&fresh,layout);
    return OK;
}

static int clone_header_range(State *s,PackedList dst,PackedList src,const RowLayout *layout,
                              size_t from_capacity,size_t to_capacity,const RowLeaf *leaf,size_t start,size_t end) {
    for (size_t k=start;k<end;++k) {
        unsigned char *from=read_header(src,layout,from_capacity,k,leaf), *to=NULL;
        size_t length=from ? whole_text_length(from) : 0;
        if (from && (leaf->shape & NATIVE_ROW_HEADER_WIDE ?
            rt_unique_clone_native_text16(s,&to,from+TEXT_PREFIX,length) :
            rt_unique_clone_native_text(s,&to,from+TEXT_PREFIX,length))) return ERROR;
        write_header(dst,layout,to_capacity,k,leaf,to);
    }
    return OK;
}

/* An explicit copy obtains independent header owners. First clear every
 * owning cell in the independent outer copy so any failed allocation can
 * unwind without touching any source header. Literal cells are immutable
 * and need neither a copy nor a destructor. */
int rt_clone_native_header_rows(State *s,PackedList *dst,const PackedList *src,const RowLayout *layout) {
    PackedList fresh={0};
    if (rt_clone_unique_rows(s,&fresh,src,layout)) return ERROR;
    if (fresh.length) {
        size_t from_capacity=plain_row_capacity(layout,payload_bytes(src->allocation));
        size_t to_capacity=plain_row_capacity(layout,payload_bytes(fresh.allocation));
        const RowLeaf *leaves=row_leaves(layout);
        for (unsigned j=0;j<layout->slots;++j) {
            const RowLeaf *leaf=leaves+j;
            if (!(leaf->shape & NATIVE_ROW_HEADER_OWNER)) continue;
            size_t end=header_range_end(leaf,fresh.length);
            for (size_t k=0;k<end;++k) write_header(fresh,layout,to_capacity,k,leaf,NULL);
            for (size_t k=end<fresh.length ? end+1 : end;k<fresh.length;++k)
                write_header(fresh,layout,to_capacity,k,leaf,NULL);
        }
        for (unsigned j=0;j<layout->slots;++j) {
            const RowLeaf *leaf=leaves+j;
            if (!(leaf->shape & NATIVE_ROW_HEADER_OWNER)) continue;
            size_t end=header_range_end(leaf,fresh.length);
            if (clone_header_range(s,fresh,*src,layout,from_capacity,to_capacity,leaf,0,end) ||
                clone_header_range(s,fresh,*src,layout,from_capacity,to_capacity,leaf,
                                   end<fresh.length ? end+1 : end,fresh.length)) {
                release_native_header_rows(fresh,layout);
                return ERROR;
            }
        }
    }
    rt_move_native_header_rows(dst,&fresh,layout);
    return OK;
}
