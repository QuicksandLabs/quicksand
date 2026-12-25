#include "../../runtime/native_header_rows.c"
#include <assert.h>

#ifndef ROW_SNAPSHOT_FAILURE
#define ROW_SNAPSHOT_FAILURE 2
#endif
enum { SOURCE, OLD, NEW, CELLS=3, PITCH=8 };
static _Alignas(uintptr_t) unsigned char storage[3][sizeof(Allocation)+CELLS*PITCH];
static unsigned char header[3][TEXT_PREFIX+2], source_first[TEXT_PREFIX+2], immortal[TEXT_PREFIX+2];
static bool outer_drops[3],child_drops[3],first_drop;
static unsigned attempts;
static Allocation *outer(unsigned n) { return (Allocation *)(void *)storage[n]; }
static void init(unsigned char *text) {
    size_t one=1;
    __builtin_memcpy(text,&one,TEXT_PREFIX);
    text[TEXT_PREFIX]='a';text[TEXT_PREFIX+1]=0;
}

int rt_fail_code(State *s,Reason reason) {
    (void)s;assert(reason==E_MEMORY);return ERROR;
}
int rt_new_unique_rows(State *s,PackedList *dst,const RowLayout *layout,size_t capacity) {
    (void)s;assert(layout->pitch==PITCH && capacity==2 && !dst->allocation && !dst->length);
    unsigned step=attempts++;
    assert(!step);
    if (ROW_SNAPSHOT_FAILURE==0) return ERROR;
    outer(NEW)->extent=CELLS*PITCH;
    *dst=(PackedList){outer(NEW),0};return OK;
}
int rt_unique_clone_native_text(State *s,unsigned char **dst,const unsigned char *data,size_t length) {
    (void)s;
    assert(data==header[SOURCE]+TEXT_PREFIX);
    assert(length==1);
    assert(!*dst);
    assert(attempts==1);++attempts;
    if (ROW_SNAPSHOT_FAILURE==1) return ERROR;
    init(header[NEW]);*dst=header[NEW];return OK;
}
int rt_unique_clone_native_text16(State *s,unsigned char **dst,const unsigned char *data,size_t length) {
    (void)s;(void)dst;(void)data;(void)length;assert(false);return ERROR;
}
void release_unique_packed(PackedList rows) {
    if (!rows.allocation) return;
    unsigned n=rows.allocation==outer(SOURCE) ? SOURCE : rows.allocation==outer(OLD) ? OLD : NEW;
    assert(rows.allocation==outer(n) && !outer_drops[n]);
    outer_drops[n]=true;
}
void release_unique_whole_text(unsigned char *value) {
    if (!value) return;
    if (value==source_first) { assert(!first_drop);first_drop=true;return; }
    unsigned n=value==header[SOURCE] ? SOURCE : value==header[OLD] ? OLD : NEW;
    assert(value==header[n] && value!=immortal && !child_drops[n]);child_drops[n]=true;
}

int main(void) {
    _Alignas(RowLayout) unsigned char a[sizeof(RowLayout)+sizeof(RowColumn)+sizeof(RowLeaf)]={0};
    _Alignas(RowLayout) unsigned char b[sizeof(a)]={0};
    RowLayout *from=(RowLayout *)(void *)a,*to=(RowLayout *)(void *)b;
    *from=(RowLayout){.block=1,.pitch=PITCH,.count=1,.slots=1,.quantum=8};
    from->columns[0]=(RowColumn){0,PITCH,0,1,8};
    RowLeaf *leaf=(RowLeaf *)(void *)(from->columns+1);
    *leaf=(RowLeaf){U64,0,0,NATIVE_ROW_HEADER_OWNER|2};
    __builtin_memcpy(b,a,sizeof(a));
    RowLeaf *out=(RowLeaf *)(void *)(to->columns+1);
    out->shape=NATIVE_ROW_HEADER_OWNER|1;
    outer(SOURCE)->extent=outer(OLD)->extent=CELLS*PITCH;
    PackedList src={outer(SOURCE),3},dst={outer(OLD),2};
    init(source_first);init(immortal);init(header[SOURCE]);init(header[OLD]);
    write_header(src,from,CELLS,0,leaf,source_first);
    write_header(src,from,CELLS,1,leaf,immortal);
    write_header(src,from,CELLS,2,leaf,header[SOURCE]);
    write_header(dst,to,CELLS,0,out,immortal);
    write_header(dst,to,CELLS,1,out,header[OLD]);
    uint64_t packet[]={1,0,(uintptr_t)from,(uintptr_t)to};
    int result=rt_snapshot_native_header_rows(NULL,&dst,&src,packet,LIST|OMIT_END);
    assert(src.allocation==outer(SOURCE) && src.length==3);
    assert(!outer_drops[SOURCE] && !child_drops[SOURCE] && !first_drop);
    assert(read_header(src,from,CELLS,1,leaf)==immortal);
    if (ROW_SNAPSHOT_FAILURE!=2) {
        assert(result==ERROR && dst.allocation==outer(OLD) && dst.length==2);
        assert(!outer_drops[OLD] && !child_drops[OLD] && !child_drops[NEW]);
        assert(outer_drops[NEW]==(ROW_SNAPSHOT_FAILURE==1));
    } else {
        assert(result==OK && dst.allocation==outer(NEW) && dst.length==2);
        assert(outer_drops[OLD] && child_drops[OLD] && !child_drops[NEW]);
        assert(read_header(dst,to,CELLS,0,out)==immortal);
        assert(read_header(dst,to,CELLS,1,out)==header[NEW]);
    }
    rt_drop_native_header_rows(&src,from);
    rt_drop_native_header_rows(&dst,to);
    assert(outer_drops[SOURCE] && outer_drops[OLD] && first_drop && child_drops[SOURCE] && child_drops[OLD]);
    assert(!src.allocation && !dst.allocation);
}
