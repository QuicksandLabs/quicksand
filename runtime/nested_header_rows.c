#include "header_list_api.h"
#include "nested_list_api.h"
#include "nested_list_cells.h"

/* Every outer cell is the ordinary two-word native child owner. A
 * compile-time descriptor selects homogeneous child cleanup or one
 * exceptional fixed child position. No child stores a mode or tag. */
static void release_child(PackedList child,unsigned mode) {
    if (mode==NATIVE_CHILD_HEADER_STATIC) release_unique_packed(child);
    else if (mode==NATIVE_CHILD_HEADER_OWNED) release_unique_header_list(child);
    else release_header_list_except(child,mode-NATIVE_CHILD_HEADER_PATTERN_BASE);
}
static void release_children(PackedList list,size_t start,size_t end,unsigned mode) {
    for (size_t j=start;j<end;++j) {
        NestedCell cell=nested_cells(list)[j];
        release_child((PackedList){cell.allocation,cell.length},mode);
    }
}
void release_nested_header_rows(PackedList list,const RowLayout *layout) {
    if (!list.allocation) return;
    uint32_t shape=row_leaves(layout)[0].shape;
    unsigned special=nested_header_special_position(shape),normal=nested_header_default_mode(shape);
    size_t split=special && special-1<list.length ? special-1 : list.length;
    release_children(list,0,split,normal);
    if (split<list.length) {
        release_children(list,split,split+1,nested_header_special_mode(shape));
        release_children(list,split+1,list.length,normal);
    }
    release_unique_packed(list);
}
void release_native_collection_rows(PackedList list,const RowLayout *layout) {
    if (native_nested_header_layout(layout)) release_nested_header_rows(list,layout);
    else release_native_header_rows(list,layout);
}
void rt_drop_nested_header_rows(PackedList *list,const RowLayout *layout) {
    release_nested_header_rows(*list,layout);
    *list=(PackedList){0};
}
void rt_move_nested_header_rows(PackedList *dst,PackedList *src,const RowLayout *layout) {
    if (dst==src) return;
    release_nested_header_rows(*dst,layout);
    *dst=*src;
    *src=(PackedList){0};
}
int rt_new_nested_header_rows(State *s,PackedList *dst,const RowLayout *layout,unsigned capacity) {
    PackedList fresh={0};
    if (rt_new_unique_rows(s,&fresh,layout,capacity)) return ERROR;
    rt_move_nested_header_rows(dst,&fresh,layout);
    return OK;
}
int rt_clone_nested_header_rows(State *s,PackedList *dst,const PackedList *src,const RowLayout *layout) {
    PackedList fresh={0};
    if (rt_new_unique_rows(s,&fresh,layout,src->length)) return ERROR;
    uint32_t shape=row_leaves(layout)[0].shape;
    bool wide=(shape & NATIVE_ROW_HEADER_WIDE)!=0;
    for (size_t j=0;j<src->length;++j) {
        NestedCell cell=nested_cells(*src)[j];
        PackedList child={cell.allocation,cell.length},copy={0};
        unsigned mode=nested_header_mode_at(shape,j);
        int result;
        if (mode==NATIVE_CHILD_HEADER_STATIC) result=rt_clone_unique_packed(s,&copy,&child,LIST|U64);
        else if (mode==NATIVE_CHILD_HEADER_OWNED) result=rt_clone_header_list(s,&copy,&child,wide ? 2 : 1);
        else {
            unsigned literal=mode-NATIVE_CHILD_HEADER_PATTERN_BASE+1;
            const int64_t bounds[2]={0,0};
            result=rt_snapshot_owned_headers(s,&copy,&child,bounds,LIST|(wide ? UTF16 : STR)|OMIT_START|OMIT_END,
                                              literal|(literal<<8));
        }
        if (result) {
            release_nested_header_rows(fresh,layout);
            return ERROR;
        }
        nested_cells(fresh)[fresh.length++]=(NestedCell){copy.allocation,copy.length};
    }
    rt_move_nested_header_rows(dst,&fresh,layout);
    return OK;
}
