#include "../../runtime/native_list_interpolation.c"
#include "../../src/number_text.c"
#include <assert.h>

extern unsigned nondet_unsigned(void);
#ifndef FORMAT_BOOL
#define FORMAT_BOOL 1
#endif
static Reason diagnostic;

int rt_fail_code(State *s,Reason reason) {
    (void)s;
    diagnostic=reason;
    return reason==P_STACK?PANIC:ERROR;
}

int main(void) {
    unsigned count=nondet_unsigned()%3,blocks=nondet_unsigned()%4;
    const bool list_bool=FORMAT_BOOL!=0;
    bool tail=(nondet_unsigned()&1)!=0;
    unsigned char cells[2]={(unsigned char)(nondet_unsigned()%10),(unsigned char)(nondet_unsigned()%10)};
    if (list_bool) for (unsigned j=0;j<2;++j) cells[j]&=1;
    const unsigned char types[]={ASCII,LIST|(list_bool?BOOL:U8),BOOL};
    uint64_t parts[]={(uintptr_t)"v=",2,(uintptr_t)cells,count,tail};
    char expected[32];size_t length=0;
    expected[length++]='v';expected[length++]='=';expected[length++]='[';
    for (unsigned j=0;j<count;++j) {
        if (j) {expected[length++]=',';expected[length++]=' ';}
        if (list_bool) {
            const char *text=cells[j]?"true":"false";
            unsigned n=cells[j]?4:5;
            for (unsigned k=0;k<n;++k) expected[length++]=text[k];
        } else expected[length++]=(char)('0'+cells[j]);
    }
    expected[length++]=']';
    const char *end=tail?"true":"false";
    for (unsigned j=0;j<(tail?4u:5u);++j) expected[length++]=end[j];
    _Alignas(size_t) unsigned char scratch[64],old[8];
    __builtin_memset(scratch,99,sizeof(scratch));
    unsigned char *out=old;
    State state={0};
    int result=rt_format_native_list_fixed_plain(&state,&out,parts,scratch,(blocks<<16)|3,types);
    bool fits=blocks && length+TEXT_PREFIX+1<=blocks*16;
    if (fits) {
        assert(result==OK && diagnostic==R_OK && out==scratch);
        size_t actual;
        __builtin_memcpy(&actual,scratch,TEXT_PREFIX);
        assert(actual==length && scratch[TEXT_PREFIX+length]==0);
        unsigned byte=nondet_unsigned()%sizeof(expected);
        if (byte<length) assert(scratch[TEXT_PREFIX+byte]==(unsigned char)expected[byte]);
    } else assert(result==PANIC && diagnostic==P_STACK && out==old);
    unsigned guard=nondet_unsigned()%sizeof(scratch);
    if (guard>=blocks*16) assert(scratch[guard]==99);
}
