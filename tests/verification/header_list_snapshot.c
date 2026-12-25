#include "../../runtime/header_list.c"
#include <assert.h>

#ifndef HEADER_SNAPSHOT_FAILURE
#define HEADER_SNAPSHOT_FAILURE 3
#endif
enum { SOURCE, OLD, NEW, CELLS=3 };
static _Alignas(uintptr_t) unsigned char outer_storage[3][sizeof(Allocation)+CELLS*sizeof(HeaderCell)];
static _Alignas(uintptr_t) unsigned char inner_storage[3][2][sizeof(Allocation)+TEXT_PREFIX+4];
static _Alignas(uintptr_t) unsigned char immortal[TEXT_PREFIX+2];
static unsigned outer_drops[3],child_drops[3][2],attempts;
static Allocation *outer(unsigned n) { return (Allocation *)(void *)outer_storage[n]; }
static Allocation *inner(unsigned n,unsigned j) { return (Allocation *)(void *)inner_storage[n][j]; }

int rt_fail_code(State *s,Reason reason) {
    (void)s;
    assert(reason==E_MEMORY);
    return ERROR;
}
Allocation *acquire_unique(State *s,size_t bytes) {
    (void)s;
    unsigned n=attempts++;
    assert(n<3);
    assert(bytes==(n ? TEXT_PREFIX+n+1 : CELLS*sizeof(HeaderCell)));
    if (n==HEADER_SNAPSHOT_FAILURE) return NULL;
    return n ? inner(NEW,n-1) : outer(NEW);
}
static void drop_outer(unsigned n) { assert(!outer_drops[n]); ++outer_drops[n]; }
static void drop_inner(unsigned n,unsigned j) { assert(!child_drops[n][j]); ++child_drops[n][j]; }
void release_unique_packed(PackedList list) {
    if (!list.allocation) return;
    if (list.allocation==outer(SOURCE)) drop_outer(SOURCE);
    else if (list.allocation==outer(OLD)) drop_outer(OLD);
    else if (list.allocation==outer(NEW)) drop_outer(NEW);
    else assert(false);
}
void release_unique_whole_text(unsigned char *header) {
    if (!header) return;
    if (header==inner(SOURCE,0)->data) drop_inner(SOURCE,0);
    else if (header==inner(SOURCE,1)->data) drop_inner(SOURCE,1);
    else if (header==inner(OLD,0)->data) drop_inner(OLD,0);
    else if (header==inner(NEW,0)->data) drop_inner(NEW,0);
    else if (header==inner(NEW,1)->data) drop_inner(NEW,1);
    else assert(false);
}
static void initialize(unsigned char *data,size_t length) {
    __builtin_memcpy(data,&length,TEXT_PREFIX);
    for (size_t j=0;j<length;++j) data[TEXT_PREFIX+j]=(unsigned char)(j+1);
    data[TEXT_PREFIX+length]=0;
}
int main(void) {
    PackedList source={outer(SOURCE),CELLS},dest={outer(OLD),1};
    initialize(inner(SOURCE,0)->data,1);
    initialize(inner(SOURCE,1)->data,2);
    initialize(inner(OLD,0)->data,1);
    initialize(immortal,1);
    header_cells(source)[0]=inner(SOURCE,0)->data;
    header_cells(source)[1]=immortal;
    header_cells(source)[2]=inner(SOURCE,1)->data;
    header_cells(dest)[0]=inner(OLD,0)->data;
    int64_t bounds[]={0,0};
    int result=rt_snapshot_owned_headers(NULL,&dest,&source,bounds,LIST|STR|OMIT_START|OMIT_END,2u|(2u<<8));
    assert(source.allocation==outer(SOURCE) && source.length==CELLS);
    assert(!outer_drops[SOURCE] && !child_drops[SOURCE][0] && !child_drops[SOURCE][1]);
    assert(header_cell(source,0)==inner(SOURCE,0)->data && header_cell(source,1)==immortal &&
           header_cell(source,2)==inner(SOURCE,1)->data);
    if (HEADER_SNAPSHOT_FAILURE!=3) {
        assert(result==ERROR && dest.allocation==outer(OLD) && dest.length==1);
        assert(header_cell(dest,0)==inner(OLD,0)->data && !outer_drops[OLD] && !child_drops[OLD][0]);
        assert(outer_drops[NEW]==(HEADER_SNAPSHOT_FAILURE!=0));
        assert(child_drops[NEW][0]==(HEADER_SNAPSHOT_FAILURE==2) && !child_drops[NEW][1]);
    } else {
        assert(result==OK && dest.allocation==outer(NEW) && dest.length==CELLS);
        assert(outer_drops[OLD]==1 && child_drops[OLD][0]==1);
        assert(header_cell(dest,1)==immortal);
        for (unsigned j=0;j<2;++j) {
            unsigned char *copy=header_cell(dest,j*2);
            assert(copy==inner(NEW,j)->data && whole_text_length(copy)==j+1);
            assert(copy[TEXT_PREFIX]==1 && copy[TEXT_PREFIX+j+1]==0);
            if (j) assert(copy[TEXT_PREFIX+1]==2);
            copy[TEXT_PREFIX]=99;
            assert(header_cell(source,j*2)[TEXT_PREFIX]==1);
        }
    }
    rt_drop_header_list_except(&source,1);
    rt_drop_header_list_except(&dest,1);
    assert(outer_drops[SOURCE]==1 && outer_drops[OLD]==1);
    assert(child_drops[SOURCE][0]==1 && child_drops[SOURCE][1]==1 && child_drops[OLD][0]==1);
    assert(!source.allocation && !dest.allocation);
}
