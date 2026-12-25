#include "runtime.h"
#include "header_list_api.h"

void rt_transfer_owned_header_result(void *out,uint64_t *packet) {
    PackedList value={(Allocation *)(uintptr_t)packet[0],packet[1]};
    if (out) rt_move_header_list(out,&value);
    else release_unique_header_list(value);
    packet[0]=packet[1]=0;
}

static inline __attribute__((always_inline)) void transfer_pattern(void *out,uint64_t *packet,unsigned index) {
    PackedList value={(Allocation *)(uintptr_t)packet[0],packet[1]};
    if (out) rt_move_header_list_except(out,&value,index);
    else release_header_list_except(value,index);
    packet[0]=packet[1]=0;
}

void rt_transfer_header_result_pattern(void *out,uint64_t *packet,unsigned index) {
    transfer_pattern(out,packet,index);
}

#define HEADER_RESULT(N) \
void rt_transfer_header_result_except_##N(void *out,uint64_t *packet) { transfer_pattern(out,packet,N); }
QS_NATIVE_HEADER_RESULT_INDICES(HEADER_RESULT)
#undef HEADER_RESULT
