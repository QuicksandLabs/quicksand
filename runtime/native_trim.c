#include "runtime.h"
#include "text_trim.h"

static inline TextBytes trimmed(const unsigned char *data, TrimWindow window, size_t width) {
    if (window.start) data += (size_t)window.start * width;
    return (TextBytes){(uintptr_t)data, (size_t)(window.end - window.start)};
}

/* Encoding and whether an explicit set is used are static call choices. */
#define NATIVE_TRIM(suffix, width, type, trim) \
TextBytes rt_trim_native##suffix(const unsigned char *data, size_t length, unsigned op) { \
    return trimmed(data, trim((TextSpan){data, (int64_t)length}, op), width); \
} \
TextBytes rt_trim_set_native##suffix(const unsigned char *data, size_t length, \
                                    const unsigned char *set, size_t set_length, unsigned op) { \
    return trimmed(data, trim_set((TextSpan){data, (int64_t)length}, \
                                 (TextSpan){set, (int64_t)set_length}, type, op), width); \
}

NATIVE_TRIM(_byte, 1, STR, trim_default_byte)
NATIVE_TRIM(8, 1, UTF8, trim_default8)
NATIVE_TRIM(16, 2, UTF16, trim_default16)
