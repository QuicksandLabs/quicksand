#include "heap_layout.h"
#include <assert.h>

#ifndef JOIN_PARTS
#define JOIN_PARTS 3
#endif

extern size_t nondet_size_t(void);

/* Multiple same-owner suffixes use source-unit offsets, remapped
 * to the relocated prefix. All appended writes start after that prefix,
 * so earlier suffix writes cannot invalidate later original reads. */
static void self_parts(void) {
    size_t start=nondet_size_t()&7, width=(nondet_size_t()&1)+1;
    size_t lengths[JOIN_PARTS],offsets[JOIN_PARTS],length=start;
    uintptr_t old=nondet_size_t(),fresh=nondet_size_t();
    if (!old || old>UINTPTR_MAX-start*width || !fresh || fresh>UINTPTR_MAX-64) return;
    for (unsigned j=0;j<JOIN_PARTS;++j) {
        offsets[j]=nondet_size_t()%(start+1);
        lengths[j]=nondet_size_t()%(start-offsets[j]+1);
        assert(checked_text_length(length,lengths[j],&length));
    }
    size_t cursor=start;
    for (unsigned j=0;j<JOIN_PARTS;++j) {
        size_t remap=SIZE_MAX;
        uintptr_t source=old+offsets[j]*width;
        assert(checked_text_alias_offset(old,start*width,source,lengths[j]*width,&remap));
        assert(remap==offsets[j]*width);
        assert(fresh+remap+lengths[j]*width<=fresh+start*width);
        assert(cursor>=start && cursor+lengths[j]<=length);
        cursor+=lengths[j];
    }
    assert(cursor==length);
}

int main(void) {
    size_t start = nondet_size_t() & MAX_LENGTH, length = start;
    size_t parts[JOIN_PARTS], total = start;
    for (unsigned j = 0; j < JOIN_PARTS; ++j) {
        parts[j] = nondet_size_t() & UINT32_MAX;
        total += parts[j];
    }
    bool accepted = true;
    for (unsigned j = 0; j < JOIN_PARTS; ++j) {
        size_t previous = length;
        if (!checked_text_length(length, parts[j], &length)) {
            assert(length == previous);
            accepted = false;
            break;
        }
        assert(length == previous + parts[j] && length <= MAX_LENGTH);
    }
    assert(accepted == (total <= MAX_LENGTH));
    if (accepted) {
        assert(length == total);
        size_t cursor = start;
        for (unsigned j = 0; j < JOIN_PARTS; ++j) {
            assert(cursor + parts[j] <= length);
            cursor += parts[j];
        }
        assert(cursor == length);
    }
    uintptr_t base = nondet_size_t(), address = nondet_size_t();
    size_t copied = nondet_size_t() & MAX_LENGTH, offset = SIZE_MAX;
    if (base && base <= UINTPTR_MAX - start) {
        bool alias = address >= base && address <= base + start && copied <= base + start - address;
        assert(checked_text_alias_offset(base, start, address, copied, &offset) == alias);
        if (alias) {
            assert(base + offset == address);
            assert(offset <= start && copied <= start - offset);
        } else assert(offset == SIZE_MAX);
    }
    self_parts();
    return 0;
}
