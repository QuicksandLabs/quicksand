#ifndef QS_OUTCOME_REPORT_H
#define QS_OUTCOME_REPORT_H

#include "outcome_root.h"
#include "outcome_text.h"

typedef struct {
    unsigned char *text;
    size_t length, limit;
} Report;

static void report_bytes(Report *out, const void *p, size_t n) {
    if (!out) {
        if (n) rt_output_zf(2, p, n);
        return;
    }
    if (n > out->limit - out->length) n = out->limit - out->length;
    if (n) move_bytes(out->text + out->length, p, n);
    out->length += n;
}

static void report_scalar(Report *out, const unsigned char *at, Type type) {
    char text[48];
    uint64_t bits = scalar_cell_bits(at, type);
    if (type == BOOL) report_bytes(out, bits ? "true" : "false", bits ? 4 : 5);
    else if (floating(type)) report_bytes(out, text, real_text(text, real_bits(bits), type == F32));
    else {
        bool sign = negative(type, bits);
        report_bytes(out, text, decimal(text, sign ? -bits : bits, sign));
    }
}

static void report_text(Report *out, const void *text, size_t length, Type type) {
    if (!wide_string(type)) report_bytes(out, text, length);
    else if (!out) rt_report_text16(text, length);
    else for (size_t j = 0; j < length;) {
        unsigned char encoded[4];
        uint32_t scalar;
        size_t units = decode_utf16((const unsigned char *)text + 2 * j, length - j, &scalar);
        if (!units) return;
        report_bytes(out, encoded, encode_utf8(encoded, scalar));
        j += units;
    }
}

static void report_list(Report *out, const unsigned char *storage, size_t length, Type item) {
    char text[48];
    report_bytes(out, "[", 1);
    if (!item) {
        report_bytes(out, text, decimal(text, length, false));
        report_bytes(out, length == 1 ? " item" : " items", length == 1 ? 5 : 6);
    }
    size_t width = element_bytes(item);
    bool texts = width == sizeof(Value);
    if (texts) storage += MANAGED_PREFIX;
    for (size_t j = 0; item && j < length; ++j, storage += width) {
        if (j) report_bytes(out, ", ", 2);
        if (texts) {
            const Value *value = (const Value *)(const void *)storage;
            report_text(out, data(*value), (size_t)value->length, item);
        } else report_scalar(out, storage, item);
    }
    report_bytes(out, "]", 1);
}

static void report_owned(Report *out, const unsigned char *payload, NativeRootField field) {
    unsigned cell = field.offset / OUTCOME_CELL;
    unsigned char *storage = outcome_cell(payload, cell);
    if (field.type & LIST) report_list(out, storage, (size_t)(uintptr_t)outcome_cell(payload, cell + 1), element(field.type));
    else report_text(out, whole_text_chars(storage), whole_text_length(storage), field.type);
}

static inline __attribute__((always_inline)) bool report_failure(Report *out, const NativeRootPlan *plan, uint16_t tag,
                                                                 const unsigned char *payload, bool owners) {
    const unsigned char *base = (const unsigned char *)plan;
    for (unsigned j = 0; j < plan->count; ++j) {
        NativeRootAlternative a = plan->alternatives[j];
        if (a.tag != tag) continue;
        report_bytes(out, base + a.name_offset, a.name_length);
        const NativeRootField *fields = (const NativeRootField *)(const void *)(base + a.fields_offset);
        if (a.fields) report_bytes(out, " {", 2);
        for (unsigned k = 0; k < a.fields; ++k) {
            NativeRootField f = fields[k];
            if (k) report_bytes(out, ", ", 2);
            report_bytes(out, base + f.name_offset, f.name_length);
            report_bytes(out, "=", 1);
            if (owners && (string(f.type) || (f.type & LIST))) report_owned(out, payload, f);
            else report_scalar(out, payload + f.offset, f.type);
        }
        if (a.fields) report_bytes(out, "}", 1);
        return true;
    }
    return false;
}

#endif
