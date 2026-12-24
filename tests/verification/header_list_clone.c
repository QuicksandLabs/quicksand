#include "../../runtime/header_list.c"
#include <assert.h>

#ifndef HEADER_CLONE_FAILURE
#define HEADER_CLONE_FAILURE 3
#endif
#ifndef HEADER_CLONE_WIDTH
#define HEADER_CLONE_WIDTH 1
#endif

enum { SOURCE = 0, OLD = 1, NEW = 2, WIDTH = HEADER_CLONE_WIDTH };
static _Alignas(uintptr_t) unsigned char lists[3][sizeof(Allocation) + 2*sizeof(HeaderCell)];
static _Alignas(uintptr_t) unsigned char children[3][2][sizeof(Allocation) + TEXT_PREFIX + 4*WIDTH];
static unsigned outer_drops[3], child_drops[3][2], attempts;

static Allocation *outer(unsigned n) { return (Allocation *)(void *)lists[n]; }
static Allocation *inner(unsigned n, unsigned j) { return (Allocation *)(void *)children[n][j]; }

int rt_fail_code(State *s, Reason reason) {
    (void)s;
    assert(reason == E_MEMORY);
    return ERROR;
}

Allocation *acquire_unique(State *s, size_t bytes) {
    (void)s;
    unsigned n = attempts++;
    assert(n < 3);
    if (!n) assert(bytes == 2 * sizeof(HeaderCell));
    else assert(bytes == TEXT_PREFIX + (n+1)*WIDTH);
    if (HEADER_CLONE_FAILURE == n) return NULL;
    return n ? inner(NEW,n-1) : outer(NEW);
}

void release_unique_packed(PackedList list) {
    if (!list.allocation) return;
    for (unsigned j = 0; j < 3; ++j)
        if (list.allocation == outer(j)) {
            assert(!outer_drops[j]);
            ++outer_drops[j];
            return;
        }
    assert(false);
}

void release_unique_whole_text(unsigned char *header) {
    if (!header) return;
    for (unsigned i = 0; i < 3; ++i)
        for (unsigned j = 0; j < 2; ++j)
            if (header == inner(i,j)->data) {
                assert(!child_drops[i][j]);
                ++child_drops[i][j];
                return;
            }
    assert(false);
}

static void initialize(unsigned owner, unsigned item, size_t length) {
    unsigned char *data = inner(owner,item)->data;
    __builtin_memcpy(data, &length, TEXT_PREFIX);
    for (size_t j=0; j<length*WIDTH; ++j) data[TEXT_PREFIX+j]=(unsigned char)(j+1+item);
    for (unsigned j=0; j<WIDTH; ++j) data[TEXT_PREFIX+length*WIDTH+j]=0;
}

int main(void) {
    PackedList source={outer(SOURCE),2}, destination={outer(OLD),1};
    for (unsigned j=0; j<2; ++j) {
        initialize(SOURCE,j,j+1);
        header_cells(source)[j]=inner(SOURCE,j)->data;
    }
    initialize(OLD,0,1);
    header_cells(destination)[0]=inner(OLD,0)->data;
    int result=rt_clone_header_list(NULL,&destination,&source,WIDTH);
    assert(source.allocation==outer(SOURCE) && source.length==2 && !outer_drops[SOURCE]);
    for (unsigned j=0; j<2; ++j) {
        assert(header_cell(source,j)==inner(SOURCE,j)->data && !child_drops[SOURCE][j]);
        assert(whole_text_length(header_cell(source,j))==j+1);
    }
    if (HEADER_CLONE_FAILURE!=3) {
        assert(result==ERROR && destination.allocation==outer(OLD) && destination.length==1);
        assert(header_cell(destination,0)==inner(OLD,0)->data && !outer_drops[OLD] && !child_drops[OLD][0]);
        assert(outer_drops[NEW]==(HEADER_CLONE_FAILURE!=0));
        assert(child_drops[NEW][0]==(HEADER_CLONE_FAILURE==2) && !child_drops[NEW][1]);
    } else {
        assert(result==OK && destination.allocation==outer(NEW) && destination.length==2);
        assert(outer_drops[OLD]==1 && child_drops[OLD][0]==1);
        for (unsigned j=0; j<2; ++j) {
            unsigned char *header=header_cell(destination,j);
            assert(header==inner(NEW,j)->data && whole_text_length(header)==j+1 && !child_drops[NEW][j]);
            for (size_t k=0; k<TEXT_PREFIX+(j+2)*WIDTH; ++k)
                assert(header[k]==header_cell(source,j)[k]);
            header[TEXT_PREFIX]=99;
            assert(header_cell(source,j)[TEXT_PREFIX]==1+j);
        }
    }
    rt_drop_header_list(&source);
    rt_drop_header_list(&destination);
    assert(outer_drops[SOURCE]==1 && outer_drops[OLD]==1);
    assert(child_drops[SOURCE][0]==1 && child_drops[SOURCE][1]==1 && child_drops[OLD][0]==1);
    assert(!source.allocation && !destination.allocation);
}
