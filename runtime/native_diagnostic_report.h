#ifndef QS_NATIVE_DIAGNOSTIC_REPORT_H
#define QS_NATIVE_DIAGNOSTIC_REPORT_H

#include "task_reason.h"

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
        if (byte_string(f.type)) {
            const unsigned char *header;
            __builtin_memcpy(&header, payload + f.offset, sizeof(header));
            if (header) native_diagnostic_piece(out, header + TEXT_PREFIX, whole_text_length(header));
            continue;
        }
        uint64_t bits = scalar_cell_bits(payload + f.offset, f.type);
        if (f.type == BOOL) native_diagnostic_piece(out, bits ? "true" : "false", bits ? 4 : 5);
        else if (floating(f.type))
            native_diagnostic_piece(out, text, real_text(text, real_bits(bits), f.type == F32));
        else {
            bool sign = negative(f.type, bits);
            native_diagnostic_piece(out, text, decimal(text, sign ? -bits : bits, sign));
        }
    }
    if (shown) native_diagnostic_piece(out, "}", 1);
}

#endif
