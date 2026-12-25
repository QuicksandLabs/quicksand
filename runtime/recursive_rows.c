#define QS_INLINE_HEAP_QUERY
#include "runtime.h"

/* Each self-recursive leaf is the ordinary allocation pointer/count
 * pair. Destruction walks only the proven unique tree. Pointer reversal
 * uses the first self-cell of a dying child as a temporary backlink;
 * its original first child is moved into the detached parent cell.
 * The backlink carries the parent's existing pointer, length and a
 * continuation index. No runtime ownership word, auxiliary allocation,
 * recursive machine stack, or live object's layout is added. */
static size_t child_count(const RowLayout *layout) {
    size_t count=0;
    const RowLeaf *leaves=row_leaves(layout);
    for (unsigned j=0;j<layout->slots;++j) count+=(leaves[j].shape&NATIVE_ROW_CHILD_SELF)!=0;
    return count;
}

static unsigned char *recursive_cell(PackedList list,const RowLayout *layout,size_t capacity,
                                     size_t children,size_t cursor) {
    size_t row=cursor/children, field=cursor%children;
    const RowLeaf *leaves=row_leaves(layout);
    for (unsigned j=0;j<layout->slots;++j) {
        const RowLeaf *leaf=leaves+j;
        if (!(leaf->shape&NATIVE_ROW_CHILD_SELF)) continue;
        if (!field) return list.allocation->data+
            plain_row_column(layout,capacity,row,leaf->column)+leaf->offset;
        --field;
    }
    __builtin_trap();
}
static PackedList read_recursive_cell(const unsigned char *cell) {
    PackedList list;
    __builtin_memcpy(&list,cell,sizeof(list));
    return list;
}
static void write_recursive_cell(unsigned char *cell,PackedList list) {
    __builtin_memcpy(cell,&list,sizeof(list));
}
static size_t recursive_capacity(PackedList list,const RowLayout *layout) {
    return plain_row_capacity(layout,payload_bytes(list.allocation));
}
static void drop_recursive_text_fields(PackedList list,const RowLayout *layout,size_t capacity) {
    const RowLeaf *leaves=row_leaves(layout);
    for (unsigned j=0;j<layout->slots;++j) {
        const RowLeaf *leaf=leaves+j;
        if (!(leaf->shape&NATIVE_ROW_HEADER_OWNER) || (leaf->shape&NATIVE_ROW_CHILD_SELF)) continue;
        unsigned literal=leaf->shape&NATIVE_ROW_HEADER_LITERAL_MASK;
        size_t split=literal && literal-1<list.length ? literal-1 : list.length;
        for (unsigned pass=0;pass<2;++pass) {
            size_t start=pass ? (split<list.length ? split+1 : split) : 0;
            size_t end=pass ? list.length : split;
            for (size_t k=start;k<end;++k) {
                unsigned char *header;
                const unsigned char *cell=list.allocation->data+
                    plain_row_column(layout,capacity,k,leaf->column)+leaf->offset;
                __builtin_memcpy(&header,cell,sizeof(header));
                release_unique_whole_text(header);
            }
        }
    }
}

void release_recursive_rows(PackedList list,const RowLayout *layout) {
    if (!list.allocation) return;
    _Static_assert(MAX_LENGTH<UINT32_MAX && MAX_HEAP/sizeof(PackedList)<UINT32_MAX,
                   "recursive drop continuation fits two native words");
    size_t children=child_count(layout);
    if (!children) __builtin_trap();
    Allocation *root=list.allocation;
    size_t cursor=0,capacity=recursive_capacity(list,layout);
    unsigned char *virtual_first=NULL;
    for (;;) {
        if (cursor<list.length*children) {
            unsigned char *cell=cursor==0 && list.allocation!=root ? virtual_first :
                recursive_cell(list,layout,capacity,children,cursor);
            PackedList child=read_recursive_cell(cell);
            if (!child.allocation || !child.length) {
                release_unique_packed(child);
                write_recursive_cell(cell,(PackedList){0});
                ++cursor;
                continue;
            }
            size_t child_capacity=recursive_capacity(child,layout);
            unsigned char *first=recursive_cell(child,layout,child_capacity,children,0);
            write_recursive_cell(cell,read_recursive_cell(first));
            uint64_t continuation=((uint64_t)list.length<<32)|(uint32_t)cursor;
            write_recursive_cell(first,(PackedList){list.allocation,(size_t)continuation});
            list=child;
            capacity=child_capacity;
            cursor=0;
            virtual_first=cell;
            continue;
        }
        PackedList parent={0};
        if (list.allocation!=root)
            parent=read_recursive_cell(recursive_cell(list,layout,capacity,children,0));
        drop_recursive_text_fields(list,layout,capacity);
        release_unique_packed(list);
        if (!parent.allocation) return;
        cursor=(size_t)(uint32_t)parent.length+1;
        list=(PackedList){parent.allocation,parent.length>>32};
        capacity=recursive_capacity(list,layout);
        // The parent resumes after the child it just destroyed. Its
        // virtual first child is no longer needed, even on a deep chain.
        virtual_first=NULL;
    }
}
void rt_drop_recursive_rows(PackedList *list,const RowLayout *layout) {
    release_recursive_rows(*list,layout);
    *list=(PackedList){0};
}
void rt_move_recursive_rows(PackedList *dst,PackedList *src,const RowLayout *layout) {
    if (dst==src) return;
    release_recursive_rows(*dst,layout);
    *dst=*src;
    *src=(PackedList){0};
}
int rt_new_recursive_rows(State *s,PackedList *dst,const RowLayout *layout,size_t capacity) {
    PackedList fresh={0};
    if (rt_new_unique_rows(s,&fresh,layout,capacity)) return ERROR;
    rt_move_recursive_rows(dst,&fresh,layout);
    return OK;
}
void release_recursive_or_header_rows(PackedList list,const RowLayout *layout) {
    if (native_recursive_row_layout(layout)) release_recursive_rows(list,layout);
    else release_native_header_rows(list,layout);
}
void release_recursive_collection_rows(PackedList list,const RowLayout *layout) {
    if (native_recursive_row_layout(layout)) release_recursive_rows(list,layout);
    else release_native_collection_rows(list,layout);
}
