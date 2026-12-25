#include "../../runtime/native_header_rows.c"
#include <assert.h>

extern unsigned nondet_unsigned(void);
enum { CELLS=2, PITCH=8 };
#ifndef ROW_OWNERSHIP_MOVE
#define ROW_OWNERSHIP_MOVE 0
#endif
static _Alignas(uintptr_t) unsigned char storage[2][sizeof(Allocation)+CELLS*PITCH];
static unsigned char headers[2][CELLS][TEXT_PREFIX+2],immortal_header[TEXT_PREFIX+2];
static bool outer_drops[2],child_drops[2][CELLS];

static Allocation *outer(unsigned j) { return (Allocation *)(void *)storage[j]; }
void release_unique_packed(PackedList rows) {
    if (!rows.allocation) return;
    assert(rows.allocation==outer(0) || rows.allocation==outer(1));
    unsigned id=rows.allocation==outer(1);
    assert(!outer_drops[id]); outer_drops[id]=true;
}
void release_unique_whole_text(unsigned char *header) {
    if (!header) return;
    assert(header!=immortal_header);
    assert(header==headers[0][0] || header==headers[1][0]);
    unsigned id=header==headers[1][0];
    assert(!child_drops[id][0]); child_drops[id][0]=true;
}

int main(void) {
    unsigned length=nondet_unsigned()%(CELLS+1),old_length=CELLS-length;
    _Alignas(RowLayout) unsigned char metadata[sizeof(RowLayout)+sizeof(RowColumn)+sizeof(RowLeaf)]={0};
    RowLayout *layout=(RowLayout *)(void *)metadata;
    *layout=(RowLayout){.block=1,.pitch=PITCH,.count=1,.slots=1,.quantum=8};
    layout->columns[0]=(RowColumn){0,8,0,1,8};
    RowLeaf *leaf=(RowLeaf *)(void *)(layout->columns+1);
    *leaf=(RowLeaf){U64,0,0,NATIVE_ROW_HEADER_OWNER|2};
    outer(0)->extent=outer(1)->extent=CELLS*PITCH;
    PackedList rows={outer(0),length},old={outer(1),old_length};
    for (unsigned j=0;j<2;++j) {
        unsigned char **cells=(unsigned char **)(void *)outer(j)->data;
        cells[0]=headers[j][0];
        cells[1]=immortal_header;
    }
    if (ROW_OWNERSHIP_MOVE) {
        rt_move_native_header_rows(&old,&rows,layout);
        assert(!rows.allocation && !rows.length && old.allocation==outer(0) && old.length==length);
        rt_drop_native_header_rows(&old,layout);
    } else {
        rt_drop_native_header_rows(&rows,layout);
        rt_drop_native_header_rows(&old,layout);
    }
    assert(outer_drops[0] && outer_drops[1]);
    assert(child_drops[0][0]==(length>0));
    assert(child_drops[1][0]==(old_length>0));
}
