#include "runtime.h"
#include "task_layout.h"
#include "task_reason.h"
#include "outcome_entry.h"
#include <assert.h>

static uint64_t matrix_reason_word(ReasonPayload reason,unsigned offset,Type nominal) {
    const NativeDiagnosticPacket *packet=native_reason_packet(reason);
    assert(packet && packet->alternative && packet->alternative->payload_type==nominal &&
        offset+sizeof(uint64_t)<=packet->alternative->payload_bytes);
    uint64_t bits;
    __builtin_memcpy(&bits,packet->data+offset,sizeof(bits));
    return bits;
}

static int matrix_word_pair(State *s,uint64_t *out,const uint64_t *args) {
    assert(s->tasks && s->stack>=TASK_RESERVE);
    *out=args[0]+args[1];
    return OK;
}

/* The upstream scheduler stress matrix now exercises native result words
 * and nominal diagnostic packets directly. A typed payload is never
 * reduced to its name or described by an occupancy/ownership bitmap. */
enum { MATRIX_OK, MATRIX_ERR, MATRIX_PANIC, MATRIX_PLAIN_ERR, MATRIX_PLAIN_PANIC,
       MATRIX_LEAVE_ERR, MATRIX_LEAVE_PANIC, MATRIX_KINDS, MATRIX_COUNT=1201, MATRIX_TEXT=90 };
enum { MATRIX_ERR_TYPE=280, MATRIX_PANIC_TYPE=281 };
#define MATRIX_LAYOUT (TASK_STATE | TASK_LAYOUT_REASON_VALUES | (1u<<16) | 3u)
static unsigned matrix_worker(State *s,uint64_t *out,const uint64_t *args,uint64_t unused,
                              unsigned char *payload,const NativeDiagnosticTarget *target) {
    (void)unused;
    unsigned kind=(unsigned)args[0],code=(unsigned)args[1];
    const NativeDiagnosticPlan *plan=(const NativeDiagnosticPlan *)(uintptr_t)args[2];
    s->line=code;
    if (kind==MATRIX_PLAIN_ERR || kind==MATRIX_PLAIN_PANIC)
        return (unsigned)failure(s,kind==MATRIX_PLAIN_ERR ? E_DENIED : P_ZERO);
    if (kind==MATRIX_LEAVE_ERR || kind==MATRIX_LEAVE_PANIC) {
        for (unsigned j=0;j<2;++j) {
            uint64_t child=0,input[]={kind==MATRIX_LEAVE_ERR?MATRIX_ERR:MATRIX_PANIC,code,(uintptr_t)plan};
            if (rt_task_spawn_native_outcome_raw(s,&child,input,(uintptr_t)matrix_worker,MATRIX_LAYOUT,plan)) return s->tag;
        }
    } else if (kind==MATRIX_ERR || kind==MATRIX_PANIC) {
        unsigned char bytes[MATRIX_TEXT],*header=NULL;
        __builtin_memset(bytes,'a'+(int)(code%26),sizeof(bytes));
        if (rt_unique_clone_native_text(s,&header,bytes,sizeof(bytes))) return s->tag;
        uint64_t fields[]={(uintptr_t)header,code};
        __builtin_memcpy(payload,fields,sizeof(fields));
        unsigned tag=kind==MATRIX_ERR?OUTCOME_ERROR_TAG:OUTCOME_PANIC_TAG;
        assert(rt_native_outcome_publish(s,plan,tag,payload,target->primary)==(kind==MATRIX_ERR?ERROR:PANIC));
        return tag;
    }
    *out=code*3u;
    return 0;
}
static void matrix_spawn(State *s,uint64_t *handle,const NativeDiagnosticPlan *plan,unsigned kind,unsigned code) {
    uint64_t args[]={kind,code,(uintptr_t)plan};
    assert(!rt_task_spawn_native_outcome_raw(s,handle,args,(uintptr_t)matrix_worker,MATRIX_LAYOUT,plan));
}
static void matrix_clear(State *s) {
    rt_catch_discard(s);
}
static void matrix_received(State *s,int status,unsigned kind,unsigned code) {
    bool panics=kind==MATRIX_PANIC || kind==MATRIX_LEAVE_PANIC || kind==MATRIX_PLAIN_PANIC;
    bool typed=kind!=MATRIX_PLAIN_ERR && kind!=MATRIX_PLAIN_PANIC;
    assert(status==(panics?PANIC:ERROR) && s->tag==(panics?PANIC:ERROR) && s->line==code);
    if (typed) {
        Type nominal=panics?MATRIX_PANIC_TYPE:MATRIX_ERR_TYPE;
        assert(matrix_reason_word(s->reason,8,nominal)==code);
        unsigned char *header=(unsigned char *)(uintptr_t)matrix_reason_word(s->reason,0,nominal);
        assert(header && whole_text_length(header)==MATRIX_TEXT);
        for (unsigned j=0;j<MATRIX_TEXT;++j) assert(whole_text_chars(header)[j]=='a'+code%26);
        if (code&1u) {
            unsigned char *taken=NULL;
            rt_native_outcome_take_text(s,&taken,0);
            assert(taken==header && !matrix_reason_word(s->reason,0,nominal));
            rt_drop_unique_whole_text(&taken);
        }
    } else assert(s->problem==(panics?P_ZERO:E_DENIED));
    matrix_clear(s);
}
static void matrix_closed(State *s) {
    drain_heap(s);
    assert(!s->tag && !s->tasks && !s->frame->duties && !s->heap && !s->stack);
}
void native_outcome_task_matrix(State *s,unsigned workers,Duty *node) {
    _Alignas(NativeDiagnosticPlan) unsigned char plan_bytes[sizeof(NativeDiagnosticPlan)+
        2*sizeof(NativeDiagnosticAlternative)+2*sizeof(NativeDiagnosticField)]={0};
    NativeDiagnosticPlan *plan=(NativeDiagnosticPlan *)(void *)plan_bytes;
    *plan=(NativeDiagnosticPlan){.payload_bytes=16,.success_type=I32,.count=2,.secondary_bytes=24,.scope_bytes=24};
    size_t at=sizeof(*plan)+2*sizeof(NativeDiagnosticAlternative);
    for (unsigned j=0;j<2;++j)
        plan->alternatives[j]=(NativeDiagnosticAlternative){.tag=j?OUTCOME_PANIC_TAG:OUTCOME_ERROR_TAG,
            .payload_type=j?MATRIX_PANIC_TYPE:MATRIX_ERR_TYPE,.payload_bytes=16,.fields=2,
            .plan_offset=(uint32_t)(sizeof(*plan)+j*sizeof(NativeDiagnosticAlternative)),.fields_offset=(uint32_t)at};
    NativeDiagnosticField *fields=(NativeDiagnosticField *)(void *)(plan_bytes+at);
    fields[0]=(NativeDiagnosticField){.type=STR,.drop_kind=NATIVE_DIAGNOSTIC_DROP_TEXT};
    fields[1]=(NativeDiagnosticField){.type=U64,.offset=8};
    _Alignas(8) unsigned char scope[96],primary[24],secondary[24];
    NativeDiagnosticTarget output={primary,secondary,sizeof(primary),sizeof(secondary)};
    uint64_t handles[MATRIX_COUNT]={0};
    assert(!rt_scheduler_open_native_outcomes(s,node,workers,MAX_STACK,scope,24));
    for (unsigned j=0;j<MATRIX_COUNT;++j) matrix_spawn(s,handles+j,plan,j%MATRIX_KINDS,j);
    for (unsigned j=0;j<MATRIX_COUNT;++j) {
        unsigned index=j*997u%MATRIX_COUNT,kind=index%MATRIX_KINDS;
        uint64_t result=UINT64_MAX;
        int status=rt_task_await_native_outcome_raw(s,&result,handles+index,&output,1);
        assert(!handles[index]);
        if (kind==MATRIX_OK) assert(!status && !s->tag && result==index*3u);
        else {
            assert(result==UINT64_MAX);
            if (kind==MATRIX_LEAVE_ERR || kind==MATRIX_LEAVE_PANIC)
                assert(s->secondary.tag==(kind==MATRIX_LEAVE_ERR?ERROR:PANIC));
            matrix_received(s,status,kind,index);
        }
    }
    assert(!rt_scheduler_close_native_outcomes(s,node));
    matrix_closed(s);
    static const struct { unsigned kinds[3],reported; unsigned secondary; bool more; } abandoned[]={
        {{MATRIX_OK,MATRIX_OK,MATRIX_OK},3,0,false},
        {{MATRIX_OK,MATRIX_ERR,MATRIX_OK},1,0,false},
        {{MATRIX_ERR,MATRIX_ERR,MATRIX_OK},0,MATRIX_ERR_TYPE,false},
        {{MATRIX_ERR,MATRIX_PANIC,MATRIX_ERR},1,MATRIX_ERR_TYPE,true},
        {{MATRIX_PANIC,MATRIX_ERR,MATRIX_PANIC},0,MATRIX_ERR_TYPE,true},
        {{MATRIX_PLAIN_ERR,MATRIX_ERR,MATRIX_OK},0,MATRIX_ERR_TYPE,false},
        {{MATRIX_ERR,MATRIX_PLAIN_PANIC,MATRIX_OK},1,MATRIX_ERR_TYPE,false},
        {{MATRIX_ERR,MATRIX_OK,MATRIX_LEAVE_PANIC},2,MATRIX_ERR_TYPE,true}
    };
    for (unsigned j=0;j<sizeof(abandoned)/sizeof(*abandoned);++j) {
        assert(!rt_scheduler_open_native_outcomes(s,node,workers,MAX_STACK,scope,24));
        for (unsigned k=0;k<3;++k) {uint64_t child=0;matrix_spawn(s,&child,plan,abandoned[j].kinds[k],40+k);}
        int status=rt_scheduler_close_native_outcomes(s,node);
        assert(s->secondary.more==abandoned[j].more);
        if (abandoned[j].secondary) {
            assert(s->secondary.tag && native_reason_packet(s->secondary.reason)->alternative->payload_type==abandoned[j].secondary);
        } else assert(!s->secondary.tag);
        unsigned first=abandoned[j].reported;
        if (first==3) assert(!status);
        else matrix_received(s,status,abandoned[j].kinds[first],40+first);
        matrix_closed(s);
    }
    static const struct { unsigned pending,kinds[2],reported,secondary; } unwound[]={
        {E_DENIED,{MATRIX_OK,MATRIX_OK},2,0},
        {E_DENIED,{MATRIX_ERR,MATRIX_OK},2,MATRIX_ERR_TYPE},
        {E_DENIED,{MATRIX_ERR,MATRIX_PANIC},1,0},
        {E_DENIED,{MATRIX_PANIC,MATRIX_PANIC},0,0},
        {E_DENIED,{MATRIX_PLAIN_PANIC,MATRIX_PANIC},0,0},
        {P_ZERO,{MATRIX_PANIC,MATRIX_ERR},2,MATRIX_PANIC_TYPE},
        {P_ZERO,{MATRIX_LEAVE_PANIC,MATRIX_OK},2,MATRIX_PANIC_TYPE}
    };
    for (unsigned j=0;j<sizeof(unwound)/sizeof(*unwound);++j) {
        Duty *checkpoint=s->frame->duties;
        assert(!rt_scheduler_open_native_outcomes(s,node,workers,MAX_STACK,scope,24));
        for (unsigned k=0;k<2;++k) {uint64_t child=0;matrix_spawn(s,&child,plan,unwound[j].kinds[k],60+k);}
        s->line=59;
        failure(s,(Reason)unwound[j].pending);
        rt_unwind(s,checkpoint);
        if (unwound[j].secondary) assert(native_reason_packet(s->secondary.reason)->alternative->payload_type==unwound[j].secondary);
        unsigned first=unwound[j].reported;
        if (first==2) {assert(s->line==59 && s->problem==unwound[j].pending);matrix_clear(s);}
        else matrix_received(s,(int)s->tag,unwound[j].kinds[first],60+first);
        matrix_closed(s);
    }
    assert(!rt_scheduler_open_native_outcomes(s,node,workers,MAX_STACK,scope,24));
    for (unsigned j=0;j<90;++j) {
        assert(!handles[j]);
        if (!(j%3)) matrix_spawn(s,handles+j,plan,MATRIX_ERR,j);
        else {
            uint64_t args[]={j,5};
            assert(!rt_task_spawn_native_word_raw(s,handles+j,args,matrix_word_pair,TASK_STATE|(1u<<16)|2,NULL));
        }
    }
    uint64_t result=0,refused=0,args[]={MATRIX_ERR,1,(uintptr_t)plan};
    assert(rt_task_await_native_outcome_raw(s,&result,handles,&output,2)==ERROR &&
           s->problem==E_DENIED && handles[0]);matrix_clear(s);
    // Missing state for a possible allocating native outcome is rejected
    // at spawn, before an invalid worker/owner transfer can take place.
    assert(rt_task_spawn_native_outcome_raw(s,&refused,args,(uintptr_t)matrix_worker,
        MATRIX_LAYOUT&~TASK_STATE,plan)==ERROR && !refused && s->problem==E_DENIED);matrix_clear(s);
    for (unsigned j=90;j--;) {
        if (!(j%3)) matrix_received(s,rt_task_await_native_outcome_raw(s,&result,handles+j,&output,1),MATRIX_ERR,j);
        else {
            TaskWord word=rt_task_await_native_word_raw(s,handles+j);
            assert(!word.status && word.bits==j+5);
        }
        assert(!handles[j]);
    }
    assert(!rt_scheduler_close_native_outcomes(s,node));matrix_closed(s);
}
#undef MATRIX_LAYOUT
