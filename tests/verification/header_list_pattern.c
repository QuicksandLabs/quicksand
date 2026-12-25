#include "../../runtime/task_reason.h"
#include "../../runtime/header_list.c"
#include <assert.h>

extern unsigned nondet_unsigned(void);
enum { CELLS=3 };
#ifndef HEADER_PATTERN_MOVE
#define HEADER_PATTERN_MOVE 0
#endif
static _Alignas(uintptr_t) unsigned char storage[2][sizeof(Allocation)+CELLS*sizeof(HeaderCell)];
static unsigned char headers[2][CELLS][TEXT_PREFIX+8], immortal[TEXT_PREFIX+8];
static bool outer_drops[2], child_drops[2][CELLS];

static Allocation *outer(unsigned which) { return (Allocation *)(void *)storage[which]; }
void release_unique_packed(PackedList list) {
    if (!list.allocation) return;
    for (unsigned j=0;j<2;++j) if (list.allocation==outer(j)) {
        assert(!outer_drops[j]);
        outer_drops[j]=true;
        return;
    }
    assert(false);
}
void release_unique_whole_text(unsigned char *header) {
    if (!header) return;
    assert(header!=immortal);
    for (unsigned j=0;j<2;++j) for (unsigned k=0;k<CELLS;++k) if (header==headers[j][k]) {
        assert(!child_drops[j][k]);
        child_drops[j][k]=true;
        return;
    }
    assert(false);
}
static void wrong_text(unsigned char *header) { (void)header; assert(false); }
static void wrong_list(PackedList list) { (void)list; assert(false); }
static PackedList make(unsigned index,unsigned length,unsigned literal) {
    PackedList list={outer(index),length};
    for (unsigned j=0;j<length;++j)
        header_cells(list)[j]=j==literal ? immortal : headers[index][j];
    return list;
}

int main(void) {
    unsigned literal=nondet_unsigned()%CELLS, length=nondet_unsigned()%(CELLS+1);
    unsigned old_length=nondet_unsigned()%(CELLS+1);
    PackedList list=make(0,length,literal), old=make(1,old_length,literal);
    _Alignas(NativeDiagnosticPlan) unsigned char metadata[sizeof(NativeDiagnosticPlan)+
        sizeof(NativeDiagnosticAlternative)+sizeof(NativeDiagnosticField)]={0};
    NativeDiagnosticPlan *plan=(NativeDiagnosticPlan *)(void *)metadata;
    *plan=(NativeDiagnosticPlan){.payload_bytes=sizeof(PackedList),.count=1};
    unsigned field_offset=sizeof(*plan)+sizeof(NativeDiagnosticAlternative);
    plan->alternatives[0]=(NativeDiagnosticAlternative){.payload_type=256,.tag=OUTCOME_ERROR_TAG,
        .fields=1,.fields_offset=field_offset,.plan_offset=sizeof(*plan),.payload_bytes=sizeof(PackedList)};
    NativeDiagnosticField *field=(NativeDiagnosticField *)(void *)(metadata+field_offset);
    *field=(NativeDiagnosticField){.type=LIST|STR,.drop_kind=NATIVE_DIAGNOSTIC_DROP_LITERAL_HEADER_BASE+literal};
    struct {const NativeDiagnosticAlternative *alternative; PackedList value;} packet={0};
    packet.value=list;
    ReasonPayload reason=reason_native_payload(plan,OUTCOME_ERROR_TAG,(unsigned char *)(void *)&packet);
    if (HEADER_PATTERN_MOVE) {
        PackedList moved={0};
        assert(take_native_outcome_list_field(reason,0,&moved));
        assert(moved.allocation==list.allocation && moved.length==length);
        drop_native_outcome_fields_pattern(reason,wrong_text,wrong_list,wrong_list,wrong_list,release_header_list_except);
        assert(!outer_drops[0] && !outer_drops[1]);
        rt_move_header_list_except(&old,&moved,literal);
        assert(!moved.allocation && !moved.length && old.allocation==outer(0) && old.length==length);
        rt_drop_header_list_except(&old,literal);
    } else {
        drop_native_outcome_fields_pattern(reason,wrong_text,wrong_list,wrong_list,wrong_list,release_header_list_except);
        rt_drop_header_list_except(&old,literal);
    }
    assert(outer_drops[0]==1 && outer_drops[1]==1);
    for (unsigned j=0;j<CELLS;++j) {
        assert(child_drops[0][j]==(j<length && j!=literal));
        assert(child_drops[1][j]==(j<old_length && j!=literal));
    }
}
