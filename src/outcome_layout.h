#ifndef QS_OUTCOME_LAYOUT_H
#define QS_OUTCOME_LAYOUT_H

#include "types.h"

/* The public tag is local to an outcome row. Its two high bits denote the
 * family; the rest is the ordinal among alternatives of that family. A
 * semantic identity is not a tag: a different function may order the same
 * alternatives differently. These objects are compiler data, never runtime
 * ownership or type descriptors. */
enum {
    OUTCOME_OK_TAG = 0,
    OUTCOME_NONE_TAG = 0x4000,
    OUTCOME_ERROR_TAG = 0x8000,
    OUTCOME_PANIC_TAG = 0xc000,
    OUTCOME_INDEX_MASK = 0x3fff,
    OUTCOME_FAMILY_MASK = 0xc000,
    OUTCOME_LIMIT = 1 << 14,
    OUTCOME_CELL = 8,
    OUTCOME_OWNED_SHIFT = 16,
    OUTCOME_OWNED_CELLS = 48,
    OUTCOME_ROWS = 256
};

static inline bool outcome_owned_cell(uint32_t offset, unsigned *cell) {
    if (offset % OUTCOME_CELL || offset / OUTCOME_CELL >= OUTCOME_OWNED_CELLS) return false;
    *cell = offset / OUTCOME_CELL;
    return true;
}

static inline uint64_t outcome_owned_bit(unsigned cell) {
    return UINT64_C(1) << (OUTCOME_OWNED_SHIFT + cell);
}

static inline uint64_t outcome_status_owned(uint64_t status) {
    return status >> OUTCOME_OWNED_SHIFT;
}

typedef struct {
    Type payload;
    Reason builtin;
    unsigned family;
} OutcomeAlternative;

typedef struct {
    const OutcomeAlternative *items;
    size_t count;
} OutcomeRow;

static inline bool outcome_identity(OutcomeAlternative a, OutcomeAlternative b) {
    return a.family == b.family && a.builtin == b.builtin && a.payload == b.payload;
}

/* A builtin reason uses its symbolic Reason identity. User payloads use the
 * exact nominal/concrete Type, with R_OK meaning no builtin identity. */
static inline bool outcome_alternative_valid(OutcomeAlternative item) {
    if (item.family != ERROR && item.family != PANIC) return false;
    if (item.builtin == R_OK) return item.payload != 0;
    if (item.payload || item.builtin >= R_ABSENT || item.builtin < P_OVERFLOW) return false;
    return (item.family == PANIC) == (item.builtin < P_COUNT);
}

static inline unsigned outcome_tag_index(unsigned family, unsigned ordinal) {
    return (family == ERROR ? OUTCOME_ERROR_TAG : OUTCOME_PANIC_TAG) | ordinal;
}

static inline unsigned outcome_tag_family(unsigned tag) {
    return tag == OUTCOME_OK_TAG ? OK : tag == OUTCOME_NONE_TAG ? NONE :
           (tag & OUTCOME_FAMILY_MASK) == OUTCOME_ERROR_TAG ? ERROR :
           (tag & OUTCOME_FAMILY_MASK) == OUTCOME_PANIC_TAG ? PANIC : OTHERWISE;
}

static inline size_t outcome_row_family_count(OutcomeRow row, unsigned family) {
    size_t count = 0;
    for (size_t j = 0; j < row.count; ++j) count += row.items[j].family == family;
    return count;
}

/* Family order determines the tag; the spelling order of the two family
 * clauses themselves does not change the signature or ABI. */
static inline bool outcome_row_same(OutcomeRow a, OutcomeRow b) {
    if (a.count != b.count) return false;
    for (unsigned family = ERROR; family <= PANIC; family *= 2) {
        size_t i = 0, j = 0;
        for (;;) {
            while (i < a.count && a.items[i].family != family) ++i;
            while (j < b.count && b.items[j].family != family) ++j;
            if (i == a.count || j == b.count) {
                if (i != a.count || j != b.count) return false;
                break;
            }
            if (!outcome_identity(a.items[i++], b.items[j++])) return false;
        }
    }
    return true;
}

static inline bool outcome_row_tag(OutcomeRow row, OutcomeAlternative item, uint16_t *tag) {
    unsigned ordinal = 0;
    if (!outcome_alternative_valid(item)) return false;
    for (size_t j = 0; j < row.count; ++j) {
        OutcomeAlternative candidate = row.items[j];
        if (candidate.family != item.family) continue;
        if (ordinal >= OUTCOME_LIMIT) return false;
        if (outcome_identity(candidate, item)) {
            *tag = (uint16_t)outcome_tag_index(item.family, ordinal);
            return true;
        }
        ++ordinal;
    }
    return false;
}

static inline bool outcome_row_alternative(OutcomeRow row, uint16_t tag, OutcomeAlternative *item) {
    unsigned family = outcome_tag_family(tag), index = tag & OUTCOME_INDEX_MASK;
    if (family != ERROR && family != PANIC) return false;
    for (size_t j = 0; j < row.count; ++j) {
        if (row.items[j].family != family) continue;
        if (!index) {
            *item = row.items[j];
            return outcome_alternative_valid(*item);
        }
        --index;
    }
    return false;
}

/* Remapping is only a failing-path operation. The payload is not touched:
 * its exact identity, and therefore its physical layout, is preserved. */
static inline bool outcome_remap(OutcomeRow source, OutcomeRow destination, uint16_t tag, uint16_t *result) {
    if (tag == OUTCOME_OK_TAG || tag == OUTCOME_NONE_TAG) {
        *result = tag;
        return true;
    }
    OutcomeAlternative alternative;
    return outcome_row_alternative(source, tag, &alternative) &&
           outcome_row_tag(destination, alternative, result);
}

/* A register payload can pass through unchanged only when every typed
 * alternative retains its row-local tag. Builtin reasons use the separate
 * low-status ABI and do not enter this branch. */
static inline unsigned outcome_register_passthrough(OutcomeRow source, OutcomeRow destination) {
    unsigned families = 0;
    for (size_t j = 0; j < source.count; ++j) {
        OutcomeAlternative item = source.items[j];
        if (!item.payload) continue;
        uint16_t tag, mapped;
        if (!outcome_row_tag(source, item, &tag) ||
            !outcome_remap(source, destination, tag, &mapped) || tag != mapped) return 0;
        families |= item.family;
    }
    return families;
}

/* Each scalar field packed into a native return register must occupy a
 * complete nonoverlapping byte span. The native emitter checks this same
 * predicate before generating shifts and loads/stores. */
static inline bool outcome_register_cell(unsigned width, unsigned offset) {
    return (width == 1 || width == 2 || width == 4 || width == 8) &&
           offset <= 8 && width <= 8 - offset;
}

typedef struct {
    uint32_t bytes, alignment;
} OutcomePayload;

/* Static data for starting a worker whose failures are typed. The names of
 * its error types follow in tag order, each a whole text, then those of its
 * panic types at the given offset. */
typedef struct {
    uint64_t layout;
    uint32_t bytes, panics;
} WorkerPlan;

typedef enum { OUTCOME_SCALAR, OUTCOME_TEXT, OUTCOME_LIST, OUTCOME_COUNT } OutcomeCellKind;

typedef struct {
    Type type;
    int slot;
    uint32_t offset;
    OutcomeCellKind kind;
} OutcomeField;

typedef struct OutcomeFields {
    OutcomeField *items;
    const uint32_t *starts;
    size_t count;
    OutcomePayload layout;
    uint64_t managed;
    bool leaf, beyond;
} OutcomeFields;

typedef struct {
    uint32_t bytes, alignment, payload_offset, payload_bytes;
    uint8_t tag_bytes;
} OutcomeLayout;

static inline bool outcome_alignment(uint32_t alignment) {
    return alignment && !(alignment & (alignment - 1));
}

static inline bool outcome_align(uint32_t value, uint32_t alignment, uint32_t *result) {
    if (!outcome_alignment(alignment) || value > UINT32_MAX - (alignment - 1)) return false;
    *result = (value + alignment - 1) & ~(alignment - 1);
    return true;
}

/* Union of payloads, independent of tag layout. Only the largest extent
 * and strictest alignment matter, never a universal runtime value slot. */
static inline bool outcome_payload_union(OutcomePayload *row, OutcomePayload item) {
    if (!outcome_alignment(row->alignment) || !outcome_alignment(item.alignment)) return false;
    if (item.bytes > row->bytes) row->bytes = item.bytes;
    if (item.alignment > row->alignment) row->alignment = item.alignment;
    return true;
}

/* No outcome -> ordinary physical value. Nullable safe-pointer absence is
 * the same layout; all other absence-only values use a byte tag. Combined
 * results use the 16-bit tag and aligned union. A split ABI can use the same
 * failure payload union independently, with the tag in a register. */
static inline bool outcome_layout(OutcomePayload success, OutcomePayload failure, unsigned outcomes,
                                  bool null_absence, OutcomeLayout *result) {
    if (!outcome_alignment(success.alignment) || !outcome_alignment(failure.alignment) ||
        (outcomes & ~(unsigned)(NONE | ERROR | PANIC))) return false;
    unsigned tag = !outcomes || (outcomes == NONE && null_absence) ? 0 : outcomes == NONE ? 1 : 2;
    OutcomePayload payload = success;
    if ((outcomes & (ERROR | PANIC)) && !outcome_payload_union(&payload, failure)) return false;
    uint32_t alignment = payload.alignment;
    if (tag > alignment) alignment = tag;
    uint32_t offset, bytes;
    if (!outcome_align(tag, alignment, &offset) ||
        !outcome_align(payload.bytes, payload.alignment, &bytes) || bytes > UINT32_MAX - offset ||
        !outcome_align(offset + bytes, alignment, &bytes)) return false;
    *result = (OutcomeLayout){bytes, alignment, offset, payload.bytes, (uint8_t)tag};
    return true;
}

/* Native function frames separately round the tag/union scratch area to
 * a 16-byte boundary. This tests whether a full return register fits,
 * including only padding belonging to that exact scratch interval. */
static inline bool outcome_register_scratch(OutcomeLayout layout, uint32_t *reserved) {
    if (layout.payload_offset > UINT32_MAX - 8) return false;
    uint32_t minimum = layout.payload_offset + 8;
    return outcome_align(layout.bytes > minimum ? layout.bytes : minimum, 16, reserved);
}

#endif
