#ifndef QS_NATIVE_DIAGNOSTIC_REPORT_H
#define QS_NATIVE_DIAGNOSTIC_REPORT_H

#include "task_reason.h"
#include "unicode.h"

#ifndef QS_DIAGNOSTIC_LISTS
#define QS_DIAGNOSTIC_LISTS 1
#endif
#ifndef QS_DIAGNOSTIC_NESTED_LISTS
#define QS_DIAGNOSTIC_NESTED_LISTS QS_DIAGNOSTIC_LISTS
#endif
#if QS_DIAGNOSTIC_NESTED_LISTS
#include "nested_list_cells.h"
#endif

typedef struct {
    unsigned char *data;
    size_t capacity, count;
} NativeDiagnosticText;

static inline void native_diagnostic_piece(NativeDiagnosticText *out, const void *data, size_t length) {
    if (!length) return;
    if (!out->data) rt_output_zf(2, data, length);
    else if (out->count < out->capacity) {
        size_t n = out->capacity - out->count;
        if (n > length) n = length;
        __builtin_memcpy(out->data + out->count, data, n);
    }
    out->count = length > SIZE_MAX - out->count ? SIZE_MAX : out->count + length;
}

#if QS_DIAGNOSTIC_LISTS
static inline void native_diagnostic_scalar(NativeDiagnosticText *out, const unsigned char *data, Type type) {
    char text[48];
    uint64_t bits = scalar_cell_bits(data, type);
    if (type == BOOL) native_diagnostic_piece(out, bits ? "true" : "false", bits ? 4 : 5);
    else if (floating(type))
        native_diagnostic_piece(out, text, real_text(text, real_bits(bits), type == F32));
    else {
        bool sign = negative(type, bits);
        native_diagnostic_piece(out, text, decimal(text, sign ? -bits : bits, sign));
    }
}

static inline void native_diagnostic_scalar_list(NativeDiagnosticText *out, PackedList list, Type type) {
    unsigned width = element_bytes(type);
    native_diagnostic_piece(out, "[", 1);
    for (size_t j = 0; j < list.length; ++j) {
        if (j) native_diagnostic_piece(out, ", ", 2);
        native_diagnostic_scalar(out, list.allocation->data + j * width, type);
    }
    native_diagnostic_piece(out, "]", 1);
}

#endif

static inline void native_diagnostic_text(NativeDiagnosticText *out, const NativeDiagnosticPacket *packet) {
    const NativeDiagnosticAlternative *item = packet->alternative;
    const unsigned char *base = (const unsigned char *)native_diagnostic_plan(item);
    const unsigned char *payload = packet->data;
    char text[48];
    native_diagnostic_piece(out, base + item->name_offset, item->name_length);
    const NativeDiagnosticField *fields = (const NativeDiagnosticField *)(const void *)(base + item->fields_offset);
    bool shown = false;
    for (unsigned k = 0; k < item->fields; ++k) {
        NativeDiagnosticField f = fields[k];
        if (!f.name_length) continue;
        native_diagnostic_piece(out, shown ? ", " : " {", 2);
        shown = true;
        native_diagnostic_piece(out, base + f.name_offset, f.name_length);
        native_diagnostic_piece(out, "=", 1);
        #if QS_DIAGNOSTIC_LISTS
        if (f.drop_kind == NATIVE_DIAGNOSTIC_DROP_LIST) {
            PackedList list;
            __builtin_memcpy(&list, payload + f.offset, sizeof(list));
            native_diagnostic_scalar_list(out, list, element(f.type));
            continue;
        }
        #if QS_DIAGNOSTIC_NESTED_LISTS
        if (f.drop_kind == NATIVE_DIAGNOSTIC_DROP_NESTED_LIST) {
            PackedList list;
            __builtin_memcpy(&list, payload + f.offset, sizeof(list));
            Type type = list_leaf(f.type);
            native_diagnostic_piece(out, "[", 1);
            for (size_t j = 0; j < list.length; ++j) {
                if (j) native_diagnostic_piece(out, ", ", 2);
                NestedCell cell = nested_cells(list)[j];
                native_diagnostic_scalar_list(out, (PackedList){cell.allocation, cell.length}, type);
            }
            native_diagnostic_piece(out, "]", 1);
            continue;
        }
        #endif
        #endif
        if (string(f.type)) {
            const unsigned char *header;
            __builtin_memcpy(&header, payload + f.offset, sizeof(header));
            if (header) {
                size_t length = whole_text_length(header);
                const unsigned char *chars = header + TEXT_PREFIX;
                if (wide_string(f.type)) {
                    for (size_t pos = 0; pos < length;) {
                        uint32_t scalar;
                        size_t units = decode_utf16(chars + 2 * pos, length - pos, &scalar);
                        if (!units) __builtin_trap();
                        unsigned char utf8[4];
                        size_t bytes = encode_utf8(utf8, scalar);
                        native_diagnostic_piece(out, utf8, bytes);
                        pos += units;
                    }
                } else native_diagnostic_piece(out, chars, length);
            }
            continue;
        }
        uint64_t bits = scalar_cell_bits(payload + f.offset, f.type);
        if (f.type == BOOL) native_diagnostic_piece(out, bits ? "true" : "false", bits ? 4 : 5);
        else if (floating(f.type)) native_diagnostic_piece(out, text, real_text(text, real_bits(bits), f.type == F32));
        else {
            bool sign = negative(f.type, bits);
            native_diagnostic_piece(out, text, decimal(text, sign ? -bits : bits, sign));
        }
    }
    if (shown) native_diagnostic_piece(out, "}", 1);
}

#endif
