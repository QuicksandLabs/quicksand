#include "../../runtime/runtime.h"
#include <assert.h>
#include "../../runtime/header_list.c"

extern unsigned nondet_unsigned(void);
static _Alignas(uintptr_t) unsigned char cells[2][sizeof(Allocation)+3*sizeof(uintptr_t)];
static _Alignas(uintptr_t) unsigned char texts[3][sizeof(Allocation)+16];
static unsigned text_drops[3], array_drops[2];
static bool fail_push;

int reserve_unique_packed(State *s, PackedList *list, size_t extra, size_t width) {
    (void)s;
    assert(extra == 1 && width == sizeof(uintptr_t) && list->length < 3);
    return fail_push ? ERROR : OK;
}

void release_unique_packed(PackedList list) {
    if (!list.allocation) return;
    unsigned id = 0;
    while (id < 2 && (void *)list.allocation != (void *)cells[id]) ++id;
    assert(id < 2 && !array_drops[id]);
    ++array_drops[id];
}

void release_unique_whole_text(unsigned char *header) {
    if (!header) return;
    unsigned id = 0;
    while (id < 3 && header != ((Allocation *)(void *)texts[id])->data) ++id;
    assert(id < 3 && !text_drops[id]);
    ++text_drops[id];
}

static void invariant(PackedList *lists, unsigned char **sources) {
    for (unsigned id = 0; id < 3; ++id) {
        unsigned occurrences = 0;
        unsigned char *header = ((Allocation *)(void *)texts[id])->data;
        for (unsigned j = 0; j < 3; ++j) occurrences += sources[j] == header;
        for (unsigned j = 0; j < 2; ++j)
            for (size_t k = 0; k < lists[j].length; ++k)
                occurrences += header_cell(lists[j], k) == header;
        assert(occurrences + text_drops[id] == 1);
    }
}

int main(void) {
    PackedList lists[2] = {{.allocation = (Allocation *)(void *)cells[0]},
                           {.allocation = (Allocation *)(void *)cells[1]}};
    unsigned char *sources[3];
    for (unsigned j = 0; j < 3; ++j) sources[j] = ((Allocation *)(void *)texts[j])->data;
    /* Begin with two distinct already-transferred cells. A third
     * genuine owner is appended to either list or remains with its
     * source if allocation fails. Then choose any move/drop. */
    for (unsigned j = 0; j < 2; ++j) {
        header_cells(lists[j])[0] = sources[j];
        lists[j].length = 1;
        sources[j] = NULL;
    }
    unsigned id = nondet_unsigned() % 2;
    fail_push = nondet_unsigned() % 2;
    unsigned char *before = sources[2];
    size_t length = lists[id].length;
    int result = rt_push_header_list(NULL, &lists[id], &sources[2]);
    if (fail_push) assert(result == ERROR && sources[2] == before && lists[id].length == length);
    else assert(result == OK && !sources[2] && lists[id].length == length+1 &&
                header_cell(lists[id], length) == before);
    invariant(lists, sources);
    unsigned a = nondet_unsigned() % 2, b = nondet_unsigned() % 2;
    if (nondet_unsigned() % 2) rt_move_header_list(&lists[a], &lists[b]);
    else rt_drop_header_list(&lists[a]);
    invariant(lists, sources);
    rt_release_header_list_frame(lists, 2);
    for (unsigned j = 0; j < 3; ++j) {
        release_unique_whole_text(sources[j]);
        assert(text_drops[j] == 1);
    }
    assert(array_drops[0] == 1 && array_drops[1] == 1);
    return 0;
}
