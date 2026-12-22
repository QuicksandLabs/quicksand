#include "runtime.h"
#include "text_trim.h"

static inline TextBytes trimmed(const unsigned char *data, TrimWindow window, size_t width) {
    if (window.start) data += (size_t)window.start * width;
    return (TextBytes){(uintptr_t)data, (size_t)(window.end - window.start)};
}

/* Encoding and whether an explicit set is used are static call choices. */
#define NATIVE_TRIM(suffix, width, type, trim) \
TextBytes rt_trim_native##suffix(const unsigned char *data, size_t length, unsigned op) { \
    return trimmed(data, trim((TextSpan){data, (int64_t)length, width}, op), width); \
} \
TextBytes rt_trim_set_native##suffix(const unsigned char *data, size_t length, \
                                    const unsigned char *set, size_t set_length, unsigned op) { \
    return trimmed(data, trim_set((TextSpan){data, (int64_t)length, width}, \
                                 (TextSpan){set, (int64_t)set_length, width}, type, op), width); \
}

NATIVE_TRIM(_byte, 1, STR, trim_default_byte)
NATIVE_TRIM(8, 1, UTF8, trim_default8)
NATIVE_TRIM(16, 2, UTF16, trim_default16)

static inline void keep_trimmed(PackedSlice *dst, Allocation *owner, uintptr_t address, size_t length) {
    uint32_t offset = owner ? (uint32_t)(address - (uintptr_t)owner->data) : 0;
    retain_reference(owner);
    rt_drop_slice(dst);
    *dst = (PackedSlice){owner, (uint32_t)length, offset};
}

void rt_keep_trimmed_whole(PackedSlice *dst, unsigned char *header, uintptr_t address, size_t length) {
    keep_trimmed(dst, whole_text_owner(header), address, length);
}

void rt_keep_trimmed_slice(PackedSlice *dst, const PackedSlice *source, uintptr_t address, size_t length) {
    keep_trimmed(dst, source->allocation, address, length);
}
