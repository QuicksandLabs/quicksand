#ifndef QS_NATIVE_DIAGNOSTIC_REPORT_H
#define QS_NATIVE_DIAGNOSTIC_REPORT_H

#include "task_reason.h"
#include "unicode.h"

#ifndef QS_DIAGNOSTIC_ROW_LISTS
#define QS_DIAGNOSTIC_ROW_LISTS 0
#endif

#ifndef QS_DIAGNOSTIC_LISTS
#define QS_DIAGNOSTIC_LISTS 1
#endif
#ifndef QS_DIAGNOSTIC_NESTED_HEADER_LISTS
#define QS_DIAGNOSTIC_NESTED_HEADER_LISTS 0
#endif
#ifndef QS_DIAGNOSTIC_NESTED_LISTS
#define QS_DIAGNOSTIC_NESTED_LISTS QS_DIAGNOSTIC_LISTS
#endif
#if QS_DIAGNOSTIC_NESTED_LISTS
#include "nested_list_cells.h"
#endif
#ifndef QS_DIAGNOSTIC_HEADER_LISTS
#define QS_DIAGNOSTIC_HEADER_LISTS QS_DIAGNOSTIC_LISTS
#endif
#if QS_DIAGNOSTIC_HEADER_LISTS
#include "header_list_cells.h"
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

static inline void native_diagnostic_header_text(NativeDiagnosticText *out, const unsigned char *header, bool wide) {
    if (!header) return;
    size_t length = whole_text_length(header);
    const unsigned char *chars = header + TEXT_PREFIX;
    if (!wide) {
        native_diagnostic_piece(out, chars, length);
        return;
    }
    for (size_t pos = 0; pos < length;) {
        uint32_t scalar;
        size_t count = decode_utf16(chars + 2 * pos, length - pos, &scalar);
        if (!count) __builtin_trap();
        unsigned char utf8[4];
        size_t bytes = encode_utf8(utf8, scalar);
        native_diagnostic_piece(out, utf8, bytes);
        pos += count;
    }
}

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
        #if QS_DIAGNOSTIC_NESTED_HEADER_LISTS
        if (f.drop_kind==NATIVE_DIAGNOSTIC_DROP_HEADER_ROWS &&
            native_nested_header_layout(native_diagnostic_row_layout(base,f))) {
            const RowLayout *layout=native_diagnostic_row_layout(base,f);
            bool wide=(row_leaves(layout)[0].shape&NATIVE_ROW_HEADER_WIDE)!=0;
            PackedList list=native_outcome_list_field(packet,f.offset);
            native_diagnostic_piece(out,"[",1);
            for (size_t j=0;j<list.length;++j) {
                if (j) native_diagnostic_piece(out,", ",2);
                NestedCell cell=nested_cells(list)[j];
                PackedList child={cell.allocation,cell.length};
                native_diagnostic_piece(out,"[",1);
                for (size_t part=0;part<child.length;++part) {
                    if (part) native_diagnostic_piece(out,", ",2);
                    native_diagnostic_header_text(out,header_cell(child,part),wide);
                }
                native_diagnostic_piece(out,"]",1);
            }
            native_diagnostic_piece(out,"]",1);
            continue;
        }
        #endif
        #if QS_DIAGNOSTIC_HEADER_LISTS
        // Printing a string-list packet depends on its element type,
        // not on which statically selected destructor owns its cells.
        if ((f.type & LIST) && string(element(f.type))) {
            PackedList list = native_outcome_list_field(packet, f.offset);
            native_diagnostic_piece(out, "[", 1);
            for (size_t j = 0; j < list.length; ++j) {
                if (j) native_diagnostic_piece(out, ", ", 2);
                native_diagnostic_header_text(out, header_cell(list, j), wide_string(element(f.type)));
            }
            native_diagnostic_piece(out, "]", 1);
            continue;
        }
        #endif
        #if QS_DIAGNOSTIC_LISTS
        #if QS_DIAGNOSTIC_ROW_LISTS
        if ((f.drop_kind == NATIVE_DIAGNOSTIC_DROP_LIST || f.drop_kind == NATIVE_DIAGNOSTIC_DROP_HEADER_ROWS) && f.type == UNKNOWN) {
            PackedList list = native_outcome_list_field(packet, f.offset);
            native_diagnostic_piece(out, "[", 1);
            native_diagnostic_piece(out, text, decimal(text, list.length, false));
            native_diagnostic_piece(out, list.length == 1 ? " item]" : " items]", list.length == 1 ? 6 : 7);
            continue;
        }
        #endif
        if (f.drop_kind == NATIVE_DIAGNOSTIC_DROP_LIST) {
            PackedList list = native_outcome_list_field(packet, f.offset);
            native_diagnostic_scalar_list(out, list, element(f.type));
            continue;
        }
        #if QS_DIAGNOSTIC_NESTED_LISTS
        if (f.drop_kind == NATIVE_DIAGNOSTIC_DROP_NESTED_LIST) {
            PackedList list = native_outcome_list_field(packet, f.offset);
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
            native_diagnostic_header_text(out, native_outcome_text_field(packet, f.offset), wide_string(f.type));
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
