#include "task_layout.h"
#include "unit.h"
#include "text_repeat_layout.h"
#include "text_owner_transfer.h"
#include "argument_layout.h"
#include "amd64.h"
#include "native_slice_inline.h"
#include "thread_span_layout.h"
#include "runtime_specialization.h"
#include "artifact.h"
#include "relocation.h"
#include "coverage.h"
#include "foreign.h"
#include "native_outcome.h"
#include "trial.h"
#include "context.h"
#include "listing.h"
#include "native_machine.h"
#include "native_ops.h"
#include "fixed_span_inline.h"
#include "direct_array_layout.h"
#include "native_pins.h"
#include "native_placement.h"
#include "native_target.h"
#include "pipeline.h"
#include "rows.h"
#include "incremental.h"
#include "image.h"
#include <elf.h>
#include "scalar_input.h"
#include "sample_layout.h"
#include <limits.h>
#include <string.h>

typedef struct {
    size_t open, close, spawn, spawn_word, await, await_word, await_packet;
} TaskRuntimeHelpers;

static const TaskRuntimeHelpers task_helpers[TASK_RUNTIME_COUNT] = {
    [TASK_RUNTIME_GENERIC] = {rt_scheduler_open, rt_scheduler_close,
        rt_task_spawn_managed_raw, 0, rt_task_await_managed_raw, 0, 0},
    [TASK_RUNTIME_MIXED_VALUES] = {rt_scheduler_open_values_mixed, rt_scheduler_close_values_mixed,
        rt_task_spawn_values_mixed_raw, rt_task_spawn_values_word_raw,
        rt_task_await_values_mixed_raw, rt_task_await_values_word_raw, rt_task_await_values_packet_raw},
    [TASK_RUNTIME_MIXED] = {rt_scheduler_open_words, rt_scheduler_close_words,
        rt_task_spawn_mixed_raw, rt_task_spawn_word_raw, rt_task_await_mixed_raw, rt_task_await_word_raw, rt_task_await_packet_raw},
    [TASK_RUNTIME_WORD_VALUES] = {rt_scheduler_open_values_only, rt_scheduler_close_values_only,
        0, rt_task_spawn_values_raw, 0, rt_task_await_values_raw, 0},
    [TASK_RUNTIME_WORDS] = {rt_scheduler_open_words_only, rt_scheduler_close_words_only,
        0, rt_task_spawn_words_raw, 0, rt_task_await_words_raw, 0},
    [TASK_RUNTIME_HEADERS] = {rt_scheduler_open_headers_only, rt_scheduler_close_headers_only,
        0, rt_task_spawn_headers_raw, 0, rt_task_await_headers_raw, 0},
    [TASK_RUNTIME_CODES] = {rt_scheduler_open_codes_only, rt_scheduler_close_codes_only,
        0, rt_task_spawn_codes_raw, 0, rt_task_await_codes_raw, 0},
    [TASK_RUNTIME_PRODUCT] = {rt_scheduler_open_product_words, rt_scheduler_close_product_words,
        0, rt_task_spawn_product_words_raw, 0, rt_task_await_product_word_raw, rt_task_await_product_packet_raw},
    [TASK_RUNTIME_PRODUCT_CODES] = {rt_scheduler_open_product_codes, rt_scheduler_close_product_codes,
        0, rt_task_spawn_product_codes_raw, 0, rt_task_await_product_codes_word_raw, rt_task_await_product_codes_packet_raw},
    [TASK_RUNTIME_PRODUCT_HEADERS] = {rt_scheduler_open_product_headers, rt_scheduler_close_product_headers,
        0, rt_task_spawn_product_headers_raw, 0, rt_task_await_product_headers_word_raw, rt_task_await_product_headers_packet_raw},
    [TASK_RUNTIME_OWNED_TEXT] = {rt_scheduler_open_owned_text, rt_scheduler_close_owned_text,
        0, rt_task_spawn_owned_text_raw, rt_task_await_unique_text_raw, 0, 0},
    [TASK_RUNTIME_TYPED_DROPS] = {rt_scheduler_open_typed_drops, rt_scheduler_close_typed_drops,
        rt_task_spawn_typed_mixed_raw, rt_task_spawn_typed_word_raw,
        rt_task_await_typed_mixed_raw, rt_task_await_typed_word_raw, rt_task_await_typed_packet_raw},
    [TASK_RUNTIME_WORD_TYPED_DROPS] = {rt_scheduler_open_word_typed_drops, rt_scheduler_close_word_typed_drops,
        0, rt_task_spawn_word_typed_raw, rt_task_await_word_typed_unique_text_raw,
        rt_task_await_word_typed_raw, rt_task_await_word_typed_packet_raw},
    [TASK_RUNTIME_NATIVE_OUTCOMES] = {rt_scheduler_open_native_outcomes, rt_scheduler_close_native_outcomes,
        0, rt_task_spawn_native_word_raw, rt_task_await_native_unique_text_raw,
        rt_task_await_native_word_raw, rt_task_await_native_packet_raw}
};

typedef struct Table {
    Record *receiver, *contract;
    size_t offset;
    struct Table *next;
} Table;

typedef struct RowLiteral {
    const char *layout;
    size_t offset;
    struct RowLiteral *next;
} RowLiteral;

enum {
    PAGE = 4096, TAIL_PREFIX = 18, NATIVE_OUTCOME_TAIL_PREFIX = 22, RUNTIME_FETCH_ALIGNMENT = 8, RUNTIME_ALIGN_THRESHOLD = 64
};

static void padding(Buffer *b, size_t alignment) {
    size_t n = (alignment - b->size % alignment) % alignment;
    static const unsigned char zeros[PAGE];
    while (n > sizeof(zeros)) {
        append(b, zeros, sizeof(zeros));
        n -= sizeof(zeros);
    }
    append(b, zeros, n);
}

static Patch *patch(Encoder *e) {
    Patch *p = allocate(sizeof(Patch));
    p->offset = e->code.size;
    p->next = e->patches;
    e->patches = p;
    word(e, 0);
    return p;
}

void global_reference(Encoder *e, unsigned offset) {
    Patch *p = patch(e);
    p->global = true;
    p->data = offset;
}

static size_t global_address(Encoder *e) {
    return (e->code.size + e->data_gap + PAGE - 1) & ~(size_t)(PAGE - 1);
}

static void relocate(Encoder *e, size_t at, size_t to) {
    if (at > SIZE_MAX - 4 || !put_relative32(e->code.data, e->code.size, at, at + 4, to))
        fatal("invalid native relocation");
}

static void fixup(Encoder *e, size_t data_offset, const size_t *runtime) {
    for (Patch *p = e->patches; p; p = p->next) {
        size_t to = data_offset + p->data;
        size_t gap = 0;
        if (p->global) {
            if (p->data >= e->global_bytes) fatal("invalid global relocation");
            relocate(e, p->offset, global_address(e) + p->data);
            continue;
        }
        if (p->helper) {
            to = runtime[p->data];
        } else if (p->label) {
            if (!p->label->bound) fatal("unresolved native branch");
            to = p->label->position;
        } else if (p->instance) {
            to = p->instance->address + p->data;
            if (!p->instance->retained) fatal("call to missing instance");
        } else gap = e->data_gap;
        if (p->short_jump) {
            if (p->offset >= e->code.size || to >= e->code.size) fatal("invalid short relocation");
            int64_t delta = (int64_t)to - (int64_t)p->offset - 1;
            if (delta < -128 || delta > 127) fatal("short branch out of range");
            e->code.data[p->offset] = (unsigned char)delta;
        } else {
            if (to >= e->code.size) fatal("invalid native relocation");
            relocate(e, p->offset, to + gap);
        }
    }
    for (Table *table = e->tables; table; table = table->next) {
        size_t at = data_offset + table->offset;
        for (Dispatch *d = e->dispatches; d; d = d->next) {
            if (!derives(table->contract, d->base)) continue;
            size_t j = 0;
            while (j < d->count && d->receivers[j] != table->receiver) ++j;
            if (j == d->count) fatal("missing dynamic method target");
            Instance *target = d->targets[j];
            if (!target->retained) continue;
            size_t pos = at + d->index * sizeof(int32_t);
            if (pos < at || !put_relative32(e->code.data, e->code.size, pos, at + e->data_gap, target->address))
                fatal("invalid method table relocation");
        }
    }
}

typedef enum { DIRECT_IMAGE, NATIVE_IMAGE, LIBRARY_IMAGE } ImageKind;

static const RuntimeImage *runtime_image(const Encoder *e) {
    if (e->numa) {
        if (e->threaded) return e->cpu >= 3 ? &numa_team_avx2 : &numa_team;
        return e->cpu >= 3 ? &numa_avx2 : &numa;
    }
    if (e->threaded) return e->cpu >= 3 ? &team_avx2 : &team;
    return e->cpu >= 3 ? &avx2 : &baseline;
}

static unsigned relocated_runtime_section(const unsigned *redirect, unsigned section) {
    return redirect && redirect[section] ? redirect[section] : section;
}

static unsigned runtime_closure(const RuntimeImage *image, const Encoder *e, const unsigned *redirect,
                                bool *live, unsigned *pending) {
    unsigned count = 0;
    for (Patch *p = e->patches; p; p = p->next) {
        if (!p->helper) continue;
        unsigned section = relocated_runtime_section(redirect, image->helpers[p->data]);
        if (!section) fatal("unavailable runtime helper");
        if (!live[section]) pending[count++] = section;
        live[section] = true;
    }
    for (unsigned i = 0; i < count; ++i) {
        const RuntimeBlock *b = image->blocks + pending[i];
        for (unsigned j = 0; j < b->count; ++j) {
            unsigned next = relocated_runtime_section(redirect, image->links[b->first + j].target);
            if (!live[next]) pending[count++] = next;
            live[next] = true;
        }
    }
    return count;
}

#include "native_header_result_indices.h"
#define HEADER_RESULT_ID(N) rt_transfer_header_result_except_##N,
static const unsigned header_result_transfers[]={QS_NATIVE_HEADER_RESULT_INDICES(HEADER_RESULT_ID)};
#undef HEADER_RESULT_ID

static unsigned native_header_result_transfer(const Instance *i) {
    unsigned mode=i->outcome_header_result;
    if (mode==OUTCOME_TEXT_STATIC) return rt_thread_transfer_unique_list;
    if (mode==OUTCOME_TEXT_OWNED) return rt_transfer_owned_header_result;
    if (mode>=HEADER_PATTERN_BASE && mode-HEADER_PATTERN_BASE<sizeof(header_result_transfers)/sizeof(*header_result_transfers))
        return header_result_transfers[mode-HEADER_PATTERN_BASE];
    fatal("invalid native header success cleanup layout");
}

static unsigned native_outcome_release_helper(Program *p, bool native_only) {
    if (p->has_native_recursive_row_outcomes) {
        if (p->has_native_nested_header_outcomes)
            return native_only ? rt_release_reason_recursive_collection_rows_native_only : rt_release_reason_owned_recursive_collection_rows_native;
        return native_only ? rt_release_reason_recursive_rows_native_only : rt_release_reason_owned_recursive_rows_native;
    }
    if (p->has_native_nested_header_outcomes)
        return native_only ? rt_release_reason_nested_header_rows_native_only : rt_release_reason_owned_nested_header_rows_native;
    if (p->has_native_owned_row_outcomes)
        return native_only ? rt_release_reason_header_rows_native_only : rt_release_reason_owned_header_rows_native;
    if (p->has_native_pattern_outcomes) {
        if (p->has_native_nested_outcomes)
            return native_only ? rt_release_reason_nested_pattern_header_native_only : rt_release_reason_owned_nested_pattern_header_native;
        return native_only ? rt_release_reason_pattern_header_native_only : rt_release_reason_owned_pattern_header_native;
    }
    if (p->has_native_owned_header_outcomes) {
        if (p->has_native_nested_outcomes)
            return native_only ? rt_release_reason_nested_header_native_only : rt_release_reason_owned_nested_header_native;
        return native_only ? rt_release_reason_header_native_only : rt_release_reason_owned_header_native;
    }
    if (p->has_native_nested_outcomes)
        return native_only ? rt_release_reason_nested_native_only : rt_release_reason_owned_nested_native;
    if (p->has_native_list_outcomes)
        return native_only ? rt_release_reason_list_native_only : rt_release_reason_owned_list_native;
    return native_only ? rt_release_reason_native_only : rt_release_reason_owned_native;
}

static unsigned native_outcome_launch_helper(Program *p, bool detected) {
    if (p->has_native_nested_header_outcomes)
        return detected ? rt_typed_nested_header_launch_detected : rt_typed_nested_header_launch;
    if (p->has_native_row_outcomes) return detected ? rt_typed_row_launch_detected : rt_typed_row_launch;
    if (p->has_native_header_outcomes)
        return p->has_native_nested_outcomes ?
            (detected ? rt_typed_collection_launch_detected : rt_typed_collection_launch) :
            (detected ? rt_typed_header_launch_detected : rt_typed_header_launch);
    return p->has_native_nested_outcomes ? (detected ? rt_typed_nested_launch_detected : rt_typed_nested_launch) :
           p->has_native_list_outcomes ? (detected ? rt_typed_list_launch_detected : rt_typed_list_launch) :
           (detected ? rt_typed_launch_detected : rt_typed_launch);
}

static unsigned *reason_redirects(Program *program, const RuntimeImage *image, const bool *live, ImageKind kind) {
    bool external = kind == LIBRARY_IMAGE || program->library;
    for (Instance *i = program->instances; i && !external; i = i->next)
        external |= i->retained && (i->external_imports || i->external_variant || i->exported);
    bool outside = external || program->trials || program->contexts || program->has_context || program->coverage;
    bool generic = live[image->helpers[rt_fail]], static_header = live[image->helpers[rt_fail_static_header]],
         owned_header = live[image->helpers[rt_fail_owned_header]] || live[image->helpers[rt_fail_move_header]];
    bool codes = runtime_reason_codes_only(outside, generic, static_header, owned_header);
    if (live[image->helpers[rt_catch_code_span]] && !codes)
        fatal("native code reason span escaped code-only image proof");
    if (live[image->helpers[rt_catch_static_header_span]] && !runtime_reason_static_headers_only(outside,generic,owned_header))
        fatal("native static reason span escaped immutable header image proof");
    bool native = program->has_native_diagnostics;
    if ((live[image->helpers[rt_catch_native_header_span]] ||
         live[image->helpers[rt_catch_native_static_header]]) &&
        ((!native && !program->has_native_managed_outcomes) || external || generic || owned_header))
        fatal("native diagnostic reason span escaped immutable header image proof");
    if (!native && !runtime_reason_headers_only(outside, generic)) return NULL;
    const unsigned pairs[][2] = {
        {rt_fail_code, !native && codes ? rt_fail_code_only : rt_fail_code},
        {rt_release_reason_payload, program->has_owned_native_outcomes ?
            native_outcome_release_helper(program, !external && !generic && !owned_header) :
            native && (external || generic) ? rt_release_reason_payload :
            owned_header ? rt_release_reason_header : rt_release_reason_code},
        {rt_reason_view, native ? rt_reason_view_native_checked : codes ? rt_reason_view_code : rt_reason_view_header},
        {rt_report_reason, native ? rt_report_reason_native_checked : codes ? rt_report_code : rt_report_header},
        {rt_sim_point, program->has_native_task_outcomes ? rt_sim_native_point : rt_sim_point},
        {rt_sim_sleep, program->has_native_task_outcomes ? rt_sim_native_sleep : rt_sim_sleep}
    };
    unsigned *redirect = allocate(image->count * sizeof(*redirect));
    bool any = false;
    for (size_t j = 0; j < sizeof(pairs) / sizeof(*pairs); ++j) {
        unsigned from = image->helpers[pairs[j][0]], to = image->helpers[pairs[j][1]];
        if (!from || !to || from == to || !live[from]) continue;
        bool whole_entry = true;
        for (unsigned k = 0; k < image->link_count; ++k)
            if (image->links[k].target == from && image->links[k].addend != -4) { whole_entry = false; break; }
        if (whole_entry) { redirect[from] = to; any = true; }
    }
    return any ? redirect : NULL;
}

/* The straight-line self-extension entry is smaller when it is the
 * only required growth kernel. If ordinary growth is also used, share
 * its code rather than linking both implementations. Generated self
 * calls supply the identical three-word ABI with suffix == *dst; never
 * redirect an entry also referenced by arbitrary runtime object code. */
static unsigned *share_self_extension(const RuntimeImage *image, const bool *live, unsigned *redirect) {
    const unsigned pairs[][2]={{rt_unique_extend_self,rt_unique_extend_whole},
                              {rt_unique_extend_self16,rt_unique_extend_whole16}};
    for (unsigned j=0;j<sizeof(pairs)/sizeof(*pairs);++j) {
        unsigned from=image->helpers[pairs[j][0]], to=image->helpers[pairs[j][1]];
        if (!from || !to || from==to || !live[from] || !live[to]) continue;
        bool generated_only=true;
        for (unsigned k=0;k<image->link_count;++k)
            if (image->links[k].target==from) {generated_only=false;break;}
        if (!generated_only) continue;
        if (!redirect) redirect=allocate(image->count*sizeof(*redirect));
        redirect[from]=to;
    }
    return redirect;
}

static size_t link_runtime(Program *program, Encoder *e, ImageKind kind) {
    const RuntimeImage *image = runtime_image(e);
    Footprint *size = e->footprint;
    size->features = e->features;
    size->data = e->data.size;
    size_t code = e->code.size;
    size_t *address = allocate(image->count * sizeof(*address));
    bool *live = allocate(image->count * sizeof(*live));
    unsigned *pending = allocate(image->count * sizeof(*pending));
    unsigned count = runtime_closure(image, e, NULL, live, pending);
    unsigned *redirect = reason_redirects(program, image, live, kind);
    redirect = share_self_extension(image,live,redirect);
    if (redirect) {
        memset(live, 0, image->count * sizeof(*live));
        count = runtime_closure(image, e, redirect, live, pending);
    }
    size_t alignment = kind == DIRECT_IMAGE ? 1 : 64;
    for (unsigned i = 1; i < image->count; ++i) {
        if (!live[i]) continue;
        const RuntimeBlock *b = image->blocks + i;
        Buffer *out = b->executable ? &e->code : &e->data;
        if (!b->executable && b->alignment > alignment) alignment = b->alignment;
        size_t block_alignment = b->alignment;
        if (kind == NATIVE_IMAGE && b->executable && b->length >= RUNTIME_ALIGN_THRESHOLD &&
            block_alignment < RUNTIME_FETCH_ALIGNMENT)
            block_alignment = RUNTIME_FETCH_ALIGNMENT;
        padding(out, block_alignment);
        address[i] = out->size;
        append(out, runtime_data + b->offset, b->length);
        if (b->executable) list_region(program, address[i], out->size, (const char *)runtime_data + b->label);
        else list_data(program, address[i], out->size, "runtime constants", NULL);
    }
    size->helpers = e->code.size - code;
    size->constants = e->data.size - size->data;
    padding(&e->code, alignment);
    size_t data_offset = e->code.size;
    e->data_gap = kind == NATIVE_IMAGE && data_offset % PAGE ? PAGE : 0;
    append(&e->code, e->data.data, e->data.size);
    size->total = e->code.size;
    size->padding = size->total - size->headers - size->instructions - size->startup -
                    size->data - size->helpers - size->constants;
    for (unsigned i = 0; i < count; ++i) {
        unsigned section = pending[i];
        if (!image->blocks[section].executable) address[section] += data_offset;
    }
    for (unsigned i = 0; i < count; ++i) {
        unsigned section = pending[i];
        const RuntimeBlock *b = image->blocks + section;
        for (unsigned j = 0; j < b->count; ++j) {
            const RuntimeLink *r = &image->links[b->first + j];
            size_t at = address[section] + r->offset;
            unsigned target = relocated_runtime_section(redirect, r->target);
            int64_t delta = (int64_t)address[target] + r->addend - (int64_t)at;
            if (!image->blocks[target].executable) delta += (int64_t)e->data_gap;
            if (!b->executable) delta -= (int64_t)e->data_gap;
            if (!put_displacement32(e->code.data, e->code.size, at, delta))
                fatal("runtime relocation out of range");
        }
    }
    size_t runtime[RT_COUNT] = {0};
    for (unsigned i = 1; i < RT_COUNT; ++i) runtime[i] = address[relocated_runtime_section(redirect, image->helpers[i])];
    fixup(e, data_offset, runtime);
    return data_offset;
}

static size_t method_table(Encoder *e, Instruction *op) {
    for (Table *t = e->tables; t; t = t->next)
        if (t->receiver == op->receiver && t->contract == op->contract) return t->offset;
    padding(&e->data, 8);
    Table *t = allocate(sizeof(Table));
    *t = (Table){op->receiver, op->contract, e->data.size, e->tables};
    e->tables = t;
    size_t count = view_root(t->contract)->method_count;
    size_t size = (count ? count : 1) * sizeof(int32_t);
    append(&e->data, allocate(size), size);
    return t->offset;
}

static void runtime_reference(Encoder *e, size_t offset) {
    if (!offset || offset >= RT_COUNT) fatal("invalid runtime target");
    const RuntimeImage *image = runtime_image(e);
    if (e->cpu >= 3 && image->avx2[offset]) e->features |= ISA_AVX2;
    Patch *p = patch(e);
    p->helper = true;
    p->data = offset;
}

static void helper(Encoder *e, size_t offset) {
    byte(e, 0xe8);
    runtime_reference(e, offset);
}

static void thread_slot(Encoder *e, unsigned id, unsigned offset) {
    encode(e, 0x48, 0x8d, 0x05);
    runtime_reference(e, id);
    encode(e, 0x48, 0x89, 0x47, offset);
}

void branch(Encoder *e, unsigned condition, Label *target) {
    if (condition) encode(e, 0x0f, condition);
    else byte(e, 0xe9);
    patch(e)->label = target ? target : e->leave;
}

void table_address(Encoder *e) {
    padding(&e->data, 8);
    encode(e, 0x48, 0x8d, 0x15);
    patch(e)->data = e->data.size;
}

static void align_loop(Encoder *e, unsigned alignment) {
    static const unsigned char nops[][9] = {
        {0}, {0x90}, {0x66, 0x90}, {0x0f, 0x1f, 0}, {0x0f, 0x1f, 0x40, 0},
        {0x0f, 0x1f, 0x44, 0, 0}, {0x66, 0x0f, 0x1f, 0x44, 0, 0},
        {0x0f, 0x1f, 0x80, 0, 0, 0, 0}, {0x0f, 0x1f, 0x84, 0, 0, 0, 0, 0},
        {0x66, 0x0f, 0x1f, 0x84, 0, 0, 0, 0, 0}
    };
    if (alignment > e->alignment) e->alignment = alignment;
    size_t remaining = (alignment - e->code.size % alignment) % alignment;
    if (remaining > 15) {
        remaining -= 2;
        encode(e, 0xeb, remaining);
    }
    while (remaining) {
        size_t n = remaining > 9 ? 9 : remaining;
        append(&e->code, nops[n], n);
        remaining -= n;
    }
}

void mark(Encoder *e, Label *l) {
    if (l->bound) fatal("native branch bound twice");
    if (l->alignment) align_loop(e, l->alignment);
    l->bound = true;
    l->position = e->code.size;
}

static size_t text_data(Encoder *e, const char *text, size_t n, size_t width) {
    padding(&e->data, 8);
    append(&e->data, &n, 8);
    size_t offset = e->data.size;
    append(&e->data, text, n * width);
    append(&e->data, "\0", width);
    return offset;
}

static void text_reference(Encoder *e, unsigned reg, size_t offset) {
    encode(e, reg >= 8 ? 0x4c : 0x48, 0x8d, 0x05 | ((reg & 7) << 3));
    patch(e)->data = offset;
}

static void literal_units(Encoder *e, unsigned reg, const char *text, size_t n, size_t width) {
    text_reference(e, reg, text_data(e, text, n, width));
}

static void literal_text_address(Encoder *e, unsigned reg, int slot, bool header) {
    if (!e->literal_offsets)
        e->literal_offsets = allocate((size_t)e->function->slots * sizeof(*e->literal_offsets));
    size_t *offset = e->literal_offsets + slot;
    if (!*offset) {
        Instruction *literal = e->function->storage[slot].literal;
        *offset = text_data(e, literal->text, literal->imm, literal->op == TEXT16 ? 2 : 1);
    }
    text_reference(e, reg, *offset - (header ? sizeof(uint64_t) : 0));
}

static void whole_text_address(Encoder *e, unsigned reg, int slot) {
    literal_text_address(e, reg, slot, true);
}

static bool text_range_home(Storage slot) {
    return slot.text_home == TEXT_HOME_SPAN || slot.text_home == TEXT_HOME_SLICE;
}

static void whole_text_pointer(Encoder *e, unsigned reg, int slot) {
    if (text_range_home(e->function->storage[slot])) fatal("text span used as a whole header");
    if (e->function->storage[slot].text_home == TEXT_HOME_LITERAL) whole_text_address(e, reg, slot);
    else load_scalar(e, reg, slot);
}

void text_span_words(Encoder *e, int slot, unsigned pointer, unsigned length) {
    Storage source = e->function->storage[slot];
    if (source.text_home == TEXT_HOME_LITERAL) {
        literal_units(e, pointer, source.literal->text, source.literal->imm, source.literal->op == TEXT16 ? 2 : 1);
        load_constant(e, length, source.literal->imm);
    } else if (source.text_home == TEXT_HOME_SLICE) {
        unsigned base = displacement(e, slot);
        if (pointer >= 8 || pointer == length || pointer == SP || pointer == BP)
            fatal("invalid owned text slice registers");
        frame_access(e, 0x8b, pointer, base);
        Label *empty = allocate(sizeof(Label));
        encode(e, 0x48, 0x85, 0xc0 | (pointer << 3) | pointer);
        branch(e, 0x84, empty);
        if (length >= 8) byte(e, 0x44);
        byte(e, 0x8b);
        frame_bytes(e, length, base + 12);
        encode(e, length >= 8 ? 0x4c : 0x48, 0x01, 0xc0 | ((length & 7) << 3) | pointer);
        encode(e, 0x48, 0x83, 0xc0 | pointer, ALLOCATION_HEADER);
        mark(e, empty);
        if (length >= 8) byte(e, 0x44);
        byte(e, 0x8b);
        frame_bytes(e, length, base + 8);
    } else if (source.text_home == TEXT_HOME_SPAN || source.text_home == TEXT_HOME_VALUE) {
        unsigned base = displacement(e, slot);
        frame_access(e, 0x8b, pointer, base);
        frame_access(e, 0x8b, length, base + (source.text_home == TEXT_HOME_SPAN ? 8 : 16));
    } else {
        if (pointer >= 8 || pointer == length || pointer == SP || pointer == BP)
            fatal("invalid whole text span registers");
        whole_text_pointer(e, pointer, slot);
        load_constant(e, length, 0);
        Label *empty = allocate(sizeof(Label));
        encode(e, 0x48, 0x85, 0xc0 | (pointer << 3) | pointer);
        branch(e, 0x84, empty);
        encode(e, length >= 8 ? 0x4c : 0x48, 0x8b);
        address_bytes(e, pointer, length, 0);
        encode(e, 0x48, 0x83, 0xc0 | pointer, TEXT_PREFIX);
        mark(e, empty);
    }
}

void text_cursor_words(Encoder *e, int slot) {
    if (e->function->storage[slot].text_home == TEXT_HOME_LITERAL) {
        literal_text_address(e, DX, slot, false);
        load_constant(e, CX, e->function->storage[slot].literal->imm);
    } else text_span_words(e, slot, DX, CX);
}

static void borrowed_span_pointer(Encoder *e, int slot) {
    Storage source = e->function->storage[slot];
    if (source.fixed_array) {
        frame_access(e, 0x8d, AX, source.fixed_origin->scratch);
        return;
    }
    unsigned base = displacement(e, slot);
    frame_access(e, 0x8b, AX, base);
    if ((source.list_home || source.slice_home) && !source.borrowed_list)
        encode(e, 0x48, 0x83, 0xc0, ALLOCATION_HEADER);
    if (source.slice_home) {
        byte(e, 0x8b);
        frame_bytes(e, DX, base + 12);
        encode(e, 0x48, 0x01, 0xd0);
    }
}

static void borrowed_span_words(Encoder *e, int slot, unsigned width) {
    Storage source = e->function->storage[slot];
    borrowed_span_pointer(e, slot);
    if (source.fixed_array) {
        const Instruction *origin = source.fixed_origin;
        size_t count = origin->imm >> 32;
        unsigned actual_width = element_bytes(element(instruction_type(origin->imm)));
        if (width != actual_width) fatal("incompatible direct fixed-array argument span");
        load_constant(e, DX, count);
        return;
    }
    if (borrowed_fixed_count(source)) {
        if (width != source.slice_width) fatal("incompatible fixed borrowed-array argument span");
        load_constant(e, DX, source.fixed_count);
        return;
    }
    unsigned base = displacement(e, slot);
    if (source.slice_home) {
        byte(e, 0x8b);
        frame_bytes(e, DX, base + 8);
    } else frame_access(e, 0x8b, DX, base + (source.list_home ? 8 : 16));
}

static void packed_span(Encoder *e, int slot) {
    if (e->function->storage[slot].fixed_array) {
        const Instruction *origin = e->function->storage[slot].fixed_origin;
        frame_access(e, 0x8d, SI, origin->scratch);
        load_constant(e, DX, origin->imm >> 32);
        return;
    }
    if (!e->function->storage[slot].packed) fatal("noncontiguous packed span");
    unsigned base = displacement(e, slot);
    frame_access(e, 0x8b, SI, base);
    if (!e->function->storage[slot].borrowed_list) encode(e, 0x48, 0x83, 0xc6, ALLOCATION_HEADER);
    if (borrowed_fixed_count(e->function->storage[slot])) {
        load_constant(e, DX, e->function->storage[slot].fixed_count);
    } else if (e->function->storage[slot].slice_home) {
        byte(e, 0x8b);
        frame_bytes(e, AX, base + 12);
        encode(e, 0x48, 0x01, 0xc6);
        byte(e, 0x8b);
        frame_bytes(e, DX, base + 8);
    } else frame_access(e, 0x8b, DX, base + 8);
}

static void literal_address(Encoder *e, unsigned reg, const char *text, size_t n) {
    literal_units(e, reg, text, n, 1);
}

static void row_literal_data(Encoder *e, const char *layout) {
    RowLiteral *literal = e->rows;
    while (literal && literal->layout != layout) literal = literal->next;
    if (!literal) {
        padding(&e->data, _Alignof(RowLayout));
        literal = allocate(sizeof(*literal));
        *literal = (RowLiteral){(char *)layout, e->data.size, e->rows};
        e->rows = literal;
        const RowLayout *row = (const RowLayout *)layout;
        append(&e->data, layout, row_layout_size(row->count, row->slots));
    }
    encode(e, 0x48, 0x8d, 0x15);
    patch(e)->data = literal->offset;
}

static void row_literal(Encoder *e, Instruction *op) {
    row_literal_data(e, row_bytes(op));
}

unsigned displacement(Encoder *e, int slot) {
    if (slot < 0 || slot >= e->function->slots) fatal("invalid frame slot");
    if (e->scalar && slot) return scalar_offset(e, slot);
    unsigned offset = e->function->storage[slot].offset;
    if ((!slot && !e->function->full_slots) ||
        (!offset && slot && !e->function->storage[slot].zero_offset) || offset >= e->function->frame_bytes)
        fatal("unavailable native frame slot");
    return offset;
}

void call_instance(Encoder *e, Instance *i) {
    byte(e, 0xe8);
    patch(e)->instance = i;
}

static unsigned tail_prefix(const Instance *i) {
    return i->tail_outcomes ? NATIVE_OUTCOME_TAIL_PREFIX : TAIL_PREFIX;
}

void jump_instance(Encoder *e, Instance *i) {
    byte(e, 0xe9);
    Patch *p = patch(e);
    p->instance = i;
    if (!e->scalar && i->tail_slots) p->data = tail_prefix(i);
}

static void address(Encoder *e, unsigned reg, int slot) {
    frame_access(e, indirect_table_home(e->function, slot) ? 0x8b : 0x8d, reg, displacement(e, slot));
}

static bool leaf_state_in_di(const Instance *i) {
    // Legacy argument packets use REP MOVSQ, which overwrites DI.
    return i->outcome_leaf && (!i->arguments || i->typed_arguments);
}

static void context(Encoder *e) {
    if (leaf_state_in_di(e->function)) return;
    if (uses_pin(e->function, PIN_STATE)) frame_access(e, 0x8b, DI, e->function->frame_bytes - 16);
    else encode(e, 0x4c, 0x89, 0xe7);
}

static void result_address(Encoder *e) {
    if (uses_pin(e->function, PIN_RESULT)) frame_access(e, 0x8b, SI, e->function->frame_bytes - 8);
    else encode(e, 0x4c, 0x89, 0xee);
}

static void store_view(Encoder *e, int slot) {
    unsigned dst = displacement(e, slot);
    frame_access(e, 0x89, AX, dst);
    frame_access(e, 0x89, CX, dst + 16);
}

static void state_operand(Encoder *e, unsigned opcode, unsigned field, unsigned offset) {
    unsigned mode = offset ? 0x40 : 0;
    if (leaf_state_in_di(e->function)) encode(e, opcode, mode | (field << 3) | DI);
    else if (uses_pin(e->function, PIN_STATE)) {
        frame_access(e, 0x8b, AX, e->function->frame_bytes - 16);
        encode(e, opcode, mode | (field << 3) | AX);
    } else encode(e, 0x41, opcode, mode | (field << 3) | SP, 0x24);
    if (offset) byte(e, (unsigned char)offset);
}

static void location(Encoder *e, Token *t) {
    state_operand(e, 0xc7, 0, 4);
    word(e, t->line);
}

static void check(Encoder *e, Label *target) {
    encode(e, 0x85, 0xc0);
    branch(e, 0x85, target);
}

static bool register_cell_leaf(const Instance *i) {
    return i->native_cell_pointers && i->typed_register_result && i->typed_register_arguments &&
           !i->frame_bytes && !i->pin_slots && !i->directives;
}

static bool saved_result_register(Instance *i, bool leaf) {
    return !i->typed_register_span_result && (!i->typed_register_result || ((i->typed_plain_packet || i->native_frame_register_result) && !leaf)) && !i->outcome_leaf;
}

static unsigned frame_header(Instance *i, bool leaf) {
    if (i->outcome_leaf || (leaf && register_cell_leaf(i))) return 0; // no calls or alignment-sensitive spills
    return (leaf ? 0 : FRAME_HEADER) + typed_frame_padding(i->saved, !saved_result_register(i, leaf)) +
           (i->tail_slots ? 16 : 0) + (typed_outcome_indirect(i) ? 16 : 0) + (i->diagnostic_result_stride ? 16 : 0);
}

static bool saved_frame_base(const Instance *i) {
    if (register_cell_leaf(i)) return false;
    return !i->outcome_leaf || i->frame_bytes || (i->arguments && !i->typed_register_arguments);
}

static void restore_registers(Encoder *e, Instance *i) {
    if (i->saved >= 3) encode(e, 0x41, 0x5f);
    if (i->saved >= 2) encode(e, 0x41, 0x5e);
    if (i->saved >= 1) byte(e, 0x5d);
    if (saved_result_register(i, e->frame_mode != FULL_FRAME)) encode(e, 0x41, 0x5d);
    if (!leaf_state_in_di(i)) encode(e, 0x41, 0x5c);
    if (saved_frame_base(i)) byte(e, 0x5b);
}

static void leaf_guard(Encoder *e, unsigned budget) {
    unsigned extra = e->threaded ? THREAD_STATE_BYTES : 0;
    Label *framed = allocate(sizeof(Label)), *selected = allocate(sizeof(Label));
    Label *denied = allocate(sizeof(Label)), *ready = allocate(sizeof(Label));
    encode(e, 0x48, 0x8b, 0x47, FRAME_OFFSET + extra, 0x48, 0x85, 0xc0);
    branch(e, 0x85, framed);
    encode(e, 0x48, 0x8b, 0x47, STACK_LIMIT_OFFSET + extra, 0x48, 0x85, 0xc0);
    branch(e, 0x85, selected);
    load_constant(e, AX, MAX_STACK);
    branch(e, 0, selected);
    mark(e, framed);
    encode(e, 0x48, 0x8b, 0x40, FRAME_LIMIT_OFFSET);
    mark(e, selected);
    encode(e, 0x48, 0x2b, 0x47, STACK_OFFSET + extra);
    branch(e, 0x82, denied);
    encode(e, 0x48, 0x3d);
    word(e, budget);
    branch(e, 0x83, ready);
    mark(e, denied);
    load_constant(e, SI, budget);
    byte(e, 0xe9);
    runtime_reference(e, rt_stack_probe);
    mark(e, ready);
}

void compact_scalar_guard(Encoder *e, unsigned budget) {
    if (e->function->static_stack) return;
    unsigned extra = e->threaded ? THREAD_STATE_BYTES : 0;
    Label *framed = allocate(sizeof(Label)), *selected = allocate(sizeof(Label));
    Label *denied = allocate(sizeof(Label)), *ready = allocate(sizeof(Label));
    encode(e, 0x49, 0x8b, 0x42, FRAME_OFFSET + extra, 0x48, 0x85, 0xc0);
    branch(e, 0x85, framed);
    encode(e, 0x49, 0x8b, 0x42, STACK_LIMIT_OFFSET + extra, 0x48, 0x85, 0xc0);
    branch(e, 0x85, selected);
    load_constant(e, AX, MAX_STACK);
    branch(e, 0, selected);
    mark(e, framed);
    encode(e, 0x48, 0x8b, 0x40, FRAME_LIMIT_OFFSET);
    mark(e, selected);
    encode(e, 0x49, 0x2b, 0x42, STACK_OFFSET + extra);
    branch(e, 0x82, denied);
    encode(e, 0x48, 0x3d);
    word(e, budget);
    branch(e, 0x83, ready);
    mark(e, denied);
    encode(e, 0x4c, 0x89, 0xd7);
    load_constant(e, SI, budget);
    byte(e, 0xe9);
    runtime_reference(e, rt_stack_probe_scalar);
    mark(e, ready);
}

void compact_scalar_failure_args(Encoder *e, Token *site, Reason reason) {
    location(e, site);
    context(e);
    load_constant(e, SI, reason);
}

void compact_scalar_tail_failure(Encoder *e) {
    byte(e, 0xe9);
    runtime_reference(e, rt_fail_code_scalar);
}

void compact_scalar_failure(Encoder *e, Token *site, Reason reason) {
    compact_scalar_failure_args(e, site, reason);
    helper(e, rt_fail_code);
    branch(e, 0, e->leave);
}

static unsigned tail_exchange_offset(const Instance *i) {
    return FRAME_HEADER + (typed_outcome_indirect(i) ? 16 : 0) +
           (i->diagnostic_result_stride ? 16 : 0);
}

static void tail_call(Encoder *e, Instruction *op) {
    Instance *i = e->function;
    unsigned count = (unsigned)op->callee->arguments;
    if (e->frame_mode != FULL_FRAME || count >= i->tail_slots ||
        (!op->inactive && op->callee->tail_slots > i->tail_slots))
        fatal("invalid tail argument capacity");
    if (i->typed_plain_packet) {
        if (!op->callee->typed_plain_packet || op->callee->typed_register_arguments ||
            op->callee->typed_register_result) fatal("mixed native tail packet");
        for (unsigned j = 0; j < count; ++j) {
            int source = op->a + (int)j;
            if (i->tail_collection_packet && typed_list_take_argument(op->callee,(int)j)) {
                Storage home=i->storage[source];
                uint64_t mask=i->tail_list_cells;
                if (j>=64 || !(mask&(UINT64_C(1)<<j)) || !home.list_home ||
                    !home.unique_owner || home.borrowed_list || home.slice_home)
                    fatal("unproved native scalar-list tail exchange source");
                unsigned field=(unsigned)__builtin_popcountll(mask&((UINT64_C(1)<<j)-1));
                unsigned offset=(unsigned)typed_argument_offset((size_t)i->tail_slots-1+
                    (unsigned)__builtin_popcountll(i->tail_text_cells)+2u*field);
                unsigned start=displacement(e,source);
                frame_access(e,0x8b,CX,i->frame_bytes+tail_exchange_offset(i));
                frame_access(e,0x8b,AX,start);
                encode(e,0x48,0x89);
                address_bytes(e,CX,AX,offset);
                frame_access(e,0x8b,AX,start+sizeof(uint64_t));
                encode(e,0x48,0x89);
                address_bytes(e,CX,AX,offset+sizeof(uint64_t));
                encode(e,0x31,0xc0);
                frame_access(e,0x89,AX,start);
                frame_access(e,0x89,AX,start+sizeof(uint64_t));
                encode(e,0x48,0x8d);
                address_bytes(e,CX,AX,offset);
            } else if (i->tail_collection_packet && j<64 &&
                       (op->callee->tail_borrow_text_arguments&(UINT64_C(1)<<j))) {
                if (!(i->tail_text_cells&(UINT64_C(1)<<j)) ||
                    i->storage[source].text_home!=TEXT_HOME_OWNED || !i->storage[source].unique_owner)
                    fatal("unproved fresh native tail text generation");
                whole_text_pointer(e,AX,source);
                frame_access(e,0x8b,CX,i->frame_bytes+tail_exchange_offset(i));
                encode(e,0x48,0x89);
                address_bytes(e,CX,AX,(unsigned)typed_argument_offset(j));
                load_constant(e,AX,0);
                store_scalar(e,source,AX);
                continue;
            } else if (typed_text_take_argument(op->callee, (int)j)) {
                uint64_t mask = i->tail_text_cells;
                if (j >= 64 || !(mask & (UINT64_C(1) << j)) ||
                    !e->function->storage[source].unique_owner ||
                    e->function->storage[source].text_home != TEXT_HOME_OWNED)
                    fatal("unproved native text tail exchange source");
                unsigned field = (unsigned)__builtin_popcountll(mask & ((UINT64_C(1) << j) - 1));
                unsigned offset = (unsigned)typed_argument_offset((size_t)i->tail_slots - 1 + field);
                whole_text_pointer(e, AX, source);
                frame_access(e, 0x8b, CX, i->frame_bytes + tail_exchange_offset(i));
                encode(e, 0x48, 0x89);
                address_bytes(e, CX, AX, offset);
                load_constant(e, AX, 0);
                store_scalar(e, source, AX);
                frame_access(e, 0x8b, CX, i->frame_bytes + tail_exchange_offset(i));
                encode(e, 0x48, 0x8d);
                address_bytes(e, CX, AX, offset);
            } else {
                load_scalar(e, AX, source);
                frame_access(e, 0x8b, CX, i->frame_bytes + tail_exchange_offset(i));
            }
            encode(e, 0x48, 0x89);
            address_bytes(e, CX, AX, (unsigned)typed_argument_offset(j));
        }
        if (i->tail_collection_packet) {
            unsigned field=0;
            for (uint64_t bits=i->tail_text_cells;bits;bits&=bits-1,++field) {
                unsigned j=(unsigned)__builtin_ctzll(bits);
                unsigned offset=(unsigned)typed_argument_offset((size_t)i->tail_slots-1+field);
                frame_access(e,0x8b,CX,i->frame_bytes+tail_exchange_offset(i));
                encode(e,0x48,0x8d);
                address_bytes(e,CX,DI,offset);
                helper(e,rt_drop_unique_whole_text);
                if (op->callee->tail_borrow_text_arguments&(UINT64_C(1)<<j)) {
                    frame_access(e,0x8b,CX,i->frame_bytes+tail_exchange_offset(i));
                    encode(e,0x48,0x8b);
                    address_bytes(e,CX,AX,(unsigned)typed_argument_offset(j));
                    encode(e,0x48,0x89);
                    address_bytes(e,CX,AX,offset);
                }
            }
        }
        context(e);
        if (i->tail_outcomes && !i->full_slots) helper(e, rt_leave_empty);
        else {
            encode(e, 0x48, 0x89, 0xe6);
            load_constant(e, DX, i->full_slots);
            helper(e, rt_word_tail_leave);
        }
    } else {
        context(e);
        encode(e, 0x48, 0x89, 0xe6);
        load_constant(e, DX, i->full_slots);
        frame_access(e, 0x8b, CX, i->frame_bytes + tail_exchange_offset(i));
        address(e, 8, op->a);
        load_constant(e, 9, count);
        helper(e, rt_tail_leave);
    }
    check(e, e->leave);
    context(e);
    result_address(e);
    frame_access(e, 0x8b, CX, i->frame_bytes + tail_exchange_offset(i));
    if (i->typed_plain_packet) encode(e, 0x48, 0x89, 0xca);
    else encode(e, 0x48, 0x8d, 0x51, SLOT_SIZE);
    if (i->tail_outcomes) {
        if (i->tail_outcomes != op->callee->tail_outcomes) fatal("inconsistent native tail row");
        frame_access(e, 0x8b, 8, i->frame_bytes + FRAME_HEADER);
        if (op->callee->diagnostic_result_stride) {
            if (!i->diagnostic_result_stride) fatal("native tail lacks diagnostic destination");
            frame_access(e, 0x8b, 9, i->frame_bytes + FRAME_HEADER + 16);
        }
    }
    adjust_frame(e, i->frame_bytes + frame_header(i, false), false);
    restore_registers(e, i);
    jump_instance(e, op->callee);
}

static bool narrow_helper(Encoder *e, Instruction *op) {
    return op->inactive || op->narrow || e->cpu < 3 ||
           (e->profile && !(profile_features(e->profile) & CPU_HAS_AVX2));
}

static unsigned text_variant(Encoder *e, bool narrow) {
    return narrow ? 0 : e->auto_text && !e->profile ? 2 : 1;
}

static size_t select_helper(Encoder *e, Instruction *op, size_t fallback) {
    bool narrow = narrow_helper(e, op);
    TextKernel kernel = text_kernel(op);
    if (kernel) {
#define SEARCH_ENTRY(name) {name, name##_target, name##_auto}
        static const size_t routines[][3] = {
            [TEXT_SPLIT] = SEARCH_ENTRY(rt_split)
        };
#undef SEARCH_ENTRY
        unsigned variant = text_variant(e, narrow);
        if (kernel != TEXT_SPLIT)
            fatal("text operation must use native spans or whole headers");
        return routines[kernel][variant];
    }
    Type type = instruction_type(op->imm);
    Type item = element(type);
    switch (op->op) {
    case COMPARE: return rt_compare;
    case FIND: return rt_find;
    case COUNT: return rt_count;
    case SUBSTRING: fatal("substring predicate must use a native span");
    case APPEND: return op->contract ? rt_view_append : fallback;
    case SET:
        if (op->contract) return rt_view_set;
        return wide_string(type) ? rt_set16 : byte_string(type) ? rt_text_set : fallback;
    case TEXT_FORMAT: {
        bool real = false;
        for (unsigned j = 0; j < (op->imm & TEXT_PARTS); ++j)
            if (floating(list_leaf((unsigned char)op->text[j]))) real = true;
        if (op->imm >> 16) return real ? rt_format_fixed : rt_format_fixed_plain;
        return real ? rt_format_parts : rt_format_parts_plain;
    }
    case PRINT: case FORMAT:
        if (op->op == PRINT && e->threaded && (op->imm & END_PRINT)) return rt_thread_print_end;
        if (table_type(op->imm)) {
            Type key = table_key(op->imm), value = list_leaf(table_item(op->imm));
            bool real = floating(key) || floating(value);
            bool wide = wide_string(key) || wide_string(value);
            if (op->op == FORMAT) {
                if (wide) return real ? rt_format_table_mixed : rt_format_table_wide;
                return real ? rt_format_table_real : rt_format_table;
            }
            if (wide) return real ? rt_print_table_mixed : rt_print_table_wide;
            return real ? rt_print_table_real : rt_print_table;
        }
        if (op->op == FORMAT) {
            if (wide_string(list_leaf(type))) return rt_format16;
            return floating(list_leaf(type)) ? rt_format : rt_format_plain;
        }
        if (wide_string(list_leaf(type))) return rt_print16;
        if (type & LIST) return floating(list_leaf(type)) ? rt_print_reals : rt_print_list;
        if (byte_string(type)) return rt_print_text;
        fatal("invalid native print type");
    case TEXT_EXTEND: return op->imm & WIDE_TEXT ? rt_extend16 : fallback;
    case REDUCE: {
        if (((op->imm >> 8) & 255) != SUM && string(item)) return rt_extreme_text;
        fatal("scalar reduction must use a native contiguous packet");
    }
    case SORT:
        switch (element_bytes(item)) {
        case 1: return rt_sort8;
        case 2: return rt_sort16;
        case 4: return rt_sort32;
        case 8: return rt_sort64;
        default: return wide_string(item) ? rt_sort_wide : rt_sort_text;
        }
    case STRING_OP: {
        if (type == TEXT_REVERSED) return rt_reversed;
        if (type >= STRIP && type <= RSTRIP) {
            if (op->b) return rt_strip_set;
            Type text = unqualified(op->imm >> 8);
            return text == UTF8 ? rt_strip8 : text == UTF16 ? rt_strip16 : rt_strip;
        }
        if (wide_string((op->imm >> 8) & ~LIST)) {
            switch (type) {
            case SPLIT: return rt_split16;
            case JOIN: return rt_join16;
            case LINES: return rt_lines16;
            case UPPER: case LOWER: return rt_case;
            default: fatal("invalid utf16 string method");
            }
        }
        if (type == LINES) return unqualified(op->imm >> 8) == UTF8 ? rt_lines8 : rt_lines;
        static const size_t methods[] = {
            [UPPER] = rt_case, [LOWER] = rt_case,
            [JOIN] = rt_join
        };
        if (type > LINES || !methods[type]) fatal("invalid string method");
        return methods[type];
    }
    default: return fallback;
    }
}

static void runtime_context(Encoder *e, Instruction *op) {
    if (op->pins) preserve_pins(e, op->pins, false);
    context(e);
}

// Marshal register-resident scalar operands before setting the runtime
// state pointer in RDI or loading span pointers. Explicit register pins may
// also require a simultaneous RDX/RCX move; save them before any clobber.
static void runtime_scalar_context(Encoder *e, Instruction *op, int dx, int cx) {
    if (op->pins) preserve_pins(e, op->pins, false);
    PacketScalarOrder order = dx && cx ? packet_scalar_order(e->function->storage[dx].reg,
                                                                e->function->storage[cx].reg, DX, CX) :
                                            SCALAR_DX_FIRST;
    if (order != SCALAR_DX_FIRST) {
        if (order == SCALAR_SWAP) {
            load_scalar(e, AX, dx);
            load_scalar(e, CX, cx);
            move_scalar(e, DX, AX, false);
        } else {
            load_scalar(e, CX, cx);
            load_scalar(e, DX, dx);
        }
    } else {
        if (dx) load_scalar(e, DX, dx);
        if (cx) load_scalar(e, CX, cx);
    }
    context(e);
}

// A one-word packet is a scalar, a whole-text header address, or a
// fixed typed array pointer. Compute pointer words before assigning context.
static void typed_single_word(Encoder *e, Instance *callee, int index, int slot) {
    if (typed_text_take_argument(callee, index)) {
        Storage home = e->function->storage[slot];
        if (home.text_home != TEXT_HOME_OWNED || !home.unique_owner)
            fatal("private text argument escaped its native owner home");
        address(e, AX, slot);
    } else if (typed_list_take_argument(callee, index)) {
        Storage home = e->function->storage[slot];
        if (!home.list_home || !home.unique_owner || home.borrowed_list || home.slice_home)
            fatal("private list argument escaped its native owner home");
        address(e, AX, slot);
    } else if (typed_list_argument(callee, index)) {
        if (!typed_fixed_argument(callee, index)) fatal("multiword borrowed list argument");
        borrowed_span_pointer(e, slot);
    } else if (typed_table_argument(callee, index)) {
        if (!native_table_home(e->function->storage[slot]))
            fatal("table argument escaped its native home");
        address(e, AX, slot);
    } else if (typed_text_argument(callee, index)) {
        if (typed_text_span_argument(callee, index)) fatal("multiword borrowed text argument");
        if (e->function->storage[slot].text_home) whole_text_pointer(e, AX, slot);
        else {
            if (callee->typed_table_arguments) fatal("native table query escaped its proven whole-text header");
            frame_access(e, 0x8b, AX, displacement(e, slot) + 16);
            Label *empty = allocate(sizeof(Label));
            encode(e, 0x48, 0x85, 0xc0);
            branch(e, 0x84, empty);
            load_scalar(e, AX, slot);
            encode(e, 0x48, 0x83, 0xe8, sizeof(uint64_t));
            mark(e, empty);
        }
    } else load_scalar(e, AX, slot);
}

// Register packets use the same word order as the memory packet. No
// temporary frame is necessary for the common small native argument shapes.
static bool typed_register_packet(Encoder *e, Instruction *op) {
    Instance *callee = op->callee;
    unsigned words = callee->typed_register_arguments;
    if (!words || typed_result_packet(callee) || callee->typed_list_take_arguments || callee->typed_text_take_arguments) return false;
    if (op->pins || op->dispatch || op->tail) fatal("invalid typed register packet");
    int slot = op->a;
    if (callee->arguments == 1) {
        if (words == 2) {
            if (typed_list_argument(callee, 0))
                borrowed_span_words(e, slot, typed_list_width(callee, 0));
            else if (typed_text_span_argument(callee, 0)) text_span_words(e, slot, AX, DX);
            else fatal("invalid typed span packet");
            move_scalar(e, CX, DX, false);
            move_scalar(e, DX, AX, false);
        } else {
            typed_single_word(e, callee, 0, slot);
            move_scalar(e, DX, AX, false);
        }
    } else {
        if (words != 2 || callee->arguments != 2 || typed_pair_arguments(callee))
            fatal("invalid typed register word count");
        // Two scalar sources may live in each other's destination registers.
        // Whole-text header sources retain the ordinary packet staging path.
        if (callee->typed_text_arguments) return false;
        bool first = typed_list_argument(callee, 0) || typed_table_argument(callee, 0),
             second = typed_list_argument(callee, 1) || typed_table_argument(callee, 1);
        if (!first && !second) {
            runtime_scalar_context(e, op, slot, slot + 1);
            return true;
        }
        if (!first) {
            load_scalar(e, CX, slot);
            typed_single_word(e, callee, 1, slot + 1);
            move_scalar(e, DX, CX, false);
            move_scalar(e, CX, AX, false);
        } else {
            typed_single_word(e, callee, 1, slot + 1);
            move_scalar(e, CX, AX, false);
            typed_single_word(e, callee, 0, slot);
            move_scalar(e, DX, AX, false);
        }
    }
    context(e);
    return true;
}

static void invoke_helper(Encoder *e, Instruction *op, size_t id) {
    helper(e, id);
    if (op->pins) preserve_pins(e, op->pins, true);
}

static void signal_failure(Encoder *e, Instruction *op, Reason reason) {
    location(e, op->token);
    if (e->frame_mode != FULL_FRAME) {
        if (op->target) fatal("invalid local failure in leaf frame");
        if (!e->leaf_failure) e->leaf_failure = allocate(sizeof(Label));
        load_constant(e, SI, reason);
        branch(e, 0, e->leaf_failure);
        return;
    }
    runtime_context(e, op);
    load_constant(e, SI, reason);
    invoke_helper(e, op, rt_fail_code);
    branch(e, 0, op->target);
}

static void scalar_span_operand(Encoder *e, unsigned base, unsigned width, unsigned opcode, unsigned reg, unsigned offset) {
    if (width == 2) byte(e, 0x66);
    else if (width == 8) byte(e, 0x48);
    byte(e, (unsigned char)opcode);
    address_bytes(e, base, reg, offset);
}

static void small_span_operand(Encoder *e, unsigned width, unsigned opcode, unsigned reg, unsigned offset) {
    scalar_span_operand(e,SI,width,opcode,reg,offset);
}

static void fixed_scalar_reverse(Encoder *e, Instruction *op) {
    const Instruction *origin=e->function->storage[op->dst].fixed_origin;
    unsigned width=element_bytes(element(instruction_type(op->imm)));
    uint32_t count=(uint32_t)(origin->imm>>32);
    DirectArrayReverse plan;
    if (!direct_array_reverse(count,width,&plan)) fatal("invalid fixed scalar reverse payload");
    if (!plan.pairs) return;
    unsigned load=width==1?0x8a:0x8b, store=width==1?0x88:0x89;
    frame_access(e,0x8d,SI,origin->scratch);
    if (small_fixed_span_count(e->function,op->dst)) {
        for (uint32_t j=0;j<plan.pairs;++j) {
            unsigned first=j*width,last=(unsigned)plan.last_offset-first;
            small_span_operand(e,width,load,AX,first);
            small_span_operand(e,width,load,DX,last);
            small_span_operand(e,width,store,DX,first);
            small_span_operand(e,width,store,AX,last);
        }
        return;
    }
    frame_access(e,0x8d,DI,origin->scratch+(unsigned)plan.last_offset);
    Label *loop=allocate(sizeof(Label));
    mark(e,loop);
    scalar_span_operand(e,SI,width,load,AX,0);
    scalar_span_operand(e,DI,width,load,DX,0);
    scalar_span_operand(e,SI,width,store,DX,0);
    scalar_span_operand(e,DI,width,store,AX,0);
    encode(e,0x48,0x83,0xc6,width); // add rsi, width
    encode(e,0x48,0x83,0xef,width); // sub rdi, width
    encode(e,0x48,0x39,0xfe);       // cmp rsi, rdi
    branch(e,0x82,loop);
}

// Accumulate at the element's actual width, and check every intermediate
// addition just as the checked scalar span kernel does.
static bool inline_fixed_sum(Encoder *e, Instruction *op, Type item) {
    if (!inline_fixed_sum_supported(e->function, op)) return false;
    uint32_t count = (uint32_t)small_inline_sum_count(e->function, op);
    if (!count) {
        load_constant(e, AX, 0);
        store_scalar(e, op->dst, AX);
        return true;
    }
    unsigned width = element_bytes(item);
    bool checked = (op->reasons & (1u << P_OVERFLOW)) != 0;
    bool uns = unsigned_type(unqualified(item));
    Label *overflow = checked ? allocate(sizeof(Label)) : NULL;
    borrowed_span_pointer(e, op->a);
    move_scalar(e, SI, AX, false);
    load_constant(e, AX, 0);
    for (uint32_t j = 0; j < count; ++j) {
        small_span_operand(e, width, width == 1 ? 0x02 : 0x03, AX, j * width);
        if (overflow) branch(e, uns ? 0x82 : 0x80, overflow);
    }
    if (width < 4) {
        if (!uns) byte(e, 0x48);
        encode(e, 0x0f, (uns ? 0xb6 : 0xbe) + (width == 2), 0xc0);
    } else if (width == 4 && !uns) encode(e, 0x48, 0x63, 0xc0);
    store_scalar(e, op->dst, AX);
    if (overflow) {
        Label *done = allocate(sizeof(Label));
        branch(e, 0, done);
        mark(e, overflow);
        signal_failure(e, op, P_OVERFLOW);
        mark(e, done);
    }
    return true;
}

static bool inline_fixed_search(Encoder *e, Instruction *op, int searched) {
    uint32_t count = small_fixed_span_count(e->function, searched);
    Type item = unqualified(element(instruction_type(op->imm))) & ~WRAP;
    if (!inline_fixed_search_supported(e->function, op)) return false;
    unsigned width = element_bytes(item);
    load_scalar(e, DX, packed_search_needle(op));
    borrowed_span_pointer(e, searched);
    move_scalar(e, SI, AX, false);
    if (op->op == COUNT) {
        load_constant(e, AX, 0);
        for (uint32_t j = 0; j < count; ++j) {
            small_span_operand(e, width, width == 1 ? 0x38 : 0x39, DX, j * width);
            encode(e, 0x0f, 0x94, 0xc1, 0x00, 0xc8); // sete cl; add al, cl
        }
        store_scalar(e, op->dst, AX);
        return true;
    }
    if (op->op == FIND) {
        Label *found = allocate(sizeof(Label));
        for (uint32_t j = 0; j < count; ++j) {
            Label *next = allocate(sizeof(Label));
            small_span_operand(e, width, width == 1 ? 0x38 : 0x39, DX, j * width);
            branch(e, 0x85, next);
            load_constant(e, AX, j);
            branch(e, 0, found);
            mark(e, next);
        }
        signal_failure(e, op, R_ABSENT);
        mark(e, found);
    } else {
        Label *found = allocate(sizeof(Label)), *done = allocate(sizeof(Label));
        for (uint32_t j = 0; j < count; ++j) {
            small_span_operand(e, width, width == 1 ? 0x38 : 0x39, DX, j * width);
            branch(e, 0x84, found);
        }
        bool negated = op->imm >> 16;
        load_constant(e, AX, negated);
        branch(e, 0, done);
        mark(e, found);
        load_constant(e, AX, !negated);
        mark(e, done);
    }
    store_scalar(e, op->dst, AX);
    return true;
}

static void zero_upper(Encoder *e, Instruction *op, const char *where) {
    if (e->reporting) printf("  line %u  vzeroupper %s\n", op->token->line, where);
    encode(e, 0xc5, 0xf8, 0x77);
    e->upper_dirty = false;
}

static unsigned native_loop_alignment(const Instruction *head) {
    if (!head->target->counted || head->target->alignment) return 0;
    unsigned remaining = 32, alignment = 32;
    for (const Instruction *op = head->next; op && remaining; op = op->next, --remaining) {
        if ((op->op == JUMP || op->op == IF_COMPARE) && op->target == head->target) return alignment;
        if (!op->native && op->op != LABEL && op->op != JUMP && op->op != CHECK_SCOPE) return 0;
        if (op->op == APPEND || op->op == SET || op->op == ROW_SET) alignment = 64;
    }
    return 0;
}

// Forward a register result through an immediate scalar return instead of
// publishing and reloading an intermediate slot. An unlabeled fallthrough
// sequence of native-frame drops cannot run cleanup or be entered separately.
static Instruction *forwarded_register_finish(Encoder *e, Instruction *op) {
    if (e->coverage || e->reporting || e->function->preserve_ymm ||
        !e->function->typed_register_result || e->function->typed_plain_packet || e->frame_mode == FULL_FRAME || op->op != INVOKE ||
        !op->callee->typed_register_result || op->dispatch || op->tail || op->pins ||
        op->inactive || op->profile || !op->dst || e->function->storage[op->dst].reg) return NULL;
    Instruction *next = op->next;
    while (next && next->op == DROP && !next->pins && !next->profile && !next->target && !next->reasons)
        next = next->next;
    if (!next || next->op != FINISH || !next->native || next->split_result || next->inactive ||
        next->profile || next->pins || next->a != op->dst ||
        unit_storage(instruction_type(next->imm)) != unit_storage(op->callee->result)) return NULL;
    return next;
}

/* An exact product forwarding call can write directly into this
 * function's caller-owned packet. Only an immediate, unlabeled return
 * of the same flattened leaves qualifies; no local owner is transferred
 * into the forwarding frame, and a null result address propagates. */
static Instruction *forwarded_product_finish(Encoder *e, Instruction *op) {
    Instance *i = e->function;
    if (e->coverage || e->reporting || i->preserve_ymm || op->op != INVOKE ||
        !typed_product_result_mask(i) || !op->dst || op->dispatch || op->tail ||
        op->pins || op->resource || op->inactive || op->profile || op->writes_receiver ||
        !op->callee->typed_arguments || i->result != op->callee->result ||
        !same_product_packet(i->typed_product_text, i->typed_product_owned, i->typed_product_lists, (unsigned)i->results,
                             op->callee->typed_product_text, op->callee->typed_product_owned, op->callee->typed_product_lists,
                             (unsigned)op->callee->results)) return NULL;
    Instruction *next = op->next;
    while (next && next->op == DROP && !next->pins && !next->profile && !next->target &&
           !next->resource && !next->reasons && !next->inactive) {
        // A forwarded result may not bypass a local owner's destruction.
        // Immutable header/borrowed argument drops have no runtime action.
        Storage storage = i->storage[next->dst];
        unsigned home = storage.text_home;
        if (next->dst > i->arguments && home != TEXT_HOME_LITERAL && home != TEXT_HOME_STATIC &&
            home != TEXT_HOME_BORROWED_HEADER && home != TEXT_HOME_SPAN && !storage.borrowed_list) return NULL;
        next = next->next;
    }
    return next && next->op == FINISH && next->a == op->dst && next->imm == i->result &&
           !next->split_result && !next->inactive && !next->profile && !next->pins && !next->resource &&
           !next->target && !next->reasons && !next->b && !next->c ? next : NULL;
}

static void finish_typed_call(Encoder *e, Instruction *op) {
    if (forwarded_product_finish(e, op)) {
        if (op->target) check(e, op->target);
        branch(e, 0, e->leave);
    } else if (forwarded_register_finish(e, op)) {
        // The callee returned both the scalar word and the exact status.
        // A local handler still observes failure before forwarding; an
        // uncaught outcome can go directly to the caller's balanced epilogue.
        if (op->target) check(e, op->target);
        if (!e->status_leave) e->status_leave = allocate(sizeof(Label));
        branch(e, 0, e->status_leave);
    } else {
        check(e, op->target);
        if (op->callee->typed_register_result && op->dst) store_scalar(e, op->dst, DX);
        if (op->callee->typed_register_span_result && op->dst) {
            Storage result = e->function->storage[op->dst];
            if (!result.borrowed_list || !result.packed) fatal("invalid register span destination");
            unsigned dest = displacement(e, op->dst);
            frame_access(e, 0x89, DX, dest);
            frame_access(e, 0x89, CX, dest + 8);
            if (result.length_reg) move_scalar(e, result.length_reg, CX, false);
        }
    }
}

/* Typed failure payloads have native field widths at their actual byte
 * offsets. The caller owns the destination; the current frame has one
 * aligned scratch union for the alternatives its operations may produce.
 * The tag is a 16-bit row-local index, not a runtime type or ownership tag. */
typedef struct DiagnosticLiteral {
    Instance *instance;
    size_t offset;
    bool active;
    Type physical_type;
    unsigned physical_family, physical_variant;
    struct DiagnosticLiteral *next;
} DiagnosticLiteral;

static Buffer native_outcome_plan_for(Instance *i, bool active, Type physical_type, unsigned physical_family, unsigned physical_variant);
static Buffer native_outcome_plan(Instance *i, bool active);

static void native_plan_address_for(Encoder *e, unsigned reg, Instance *i, bool active,
                                    Type physical_type, unsigned physical_family, unsigned physical_variant) {
    DiagnosticLiteral *literal = e->diagnostic_plans;
    while (literal && (literal->instance != i || literal->active != active ||
           literal->physical_type != physical_type || literal->physical_family != physical_family ||
           literal->physical_variant != physical_variant)) literal = literal->next;
    if (!literal) {
        Buffer plan = native_outcome_plan_for(i, active, physical_type, physical_family, physical_variant);
        padding(&e->data, _Alignof(NativeDiagnosticPlan));
        literal = allocate(sizeof(*literal));
        *literal = (DiagnosticLiteral){.instance = i, .offset = e->data.size, .active = active,
                                        .physical_type = physical_type, .physical_family = physical_family,
                                        .physical_variant = physical_variant, .next = e->diagnostic_plans};
        e->diagnostic_plans = literal;
        append(&e->data, plan.data, plan.size);
    }
    text_reference(e, reg, literal->offset);
}

static void native_plan_address(Encoder *e, unsigned reg, Instance *i, bool active) {
    native_plan_address_for(e, reg, i, active, UNKNOWN, 0, 0);
}

static OutcomeRow native_outcome_result(Instance *i) {
    if (i->tail_outcomes) return *i->tail_outcomes;
    if (i->dispatch_outcomes) return *i->dispatch_outcomes;
    return i->outcome_result.count ? i->outcome_result : i->function->outcome_row;
}

static uint16_t active_outcome_tag(Encoder *e, unsigned family, Type payload) {
    uint16_t tag;
    OutcomeAlternative item = {.payload = payload, .family = family};
    if (!outcome_row_tag(e->function->outcome_active, item, &tag))
        fatal("typed outcome absent from active native row");
    return tag;
}

static void store_outcome_tag(Encoder *e, unsigned tag) {
    encode(e, 0x66, 0xc7);
    frame_bytes(e, 0, e->function->outcome_tag_offset);
    byte(e, tag);
    byte(e, tag >> 8);
}

static void load_outcome_tag(Encoder *e, unsigned reg) {
    encode(e, reg >= 8 ? 0x4c : 0x48, 0x0f, 0xb7);
    frame_bytes(e, reg, e->function->outcome_tag_offset);
}

static void frame_payload_store(Encoder *e, unsigned width, unsigned offset) {
    if (width == 2) byte(e, 0x66);
    if (width == 8) byte(e, 0x48);
    byte(e, width == 1 ? 0x88 : 0x89);
    frame_bytes(e, AX, offset);
}

static void frame_payload_load(Encoder *e, unsigned width, unsigned offset) {
    if (width == 1 || width == 2) encode(e, 0x0f, width == 1 ? 0xb6 : 0xb7);
    else {
        if (width == 8) byte(e, 0x48);
        byte(e, 0x8b);
    }
    frame_bytes(e, AX, offset);
}

static void caller_payload_store(Encoder *e, unsigned width, unsigned offset) {
    if (width == 2) byte(e, 0x66);
    if (width == 8) byte(e, 0x48);
    byte(e, width == 1 ? 0x88 : 0x89);
    address_bytes(e, DI, AX, offset);
}

typedef enum {
    PAYLOAD_FROM_SLOTS, PAYLOAD_TO_SLOTS, PAYLOAD_TO_CALLER,
    PAYLOAD_PACK_RETURN, PAYLOAD_UNPACK_RETURN, PAYLOAD_PACK_SLOTS, PAYLOAD_TAKE_OWNERS
} PayloadMove;

static void raw_payload_to_slot(Encoder *e, Type scalar, int slot) {
    unsigned width = (unsigned)layout_size(scalar, false);
    if (unqualified(scalar) == F32)
        encode(e, 0x66, 0x0f, 0x6e, 0xc0, 0xf3, 0x0f, 0x5a, 0xc0, 0x66, 0x48, 0x0f, 0x7e, 0xc0);
    else if (integer(scalar) && !unsigned_type(scalar)) {
        if (width == 1 || width == 2) encode(e, 0x48, 0x0f, width == 1 ? 0xbe : 0xbf, 0xc0);
        else if (width == 4) encode(e, 0x48, 0x63, 0xc0);
    }
    store_scalar(e, slot, AX);
}

static void move_outcome_fields_mask(Encoder *e, Type type, int slot, unsigned relative, PayloadMove mode, uint64_t loans) {
    if (native_outcome_list_payload(type)) {
        unsigned offset = e->function->outcome_payload_offset + relative;
        if (mode == PAYLOAD_FROM_SLOTS && (loans & 1)) {
            Instance *fn = e->function;
            int anchor = fn->outcome_local_list_anchors ? fn->outcome_local_list_anchors[slot] : 0;
            Storage field = fn->storage[slot];
            if (!native_outcome_scalar_list(type) || !anchor ||
                (anchor != slot && (!field.borrowed_list || !fn->outcome_list_borrow_anchors ||
                                    fn->outcome_list_borrow_anchors[slot] != anchor)))
                fatal("typed local list loan lacks its native owner anchor");
            Storage owner = fn->storage[anchor];
            if (!owner.list_home || !owner.packed || !owner.unique_owner || owner.borrowed_list || owner.slice_home)
                fatal("typed local list loan anchor is not an independent native owner");
            unsigned source = displacement(e, anchor);
            for (unsigned j = 0; j < 2; ++j) {
                frame_access(e, 0x8b, AX, source + j * WHOLE_SLOT_SIZE);
                frame_payload_store(e, WHOLE_SLOT_SIZE, offset + j * WHOLE_SLOT_SIZE);
            }
            return;
        }
        if ((mode == PAYLOAD_TAKE_OWNERS || mode == PAYLOAD_TO_SLOTS) && e->function->storage[slot].borrowed_list) {
            if (!native_outcome_scalar_list(type)) fatal("invalid nonowning typed catch list");
            if (mode == PAYLOAD_TO_SLOTS) {
                unsigned destination = displacement(e, slot);
                frame_payload_load(e, WHOLE_SLOT_SIZE, offset);
                // A packed owner carries the allocation header pointer;
                // the caught read loan is an ordinary raw data span.
                encode(e, 0x48, 0x83, 0xc0, ALLOCATION_HEADER);
                frame_access(e, 0x89, AX, destination);
                frame_payload_load(e, WHOLE_SLOT_SIZE, offset + WHOLE_SLOT_SIZE);
                frame_access(e, 0x89, AX, destination + WHOLE_SLOT_SIZE);
                unsigned length = e->function->storage[slot].length_reg;
                if (length) move_scalar(e, length, AX, false);
            }
            return;
        }
        if (mode == PAYLOAD_FROM_SLOTS || mode == PAYLOAD_TAKE_OWNERS) {
            Storage home = e->function->storage[slot];
            bool headers = native_header_list_type(type);
            if (headers ? !home.header_list_home || home.header_list_alias :
                !home.list_home || !home.unique_owner || home.borrowed_list || home.slice_home ||
                (nested_scalar_list_type(type) != (native_nested_list_home(home) != UNKNOWN)) ||
                (native_outcome_row_list(type) && !unique_row_home(home)) ||
                (nested_header_list_type(type) && !native_nested_header_home(home)))
                fatal("typed outcome field lacks native unique list storage");
            if (mode == PAYLOAD_FROM_SLOTS) {
                unsigned source = displacement(e, slot);
                for (unsigned j = 0; j < 2; ++j) {
                    frame_access(e, 0x8b, AX, source + j * WHOLE_SLOT_SIZE);
                    frame_payload_store(e, WHOLE_SLOT_SIZE, offset + j * WHOLE_SLOT_SIZE);
                }
                load_constant(e, AX, 0);
                frame_access(e, 0x89, AX, source);
                frame_access(e, 0x89, AX, source + WHOLE_SLOT_SIZE);
            } else {
                context(e);
                address(e, SI, slot);
                load_constant(e, DX, relative);
                if (nested_header_list_type(type)) {
                    if (!native_nested_header_home(home)) fatal("typed nested-header payload lacks static layout");
                    row_literal_data(e,home.row_layout);
                    move_scalar(e,CX,DX,false);
                    load_constant(e,DX,relative);
                    helper(e,rt_native_outcome_take_nested_header_rows);
                } else if (native_outcome_row_list(type) && native_row_owns_headers(native_row_layout(home))) {
                    row_literal_data(e,home.row_layout);
                    move_scalar(e,CX,DX,false);
                    load_constant(e,DX,relative);
                    helper(e,native_recursive_row_layout(native_row_layout(home)) ?
                           rt_native_outcome_take_recursive_rows : rt_native_outcome_take_header_rows);
                } else if (headers && !home.header_list_static && home.header_literal) {
                    load_constant(e,CX,home.header_literal-1);
                    helper(e,rt_native_outcome_take_header_list_except);
                } else helper(e, headers && !home.header_list_static ? rt_native_outcome_take_header_list :
                           nested_scalar_list_type(type) ? rt_native_outcome_take_nested_list : rt_native_outcome_take_list);
            }
        } else if (mode == PAYLOAD_TO_CALLER) {
            for (unsigned j = 0; j < 2; ++j) {
                frame_payload_load(e, WHOLE_SLOT_SIZE, offset + j * WHOLE_SLOT_SIZE);
                caller_payload_store(e, WHOLE_SLOT_SIZE, relative + j * WHOLE_SLOT_SIZE);
            }
        } else if (mode != PAYLOAD_TO_SLOTS) fatal("native list outcome field in register payload");
        return;
    }
    if (string(type)) {
        unsigned offset = e->function->outcome_payload_offset + relative;
        if (mode == PAYLOAD_FROM_SLOTS || mode == PAYLOAD_TAKE_OWNERS || mode == PAYLOAD_TO_SLOTS) {
            Storage home = e->function->storage[slot];
            bool owned = home.text_home == TEXT_HOME_OWNED && home.unique_owner;
            bool immutable = home.text_home == TEXT_HOME_LITERAL || home.text_home == TEXT_HOME_STATIC;
            if (!owned && !immutable) fatal("typed outcome field lacks native string storage");
            if (mode == PAYLOAD_FROM_SLOTS) {
                whole_text_pointer(e, AX, slot);
                frame_payload_store(e, WHOLE_SLOT_SIZE, offset);
                if (owned && !(loans & 1)) {
                    load_constant(e, AX, 0);
                    store_scalar(e, slot, AX);
                }
            } else if (mode == PAYLOAD_TAKE_OWNERS && owned) {
                context(e);
                address(e, SI, slot);
                load_constant(e, DX, relative);
                helper(e, rt_native_outcome_take_text);
            } else if (mode == PAYLOAD_TO_SLOTS && immutable) {
                frame_payload_load(e, WHOLE_SLOT_SIZE, offset);
                store_scalar(e, slot, AX);
            }
        } else if (mode == PAYLOAD_TO_CALLER) {
            frame_payload_load(e, WHOLE_SLOT_SIZE, offset);
            caller_payload_store(e, WHOLE_SLOT_SIZE, relative);
        } else {
            if (!outcome_register_cell(WHOLE_SLOT_SIZE, relative)) fatal("static string register payload overflow");
            if (mode == PAYLOAD_PACK_SLOTS) {
                Storage home = e->function->storage[slot];
                if (home.text_home != TEXT_HOME_LITERAL && home.text_home != TEXT_HOME_STATIC)
                    fatal("owned string outcome in register payload");
                whole_text_pointer(e, DX, slot);
            } else if (mode == PAYLOAD_PACK_RETURN) {
                frame_payload_load(e, WHOLE_SLOT_SIZE, offset);
                move_scalar(e, DX, AX, false);
            } else if (mode == PAYLOAD_UNPACK_RETURN) {
                move_scalar(e, AX, DX, false);
                frame_payload_store(e, WHOLE_SLOT_SIZE, offset);
            } else fatal("invalid static string outcome register move");
        }
        return;
    }
    Type scalar = unit_storage(type);
    if (integer(scalar) || floating(scalar) || unqualified(scalar) == BOOL) {
        if (mode == PAYLOAD_TAKE_OWNERS) return;
        unsigned width = (unsigned)layout_size(scalar, false);
        unsigned offset = e->function->outcome_payload_offset + relative;
        if (mode == PAYLOAD_FROM_SLOTS || mode == PAYLOAD_PACK_SLOTS) {
            load_scalar(e, AX, slot);
            if (unqualified(scalar) == F32) // internal scalar real bits are binary64
                encode(e, 0x66, 0x48, 0x0f, 0x6e, 0xc0, 0xf2, 0x0f, 0x5a, 0xc0, 0x66, 0x0f, 0x7e, 0xc0);
            if (mode == PAYLOAD_FROM_SLOTS) frame_payload_store(e, width, offset);
            else {
                if (!outcome_register_cell(width, relative)) fatal("typed register payload overflow");
                if (width == 1 || width == 2) {
                    byte(e, 0x25); word(e, width == 1 ? UINT8_MAX : UINT16_MAX);
                } else if (width == 4) encode(e, 0x89, 0xc0);
                if (relative) encode(e, 0x48, 0xc1, 0xe0, relative * 8);
                encode(e, 0x48, 0x09, 0xc2);
            }
        } else if (mode == PAYLOAD_PACK_RETURN) {
            if (!outcome_register_cell(width, relative)) fatal("typed register payload overflow");
            frame_payload_load(e, width, offset);
            if (relative) encode(e, 0x48, 0xc1, 0xe0, relative * 8);
            encode(e, 0x48, 0x09, 0xc2); // OR into the zeroed RDX payload word.
        } else if (mode == PAYLOAD_UNPACK_RETURN) {
            if (!outcome_register_cell(width, relative)) fatal("typed register payload overflow");
            move_scalar(e, AX, DX, false);
            if (relative) encode(e, 0x48, 0xc1, 0xe8, relative * 8);
            frame_payload_store(e, width, offset);
        } else {
            frame_payload_load(e, width, offset);
            if (mode == PAYLOAD_TO_CALLER) caller_payload_store(e, width, relative);
            else raw_payload_to_slot(e, scalar, slot);
        }
        return;
    }
    Record *r = record(type);
    if (!r) fatal("invalid native typed outcome field");
    if (!r->count && mode == PAYLOAD_TO_SLOTS) {
        load_constant(e, AX, 0);
        store_scalar(e, slot, AX);
    }
    for (int j = 0; j < r->count; ++j) {
        Field f = r->fields[j];
        move_outcome_fields_mask(e, f.type, slot + f.offset, relative + native_outcome_field_offset(type, j), mode,
                                 f.offset < 64 ? loans >> f.offset : 0);
    }
}

static void move_outcome_fields(Encoder *e, Type type, int slot, unsigned relative, PayloadMove mode) {
    move_outcome_fields_mask(e, type, slot, relative, mode, 0);
}

static void initialize_diagnostic_destination(Encoder *e) {
    Instance *i = e->function;
    frame_access(e, 0x8d, AX, i->diagnostic_offset);
    frame_access(e, 0x89, AX, i->diagnostic_target_offset);
    frame_access(e, 0x8d, AX, i->diagnostic_offset + i->diagnostic_stride);
    frame_access(e, 0x89, AX, i->diagnostic_target_offset + 8);
    load_constant(e, AX, i->diagnostic_stride);
    frame_access(e, 0x89, AX, i->diagnostic_target_offset + 16);
    frame_access(e, 0x89, AX, i->diagnostic_target_offset + 24);
}

static Label *native_cleanup_thunk(Encoder *e, Instruction *op) {
    Resource *r = op->resource;
    unsigned source = displacement(e, op->a);
    if (indirect_table_home(e->function, op->a) || r->diagnostic_offset < source)
        fatal("invalid native cleanup argument layout");
    unsigned delta = r->diagnostic_offset - source;
    unsigned helper = r->record->worker ? (sim_threads(e->function) ?
        rt_sim_thread_join_native_outcome_words : r->record->worker->outcome_header_result ?
        rt_thread_join_native_header_outcome_words : native_thread_owned_result(r->record->worker) ?
        rt_thread_join_native_managed_outcome_words : rt_thread_join_native_outcome_words) : 0;
    for (NativeCleanupThunk *thunk = e->cleanup_thunks; thunk; thunk = thunk->next)
        if (thunk->entry == r->cleanup && thunk->delta == delta && thunk->stride == r->diagnostic_stride && thunk->helper == helper)
            return &thunk->start;
    NativeCleanupThunk *thunk = allocate(sizeof(*thunk));
    thunk->entry = r->cleanup;
    thunk->delta = delta;
    thunk->stride = r->diagnostic_stride;
    thunk->helper = helper;
    thunk->next = e->cleanup_thunks;
    e->cleanup_thunks = thunk;
    return &thunk->start;
}

static void emit_native_cleanup_thunks(Encoder *e) {
    for (NativeCleanupThunk *thunk = e->cleanup_thunks; thunk; thunk = thunk->next) {
        mark(e, &thunk->start);
        byte(e, 0x57);
        adjust_frame(e, 4 * WHOLE_SLOT_SIZE, true);
        encode(e, 0x48, 0x8d);
        address_bytes(e, DX, AX, thunk->delta);
        encode(e, 0x48, 0x89);
        address_bytes(e, SP, AX, 0);
        encode(e, 0x4c, 0x8d);
        address_bytes(e, AX, 8, sizeof(NativeDiagnosticPacket));
        encode(e, 0x48, 0x8d);
        address_bytes(e, DX, AX, thunk->delta + thunk->stride);
        encode(e, 0x48, 0x89);
        address_bytes(e, SP, AX, WHOLE_SLOT_SIZE);
        load_constant(e, AX, thunk->stride);
        encode(e, 0x48, 0x89);
        address_bytes(e, SP, AX, 2 * WHOLE_SLOT_SIZE);
        encode(e, 0x48, 0x89);
        address_bytes(e, SP, AX, 3 * WHOLE_SLOT_SIZE);
        if (thunk->helper) {
            move_scalar(e, CX, SP, false);
            helper(e, thunk->helper);
        } else {
            move_scalar(e, 9, SP, false);
            encode(e, 0x31, 0xc9);
            call_instance(e, thunk->entry);
        }
        adjust_frame(e, 4 * WHOLE_SLOT_SIZE, false);
        encode(e, 0x5f, 0x8b, 0x07, 0xc3);
    }
}

static void diagnostic_destination(Encoder *e, unsigned reg) {
    if (!e->function->diagnostic_stride) fatal("native diagnostic caller lacks a destination");
    frame_access(e, 0x8d, reg, e->function->diagnostic_target_offset);
}

static void publish_active_outcome(Encoder *e, Instruction *op) {
    runtime_context(e, op);
    if (op->op == FAIL && op->outcome_variant)
        native_plan_address_for(e, SI, e->function, true, typed_outcome_payload(op),
                                typed_outcome_family(op), op->outcome_variant);
    else native_plan_address(e, SI, e->function, true);
    load_outcome_tag(e, DX);
    frame_access(e, 0x8d, CX, e->function->outcome_payload_offset);
    frame_access(e, 0x8d, 8, e->function->diagnostic_offset);
    invoke_helper(e, op, rt_native_outcome_publish);
}

static void publish_called_outcome(Encoder *e, Instruction *op) {
    if (!e->function->diagnostic_stride) return;
    if (op->callee->diagnostic_result_stride || (op->dispatch && op->dispatch->diagnostic_stride)) {
        OutcomeRow row = op->dispatch && op->dispatch->physical_outcomes ? *op->dispatch->physical_outcomes : native_outcome_result(op->callee);
        for (size_t j = 0; j < row.count; ++j)
            if (native_outcome_variants(row.items[j].payload)) return;
    }
    Label *ready = allocate(sizeof(Label));
    load_outcome_tag(e, CX);
    encode(e, 0x85, 0xc9);
    branch(e, 0x84, ready);
    publish_active_outcome(e, op);
    mark(e, ready);
}

static void typed_call_destination(Encoder *e, Instruction *op) {
    Instance *callee = op->callee;
    bool dynamic = op->dispatch && op->dispatch->physical_outcomes;
    if (callee->diagnostic_result_stride || (dynamic && op->dispatch->diagnostic_stride)) diagnostic_destination(e, 9);
    if (!typed_outcome_return(callee) && !dynamic) {
        if (callee->tail_outcomes) load_constant(e, 8, 0);
        return;
    }
    if (!e->function->outcome_active.count) fatal("typed call lacks caller-owned native payload storage");
    store_outcome_tag(e, 0);
    if (dynamic || typed_outcome_indirect(callee)) frame_access(e, 0x8d, 8, e->function->outcome_payload_offset);
}

/* With a pinned state register, state_operand uses AX as its address.
 * Restore the ordinary failure status after updating the state. */
static void mark_leaf_failure(Encoder *e, unsigned family, bool reason) {
    state_operand(e, 0xc7, 0, 0);
    word(e, family);
    if (reason) {
        state_operand(e, 0xc7, 0, 8);
        word(e, family == PANIC ? P_CUSTOM : E_CUSTOM);
    }
    if (uses_pin(e->function, PIN_STATE)) load_constant(e, AX, family);
}

static void typed_call_tag(Encoder *e, Instruction *op) {
    Instance *callee = op->callee;
    bool dynamic = op->dispatch && op->dispatch->physical_outcomes;
    if (!typed_outcome_return(callee) && !dynamic) return;
    OutcomeRow row = dynamic ? *op->dispatch->physical_outcomes : native_outcome_result(callee);
    Label *done = allocate(sizeof(Label));
    // Success and legacy builtin outcomes do not run the typed remapping.
    encode(e, 0x3d);
    word(e, OUTCOME_ERROR_TAG);
    branch(e, 0x82, done);
    // The callee's register already contains the exact native byte layout.
    // When every typed alternative has the same ordinal at this edge, the
    // complete packet can be stored once without case-by-case repacking.
    unsigned family = !dynamic && callee->outcome_register ?
        outcome_register_passthrough(row, e->function->outcome_active) : 0;
    if (family && (!native_body(callee)->outcome_leaf || family == ERROR || family == PANIC)) {
        unsigned offset = e->function->outcome_payload_offset;
        // The aligned scratch packet reserves its own 16-byte-rounded
        // interval, including padding; the selected register union is <=8.
        if (offset > e->function->frame_bytes || e->function->frame_bytes - offset < 8)
            fatal("native register payload scratch is too small");
        frame_access(e, 0x89, DX, offset);
        encode(e, 0x66, 0x89);
        frame_bytes(e, AX, e->function->outcome_tag_offset);
        if (native_body(callee)->outcome_leaf) mark_leaf_failure(e, family, !e->plain_typed_catches);
        mark(e, done);
        publish_called_outcome(e, op);
        return;
    }
    for (size_t j = 0; j < row.count; ++j) {
        OutcomeAlternative item = row.items[j];
        uint16_t active;
        if (!item.payload || ((callee->tail_outcomes || callee->dispatch_outcomes || dynamic) &&
            !outcome_row_tag(e->function->outcome_active, item, &active))) continue;
        uint16_t tag;
        if (!outcome_row_tag(row, item, &tag)) fatal("invalid callee outcome row");
        Label *next = allocate(sizeof(Label));
        encode(e, 0x3d);
        word(e, tag);
        branch(e, 0x85, next);
        if (!dynamic && callee->outcome_register) {
            move_outcome_fields(e, item.payload, 0, 0, PAYLOAD_UNPACK_RETURN);
            load_constant(e, AX, tag);
        }
        store_outcome_tag(e, active_outcome_tag(e, item.family, item.payload));
        if (!dynamic && native_body(callee)->outcome_leaf) mark_leaf_failure(e, item.family, true);
        branch(e, 0, done);
        mark(e, next);
    }
    // A high-bit tag from a typed entry must belong to its declared row.
    encode(e, 0x0f, 0x0b);
    mark(e, done);
    publish_called_outcome(e, op);
}

static void remap_native_diagnostic(Encoder *e, Instruction *op) {
    Instance *i = e->function;
    if (!i->outcome_active.count) return;
    store_outcome_tag(e, 0);
    if (op) runtime_context(e, op); else context(e);
    frame_access(e, 0x8d, SI, i->outcome_payload_offset);
    load_constant(e, DX, i->diagnostic_raw_bytes);
    if (op) invoke_helper(e, op, rt_native_outcome_extract);
    else helper(e, rt_native_outcome_extract);
    Label *mapped = allocate(sizeof(Label));
    encode(e, 0x48, 0x85, 0xc0);
    branch(e, 0x84, mapped);
    for (size_t j = 0; j < i->outcome_active.count; ++j) {
        OutcomeAlternative item = i->outcome_active.items[j];
        if (!item.payload) continue;
        Label *next = allocate(sizeof(Label));
        load_constant(e, CX, ((uint64_t)item.family << 32) | item.payload);
        encode(e, 0x48, 0x39, 0xc8);
        branch(e, 0x85, next);
        store_outcome_tag(e, active_outcome_tag(e, item.family, item.payload));
        branch(e, 0, mapped);
        mark(e, next);
    }
    encode(e, 0x0f, 0x0b);
    mark(e, mapped);
    state_operand(e, 0x8b, AX, 0);
}

static void typed_task_await(Encoder *e, Instruction *op) {
    Instance *i = e->function;
    unsigned results = worker_packet_results(op->callee);
    if (!i->diagnostic_stride || (size_t)results * WHOLE_SLOT_SIZE > i->diagnostic_stride)
        fatal("invalid native typed await layout");
    if (typed_outcome_frame(i)) store_outcome_tag(e, 0);
    location(e, op->token);
    runtime_context(e, op);
    diagnostic_destination(e, CX);
    bool owned = op->callee->typed_text_unique_result || native_worker_list_result(op->callee);
    if (owned && op->dst) {
        Storage home = i->storage[op->dst];
        if (op->callee->outcome_header_result ?
            (!home.header_list_home || home.header_list_alias) :
            (!home.unique_owner || (native_worker_list_result(op->callee) ?
             (!home.list_home || home.borrowed_list || home.slice_home) : home.text_home != TEXT_HOME_OWNED)))
            fatal("invalid native managed worker result");
        address(e, SI, op->dst);
    } else if (results && !owned) frame_access(e, 0x8d, SI, i->diagnostic_offset);
    else load_constant(e, SI, 0);
    address(e, DX, op->a);
    if (op->op == THREAD_JOIN) {
        invoke_helper(e, op, sim_threads(e->function) ? rt_sim_thread_join_native_outcome_words :
                      op->callee->outcome_header_result ? rt_thread_join_native_header_outcome_words :
                      owned ? rt_thread_join_native_managed_outcome_words : rt_thread_join_native_outcome_words);
    } else {
        load_constant(e, 8, results);
        invoke_helper(e, op, sim_threads(e->function) ? rt_sim_await_native_outcome_raw : rt_task_await_native_outcome_raw);
    }
    Label *success = allocate(sizeof(Label));
    encode(e, 0x85, 0xc0);
    branch(e, 0x84, success);
    remap_native_diagnostic(e, op);
    branch(e, 0, op->target);
    mark(e, success);
    if (op->dst && !owned)
        for (unsigned j = 0; j < results; ++j) {
            frame_access(e, 0x8b, AX, i->diagnostic_offset + j * WHOLE_SLOT_SIZE);
            store_scalar(e, op->dst + (int)j, AX);
        }
}

static void typed_register_success(Encoder *e, Instruction *op) {
    if (!op->callee->outcome_register || !op->dst || op->callee->result == VOID ||
        op->callee->result == NEVER) return;
    move_scalar(e, AX, DX, false);
    raw_payload_to_slot(e, unit_storage(op->callee->result), op->dst);
}

static bool single_outcome_cell(Type *type, int *slot) {
    while (!integer(*type) && !floating(*type) && unqualified(*type) != BOOL) {
        Record *r = record(*type);
        if (!r || r->count != 1 || r->fields[0].byte_offset) return false;
        *slot += r->fields[0].offset;
        *type = r->fields[0].type;
    }
    return true;
}

static void leaf_outcome_return(Encoder *e, unsigned tag, Type payload, int slot) {
    if (slot && payload != VOID && payload != NEVER) {
        Type scalar = payload;
        int source = slot;
        if (single_outcome_cell(&scalar, &source)) {
            scalar = unit_storage(scalar);
            load_scalar(e, DX, source);
            unsigned width = (unsigned)layout_size(scalar, false);
            if (unqualified(scalar) == F32)
                encode(e, 0x66, 0x48, 0x0f, 0x6e, 0xc2, 0xf2, 0x0f, 0x5a, 0xc0, 0x66, 0x0f, 0x7e, 0xc2);
            else if (width == 1 || width == 2) encode(e, 0x0f, width == 1 ? 0xb6 : 0xb7, 0xd2);
            else if (width == 4) encode(e, 0x89, 0xd2);
        } else {
            encode(e, 0x31, 0xd2);
            move_outcome_fields(e, payload, slot, 0, PAYLOAD_PACK_SLOTS);
        }
    }
    load_constant(e, AX, tag);
    if (!e->status_leave) e->status_leave = allocate(sizeof(Label));
    branch(e, 0, e->status_leave);
}

static void typed_outcome_exit(Encoder *e, Instance *i) {
    if (!typed_outcome_return(i) || !typed_outcome_frame(i)) return;
    OutcomeRow row = native_outcome_result(i);
    Label *done = allocate(sizeof(Label));
    load_outcome_tag(e, CX);
    encode(e, 0x85, 0xc9);
    if (i->outcome_register) {
        Label *failure = allocate(sizeof(Label));
        branch(e, 0x85, failure);
        // Legacy builtin failure status remains in AX. A successful scalar
        // occupies the same RDX payload word as a typed failure.
        encode(e, 0x85, 0xc0);
        branch(e, 0x85, done);
        encode(e, 0x31, 0xd2);
        if (i->result != VOID && i->result != NEVER)
            move_outcome_fields(e, i->result, 0, 0, PAYLOAD_PACK_RETURN);
        encode(e, 0x31, 0xc0);
        branch(e, 0, done);
        mark(e, failure);
    } else branch(e, 0x84, done);
    for (size_t j = 0; j < row.count; ++j) {
        OutcomeAlternative item = row.items[j];
        uint16_t active, result;
        if (!item.payload || !outcome_row_tag(i->outcome_active, item, &active)) continue;
        if (!outcome_row_tag(row, item, &result)) fatal("invalid outgoing typed outcome row");
        Label *next = allocate(sizeof(Label));
        encode(e, 0x81, 0xf9);
        word(e, active);
        branch(e, 0x85, next);
        if (i->outcome_register) {
            encode(e, 0x31, 0xd2);
            move_outcome_fields(e, item.payload, 0, 0, PAYLOAD_PACK_RETURN);
        } else {
            // The indirect ABI pointer was saved in the header before frame entry.
            frame_access(e, 0x8b, DI, i->frame_bytes + FRAME_HEADER);
            move_outcome_fields(e, item.payload, 0, 0, PAYLOAD_TO_CALLER);
        }
        load_constant(e, AX, result);
        branch(e, 0, done);
        mark(e, next);
    }
    encode(e, 0x0f, 0x0b); // Impossible unhandled alternative.
    mark(e, done);
}

static void native_probe_pointer(Encoder *e, Instruction *op, unsigned reg, Type type, bool nullable) {
    unsigned width = table_group(e->cpu, e->profile, op->inactive || op->narrow, capped_vector(op->encoding));
    bool text_keys = native_text_key_table_type(type);
    unsigned probe = nullable ?
        (width == 64 ? rt_native_owned_text_probe64 : width == 32 ? rt_native_owned_text_probe32 :
         width == 16 ? rt_native_owned_text_probe16 : rt_native_owned_text_probe8) : text_keys ?
        (width == 64 ? rt_native_text_probe64 : width == 32 ? rt_native_text_probe32 :
         width == 16 ? rt_native_text_probe16 : rt_native_text_probe8) :
        (width == 64 ? rt_native_probe64 : width == 32 ? rt_native_probe32 :
         width == 16 ? rt_native_probe16 : rt_native_probe8);
    if (width == 64) e->features |= ISA_AVX512F | ISA_AVX512BW;
    else if (width == 32) e->features |= ISA_AVX2;
    encode(e, 0x4c, 0x8d, 5 + (reg - 8) * 8);
    Patch *pointer = patch(e);
    pointer->helper = true;
    pointer->data = probe;
}

static void emit_native_table(Encoder *e, Instruction *op, Type type) {
    int home = native_table_slot(op);
    bool text_key = native_text_key_table_type(type);
    bool text_item = native_text_item_table_type(type);
    bool owns_keys = native_table_owned_keys(e->function->storage[home]);
    bool owns_items = native_table_owned_items(e->function->storage[home]);
    if (op->op == TABLE_COLLECT) {
        Storage column = e->function->storage[op->dst];
        bool static_headers = column.header_list_home && column.header_list_static && !column.header_list_alias;
        if (!(static_headers && (text_key || text_item)) &&
            (!column.list_home || !column.unique_owner || native_table_home(column)))
            fatal("native table column escaped packed layout");
        location(e, op->token);
        runtime_context(e, op);
        address(e, SI, op->dst);
        address(e, DX, op->a);
        load_constant(e, CX, type);
        load_constant(e, 8, (op->imm & TABLE_VALUES) != 0);
        invoke_helper(e, op, text_item ? rt_collect_static_text_items :
                              static_headers ? rt_collect_static_text_keys : rt_collect_unique_table);
        check(e, op->target);
        return;
    }
    if (op->op == TABLE_EQUAL) {
        address(e, DI, op->a);
        address(e, SI, op->b);
        load_constant(e, DX, type);
        load_constant(e, CX, native_table_home(e->function->storage[op->b]));
        load_constant(e, 8, op->imm);
        bool nullable = owns_keys || native_table_owned_keys(e->function->storage[op->b]);
        native_probe_pointer(e, op, 9, type, nullable);
        invoke_helper(e, op, nullable ? rt_equal_native_owned_text_table :
                              text_key ? rt_equal_static_text_table : text_item ? rt_equal_static_item_table : rt_equal_unique_table);
        store_scalar(e, op->dst, AX);
        return;
    }
    if (op->op == TABLE_UPDATE || op->op == TABLE_COMBINE || op->op == CLONE || op->op == PRINT) {
        if (op->op == TABLE_UPDATE && op->dst == op->a) return;
        if (op->reasons) location(e, op->token);
        runtime_context(e, op);
        address(e, SI, home);
        if (op->op == PRINT) {
            load_constant(e, DX, type);
            bool real = floating(table_key(type)) || floating(table_item(type));
            size_t helper_id = text_key ?
                (wide_string(table_key(type)) ? (real ? rt_print_static_wide_real_table : rt_print_static_wide_table) :
                 (real ? rt_print_static_text_real_table : rt_print_static_text_table)) :
                text_item ? (wide_string(table_item(type)) ?
                    (real ? rt_print_static_item_wide_real_table : rt_print_static_item_wide_table) :
                    (real ? rt_print_static_item_real_table : rt_print_static_item_table)) :
                (real ? rt_print_native_real_table : rt_print_native_table);
            invoke_helper(e, op, helper_id);
        } else {
            address(e, DX, op->a);
            if (op->op == TABLE_COMBINE) {
                address(e, CX, op->b);
                load_constant(e, 8, (uint64_t)(uint32_t)op->imm << 32 | type);
                native_probe_pointer(e, op, 9, type, owns_keys);
                invoke_helper(e, op, text_key ? rt_combine_static_text_table : rt_combine_unique_table);
            } else {
                load_constant(e, CX, type);
                if (op->op == TABLE_UPDATE) {
                    native_probe_pointer(e, op, 8, type, owns_keys);
                    invoke_helper(e, op, text_key ? rt_update_static_text_table :
                                          text_item ? rt_update_static_item_table : rt_update_unique_table);
                } else invoke_helper(e, op, owns_keys ? rt_clone_native_owned_text_table :
                                      owns_items ? rt_clone_native_owned_item_table :
                                      text_key ? rt_clone_static_text_table :
                                      text_item ? rt_clone_static_item_table : rt_clone_unique_table);
            }
        }
        check(e, op->target);
        return;
    }
    if (op->op == TABLE_CLEAR) {
        address(e, DI, home);
        if (owns_keys || owns_items) load_constant(e, SI, type);
        invoke_helper(e, op, owns_keys ? rt_drop_native_owned_text_table :
                              owns_items ? rt_drop_native_owned_item_table : rt_drop_unique_packed);
        return;
    }
    if (op->op == TABLE_STEP) {
        load_scalar(e, SI, op->b);
        address(e, DI, home);
        load_constant(e, DX, type);
        invoke_helper(e, op, text_key ? rt_step_static_text_table : rt_step_unique_table);
        store_scalar(e, op->b, AX);
        store_scalar(e, op->dst, DX);
        return;
    }
    if (op->reasons) location(e, op->token);
    if (home == op->dst) {
        if (text_key && (op->op == TABLE_NEW || op->op == TABLE_PUT)) {
            Storage key = e->function->storage[op->a];
            if (op->b) load_scalar(e, CX, op->b);
            if (owns_keys) {
                if (key.text_home != TEXT_HOME_OWNED || !key.unique_owner)
                    fatal("native owning table key lacks unique header");
                address(e, DX, op->a);
            } else {
                if (key.text_home != TEXT_HOME_LITERAL && key.text_home != TEXT_HOME_STATIC)
                    fatal("native static table key lacks immutable header");
                whole_text_pointer(e, DX, op->a);
            }
            runtime_context(e, op);
        } else if (text_item && (op->op == TABLE_NEW || op->op == TABLE_PUT || op->op == TABLE_REPLACE)) {
            int item = op->op == TABLE_REPLACE ? op->a : op->b;
            Storage header = e->function->storage[item];
            if (owns_items ? (header.text_home != TEXT_HOME_OWNED || !header.unique_owner) :
                (header.text_home != TEXT_HOME_LITERAL && header.text_home != TEXT_HOME_STATIC))
                fatal("native table item lacks its proven header");
            if (op->op == TABLE_REPLACE) {
                if (owns_items) address(e, DX, item);
                else whole_text_pointer(e, DX, item);
                load_scalar(e, CX, op->b);
            } else {
                load_scalar(e, DX, op->a);
                if (owns_items) address(e, CX, item);
                else whole_text_pointer(e, CX, item);
            }
            runtime_context(e, op);
        } else runtime_scalar_context(e, op, op->a, op->b);
        if (!op->b) load_constant(e, CX, 0);
        address(e, SI, home);
        load_constant(e, 8, type);
        if (op->op == TABLE_NEW) {
            load_constant(e, 9, (uint32_t)(op->imm >> 32));
            invoke_helper(e, op, owns_keys ? rt_new_native_owned_text_table :
                                  owns_items ? rt_new_native_owned_item_table :
                                  text_key ? rt_new_static_text_table :
                                  text_item ? rt_new_static_item_table : rt_new_unique_table);
        } else if (op->op == TABLE_PUT) {
            native_probe_pointer(e, op, 9, type, owns_keys);
            invoke_helper(e, op, owns_keys ? rt_put_native_owned_text_table :
                                  owns_items ? rt_put_native_owned_item_table :
                                  text_key ? rt_put_static_text_table :
                                  text_item ? rt_put_static_item_table : rt_put_unique_table);
        } else if (op->op == TABLE_REPLACE) invoke_helper(e, op, owns_items ? rt_replace_native_owned_item_table :
                                                          text_key ? rt_replace_static_text_table :
                                                          text_item ? rt_replace_static_item_table : rt_replace_unique_table);
        else fatal("invalid native table mutation");
        check(e, op->target);
        return;
    }
    if (text_key && (op->op == TABLE_GET || op->op == TABLE_REMOVE)) {
        Storage key = e->function->storage[op->b];
        if (key.text_home != TEXT_HOME_LITERAL && key.text_home != TEXT_HOME_STATIC &&
            key.text_home != TEXT_HOME_BORROWED_HEADER &&
            !(key.text_home == TEXT_HOME_OWNED && key.unique_owner))
            fatal("native static table lookup lacks a statically live header");
        whole_text_pointer(e, DX, op->b);
        runtime_context(e, op);
    } else runtime_scalar_context(e, op, op->b, 0);
    address(e, SI, home);
    load_constant(e, CX, (uint64_t)(uint32_t)op->imm << 32 | type);
    if (op->op == TABLE_GET || op->op == TABLE_REMOVE) {
        native_probe_pointer(e, op, 8, type, owns_keys);
        if (owns_items && op->op == TABLE_REMOVE) address(e, 9, op->dst);
        unsigned key_home = e->function->storage[op->b].text_home;
        bool query_owned = text_key && (key_home == TEXT_HOME_OWNED || key_home == TEXT_HOME_BORROWED_HEADER);
        invoke_helper(e, op, owns_keys ?
            (op->op == TABLE_GET ? rt_get_native_owned_text_table : rt_remove_native_owned_text_table) :
            text_key ? (op->op == TABLE_GET ?
                (query_owned ? rt_get_static_text_table_nullable : rt_get_static_text_table) :
                (query_owned ? rt_remove_static_text_table_nullable : rt_remove_static_text_table)) :
            text_item ? (op->op == TABLE_GET ? rt_get_static_item_table :
                          owns_items ? rt_remove_native_owned_item_table : rt_remove_static_item_table) :
            (op->op == TABLE_GET ? rt_get_unique_table : rt_remove_unique_table));
    } else if (op->op == TABLE_READ) invoke_helper(e, op, text_key ? rt_read_static_text_table :
                                                    text_item ? rt_read_static_item_table : rt_read_unique_table);
    else fatal("invalid native table read");
    if (op->op != TABLE_GET || !(uint32_t)op->imm) check(e, op->target);
    if (!(owns_items && op->op == TABLE_REMOVE)) store_scalar(e, op->dst, DX);
}

static void emit_operation(Encoder *e, Instruction *op, bool transfer) {
    if (omitted_check(op)) return;
    if (op->native_join_deferred_move && op->op == COPY) {
        unsigned home = e->function->storage[op->dst].text_home;
        if (home == TEXT_HOME_VALUE || home == TEXT_HOME_OWNED) transfer = true;
    }
    if ((op->op == DROP && e->function->storage[op->dst].fixed_array) ||
        (op->op == COPY && e->function->storage[op->dst].fixed_array &&
         e->function->storage[op->a].fixed_array)) return;
    if (op->op == DROP && (e->frame_mode != FULL_FRAME || e->function->storage[op->dst].borrowed_list)) return;
    unsigned text_home = (op->op == TEXT || op->op == TEXT16 || op->op == DROP || op->op == COPY || op->op == INPUT ||
                          op->op == CONCAT || op->op == TEXT_EXTEND || op->op == TEXT_JOIN || op->op == SET) ?
                         e->function->storage[op->dst].text_home : TEXT_HOME_VALUE;
    bool unique_text = e->function->storage[op->dst].text_home == TEXT_HOME_OWNED &&
                       e->function->storage[op->dst].unique_owner;
    if (((op->op == TEXT || op->op == TEXT16) && text_home == TEXT_HOME_LITERAL) ||
        (op->op == DROP && (text_home == TEXT_HOME_LITERAL || text_home == TEXT_HOME_STATIC ||
                            text_home == TEXT_HOME_BORROWED_HEADER || text_home == TEXT_HOME_SPAN))) return;
    e->encoding = op->encoding;
    bool boundary = (!op->native && (op->op != LABEL || branch_label(op->target))) ||
                    op->op == APPEND || op->op == SET || op->op == ROW_SET || op->op == IF_TRUE ||
                    op->op == IF_FALSE || op->op == IF_COMPARE || op->op == FINISH;
    bool clear = e->function->preserve_ymm ? op->op == FINISH && (e->features & ISA_WIDE) :
                 boundary && e->upper_dirty;
    if (e->cpu >= 3 && clear && !op->inactive) {
        e->features |= ISA_AVX;
        zero_upper(e, op, "before boundary");
    }
    bool view_span = op->op == GET && !op->pins && e->function->storage[op->a].view_list_home &&
                     e->function->storage[op->dst].text_home == TEXT_HOME_SPAN;
    if (op->op == FINISH && (e->function->typed_plain_packet || e->function->native_frame_register_result) && e->function->typed_register_result) {
        if (!op->a || e->function->results != 1 ||
            (e->function->thread_borrow_relay && !e->function->storage[op->a].raw_handle))
            fatal("invalid native register result");
        // A full frame keeps the result in a callee-saved register
        // across cleanup. A lowered pure self-tail loop may instead
        // have a leaf frame and can return directly in RDX.
        load_scalar(e, e->frame_mode == FULL_FRAME ? 13 : DX, op->a);
        branch(e, 0, e->leave);
        return;
    }
    if (op->op == FINISH && e->function->outcome_register && !e->reporting) {
        if (e->function->outcome_leaf) leaf_outcome_return(e, OUTCOME_OK_TAG, e->function->result, op->a);
        else {
            if (op->a) move_outcome_fields(e, e->function->result, op->a, 0, PAYLOAD_FROM_SLOTS);
            store_outcome_tag(e, 0);
            branch(e, 0, e->leave);
        }
        return;
    }
    if (op->native || view_span) {
        machine_op(e, op);
        return;
    }
    if (e->reporting) return;
    if (op->native_lazy_fixed) {
        Storage home = e->function->storage[op->dst];
        if (!home.fixed_array || home.fixed_origin != op)
            fatal("native lazy array lost its fixed stack payload");
        size_t bytes = (size_t)(op->imm >> 32) * element_bytes(element(instruction_type(op->imm)));
        runtime_context(e, op);
        frame_access(e, 0x8d, SI, op->scratch);
        load_constant(e, DX, bytes);
        invoke_helper(e, op, rt_zero_native_array);
        return;
    }
    if (op->native_fixed_owner) {
        Storage home = e->function->storage[op->dst];
        if (!home.list_home || !home.unique_owner || home.borrowed_list || home.slice_home)
            fatal("native heap fixed array escaped its unique owner layout");
        unsigned count = array_mode(op->imm) == ARRAY_VALUES ? (unsigned)(op->imm >> 32) : 0;
        unsigned reserve = (unsigned)typed_argument_bytes(count);
        if (reserve > e->function->call_stack_bytes || e->temporary_stack)
            fatal("invalid native fixed array initializer frame");
        adjust_frame(e, reserve, true);
        e->temporary_stack = reserve;
        for (unsigned j = 0; j < count; ++j) {
            load_scalar(e, AX, op->a + (int)j);
            encode(e, 0x48, 0x89);
            address_bytes(e, SP, AX, j * sizeof(uint64_t));
        }
        location(e, op->token);
        runtime_context(e, op);
        address(e, SI, op->dst);
        if (count) encode(e, 0x48, 0x89, 0xe2);
        else load_constant(e, DX, 0);
        load_constant(e, CX, op->imm);
        invoke_helper(e, op, rt_array_unique_packed);
        adjust_frame(e, reserve, false);
        e->temporary_stack = 0;
        check(e, op->target);
        if (home.length_reg) frame_access(e, 0x8b, home.length_reg, displacement(e, op->dst) + 8);
        return;
    }
    Type native_table = native_table_operation(e->function->storage, op);
    if (native_table) {
        emit_native_table(e, op, native_table);
        return;
    }
    if (op->op == COPY && native_table_home(e->function->storage[op->dst]) &&
        e->function->storage[op->dst].borrowed_list) {
        if (!native_table_home(e->function->storage[op->a]) ||
            displacement(e, op->dst) != displacement(e, op->a))
            fatal("invalid static table loan");
        return;
    }
    if ((op->op == DROP || op->op == COPY) &&
        native_table_owns_text(e->function->storage[op->dst])) {
        Storage target = e->function->storage[op->dst];
        if (target.borrowed_list) {
            if (op->op == DROP) return;
            fatal("unresolved native owned table alias");
        }
        if (op->op == DROP) {
            address(e, DI, op->dst);
            load_constant(e, SI, native_table_home(target));
            invoke_helper(e, op, native_table_owned_items(target) ?
                                  rt_drop_native_owned_item_table : rt_drop_native_owned_text_table);
        } else {
            if (!native_table_owns_text(e->function->storage[op->a]) ||
                native_table_home(e->function->storage[op->a]) != native_table_home(target) ||
                (!transfer && op->a != op->dst && !op->inactive))
                fatal("native owned table copy must transfer exactly one owner");
            address(e, DI, op->dst);
            address(e, SI, op->a);
            load_constant(e, DX, native_table_home(target));
            invoke_helper(e, op, native_table_owned_items(target) ?
                                  rt_move_native_owned_item_table : rt_move_native_owned_text_table);
        }
        return;
    }
    if (op->op == CLONE && table_type((Type)op->imm)) {
        location(e, op->token);
        runtime_context(e, op);
        address(e, SI, op->dst);
        address(e, DX, op->a);
        load_constant(e, CX, op->imm);
        invoke_helper(e, op, plain_scalar_table_type((Type)op->imm) ? rt_clone_scalar_table : rt_clone_owned_table);
        check(e, op->target);
        return;
    }
    if (op->op == ACQUIRE || op->op == GROUP_ENTER || op->op == SCHED_OPEN ||
        op->op == ENTER_SCOPE || op->op == OPEN_NODES) e->cleanup = true;
    if (op->op == COPY && e->function->storage[op->dst].raw_handle) {
        if (!e->function->storage[op->a].raw_handle) fatal("mixed task handle copy");
        load_scalar(e, AX, op->a);
        store_scalar(e, op->dst, AX);
        if (transfer && op->a != op->dst) {
            encode(e, 0x31, 0xc0);
            store_scalar(e, op->a, AX);
        }
        return;
    }
    if (op->op == DROP && e->function->storage[op->dst].raw_handle) {
        encode(e, 0x31, 0xc0);
        store_scalar(e, op->dst, AX);
        return;
    }
    if (op->op == COPY && record(op->imm) && record(op->imm)->view_of) {
        unsigned src = displacement(e, op->a);
        frame_access(e, 0x8b, AX, src);
        frame_access(e, 0x8b, CX, src + 16);
        store_view(e, op->dst);
        return;
    }
    if (op->op==VIEW && op->native_outcome_row_slice && op->row_slice_plan==SLICE_COPY) {
        Storage source=e->function->storage[op->a], destination=e->function->storage[op->dst];
        if (!native_row_home(source) || row_span_home(source) || !unique_row_home(destination) ||
            e->temporary_stack || e->function->call_stack_bytes<32)
            fatal("native typed row range escaped its static packet");
        adjust_frame(e,32,true);
        e->temporary_stack=32;
        for (int j=0;j<2;++j) {
            load_scalar(e,AX,op->b+j);
            encode(e,0x48,0x89);
            address_bytes(e,SP,AX,(unsigned)j*8);
        }
        if (op->reasons) location(e,op->token);
        runtime_context(e,op);
        row_literal_data(e,(const char *)native_row_layout(source));
        encode(e,0x48,0x89);
        address_bytes(e,SP,DX,16);
        row_literal_data(e,(const char *)native_row_layout(destination));
        encode(e,0x48,0x89);
        address_bytes(e,SP,DX,24);
        address(e,SI,op->dst);
        address(e,DX,op->a);
        encode(e,0x48,0x89,0xe1);
        load_constant(e,8,(unsigned)op->imm);
        invoke_helper(e,op,rt_snapshot_native_header_rows);
        adjust_frame(e,32,false);
        e->temporary_stack=0;
        if (op->reasons) check(e,op->target);
        return;
    }
    if (op->op == VIEW && op->row_slice_plan) {
        Storage source = e->function->storage[op->a], destination = e->function->storage[op->dst];
        bool copy = op->row_slice_plan == SLICE_COPY, parent_span = row_span_home(source);
        bool anchored = row_anchor_home(source);
        unsigned prefix = copy && anchored ? 16 : 0;
        unsigned reserve = prefix + 16;
        if (!native_row_home(source) || (copy ? !unique_row_home(destination) : !row_span_home(destination)) ||
            e->function->call_stack_bytes < reserve || e->temporary_stack)
            fatal("native row slice escaped its static plan");
        adjust_frame(e, reserve, true);
        e->temporary_stack = reserve;
        if (prefix) {
            unsigned base = displacement(e, op->a);
            for (unsigned j = 0; j < 2; ++j) {
                frame_access(e, 0x8b, AX, base + j * sizeof(uint64_t));
                encode(e, 0x48, 0x89);
                address_bytes(e, SP, AX, j * sizeof(uint64_t));
            }
        }
        for (unsigned j = 0; j < 2; ++j) {
            load_scalar(e, AX, op->b + (int)j);
            encode(e, 0x48, 0x89);
            address_bytes(e, SP, AX, prefix + j * sizeof(uint64_t));
        }
        if (op->reasons) location(e, op->token);
        runtime_context(e, op);
        row_literal_data(e, (const char *)native_row_layout(source));
        move_scalar(e, 9, DX, false);
        address(e, SI, op->dst);
        address(e, DX, prefix ? source.row_borrow->owner : op->a);
        encode(e, 0x48, 0x89, 0xe1);
        load_constant(e, 8, (unsigned)op->imm);
        size_t helper;
        if (copy) helper = parent_span ? (anchored ? rt_snapshot_anchored_rows : rt_snapshot_aos_row_span) :
                                        rt_snapshot_unique_rows;
        else if (parent_span) helper = anchored ? rt_subview_anchored_rows : rt_subview_aos_rows;
        else helper = row_anchor_home(destination) ? rt_view_anchored_rows : rt_view_unique_aos_rows;
        invoke_helper(e, op, helper);
        adjust_frame(e, reserve, false);
        e->temporary_stack = 0;
        if (op->reasons) check(e, op->target);
        return;
    }
    if (op->native_empty_row_copy) {
        Storage home=e->function->storage[op->dst];
        if (op->op!=COPY || !unique_row_home(home) || !native_recursive_row_layout(native_row_layout(home)))
            fatal("empty recursive row moved outside its native packet");
        unsigned dst=displacement(e,op->dst);
        encode(e,0x31,0xc0);
        frame_access(e,0x89,AX,dst);
        frame_access(e,0x89,AX,dst+8);
        return;
    }
    if (op->native_owner_move && op->op!=VIEW) {
        Storage dst = e->function->storage[op->dst], src = e->function->storage[op->a];
        if (op->op != COPY || !dst.list_home || !src.list_home || !dst.unique_owner || !src.unique_owner ||
            !dst.packed || !src.packed || op->dst == op->a) fatal("invalid unique order transfer");
        // Every destination in this compiler-generated exchange is empty:
        // the temporary starts empty and each prior move clears its source.
        unsigned from = displacement(e, op->a), to = displacement(e, op->dst);
        frame_access(e, 0x8b, AX, from);
        frame_access(e, 0x8b, DX, from + 8);
        frame_access(e, 0x89, AX, to);
        frame_access(e, 0x89, DX, to + 8);
        encode(e, 0x31, 0xc0);
        frame_access(e, 0x89, AX, from);
        frame_access(e, 0x89, AX, from + 8);
        return;
    }
    if (op->op == ROW_ORDER && unique_row_home(e->function->storage[op->a]) &&
        e->function->storage[op->dst].unique_owner) {
        if (op->reasons) location(e, op->token);
        runtime_context(e, op);
        address(e, SI, op->dst);
        address(e, DX, op->a);
        load_constant(e, CX, (unsigned)op->imm);
        invoke_helper(e, op, rt_new_unique_order);
        if (op->reasons) check(e, op->target);
        return;
    }
    if (op->op == ROW_SORT && unique_row_home(e->function->storage[op->dst])) {
        if (!e->function->storage[op->a].unique_owner) fatal("native rows require native sort order");
        if (op->reasons) location(e, op->token);
        runtime_context(e, op);
        address(e, SI, op->dst);
        row_literal_data(e, e->function->storage[op->dst].row_layout);
        move_scalar(e, CX, DX, false);
        address(e, DX, op->a);
        invoke_helper(e, op, rt_sort_unique_rows);
        if (op->reasons) check(e, op->target);
        return;
    }
    bool row_read = (op->op == ROW_GET || op->op == ROW_REMOVE) && native_row_home(e->function->storage[op->a]);
    bool row_write = (op->op == ROW_SET || op->op == ROW_INSERT) && unique_row_home(e->function->storage[op->dst]);
    if (row_read || row_write) {
        int owner = row_read ? op->a : op->dst;
        Storage home = e->function->storage[owner];
        const char *layout = (const char *)native_row_layout(home);
        bool anchored = row_read && row_anchor_home(home);
        unsigned leading = anchored ? 16 : 0;
        unsigned count = (unsigned)row_slots(op, row_read ? 0 : 1);
        unsigned first=row_column(op)<0 ? 0 : (unsigned)op->contract->fields[row_column(op)].offset;
        const RowLayout *physical=(const RowLayout *)layout;
        bool recursive=native_recursive_row_layout(physical);
        if (recursive && (!row_read || op->op!=ROW_GET || anchored || row_span_home(home)))
            fatal("unproved recursive row operation");
        unsigned reserve=(unsigned)typed_argument_bytes(native_row_packet_words(physical,first,count))+leading;
        if (reserve > e->function->call_stack_bytes || e->temporary_stack)
            fatal("invalid native row field packet");
        adjust_frame(e, reserve, true);
        e->temporary_stack = reserve;
        if (row_write) for (unsigned j = 0; j < count; ++j) {
            if (string(op->contract->flat[first+j])) whole_text_pointer(e,AX,op->a+(int)j);
            else load_scalar(e, AX, op->a + (int)j);
            encode(e, 0x48, 0x89);
            address_bytes(e, SP, AX, j * sizeof(uint64_t));
        }
        if (op->b) load_scalar(e, AX, op->b);
        else encode(e, 0x31, 0xc0);
        if (op->reasons) location(e, op->token);
        runtime_context(e, op);
        row_literal_data(e, layout);
        if (anchored) {
            // Split-row slice stores only logical first/count. The owner
            // slot is a static compiler fact, not a runtime reference.
            move_scalar(e, 9, DX, false);
            move_scalar(e, 8, AX, false);
            address(e, DX, home.row_borrow->owner);
            address(e, CX, owner);
            encode(e, 0x48, 0x8d);
            address_bytes(e, SP, SI, leading);
            load_constant(e, AX, (unsigned)op->imm);
            encode(e, 0x48, 0x89);
            address_bytes(e, SP, AX, 0);
            invoke_helper(e, op, rt_read_anchored_row);
        } else {
            move_scalar(e, 8, DX, false);
            move_scalar(e, CX, AX, false);
            if (row_read) {
                encode(e, 0x48, 0x89, 0xe6);
                address(e, DX, owner);
            } else {
                address(e, SI, owner);
                encode(e, 0x48, 0x89, 0xe2);
            }
            load_constant(e, 9, (unsigned)op->imm);
            invoke_helper(e, op, row_read ? (recursive ? rt_read_recursive_row : op->op == ROW_REMOVE ? rt_remove_unique_row :
                                            row_span_home(home) ? rt_read_aos_row_span : rt_read_unique_row) :
                                           (op->op == ROW_INSERT ? rt_insert_unique_row : rt_write_unique_row));
        }
        if (row_read) {
            if (op->reasons) {
                Label *ok = allocate(sizeof(Label));
                encode(e, 0x85, 0xc0);
                branch(e, 0x84, ok);
                adjust_frame(e, reserve, false);
                branch(e, 0, op->target);
                mark(e, ok);
            }
            unsigned word_index=0;
            for (unsigned j=0;j<count;++j) {
                int slot=op->dst+(int)j;
                unsigned words=(row_leaves(physical)[first+j].shape&NATIVE_ROW_CHILD_SELF) ? 2 : 1;
                for (unsigned k=0;k<words;++k) {
                    encode(e,0x48,0x8b);
                    address_bytes(e,SP,AX,leading+word_index++*sizeof(uint64_t));
                    if (words==2) {
                        if (!e->function->storage[slot].borrowed_list)
                            fatal("recursive child read must borrow its owner packet");
                        frame_access(e,0x89,AX,displacement(e,slot)+k*sizeof(uint64_t));
                    } else store_scalar(e,slot,AX);
                }
            }
        }
        adjust_frame(e, reserve, false);
        e->temporary_stack = 0;
        if (row_write && op->reasons) check(e, op->target);
        return;
    }
    if ((op->op == ROW_CLONE || op->op == ROW_EXTEND) && unique_row_home(e->function->storage[op->dst])) {
        if (!unique_row_home(e->function->storage[op->a])) fatal("mixed native row owner");
        if (op->reasons) location(e, op->token);
        runtime_context(e, op);
        address(e, SI, op->dst);
        if (op->op == ROW_EXTEND) {
            row_literal_data(e, e->function->storage[op->a].row_layout);
            move_scalar(e, 8, DX, false);
        }
        row_literal_data(e, e->function->storage[op->dst].row_layout);
        move_scalar(e, CX, DX, false);
        address(e, DX, op->a);
        bool owned_headers=native_row_owns_headers(native_row_layout(e->function->storage[op->dst]));
        invoke_helper(e, op, op->op == ROW_CLONE ? (owned_headers ? rt_clone_native_header_rows : rt_clone_unique_rows) : rt_extend_unique_rows);
        if (op->reasons) check(e, op->target);
        return;
    }
    if (unique_row_home(e->function->storage[op->dst]) &&
        (op->op == ROW_NEW || op->op == ROW_APPEND || op->op == ROW_CLEAR || op->op == ROW_REVERSE)) {
        const char *raw = e->function->storage[op->dst].row_layout;
        const RowLayout *layout = (const RowLayout *)raw;
        bool recursive=native_recursive_row_layout(layout);
        unsigned reserve=op->op==ROW_APPEND ? (unsigned)typed_argument_bytes(native_row_packet_words(layout,0,(unsigned)row_slots(op,1))) : 0;
        if (reserve > e->function->call_stack_bytes || e->temporary_stack)
            fatal("invalid native row argument packet");
        bool owned_headers=native_row_owns_headers(layout);
        if (op->op == ROW_CLEAR) {
            address(e, DI, op->dst);
            if (owned_headers) {
                row_literal_data(e,raw);
                move_scalar(e,SI,DX,false);
            }
            invoke_helper(e, op, owned_headers ? rt_drop_native_header_rows : rt_drop_unique_packed);
            return;
        }
        adjust_frame(e, reserve, true);
        e->temporary_stack = reserve;
        if (op->op==ROW_APPEND) {
            unsigned word_index=0;
            for (unsigned j=0;j<layout->slots;++j) {
                int slot=op->a+(int)j;
                unsigned words=(row_leaves(layout)[j].shape&NATIVE_ROW_CHILD_SELF) ? 2 : 1;
                for (unsigned k=0;k<words;++k) {
                    if (words==2) {
                        if (!unique_row_home(e->function->storage[slot])) fatal("recursive row append needs a unique child");
                        frame_access(e,0x8b,AX,displacement(e,slot)+k*sizeof(uint64_t));
                    } else if (string(op->contract->flat[j])) whole_text_pointer(e,AX,slot);
                    else load_scalar(e,AX,slot);
                    encode(e,0x48,0x89);
                    address_bytes(e,SP,AX,word_index++*sizeof(uint64_t));
                }
            }
        }
        if (op->reasons) location(e, op->token);
        runtime_context(e, op);
        address(e, SI, op->dst);
        row_literal_data(e, raw);
        if (op->op == ROW_NEW) {
            load_constant(e, CX, (unsigned)op->imm);
            invoke_helper(e, op, recursive ? rt_new_recursive_rows : owned_headers ? rt_new_native_header_rows : rt_new_unique_rows);
        } else if (op->op == ROW_APPEND) {
            encode(e, 0x48, 0x89, 0xe1);
            invoke_helper(e, op, recursive ? rt_push_recursive_rows : rt_push_unique_rows);
        } else invoke_helper(e, op, rt_reverse_unique_rows);
        adjust_frame(e, reserve, false);
        e->temporary_stack = 0;
        if (op->reasons) check(e, op->target);
        if (op->op==ROW_APPEND && owned_headers) {
            for (unsigned j=0;j<layout->slots;++j) {
                int slot=op->a+(int)j;
                if (row_leaves(layout)[j].shape&NATIVE_ROW_CHILD_SELF) {
                    unsigned from=displacement(e,slot);
                    load_constant(e,AX,0);
                    frame_access(e,0x89,AX,from);
                    frame_access(e,0x89,AX,from+WHOLE_SLOT_SIZE);
                    continue;
                }
                if (!string(op->contract->flat[j])) continue;
                Storage source=e->function->storage[slot];
                if (source.text_home!=TEXT_HOME_OWNED) continue;
                if (!source.unique_owner || !(row_leaves(layout)[j].shape & NATIVE_ROW_HEADER_OWNER))
                    fatal("native row append lacks its unique header transfer");
                load_constant(e,AX,0);
                store_scalar(e,slot,AX);
            }
        }
        return;
    }
    if (op->op==GET && native_nested_header_home(e->function->storage[op->a])) {
        Storage child=e->function->storage[op->dst];
        if (!child.header_list_home || !child.header_list_alias || !child.header_list_static)
            fatal("nested header child read lacks a closed static packet loan");
        machine_op(e,op);
        return;
    }
    if (native_nested_header_home(e->function->storage[op->dst]) &&
        (op->op==NEW_LIST || op->op==APPEND || op->op==CLONE)) {
        Storage home=e->function->storage[op->dst];
        if (!home.unique_owner || home.borrowed_list) fatal("nested header allocation lacks unique owner");
        location(e,op->token);
        runtime_context(e,op);
        address(e,SI,op->dst);
        if (op->op==NEW_LIST) {
            row_literal_data(e,home.row_layout);
            load_constant(e,CX,list_reserve((unsigned)op->imm));
            invoke_helper(e,op,rt_new_nested_header_rows);
        } else if (op->op==APPEND) {
            Storage child=e->function->storage[op->a];
            if (!child.header_list_home || child.header_list_alias)
                fatal("nested header child lacks native owner");
            address(e,DX,op->a);
            invoke_helper(e,op,rt_push_nested_list);
        } else {
            if (!native_nested_header_home(e->function->storage[op->a]))
                fatal("nested header clone lacks native source");
            row_literal_data(e,home.row_layout);
            move_scalar(e,CX,DX,false);
            address(e,DX,op->a);
            invoke_helper(e,op,rt_clone_nested_header_rows);
        }
        check(e,op->target);
        return;
    }
    if (native_nested_list_home(e->function->storage[op->dst]) && op->op != CATCH) {
        bool borrowed = e->function->storage[op->dst].borrowed_list;
        if (op->op == COPY && borrowed) {
            if (!native_nested_list_home(e->function->storage[op->a]) ||
                !e->function->storage[op->a].borrowed_list)
                fatal("invalid native nested borrow copy");
            unsigned src = displacement(e, op->a), dst = displacement(e, op->dst);
            if (src != dst) {
                frame_access(e, 0x8b, AX, src);
                frame_access(e, 0x8b, DX, src + 8);
                frame_access(e, 0x89, AX, dst);
                frame_access(e, 0x89, DX, dst + 8);
            }
            return;
        }
        if (op->op == DROP || op->op == COPY) {
            address(e, DI, op->dst);
            if (op->op == COPY) {
                if (!native_nested_list_home(e->function->storage[op->a]) ||
                    (!transfer && op->a != op->dst && !op->inactive))
                    fatal("nested list copy must transfer ownership");
                address(e, SI, op->a);
            }
            invoke_helper(e, op, op->op == COPY ? rt_move_nested_list : rt_drop_nested_list);
            return;
        }
        if (op->op == VIEW) {
            bool parent_borrow = e->function->storage[op->a].borrowed_list;
            if (!native_nested_list_home(e->function->storage[op->a]) ||
                e->temporary_stack || e->function->call_stack_bytes < 16) fatal("invalid native nested slice");
            if (borrowed && (op->imm & (OMIT_START|OMIT_END)) == (OMIT_START|OMIT_END)) {
                borrowed_span_words(e, op->a, 2 * WHOLE_SLOT_SIZE);
                unsigned dst = displacement(e, op->dst);
                frame_access(e, 0x89, AX, dst);
                frame_access(e, 0x89, DX, dst + 8);
                return;
            }
            adjust_frame(e, 16, true);
            e->temporary_stack = 16;
            for (int j = 0; j < 2; ++j) {
                load_scalar(e, AX, op->b + j);
                encode(e, 0x48, 0x89);
                address_bytes(e, SP, AX, (unsigned)j * WHOLE_SLOT_SIZE);
            }
            location(e, op->token);
            runtime_context(e, op);
            address(e, SI, op->dst);
            address(e, DX, op->a);
            encode(e, 0x48, 0x89, 0xe1);
            load_constant(e, 8, (unsigned)op->imm);
            invoke_helper(e, op, borrowed ? (parent_borrow ? rt_borrow_nested_span : rt_borrow_nested_list) :
                          (parent_borrow ? rt_snapshot_nested_span : rt_snapshot_nested_list));
            adjust_frame(e, 16, false);
            e->temporary_stack = 0;
            check(e, op->target);
            return;
        }
        if (op->op == CLONE) {
            if (!native_nested_list_home(e->function->storage[op->a])) fatal("nested list clone lacks native source");
            if (op->reasons) location(e, op->token);
            runtime_context(e, op);
            address(e, SI, op->dst);
            address(e, DX, op->a);
            load_constant(e, CX, (unsigned)op->imm);
            invoke_helper(e, op, e->function->storage[op->a].borrowed_list ?
                          rt_clone_nested_span : rt_clone_nested_list);
            if (op->reasons) check(e, op->target);
            return;
        }
        if (nested_scalar_path(op)) {
            if (op->op == EXTEND) {
                if (!e->function->storage[op->a].borrowed_list ||
                    op->nested_extension_plan != NESTED_EXTENSION_CELL)
                    fatal("native nested extension lacks a proven child cell loan");
                location(e, op->token);
                runtime_scalar_context(e, op, op->c, 0);
                address(e, SI, op->dst);
                frame_access(e, 0x8b, CX, displacement(e, op->a));
                load_constant(e, 8, op->imm);
                invoke_helper(e, op, rt_extend_nested_scalar_cell);
                if (op->reasons) check(e, op->target);
                return;
            }
            if (e->temporary_stack || e->function->call_stack_bytes < 32)
                fatal("invalid native nested scalar path packet");
            adjust_frame(e, 32, true);
            e->temporary_stack = 32;
            int args[] = {op->c, op->a, op->b};
            for (unsigned j = 0; j < 3; ++j) if (args[j]) {
                load_scalar(e, AX, args[j]);
                encode(e, 0x48, 0x89);
                address_bytes(e, SP, AX, j * WHOLE_SLOT_SIZE);
            }
            location(e, op->token);
            runtime_context(e, op);
            address(e, SI, op->dst);
            encode(e, 0x48, 0x89, 0xe2);
            load_constant(e, CX, op->imm);
            invoke_helper(e, op, op->op == SET ? (op->imm & STREAM_STORE ? rt_stream_nested_scalar :
                          rt_set_nested_scalar) : rt_push_nested_scalar);
            adjust_frame(e, 32, false);
            e->temporary_stack = 0;
            if (op->reasons) check(e, op->target);
            return;
        }
        int source = nested_list_store_operand(op);
        if (op->op == NEW_LIST || source) {
            location(e, op->token);
            int index = op->op == INSERT ? op->a : op->b;
            if (index) runtime_scalar_context(e, op, 0, index);
            else runtime_context(e, op);
            address(e, SI, op->dst);
            if (op->op == NEW_LIST) load_constant(e, DX, list_reserve((unsigned)op->imm));
            else {
                Storage item = e->function->storage[source];
                if (!item.list_home || !item.unique_owner || item.borrowed_list || item.slice_home)
                    fatal("nested list item escaped unique scalar-list ownership");
                address(e, DX, source);
                if (index) load_constant(e, 8, (unsigned)op->imm);
            }
            size_t helper = op->op == NEW_LIST ? rt_new_nested_list : op->op == APPEND ? rt_push_nested_list :
                op->op == SET ? rt_set_nested_list : rt_insert_nested_list;
            invoke_helper(e, op, helper);
            if (op->reasons) check(e, op->target);
            return;
        }
        if (op->op == REVERSE) {
            runtime_context(e, op);
            address(e, SI, op->dst);
            invoke_helper(e, op, rt_reverse_nested_list);
            return;
        }
        fatal("unsupported native nested list operation");
    }
    if ((op->op == POP || op->op == REMOVE) && native_nested_list_home(e->function->storage[op->a])) {
        if (!e->function->storage[op->dst].unique_owner) fatal("nested cell removal requires a unique result");
        location(e, op->token);
        if (op->op == REMOVE) runtime_scalar_context(e, op, 0, op->b);
        else runtime_context(e, op);
        address(e, SI, op->a);
        address(e, DX, op->dst);
        if (op->op == REMOVE) load_constant(e, 8, (unsigned)op->imm);
        invoke_helper(e, op, op->op == POP ? rt_pop_nested_list : rt_remove_nested_list);
        if (op->reasons) check(e, op->target);
        return;
    }
    if (op->op == GET && native_nested_list_home(e->function->storage[op->a])) {
        Storage child = e->function->storage[op->dst];
        if (!child.borrowed_list && !child.unique_owner) fatal("nested list read requires a static owner or borrow");
        machine_op(e, op);
        return;
    }
    if (op->op == ARRAY_STORAGE && (op->imm & PACK_OWNED) && array_mode(op->imm) == ARRAY_TEXT &&
        string(stack_type(op)) && e->function->storage[op->dst].text_home == TEXT_HOME_OWNED) {
        if (!e->function->storage[op->dst].unique_owner) fatal("fixed text outcome lacks native owner");
        location(e,op->token);
        runtime_context(e,op);
        address(e,SI,op->dst);
        text_span_words(e,op->a,DX,CX);
        load_constant(e,8,op->imm >> 32);
        load_constant(e,9,text_width(stack_type(op)));
        invoke_helper(e,op,rt_unique_fixed_text);
        check(e,op->target);
        return;
    }
    if (e->function->storage[op->dst].header_list_home && op->op != CATCH &&
        !(op->callee && op->callee->outcome_header_result &&
          (op->op==INVOKE || op->op==THREAD_JOIN || op->op==TASK_AWAIT))) {
        bool static_cells = e->function->storage[op->dst].header_list_static;
        unsigned literal = static_cells ? 0 : e->function->storage[op->dst].header_literal;
        if (e->function->storage[op->dst].header_list_alias) {
            if (op->op == DROP) return;
            if (op->op != COPY || !e->function->storage[op->a].header_list_home)
                fatal("invalid borrowed header list packet");
            unsigned source = displacement(e, op->a), destination = displacement(e, op->dst);
            if (static_header_list_alias(e->function->storage[op->dst])) {
                if (source != destination) fatal("invalid static header list loan");
                return;
            }
            frame_access(e, 0x8b, AX, source);
            frame_access(e, 0x8b, DX, source + sizeof(uintptr_t));
            frame_access(e, 0x89, AX, destination);
            frame_access(e, 0x89, DX, destination + sizeof(uintptr_t));
            return;
        }
        if (op->op == DROP || op->op == COPY) {
            if (op->pins) preserve_pins(e, op->pins, false);
            address(e, DI, op->dst);
            if (op->op == COPY) {
                if (!e->function->storage[op->a].header_list_home ||
                    e->function->storage[op->a].header_list_static != static_cells ||
                    (!static_cells && e->function->storage[op->a].header_literal != literal) ||
                    (!transfer && op->a != op->dst && !op->inactive))
                    fatal("native header list copy must transfer ownership");
                address(e, SI, op->a);
            }
            if (literal) {
                load_constant(e,op->op==COPY ? DX : SI,literal-1);
                invoke_helper(e,op,op->op==COPY ? rt_move_header_list_except : rt_drop_header_list_except);
            } else invoke_helper(e, op, static_cells ? (op->op == COPY ? rt_move_unique_packed : rt_drop_unique_packed) :
                             (op->op == COPY ? rt_move_header_list : rt_drop_header_list));
            return;
        }
        if (op->op==VIEW && op->native_header_slice_source) {
            Storage source=e->function->storage[op->a];
            if (!source.header_list_home || e->temporary_stack || e->function->call_stack_bytes<16)
                fatal("native header range escaped its source layout");
            adjust_frame(e,16,true);
            e->temporary_stack=16;
            for (int j=0;j<2;++j) {
                load_scalar(e,AX,op->b+j);
                encode(e,0x48,0x89);
                address_bytes(e,SP,AX,(unsigned)j*8);
            }
            location(e,op->token);
            runtime_context(e,op);
            address(e,SI,op->dst);
            address(e,DX,op->a);
            encode(e,0x48,0x89,0xe1);
            load_constant(e,8,(unsigned)op->imm);
            unsigned source_mode=op->native_header_slice_source;
            unsigned literals=(source_mode>=HEADER_PATTERN_BASE ? source_mode-HEADER_PATTERN_BASE+1 : 0) | (literal<<8);
            if (!static_cells) load_constant(e,9,literals);
            invoke_helper(e,op,static_cells ? rt_snapshot_static_headers : rt_snapshot_owned_headers);
            adjust_frame(e,16,false);
            e->temporary_stack=0;
            check(e,op->target);
            return;
        }
        if (literal && op->op!=NEW_LIST && op->op!=APPEND)
            fatal("header literal position changed by an unproved operation");
        if (op->op == CLONE) {
            Storage source = e->function->storage[op->a];
            if (!source.header_list_home || source.header_list_static != static_cells)
                fatal("mixed native header list copy");
            location(e, op->token);
            runtime_context(e, op);
            address(e, SI, op->dst);
            address(e, DX, op->a);
            load_constant(e, CX, static_cells ? LIST | U64 : text_width(element(op->imm)));
            invoke_helper(e, op, static_cells ? rt_clone_unique_packed : rt_clone_header_list);
            check(e, op->target);
            return;
        }
        if (op->op == SET) {
            if (static_cells) {
                whole_text_pointer(e, AX, op->a);
                machine_set_static_header(e, op);
                return;
            }
            if (op->reasons) location(e, op->token);
            runtime_scalar_context(e, op, 0, op->b);
            address(e, SI, op->dst);
            address(e, DX, op->a);
            load_constant(e, 8, (unsigned)op->imm);
            invoke_helper(e, op, rt_set_header_list);
            if (op->reasons) check(e, op->target);
            return;
        }
        if (op->op == INSERT) {
            location(e, op->token);
            runtime_scalar_context(e, op, 0, op->a);
            address(e, SI, op->dst);
            if (static_cells) whole_text_pointer(e, DX, op->b);
            else address(e, DX, op->b);
            load_constant(e, 8, (unsigned)op->imm);
            invoke_helper(e, op, static_cells ? rt_insert_static_header_list : rt_insert_header_list);
            check(e, op->target);
            return;
        }
        if (op->op == SORT) {
            runtime_context(e, op);
            address(e, SI, op->dst);
            invoke_helper(e, op, wide_string(element(instruction_type(op->imm))) ?
                             rt_sort_header_list16 : rt_sort_header_list);
            if (op->reasons) check(e, op->target);
            return;
        }
        if (op->op == REVERSE) {
            runtime_context(e, op);
            address(e, SI, op->dst);
            load_constant(e, DX, LIST | U64);
            invoke_helper(e, op, rt_reverse_unique_packed);
            if (op->reasons) check(e, op->target);
            return;
        }
        if (op->op == NEW_LIST || op->op == APPEND) {
            location(e, op->token);
            runtime_context(e, op);
            address(e, SI, op->dst);
            bool literal_source=false;
            if (op->op == NEW_LIST) load_constant(e, DX, list_reserve((unsigned)op->imm));
            else {
                unsigned home=e->function->storage[op->a].text_home;
                literal_source = static_cells || (literal && (home==TEXT_HOME_LITERAL || home==TEXT_HOME_STATIC));
                if (literal_source) whole_text_pointer(e, DX, op->a);
                else address(e, DX, op->a);
            }
            if (literal && op->op==NEW_LIST) {
                load_constant(e,CX,literal-1);
                invoke_helper(e,op,rt_new_header_list_except);
            } else invoke_helper(e, op, static_cells || literal_source ?
                (op->op == NEW_LIST ? rt_new_static_header_list : rt_push_static_header_list) :
                (op->op == NEW_LIST ? rt_new_header_list : rt_push_header_list));
            check(e, op->target);
            return;
        }
        fatal("unsupported native owning header list operation");
    }
    int header_search = header_search_list(op);
    if (header_search && e->function->storage[header_search].header_list_home) {
        int query = header_search == op->a ? op->b : op->a;
        bool wide = wide_string(element(instruction_type(op->imm)));
        if (op->op == FIND) location(e, op->token);
        runtime_context(e, op);
        address(e, SI, header_search);
        text_span_words(e, query, DX, CX);
        if (op->op == COMPARE) load_constant(e, 8, (unsigned)op->imm);
        size_t helper = op->op == FIND ? (wide ? rt_find_header_list_span16 : rt_find_header_list_span) :
            op->op == COUNT ? (wide ? rt_count_header_list_span16 : rt_count_header_list_span) :
                              (wide ? rt_contains_header_list_span16 : rt_contains_header_list_span);
        invoke_helper(e, op, helper);
        if (op->op == FIND) {
            encode(e, 0x85, 0xd2);
            branch(e, 0x85, op->target);
        }
        store_scalar(e, op->dst, AX);
        return;
    }
    if ((op->op == POP || op->op == REMOVE) && e->function->storage[op->a].header_list_home) {
        bool static_cells = e->function->storage[op->a].header_list_static;
        location(e, op->token);
        if (op->op == REMOVE) runtime_scalar_context(e, op, 0, op->b);
        else runtime_context(e, op);
        address(e, SI, op->a);
        address(e, DX, op->dst);
        if (op->op == REMOVE) {
            load_constant(e, 8, (unsigned)op->imm);
            invoke_helper(e, op, static_cells ? rt_remove_static_header_list : rt_remove_header_list);
        } else invoke_helper(e, op, static_cells ? rt_pop_static_header_list : rt_pop_header_list);
        if (op->reasons) check(e, op->target);
        return;
    }
    if (op->op==FORMAT && native_header_list_type((Type)op->imm) && e->function->storage[op->a].header_list_home &&
        e->function->storage[op->dst].text_home==TEXT_HOME_OWNED && e->function->storage[op->dst].unique_owner) {
        location(e,op->token);
        runtime_context(e,op);
        address(e,SI,op->dst);
        address(e,DX,op->a);
        invoke_helper(e,op,wide_string(element((Type)op->imm)) ? rt_format_unique_header_list16 : rt_format_unique_header_list);
        check(e,op->target);
        return;
    }
    if (op->op == GET && e->function->storage[op->a].header_list_home) {
        if (e->function->storage[op->dst].text_home != TEXT_HOME_BORROWED_HEADER &&
            !(e->function->storage[op->a].header_list_static && e->function->storage[op->dst].text_home==TEXT_HOME_STATIC))
            fatal("invalid header list read destination");
        machine_op(e, op);
        return;
    }
    if (op->op == STRING_OP && (op->imm & 255) == JOIN && e->function->storage[op->a].header_list_home) {
        bool wide = wide_string((op->imm >> 8) & ~LIST);
        bool unique = e->function->storage[op->dst].unique_owner;
        location(e, op->token);
        runtime_context(e, op);
        address(e, SI, op->dst);
        address(e, DX, op->a);
        text_span_words(e, op->b, CX, 8);
        invoke_helper(e, op, unique ? (wide ? rt_join_unique_header_list16 : rt_join_unique_header_list) :
                                      (wide ? rt_join_header_list16 : rt_join_header_list));
        check(e, op->target);
        return;
    }
    if (op->op == DROP && e->function->storage[op->dst].view_list_home) {
        if (e->function->storage[op->dst].view_list_alias) return;
        if (op->pins) preserve_pins(e, op->pins, false);
        address(e, DI, op->dst);
        invoke_helper(e, op, e->function->storage[op->dst].view_list_unique ? rt_drop_unique_packed :
                             e->function->storage[op->dst].view_list_borrowed_source ? rt_drop_packed : rt_drop_view_list);
        return;
    }
    if (op->op == COPY && e->function->storage[op->dst].view_list_home) {
        if (!e->function->storage[op->a].view_list_home) fatal("mixed view list copy");
        if (e->function->storage[op->dst].view_list_alias) {
            if (!e->function->storage[op->a].view_list_unique && !e->function->storage[op->a].view_list_alias)
                fatal("view list alias requires a proven owner");
            unsigned source = displacement(e, op->a), destination = displacement(e, op->dst);
            frame_access(e, 0x8b, AX, source);
            frame_access(e, 0x8b, DX, source + sizeof(uintptr_t));
            frame_access(e, 0x89, AX, destination);
            frame_access(e, 0x89, DX, destination + sizeof(uintptr_t));
            return;
        }
        if (op->pins) preserve_pins(e, op->pins, false);
        address(e, DI, op->dst);
        address(e, SI, op->a);
        bool borrowed = e->function->storage[op->dst].view_list_borrowed_source;
        if (borrowed != e->function->storage[op->a].view_list_borrowed_source) fatal("mixed view list source ownership");
        bool unique = e->function->storage[op->dst].view_list_unique;
        if (unique != e->function->storage[op->a].view_list_unique || (unique && !transfer && op->a != op->dst && !op->inactive))
            fatal("unique view list copy must transfer ownership");
        invoke_helper(e, op, unique ? rt_move_unique_packed : borrowed ? (transfer ? rt_move_packed : rt_copy_packed) :
                                       (transfer ? rt_move_view_list : rt_copy_view_list));
        return;
    }
    if (op->op == DROP && e->function->storage[op->dst].slice_home) {
        if (op->pins) preserve_pins(e, op->pins, false);
        address(e, DI, op->dst);
        invoke_helper(e, op, rt_drop_slice);
        return;
    }
    if (op->op == COPY && e->function->storage[op->dst].borrowed_list &&
        native_row_home(e->function->storage[op->dst])) {
        Storage source=e->function->storage[op->a], destination=e->function->storage[op->dst];
        if (!native_row_home(source) ||
            (!unique_row_home(source) && row_span_home(source)!=row_span_home(destination)))
            fatal("row loan requires proven native owner or stable packet");
        unsigned src = displacement(e, op->a), dst = displacement(e, op->dst);
        frame_access(e, 0x8b, AX, src);
        frame_access(e, 0x8b, DX, src + 8);
        frame_access(e, 0x89, AX, dst);
        frame_access(e, 0x89, DX, dst + 8);
        return;
    }
    if (op->op == COPY && e->function->storage[op->dst].borrowed_list) {
        Storage destination = e->function->storage[op->dst];
        unsigned dst = displacement(e, op->dst);
        if (e->function->storage[op->a].borrowed_list && displacement(e, op->a) == dst && !destination.length_reg)
            return;
        if (borrowed_fixed_count(destination)) {
            borrowed_span_pointer(e, op->a);
            frame_access(e, 0x89, AX, dst);
            return;
        }
        borrowed_span_words(e, op->a, element_bytes(element(op->imm)));
        frame_access(e, 0x89, AX, dst);
        frame_access(e, 0x89, DX, dst + sizeof(uint64_t));
        if (destination.length_reg) move_scalar(e, destination.length_reg, DX, false);
        return;
    }
    if (op->op == COPY && text_home == TEXT_HOME_SPAN) {
        unsigned base = displacement(e, op->dst);
        if (e->function->storage[op->a].text_home == TEXT_HOME_SPAN && displacement(e, op->a) == base) return;
        text_span_words(e, op->a, AX, DX);
        frame_access(e, 0x89, AX, base);
        frame_access(e, 0x89, DX, base + 8);
        return;
    }
    if (op->op == COPY && (e->function->storage[op->dst].slice_home || e->function->storage[op->a].slice_home)) {
        Storage destination = e->function->storage[op->dst], source = e->function->storage[op->a];
        if (!destination.slice_home || !source.slice_home)
            fatal("invalid compact slice copy");
        if (op->pins) preserve_pins(e, op->pins, false);
        address(e, DI, op->dst);
        address(e, SI, op->a);
        invoke_helper(e, op, transfer ? rt_move_slice : rt_copy_slice);
        return;
    }
    if (op->op == DROP && e->function->storage[op->dst].list_home) {
        if (op->pins) preserve_pins(e, op->pins, false);
        address(e, DI, op->dst);
        Storage home=e->function->storage[op->dst];
        bool headers=e->function->row_plan && unique_row_home(e->function->row_plan[op->dst]) &&
            native_row_owns_headers(native_row_layout(e->function->row_plan[op->dst]));
        if (headers) {
            row_literal_data(e,home.row_layout);
            move_scalar(e,SI,DX,false);
        }
        invoke_helper(e, op, headers ? (native_nested_header_home(home) ? rt_drop_nested_header_rows :
                        native_recursive_row_layout(native_row_layout(home)) ? rt_drop_recursive_rows : rt_drop_native_header_rows) :
                      home.unique_owner ? rt_drop_unique_packed : rt_drop_packed);
        return;
    }
    if (op->op == COPY && (e->function->storage[op->dst].list_home || e->function->storage[op->a].list_home)) {
        Storage destination = e->function->storage[op->dst], source = e->function->storage[op->a];
        if (!destination.list_home || !source.list_home || destination.borrowed_list != source.borrowed_list)
            fatal("invalid packed list copy");
        if (op->pins) preserve_pins(e, op->pins, false);
        address(e, DI, op->dst);
        address(e, SI, op->a);
        if (destination.unique_owner != source.unique_owner || (destination.unique_owner && !transfer && op->a != op->dst && !op->inactive))
            fatal("unique scalar list copy must transfer ownership");
        bool headers=e->function->row_plan && unique_row_home(e->function->row_plan[op->dst]) &&
            native_row_owns_headers(native_row_layout(e->function->row_plan[op->dst]));
        if (headers) row_literal_data(e,destination.row_layout);
        invoke_helper(e, op, headers ? (native_nested_header_home(destination) ? rt_move_nested_header_rows :
                        native_recursive_row_layout(native_row_layout(destination)) ? rt_move_recursive_rows : rt_move_native_header_rows) :
                             destination.unique_owner ? rt_move_unique_packed : (transfer ? rt_move_packed : rt_copy_packed));
        unsigned length = e->function->storage[op->dst].length_reg;
        if (length) frame_access(e, 0x8b, length, displacement(e, op->dst) + 8);
        return;
    }
    if (op->op == SET && string(instruction_type(op->imm)) && text_home == TEXT_HOME_OWNED) {
        location(e, op->token);
        runtime_scalar_context(e, op, op->a, op->b);
        if (unique_text) whole_text_pointer(e, SI, op->dst);
        else address(e, SI, op->dst);
        load_constant(e, 8, (unsigned)op->imm & RELATIVE);
        Type type = unqualified(instruction_type(op->imm));
        invoke_helper(e, op, type == UTF16 ? (unique_text ? rt_set_unique_whole_text16 : rt_set_whole_text16) :
                             type == UTF8 ? (unique_text ? rt_set_unique_whole_utf8 : rt_set_whole_utf8) :
                             type == ASCII ? (unique_text ? rt_set_unique_whole_ascii : rt_set_whole_ascii) :
                             (unique_text ? rt_set_unique_whole_text : rt_set_whole_text));
        check(e, op->target);
        return;
    }
    if (op->op == CLONE && string((Type)op->imm) && e->function->storage[op->dst].text_home == TEXT_HOME_OWNED) {
        location(e, op->token);
        runtime_context(e, op);
        address(e, SI, op->dst);
        text_span_words(e, op->a, DX, CX);
        invoke_helper(e, op, wide_string((Type)op->imm) ?
                      (unique_text ? rt_unique_clone_native_text16 : rt_clone_native_text16) :
                      (unique_text ? rt_unique_clone_native_text : rt_clone_native_text));
        check(e, op->target);
        return;
    }
    if (op->op == CLONE && (e->function->storage[op->dst].list_home || e->function->storage[op->dst].slice_home)) {
        Storage destination = e->function->storage[op->dst], source = e->function->storage[op->a];
        bool span = source.borrowed_list || source.fixed_array;
        if (span ? (!destination.unique_owner || !destination.list_home || destination.borrowed_list) :
            (destination.list_home != source.list_home || destination.slice_home != source.slice_home))
            fatal("invalid compact collection clone");
        location(e, op->token);
        runtime_context(e, op);
        address(e, SI, op->dst);
        if (span) {
            borrowed_span_words(e, op->a, element_bytes(element((Type)op->imm)));
            move_scalar(e, CX, DX, false);
            move_scalar(e, DX, AX, false);
            load_constant(e, 8, (unsigned)op->imm);
            invoke_helper(e, op, rt_clone_unique_span);
        } else {
            address(e, DX, op->a);
            load_constant(e, CX, (unsigned)op->imm);
            invoke_helper(e, op, destination.slice_home ? rt_clone_slice : destination.unique_owner ? rt_clone_unique_packed : rt_clone_packed);
        }
        check(e, op->target);
        unsigned length = e->function->storage[op->dst].length_reg;
        if (length) frame_access(e, 0x8b, length, displacement(e, op->dst) + 8);
        return;
    }
    if (op->op == NEW_LIST && (e->function->storage[op->dst].list_home || e->function->storage[op->dst].slice_home)) {
        Storage destination = e->function->storage[op->dst];
        location(e, op->token);
        runtime_context(e, op);
        address(e, SI, op->dst);
        load_constant(e, DX, (unsigned)op->imm);
        invoke_helper(e, op, destination.slice_home ? rt_new_slice : destination.unique_owner ? rt_new_unique_packed : rt_new_packed);
        check(e, op->target);
        unsigned length = e->function->storage[op->dst].length_reg;
        if (length) frame_access(e, 0x8b, length, displacement(e, op->dst) + 8);
        return;
    }
    if (op->op == DROP && text_home == TEXT_HOME_OWNED) {
        if (op->pins) preserve_pins(e, op->pins, false);
        address(e, DI, op->dst);
        invoke_helper(e, op, unique_text ? rt_drop_unique_whole_text : rt_drop_whole_text);
        return;
    }
    if ((op->op == TEXT || op->op == TEXT16) && text_home == TEXT_HOME_SPAN) {
        unsigned base = displacement(e, op->dst);
        literal_units(e, AX, op->text, op->imm, op->op == TEXT16 ? 2 : 1);
        load_constant(e, DX, op->imm);
        frame_access(e, 0x89, AX, base);
        frame_access(e, 0x89, DX, base + 8);
        return;
    }
    if ((op->op == TEXT || op->op == TEXT16) && text_home == TEXT_HOME_STATIC) {
        text_reference(e, AX, text_data(e, op->text, op->imm, op->op == TEXT16 ? 2 : 1) - sizeof(uint64_t));
        store_scalar(e, op->dst, AX);
        return;
    }
    if (op->op == COPY && (text_home || e->function->storage[op->a].text_home)) {
        unsigned source_home = e->function->storage[op->a].text_home;
        if ((text_home == TEXT_HOME_STATIC && (source_home == TEXT_HOME_STATIC || source_home == TEXT_HOME_LITERAL)) ||
            (text_home == TEXT_HOME_BORROWED_HEADER &&
             (source_home == TEXT_HOME_BORROWED_HEADER ||
              (source_home == TEXT_HOME_OWNED &&
               ((e->function->whole_text_borrows && e->function->whole_text_borrows[op->dst]) ||
                (e->function->worker_borrowed_text_slots && e->function->worker_borrowed_text_slots[op->dst])) &&
               e->function->storage[op->a].unique_owner)))) {
            whole_text_pointer(e, AX, op->a);
            store_scalar(e, op->dst, AX);
            return;
        }
        if (text_home != TEXT_HOME_OWNED || source_home != TEXT_HOME_OWNED)
            fatal("invalid whole text copy");
        if (op->pins) preserve_pins(e, op->pins, false);
        address(e, DI, op->dst);
        address(e, SI, op->a);
        if (unique_text != e->function->storage[op->a].unique_owner ||
            (unique_text && !transfer && !op->native_text_last_use && op->a != op->dst && !op->inactive))
            fatal("unique whole text copy must transfer ownership");
        invoke_helper(e, op, unique_text ? rt_move_unique_whole_text :
                                       transfer ? rt_move_whole_text : rt_copy_whole_text);
        return;
    }
    if (op->op == COPY || op->op == DROP) {
        runtime_context(e, op);
        address(e, 6, op->dst);
        if (op->op == COPY) address(e, 2, op->a);
        invoke_helper(e, op, op->op == DROP ? rt_drop : transfer ? rt_move : rt_copy);
        unsigned length = e->function->storage[op->dst].length_reg;
        if (length && op->op == COPY) frame_access(e, 0x8b, length, displacement(e, op->dst) + 16);
        return;
    }
    if (op->op == STRING_OP && (op->imm & 255) == REPLACE) {
        static const size_t whole[2][4] = {
            {rt_replace_whole, rt_replace_whole_target, rt_replace_whole_auto, rt_replace_whole16},
            {rt_unique_replace_whole, rt_unique_replace_whole_target, rt_unique_replace_whole_auto, rt_unique_replace_whole16}
        };
        static const size_t spans[2][4] = {
            {rt_replace_spans, rt_replace_spans_target, rt_replace_spans_auto, rt_replace_spans16},
            {rt_unique_replace_spans, rt_unique_replace_spans_target, rt_unique_replace_spans_auto, rt_unique_replace_spans16}
        };
        static const size_t legacy[] = {rt_store_replaced_spans, rt_store_replaced_spans_target,
                                        rt_store_replaced_spans_auto, rt_store_replaced_spans16};
        int sources[] = {op->a, op->b, op->c};
        bool native = e->function->storage[op->dst].text_home == TEXT_HOME_OWNED;
        bool span = !native;
        for (unsigned j = 0; j < 3; ++j) {
            Storage source = e->function->storage[sources[j]];
            span |= !source.text_home || text_range_home(source);
        }
        bool wide = wide_string((Type)(op->imm >> 8));
        unsigned variant = text_variant(e, narrow_helper(e, op));
        location(e, op->token);
        if (span) {
            if (op->pins) preserve_pins(e, op->pins, false);
            unsigned reserve = (unsigned)typed_argument_bytes(6);
            if (reserve > e->function->call_stack_bytes || e->temporary_stack)
                fatal("invalid native replacement span packet");
            adjust_frame(e, reserve, true);
            e->temporary_stack = reserve;
            for (unsigned j = 0; j < 3; ++j) {
                text_span_words(e, sources[j], AX, DX);
                encode(e, 0x48, 0x89);
                address_bytes(e, SP, AX, j * 16);
                encode(e, 0x48, 0x89);
                address_bytes(e, SP, DX, j * 16 + 8);
            }
            context(e);
            address(e, SI, op->dst);
            encode(e, 0x48, 0x89, 0xe2);
            invoke_helper(e, op, native ? spans[unique_text][wide ? 3 : variant] : legacy[wide ? 3 : variant]);
            adjust_frame(e, reserve, false);
            e->temporary_stack = 0;
        } else {
            runtime_context(e, op);
            address(e, SI, op->dst);
            whole_text_pointer(e, DX, op->a);
            whole_text_pointer(e, CX, op->b);
            whole_text_pointer(e, 8, op->c);
            invoke_helper(e, op, whole[unique_text][wide ? 3 : variant]);
        }
        check(e, op->target);
        return;
    }
    if (op->op == STRING_OP && (op->imm & 255) >= STRIP && (op->imm & 255) <= RSTRIP &&
        text_range_home(e->function->storage[op->dst])) {
        Storage source = e->function->storage[op->a], destination = e->function->storage[op->dst];
        if (destination.text_home != TEXT_HOME_SPAN)
            unsupported(op->token, "trimmed string view without a statically proven owner lifetime");
        Type type = unqualified((Type)(op->imm >> 8));
        if (!source.text_home || (op->b && !e->function->storage[op->b].text_home))
            fatal("invalid native trim source");
        if (op->pins) preserve_pins(e, op->pins, false);
        text_span_words(e, op->a, DI, SI);
        if (op->b) {
            text_span_words(e, op->b, DX, CX);
            load_constant(e, 8, op->imm & 255);
            invoke_helper(e, op, type == UTF16 ? rt_trim_set_native16 :
                                  type == UTF8 ? rt_trim_set_native8 : rt_trim_set_native_byte);
        } else {
            load_constant(e, DX, op->imm & 255);
            invoke_helper(e, op, type == UTF16 ? rt_trim_native16 :
                                  type == UTF8 ? rt_trim_native8 : rt_trim_native_byte);
        }
        unsigned base = displacement(e, op->dst);
        frame_access(e, 0x89, AX, base);
        frame_access(e, 0x89, DX, base + 8);
        return;
    }
    if (text_kernel(op) == TEXT_VALIDATE) {
        // Legacy homes, too, contain contiguous byte text. The validator
        // needs only data/count; the existing typed/legacy copy publishes
        // the result after successful validation.
        if (!!e->function->storage[op->a].text_home != !!e->function->storage[op->dst].text_home)
            fatal("incompatible text validation homes");
        static const size_t routines[] = {rt_validate_span, rt_validate_span_target, rt_validate_span_auto};
        location(e, op->token);
        runtime_context(e, op);
        text_span_words(e, op->a, SI, DX);
        load_constant(e, CX, (unsigned)(op->imm >> 8));
        invoke_helper(e, op, routines[text_variant(e, narrow_helper(e, op))]);
        check(e, op->target);
        // No allocation or reencoding. Only publish the same typed storage
        // after validation succeeds; a failed assignment keeps its old owner.
        Instruction copy = *op;
        copy.op = COPY;
        copy.imm = op->imm >> 8;
        copy.target = NULL;
        copy.reasons = 0;
        copy.native = false;
        emit_operation(e, &copy, transfer);
        return;
    }
    if (op->op == STRING_OP && (op->imm & 255) == TEXT_REVERSED && !op->b && !op->c &&
        e->function->storage[op->dst].text_home == TEXT_HOME_OWNED) {
        Type type = unqualified((Type)(op->imm >> 8));
        location(e, op->token);
        runtime_context(e, op);
        address(e, SI, op->dst);
        text_span_words(e, op->a, DX, CX);
        invoke_helper(e, op, type == UTF16 ? (unique_text ? rt_unique_reverse_native16 : rt_reverse_native16) :
                            type == UTF8 ? (unique_text ? rt_unique_reverse_native8 : rt_reverse_native8) :
                                           (unique_text ? rt_unique_reverse_native_byte : rt_reverse_native_byte));
        check(e, op->target);
        return;
    }
    if (op->op == STRING_OP && (op->imm & 255) <= LOWER && !op->b && !op->c &&
        e->function->storage[op->dst].text_home == TEXT_HOME_OWNED) {
        Type type = unqualified((Type)(op->imm >> 8));
        location(e, op->token);
        runtime_context(e, op);
        address(e, SI, op->dst);
        text_span_words(e, op->a, DX, CX);
        load_constant(e, 8, (op->imm & 255) == UPPER);
        invoke_helper(e, op, type == UTF16 ? (unique_text ? rt_unique_case_native16 : rt_case_native16) :
                            type == UTF8 ? (unique_text ? rt_unique_case_native8 : rt_case_native8) :
                                           (unique_text ? rt_unique_case_native_byte : rt_case_native_byte));
        check(e, op->target);
        return;
    }
    if (op->op == TEXT_REPEAT && e->function->storage[op->dst].text_home == TEXT_HOME_OWNED) {
        bool grow = op->dst == op->a;
        if (!e->function->storage[op->a].text_home ||
            ((op->imm & REPEAT_OWNED_SOURCE) && e->function->storage[op->a].text_home != TEXT_HOME_OWNED))
            fatal("invalid native repeat source");
        if (op->pins) preserve_pins(e, op->pins, false);
        if (transfer) {
            if (!unique_text || !e->function->storage[op->a].unique_owner ||
                !repeat_last_use_shape(op)) fatal("invalid unique repeat transfer");
            load_scalar(e, CX, op->b);
            location(e, op->token);
            context(e);
            address(e, SI, op->dst);
            address(e, DX, op->a);
            load_constant(e, 8, (unsigned)op->imm);
            invoke_helper(e, op, rt_move_repeat_native);
            check(e, op->target);
            return;
        }
        load_scalar(e, 8, op->b);
        location(e, op->token);
        context(e);
        address(e, SI, op->dst);
        text_span_words(e, op->a, DX, CX);
        load_constant(e, 9, (unsigned)op->imm | (grow ? GROW_TEXT : 0));
        invoke_helper(e, op, unique_text ? rt_unique_repeat_native : rt_repeat_native);
        check(e, op->target);
        return;
    }
    if (op->op == TRANSCODE && e->function->storage[op->dst].text_home == TEXT_HOME_OWNED) {
        location(e, op->token);
        runtime_context(e, op);
        address(e, SI, op->dst);
        text_span_words(e, op->a, DX, CX);
        load_constant(e, 8, (unsigned)op->imm);
        invoke_helper(e, op, unique_text ? rt_unique_transcode_native : rt_transcode_native);
        check(e, op->target);
        return;
    }
    if (typed_scalar_format(op) && e->function->storage[op->dst].text_home == TEXT_HOME_OWNED) {
        if (op->pins) preserve_pins(e, op->pins, false);
        load_scalar(e, DX, op->a);
        location(e, op->token);
        context(e);
        address(e, SI, op->dst);
        Type type = unqualified((Type)op->imm);
        size_t routine = unique_text ? rt_unique_format_whole_flag : rt_format_whole_flag;
        if (integer(type) || floating(type)) {
            routine = floating(type) ? (unique_text ? rt_unique_format_whole_float : rt_format_whole_float) :
                                       (unique_text ? rt_unique_format_whole_integer : rt_format_whole_integer);
            load_constant(e, CX, floating(type) ? type == F32 : !unsigned_type(type));
        }
        invoke_helper(e, op, routine);
        check(e, op->target);
        return;
    }
    if (op->op == INPUT && text_home == TEXT_HOME_OWNED) {
        location(e, op->token);
        runtime_context(e, op);
        address(e, SI, op->dst);
        load_constant(e, DX, (unsigned)op->imm);
        invoke_helper(e, op, unique_text ? rt_unique_input_whole : rt_input_whole);
        check(e, op->target);
        return;
    }
    unsigned format_words = native_format_words(op);
    bool fixed_format = format_words && (op->imm >> 16);
    if (format_words && e->function->storage[op->dst].text_home ==
        (fixed_format ? TEXT_HOME_STATIC : TEXT_HOME_OWNED)) {
        unsigned reserve = (unsigned)typed_argument_bytes(format_words), word = 0;
        unsigned count = (unsigned)(op->imm & TEXT_PARTS);
        if (reserve > e->function->call_stack_bytes || e->temporary_stack) fatal("invalid native interpolation packet");
        adjust_frame(e, reserve, true);
        e->temporary_stack = reserve;
        bool real = false, lists=false;
        for (unsigned j = 0; j < count; ++j) {
            Type type = (unsigned char)op->text[j];
            int slot = op->a + (int)j;
            if (byte_string(type) || format_scalar_list(type)) {
                if (format_scalar_list(type)) {
                    lists=true;
                    real|=floating(element(type));
                    borrowed_span_words(e,slot,element_bytes(element(type)));
                } else {
                    if (!e->function->storage[slot].text_home) fatal("invalid native interpolation text source");
                    text_span_words(e, slot, AX, DX);
                }
                encode(e, 0x48, 0x89);
                address_bytes(e, SP, AX, word++ * 8);
                encode(e, 0x48, 0x89);
                address_bytes(e, SP, DX, word++ * 8);
            } else {
                real |= floating(type);
                load_scalar(e, AX, slot);
                encode(e, 0x48, 0x89);
                address_bytes(e, SP, AX, word++ * 8);
            }
        }
        if (word != format_words) fatal("invalid native interpolation layout");
        location(e, op->token);
        runtime_context(e, op);
        address(e, SI, op->dst);
        encode(e, 0x48, 0x89, 0xe2);
        if (fixed_format) {
            frame_access(e, 0x8d, CX, op->scratch);
            load_constant(e, 8, (unsigned)op->imm);
            literal_address(e, 9, op->text, count);
            invoke_helper(e, op, lists ? (real ? rt_format_native_list_fixed : rt_format_native_list_fixed_plain) :
                (real ? rt_format_native_fixed : rt_format_native_fixed_plain));
        } else {
            load_constant(e, CX, count);
            literal_address(e, 8, op->text, count);
            size_t routine=lists ? (real ? (unique_text ? rt_unique_format_native_list_parts : rt_format_native_list_parts) :
                (unique_text ? rt_unique_format_native_list_parts_plain : rt_format_native_list_parts_plain)) :
                (real ? (unique_text ? rt_unique_format_native_parts : rt_format_native_parts) :
                (unique_text ? rt_unique_format_native_parts_plain : rt_format_native_parts_plain));
            invoke_helper(e,op,routine);
        }
        adjust_frame(e, reserve, false);
        e->temporary_stack = 0;
        check(e, op->target);
        return;
    }
    if (op->op==TEXT_FORMAT && op->text)
        for (unsigned j=0;j<(op->imm&TEXT_PARTS);++j) {
            Storage source=e->function->storage[op->a+(int)j];
            if (format_scalar_list((unsigned char)op->text[j]) &&
                (source.list_home || source.slice_home || source.fixed_array))
                fatal("native scalar list interpolation escaped its text layout");
        }
    unsigned span_parts = text_span_parts(e->function, op);
    if (span_parts) {
        unsigned reserve = (unsigned)typed_argument_bytes(2 * span_parts);
        if (reserve > e->function->call_stack_bytes || e->temporary_stack) fatal("invalid byte span join packet");
        location(e, op->token);
        adjust_frame(e, reserve, true);
        e->temporary_stack = reserve;
        for (unsigned j = 0; j < span_parts; ++j) {
            int slot = op->op == TEXT_JOIN ? op->a + (int)j : ((op->op == TEXT_EXTEND || j) ? op->b : op->a);
            text_span_words(e, slot, AX, DX);
            encode(e, 0x48, 0x89);
            address_bytes(e, SP, AX, j * 16);
            encode(e, 0x48, 0x89);
            address_bytes(e, SP, DX, j * 16 + 8);
        }
        runtime_context(e, op);
        address(e, SI, op->dst);
        encode(e, 0x48, 0x89, 0xe2);
        bool grow = op->op == TEXT_EXTEND || (op->op == TEXT_JOIN && (op->imm & GROW_TEXT));
        load_constant(e, CX, span_parts);
        static const size_t span_joins[2][2][2] = {
            {{rt_concat_text_spans, rt_extend_text_spans}, {rt_concat_wide_spans, rt_extend_wide_spans}},
            {{rt_unique_concat_text_spans, rt_unique_extend_text_spans}, {rt_unique_concat_wide_spans, rt_unique_extend_wide_spans}}
        };
        invoke_helper(e, op, span_joins[unique_text][!!(op->imm & WIDE_TEXT)][grow]);
        adjust_frame(e, reserve, false);
        e->temporary_stack = 0;
        check(e, op->target);
        return;
    }
    if (op->op == TEXT_JOIN && text_home == TEXT_HOME_OWNED) {
        unsigned count = (unsigned)(op->imm & TEXT_PARTS);
        bool grow = op->imm & GROW_TEXT;
        bool wide = op->imm & WIDE_TEXT;
        if (!count) fatal("invalid whole text join");
        for (unsigned j = 0; j < count; ++j)
            if (!e->function->storage[op->a + (int)j].text_home) fatal("invalid whole text join source");
        location(e, op->token);
        if ((!grow && count == 2) || (grow && count == 1)) {
            runtime_context(e, op);
            address(e, SI, op->dst);
            whole_text_pointer(e, DX, op->a);
            if (!grow) whole_text_pointer(e, CX, op->a + 1);
            static const size_t joins[2][2][2] = {
                {{rt_concat_whole, rt_extend_whole}, {rt_concat_whole16, rt_extend_whole16}},
                {{rt_unique_concat_whole, rt_unique_extend_whole}, {rt_unique_concat_whole16, rt_unique_extend_whole16}}
            };
            invoke_helper(e, op, joins[unique_text][wide][grow]);
        } else {
            bool direct = whole_join_direct(e->function, op);
            unsigned reserve = direct ? 0 : (unsigned)typed_argument_bytes(count);
            if (reserve > e->function->call_stack_bytes || e->temporary_stack) fatal("invalid whole text join packet");
            adjust_frame(e, reserve, true);
            e->temporary_stack = reserve;
            if (!direct) {
                for (unsigned j = 0; j < count; ++j) {
                    whole_text_pointer(e, AX, op->a + (int)j);
                    encode(e, 0x48, 0x89);
                    address_bytes(e, SP, AX, (unsigned)typed_argument_offset(j));
                }
            }
            runtime_context(e, op);
            address(e, SI, op->dst);
            if (direct) address(e, DX, op->a);
            else encode(e, 0x48, 0x89, 0xe2);
            uint64_t self_parts=whole_text_self_parts(e->function,op);
            if (self_parts) {
                load_constant(e,CX,count);
                load_constant(e,8,self_parts);
                invoke_helper(e,op,wide?rt_unique_extend_self_parts16:rt_unique_extend_self_parts);
            } else {
                load_constant(e, CX, (unsigned)op->imm);
                invoke_helper(e, op, wide ? (unique_text ? rt_unique_join_whole16 : rt_join_whole16) :
                                           (unique_text ? rt_unique_join_whole : rt_join_whole));
            }
            adjust_frame(e, reserve, false);
            e->temporary_stack = 0;
        }
        check(e, op->target);
        return;
    }
    if ((op->op == CONCAT || op->op == TEXT_EXTEND) && text_home == TEXT_HOME_OWNED) {
        if (!e->function->storage[op->a].text_home || !e->function->storage[op->b].text_home)
            fatal("invalid whole text operation");
        location(e, op->token);
        runtime_context(e, op);
        address(e, SI, op->dst);
        if (op->op == CONCAT) {
            whole_text_pointer(e, DX, op->a);
            whole_text_pointer(e, CX, op->b);
            invoke_helper(e, op, op->imm & WIDE_TEXT ? (unique_text ? rt_unique_concat_whole16 : rt_concat_whole16) :
                                                      (unique_text ? rt_unique_concat_whole : rt_concat_whole));
        } else if (unique_text && op->dst == op->a && op->a == op->b) {
            // Supply the same packet as general growth. The image linker
            // may share that helper when both variants would be retained.
            whole_text_pointer(e, DX, op->b);
            invoke_helper(e, op, op->imm & WIDE_TEXT ? rt_unique_extend_self16 : rt_unique_extend_self);
        } else {
            whole_text_pointer(e, DX, op->b);
            invoke_helper(e, op, op->imm & WIDE_TEXT ? (unique_text ? rt_unique_extend_whole16 : rt_extend_whole16) :
                                                      (unique_text ? rt_unique_extend_whole : rt_extend_whole));
        }
        check(e, op->target);
        return;
    }
    TextKernel wide_kernel = wide_text_kernel(op);
    if (wide_kernel) {
        static const size_t wide_routines[] = {
            [TEXT_COMPARE] = rt_compare_whole16,
            [TEXT_AFFIX] = rt_affix_whole16,
            [TEXT_FIND] = rt_find_whole16,
            [TEXT_COUNT] = rt_count_whole16,
            [TEXT_CONTAINS] = rt_contains_whole16
        };
        if (wide_kernel == TEXT_FIND) location(e, op->token);
        runtime_context(e, op);
        if (!e->function->storage[op->a].text_home || !e->function->storage[op->b].text_home ||
            text_range_home(e->function->storage[op->a]) || text_range_home(e->function->storage[op->b])) {
            static const size_t wide_spans[] = {
                [TEXT_COMPARE] = rt_compare_wide_span,
                [TEXT_AFFIX] = rt_affix_wide_span,
                [TEXT_FIND] = rt_find_wide_span,
                [TEXT_COUNT] = rt_count_wide_span,
                [TEXT_CONTAINS] = rt_contains_wide_span
            };
            text_span_words(e, op->a, SI, DX);
            text_span_words(e, op->b, CX, 8);
            if (wide_kernel != TEXT_FIND && wide_kernel != TEXT_COUNT)
                load_constant(e, 9, (unsigned)op->imm);
            invoke_helper(e, op, wide_spans[wide_kernel]);
        } else {
            whole_text_pointer(e, SI, op->a);
            whole_text_pointer(e, DX, op->b);
            if (wide_kernel != TEXT_FIND && wide_kernel != TEXT_COUNT)
                load_constant(e, CX, (unsigned)op->imm);
            invoke_helper(e, op, wide_routines[wide_kernel]);
        }
        if (wide_kernel == TEXT_FIND) {
            encode(e, 0x85, 0xd2);
            branch(e, 0x85, op->target);
        }
        store_scalar(e, op->dst, AX);
        return;
    }
    TextKernel kernel = text_kernel(op);
    if ((kernel == TEXT_COMPARE || kernel == TEXT_AFFIX || kernel == TEXT_FIND ||
         kernel == TEXT_COUNT || kernel == TEXT_CONTAINS) &&
        (!e->function->storage[op->a].text_home || !e->function->storage[op->b].text_home ||
         text_range_home(e->function->storage[op->a]) || text_range_home(e->function->storage[op->b]))) {
#define SPAN_ROUTINES(name) {name, name##_target, name##_auto}
        static const size_t routines[][3] = {
            [TEXT_COMPARE] = SPAN_ROUTINES(rt_compare_text_span),
            [TEXT_AFFIX] = SPAN_ROUTINES(rt_affix_text_span),
            [TEXT_FIND] = SPAN_ROUTINES(rt_find_text_span),
            [TEXT_COUNT] = SPAN_ROUTINES(rt_count_text_span),
            [TEXT_CONTAINS] = SPAN_ROUTINES(rt_contains_text_span)
        };
#undef SPAN_ROUTINES
        if (kernel == TEXT_FIND) location(e, op->token);
        runtime_context(e, op);
        text_span_words(e, op->a, SI, DX);
        text_span_words(e, op->b, CX, 8);
        if (kernel != TEXT_FIND && kernel != TEXT_COUNT) load_constant(e, 9, (unsigned)op->imm);
        invoke_helper(e, op, routines[kernel][text_variant(e, narrow_helper(e, op))]);
        if (kernel == TEXT_FIND) {
            encode(e, 0x85, 0xd2);
            branch(e, 0x85, op->target);
        }
        store_scalar(e, op->dst, AX);
        return;
    }
    if ((kernel == TEXT_COMPARE || kernel == TEXT_AFFIX || kernel == TEXT_FIND ||
         kernel == TEXT_COUNT || kernel == TEXT_CONTAINS) &&
        e->function->storage[op->a].text_home && e->function->storage[op->b].text_home) {
#define WHOLE_ROUTINES(name) {name, name##_target, name##_auto}
        static const size_t routines[][3] = {
            [TEXT_COMPARE] = WHOLE_ROUTINES(rt_compare_whole),
            [TEXT_AFFIX] = WHOLE_ROUTINES(rt_affix_whole),
            [TEXT_FIND] = WHOLE_ROUTINES(rt_find_whole),
            [TEXT_COUNT] = WHOLE_ROUTINES(rt_count_whole),
            [TEXT_CONTAINS] = WHOLE_ROUTINES(rt_contains_whole)
        };
#undef WHOLE_ROUTINES
        if (kernel == TEXT_FIND) location(e, op->token);
        runtime_context(e, op);
        whole_text_pointer(e, SI, op->a);
        whole_text_pointer(e, DX, op->b);
        if (kernel != TEXT_FIND && kernel != TEXT_COUNT) load_constant(e, CX, (unsigned)op->imm);
        invoke_helper(e, op, routines[kernel][text_variant(e, narrow_helper(e, op))]);
        if (kernel == TEXT_FIND) {
            encode(e, 0x85, 0xd2);
            branch(e, 0x85, op->target);
        }
        store_scalar(e, op->dst, AX);
        return;
    }
    if (op->op==REVERSE && e->function->storage[op->dst].fixed_array) {
        fixed_scalar_reverse(e,op);
        return;
    }
    if (op->op==SORT && e->function->storage[op->dst].fixed_array) {
        if ((e->function->storage[op->dst].fixed_origin->imm>>32)<2) return;
        static const size_t sorts[]={rt_sort_scalar_span8,rt_sort_scalar_span16,
                                     rt_sort_scalar_span32,rt_sort_scalar_span64};
        Type item=element(instruction_type(op->imm));
        unsigned lane=__builtin_ctz(element_bytes(item));
        runtime_context(e,op);
        packed_span(e,op->dst);
        load_constant(e,CX,item);
        invoke_helper(e,op,sorts[lane]);
        return;
    }
    int mutated = packed_mutation_list(op);
    if (mutated && (e->function->storage[mutated].list_home || e->function->storage[mutated].slice_home)) {
        Storage home = e->function->storage[mutated];
        unsigned layout = home.slice_home ? 1 : home.unique_owner ? 2 : 0;
        if (home.slice_home && !home.packed) fatal("invalid static slice mutation");
        static const size_t inserts[] = {rt_insert_packed, rt_insert_slice, rt_insert_unique_packed};
        static const size_t removes[] = {rt_remove_packed, rt_remove_slice, rt_remove_unique_packed};
        static const size_t reverses[] = {rt_reverse_packed, rt_reverse_slice, rt_reverse_unique_packed};
        static const size_t sorts[][3] = {
            {rt_sort_packed8, rt_sort_slice8, rt_sort_unique_packed8},
            {rt_sort_packed16, rt_sort_slice16, rt_sort_unique_packed16},
            {rt_sort_packed32, rt_sort_slice32, rt_sort_unique_packed32},
            {rt_sort_packed64, rt_sort_slice64, rt_sort_unique_packed64}
        };
        if (op->op == INSERT) runtime_scalar_context(e, op, op->a, op->b);
        else if (op->op == REMOVE) runtime_scalar_context(e, op, op->b, 0);
        else runtime_context(e, op);
        location(e, op->token);
        address(e, SI, mutated);
        if (op->op == INSERT) {
            load_constant(e, 8, (unsigned)op->imm);
            invoke_helper(e, op, inserts[layout]);
            check(e, op->target);
        } else if (op->op == REVERSE || op->op == SORT) {
            load_constant(e, DX, (unsigned)op->imm);
            unsigned lane = __builtin_ctz(element_bytes(element(instruction_type(op->imm))));
            invoke_helper(e, op, op->op == REVERSE ? reverses[layout] : sorts[lane][layout]);
            check(e, op->target);
        } else {
            if (op->op == REMOVE) {
                load_constant(e, CX, (unsigned)op->imm);
                invoke_helper(e, op, removes[layout]);
            } else {
                load_constant(e, DX, (unsigned)op->imm);
                invoke_helper(e, op, home.slice_home ? rt_pop_slice : rt_pop_packed);
            }
            encode(e, 0x85, 0xd2);
            branch(e, 0x85, op->target);
            store_scalar(e, op->dst, AX);
        }
        return;
    }
    if (packed_extension(op)) {
        Storage destination = e->function->storage[op->dst], source = e->function->storage[op->a];
        if (destination.unique_owner && (source.borrowed_list || source.fixed_array)) {
            location(e, op->token);
            runtime_context(e, op);
            address(e, SI, op->dst);
            borrowed_span_words(e, op->a, element_bytes(element(instruction_type(op->imm))));
            move_scalar(e, CX, DX, false);
            move_scalar(e, DX, AX, false);
            load_constant(e, 8, (unsigned)op->imm);
            invoke_helper(e, op, rt_extend_unique_packed_span);
            check(e, op->target);
            return;
        }
        if ((destination.list_home || destination.slice_home) && (source.list_home || source.slice_home)) {
            if (source.borrowed_list || destination.borrowed_list)
                fatal("packed extension escaped its statically selected span or owner layout");
            unsigned layout = destination.slice_home ? 1 : destination.unique_owner ? 2 : 0;
            if (destination.slice_home && !destination.packed)
                fatal("invalid static slice extension");
            static const size_t lists[] = {rt_extend_packed_list, rt_extend_slice_list, rt_extend_unique_packed_list};
            static const size_t views[] = {rt_extend_packed_view, rt_extend_slice_view};
            location(e, op->token);
            runtime_context(e, op);
            address(e, SI, op->dst);
            address(e, DX, op->a);
            load_constant(e, CX, (unsigned)op->imm);
            if (source.slice_home) {
                if (destination.unique_owner) fatal("unique list extension from an unresolved slice");
            }
            invoke_helper(e, op, source.slice_home ? views[layout] : lists[layout]);
            check(e, op->target);
            return;
        }
    }
    if (packed_comparison(op)) {
        Storage left = e->function->storage[op->a], right = e->function->storage[op->b];
        bool raw = left.fixed_array || left.borrowed_list || right.fixed_array || right.borrowed_list ||
                   !(left.list_home || left.slice_home) || !(right.list_home || right.slice_home);
        if (raw) {
            Type item = unqualified(element(instruction_type(op->imm))) & ~WRAP;
            if (item < BOOL || item > F64) fatal("non-scalar raw span comparison");
            unsigned width = element_bytes(item);
#define SPAN_COMPARE_ENTRIES(name) rt_compare_cc_##name
            static const size_t routines[] = {
                SPAN_COMPARE_ENTRIES(bool), SPAN_COMPARE_ENTRIES(i8), SPAN_COMPARE_ENTRIES(u8),
                SPAN_COMPARE_ENTRIES(i16), SPAN_COMPARE_ENTRIES(u16), SPAN_COMPARE_ENTRIES(i32),
                SPAN_COMPARE_ENTRIES(u32), SPAN_COMPARE_ENTRIES(i64), SPAN_COMPARE_ENTRIES(u64),
                SPAN_COMPARE_ENTRIES(f32), SPAN_COMPARE_ENTRIES(f64)
            };
#undef SPAN_COMPARE_ENTRIES
            if (op->pins) preserve_pins(e, op->pins, false);
            borrowed_span_words(e, op->a, width);
            move_scalar(e, DI, AX, false);
            move_scalar(e, SI, DX, false);
            borrowed_span_words(e, op->b, width);
            move_scalar(e, CX, DX, false);
            move_scalar(e, DX, AX, false);
            load_constant(e, 8, (op->imm >> 8) & 255);
            invoke_helper(e, op, routines[item - BOOL]);
            store_scalar(e, op->dst, AX);
            return;
        }
        if ((left.list_home || left.slice_home) && (right.list_home || right.slice_home)) {
            Type item = unqualified(element(instruction_type(op->imm))) & ~WRAP;
            if (item < BOOL || item > F64) fatal("non-scalar packed comparison");
#define COMPARE_ENTRIES(name) {rt_compare_pp_##name, rt_compare_pv_##name, rt_compare_vp_##name, rt_compare_vv_##name}
            static const size_t routines[][4] = {
                COMPARE_ENTRIES(bool), COMPARE_ENTRIES(i8), COMPARE_ENTRIES(u8), COMPARE_ENTRIES(i16),
                COMPARE_ENTRIES(u16), COMPARE_ENTRIES(i32), COMPARE_ENTRIES(u32), COMPARE_ENTRIES(i64),
                COMPARE_ENTRIES(u64), COMPARE_ENTRIES(f32), COMPARE_ENTRIES(f64)
            };
#undef COMPARE_ENTRIES
            runtime_context(e, op);
            address(e, SI, op->a);
            address(e, DX, op->b);
            load_constant(e, CX, (op->imm >> 8) & 255);
            invoke_helper(e, op, routines[item - BOOL][2 * left.slice_home + right.slice_home]);
            store_scalar(e, op->dst, AX);
            return;
        }
    }
    int searched = packed_search_list(op);
    if (searched) {
        if (inline_fixed_search(e, op, searched)) return;
        Type item = unqualified(element(instruction_type(op->imm))) & ~WRAP;
        if (item < BOOL || item > F64) fatal("non-scalar packed search");
#define SEARCH_ENTRIES(name) { \
    rt_index_packed_##name, rt_count_packed_##name \
}
        static const size_t routines[][2] = {
            SEARCH_ENTRIES(bool), SEARCH_ENTRIES(i8), SEARCH_ENTRIES(u8), SEARCH_ENTRIES(i16),
            SEARCH_ENTRIES(u16), SEARCH_ENTRIES(i32), SEARCH_ENTRIES(u32), SEARCH_ENTRIES(i64),
            SEARCH_ENTRIES(u64), SEARCH_ENTRIES(f32), SEARCH_ENTRIES(f64)
        };
#undef SEARCH_ENTRIES
        runtime_scalar_context(e, op, 0, packed_search_needle(op));
        Storage source = e->function->storage[searched];
        if (source.fixed_array || source.list_home || source.slice_home) packed_span(e, searched);
        else {
            unsigned base = displacement(e, searched);
            frame_access(e, 0x8b, SI, base);
            frame_access(e, 0x8b, DX, base + 16);
        }
        invoke_helper(e, op, routines[item - BOOL][op->op == COUNT]);
        if (op->op == FIND) {
            Label *found = allocate(sizeof(Label));
            encode(e, 0x48, 0x85, 0xc0);
            branch(e, 0x89, found);
            signal_failure(e, op, R_ABSENT);
            mark(e, found);
        } else if (op->op == COMPARE) {
            encode(e, 0x48, 0x85, 0xc0);
            encode(e, 0x0f, op->imm >> 16 ? 0x98 : 0x99, 0xc0, 0x0f, 0xb6, 0xc0);
        }
        store_scalar(e, op->dst, AX);
        return;
    }
    bool native_reduction = op->op == REDUCE && !op->b && !op->c &&
                            (instruction_type(op->imm) & LIST) &&
                            (integer(element(instruction_type(op->imm))) || floating(element(instruction_type(op->imm))));
    if (op->op == REDUCE && (native_reduction || e->function->storage[op->a].list_home ||
                            e->function->storage[op->a].slice_home || e->function->storage[op->a].fixed_array)) {
        unsigned reduction = (unsigned)(op->imm >> 8) & 255;
        if ((reduction != SUM && reduction != MINIMUM && reduction != MAXIMUM) || op->b || op->c)
            fatal("invalid packed list reduction");
        Type item = element(instruction_type(op->imm));
        if (reduction == SUM && !(op->imm >> 16) && inline_fixed_sum(e, op, item)) return;
        runtime_context(e, op);
        Storage source = e->function->storage[op->a];
        if (source.list_home || source.slice_home || source.fixed_array) packed_span(e, op->a);
        else {
            // Scalar language slices are contiguous. Legacy container
            // homes may still carry a descriptor, but the reduction ABI
            // accepts only its native data pointer and element count.
            unsigned base = displacement(e, op->a);
            frame_access(e, 0x8b, SI, base);
            frame_access(e, 0x8b, DX, base + 16);
        }
        if (op->imm >> 16) {
#define SPLIT_ENTRY(name) {rt_split4_##name, rt_split_##name}
            static const size_t split[][2] = {
                [I8] = SPLIT_ENTRY(i8), [U8] = SPLIT_ENTRY(u8),
                [I16] = SPLIT_ENTRY(i16), [U16] = SPLIT_ENTRY(u16),
                [I32] = SPLIT_ENTRY(i32), [U32] = SPLIT_ENTRY(u32),
                [I64] = SPLIT_ENTRY(i64), [U64] = SPLIT_ENTRY(u64),
                [WRAP | I8] = SPLIT_ENTRY(wrap8), [WRAP | U8] = SPLIT_ENTRY(wrap8),
                [WRAP | I16] = SPLIT_ENTRY(wrap16), [WRAP | U16] = SPLIT_ENTRY(wrap16),
                [WRAP | I32] = SPLIT_ENTRY(wrap32), [WRAP | U32] = SPLIT_ENTRY(wrap32),
                [WRAP | I64] = SPLIT_ENTRY(wrap64), [WRAP | U64] = SPLIT_ENTRY(wrap64),
                [F32] = SPLIT_ENTRY(f32), [F64] = SPLIT_ENTRY(f64)
            };
#undef SPLIT_ENTRY
            Type index = unqualified(item);
            if (index >= sizeof(split) / sizeof(*split) || !split[index][0]) fatal("invalid split type");
            if (op->reasons) location(e, op->token);
            load_constant(e, CX, (unsigned)op->imm);
            invoke_helper(e, op, split[index][(op->imm >> 16) != 4]);
            if (op->reasons) {
                encode(e, 0x85, 0xd2);
                branch(e, 0x85, op->target);
            }
        } else if (reduction != SUM) {
#define EXTREME_ENTRIES(name) rt_extreme_packed_##name
            static const size_t extremes[] = {
                EXTREME_ENTRIES(i8), EXTREME_ENTRIES(u8), EXTREME_ENTRIES(i16), EXTREME_ENTRIES(u16),
                EXTREME_ENTRIES(i32), EXTREME_ENTRIES(u32), EXTREME_ENTRIES(i64), EXTREME_ENTRIES(u64),
                EXTREME_ENTRIES(f32), EXTREME_ENTRIES(f64)
            };
#undef EXTREME_ENTRIES
            Type lane = unqualified(item) & ~WRAP;
            if (lane < I8 || lane > F64) fatal("non-numeric packed extrema");
            if (op->reasons) location(e, op->token);
            load_constant(e, CX, reduction == MAXIMUM);
            invoke_helper(e, op, extremes[lane - I8]);
            if (op->reasons) {
                encode(e, 0x85, 0xd2);
                branch(e, 0x85, op->target);
            }
        } else if (item & WRAP) {
            static const size_t wide[] = {rt_wrap_packed8, rt_wrap_packed16, rt_wrap_packed32, rt_wrap_packed64};
            static const size_t small[] = {rt_narrow_packed8, rt_narrow_packed16, rt_narrow_packed32, rt_narrow_packed64};
            unsigned lane = ((unqualified(item) & ~WRAP) - I8) / 2;
            if (lane >= 4) fatal("invalid packed wrapping reduction");
            load_constant(e, CX, (unsigned)op->imm);
            invoke_helper(e, op, narrow_helper(e, op) ? small[lane] : wide[lane]);
        } else {
            static const size_t sums[] = {
                rt_sum_packed_i8, rt_sum_packed_u8, rt_sum_packed_i16, rt_sum_packed_u16,
                rt_sum_packed_i32, rt_sum_packed_u32, rt_sum_packed_i64, rt_sum_packed_u64,
                rt_sum_packed_f32, rt_sum_packed_f64
            };
            if (!integer(item) && !floating(item)) fatal("invalid packed sum");
            if (op->reasons) location(e, op->token);
            invoke_helper(e, op, sums[unqualified(item) - I8]);
            if (op->reasons) {
                encode(e, 0x85, 0xd2);
                branch(e, 0x85, op->target);
            }
        }
        store_scalar(e, op->dst, AX);
        return;
    }
    if (op->op == VIEW && e->function->storage[op->dst].text_home == TEXT_HOME_SLICE)
        unsupported(op->token, "string view without a statically proven owner lifetime");
    if (op->op == VIEW && e->function->storage[op->dst].text_home == TEXT_HOME_SPAN) {
        Storage source = e->function->storage[op->a];
        if (source.text_home == TEXT_HOME_VALUE || source.text_home == TEXT_HOME_SLICE || e->coverage)
            fatal("invalid borrowed text subview");
        if ((op->imm & (OMIT_START | OMIT_END)) == (OMIT_START | OMIT_END)) {
            unsigned dst = displacement(e, op->dst);
            text_span_words(e, op->a, AX, DX);
            frame_access(e, 0x89, AX, dst);
            frame_access(e, 0x89, DX, dst + 8);
            return;
        }
        unsigned reserve = op->scratch ? 0 : 16;
        if (reserve > e->function->call_stack_bytes || e->temporary_stack) fatal("invalid borrowed text slice bounds");
        adjust_frame(e, reserve, true);
        e->temporary_stack = reserve;
        if (reserve)
            for (int j = 0; j < 2; ++j) {
                load_scalar(e, AX, op->b + j);
                encode(e, 0x48, 0x89);
                address_bytes(e, SP, AX, (unsigned)j * 8);
            }
        else {
            unsigned first = displacement(e, op->b);
            if (displacement(e, op->b + 1) != first + 8)
                fatal("noncontiguous borrowed text bounds");
        }
        location(e, op->token);
        runtime_context(e, op);
        address(e, SI, op->dst);
        text_span_words(e, op->a, DX, CX);
        if (reserve) encode(e, 0x49, 0x89, 0xe0);
        else address(e, 8, op->b);
        load_constant(e, 9, (unsigned)op->imm);
        invoke_helper(e, op, wide_string(instruction_type(op->imm)) ? rt_view_text_span16 : rt_view_text_span);
        adjust_frame(e, reserve, false);
        e->temporary_stack = 0;
        check(e, op->target);
        return;
    }
    if (inline_absolute_borrowed_slice(e->function, op)) {
        Storage destination = e->function->storage[op->dst];
        unsigned width = destination.slice_width, dst = displacement(e, op->dst);
        borrowed_span_words(e, op->a, width);
        if (op->imm & OMIT_START) {
            // A prefix never changes the data pointer.
            if (!(op->imm & OMIT_END)) {
                load_scalar(e, CX, op->b + 1);
                encode(e, 0x48, 0x39, 0xd1);
                encode(e, 0x48, 0x0f, 0x47, 0xca);
                move_scalar(e, DX, CX, false);
            }
            frame_access(e, 0x89, AX, dst);
            frame_access(e, 0x89, DX, dst + 8);
            if (destination.length_reg) move_scalar(e, destination.length_reg, DX, false);
            return;
        }
        if (op->imm & OMIT_END) {
            // The clamped start cannot exceed length. The suffix needs
            // just one subtraction; leave the pointer unchanged if empty.
            load_scalar(e, CX, op->b);
            encode(e, 0x48, 0x39, 0xd1);
            encode(e, 0x48, 0x0f, 0x47, 0xca);
            encode(e, 0x48, 0x29, 0xca);
            Label *empty = allocate(sizeof(Label));
            branch(e, 0x84, empty);
            encode(e, 0x48, 0x8d, 0x04, (__builtin_ctz(width) << 6) | 0x08);
            mark(e, empty);
            frame_access(e, 0x89, AX, dst);
            frame_access(e, 0x89, DX, dst + 8);
            if (destination.length_reg) move_scalar(e, destination.length_reg, DX, false);
            return;
        }
        // Preserve the original pointer for an empty window exactly
        // as the checked runtime helper does. AX/CX/DX are scratch.
        frame_access(e, 0x89, AX, dst);
        load_scalar(e, CX, op->b);
        encode(e, 0x48, 0x39, 0xd1);       // cmp rcx, rdx
        encode(e, 0x48, 0x0f, 0x47, 0xca); // cmova rcx, rdx
        load_scalar(e, AX, op->b + 1);
        encode(e, 0x48, 0x39, 0xd0);       // cmp rax, rdx
        encode(e, 0x48, 0x0f, 0x47, 0xc2); // cmova rax, rdx
        encode(e, 0x48, 0x29, 0xc8); // sub rax, rcx
        Label *empty = allocate(sizeof(Label)), *done = allocate(sizeof(Label));
        branch(e, 0x86, empty); // result is zero when end <= first
        frame_access(e, 0x8b, DX, dst);
        encode(e, 0x48, 0x8d, 0x14, (__builtin_ctz(width) << 6) | 0x0a);
        frame_access(e, 0x89, DX, dst);
        branch(e, 0, done);
        mark(e, empty);
        load_constant(e, AX, 0);
        mark(e, done);
        frame_access(e, 0x89, AX, dst + 8);
        if (destination.length_reg) move_scalar(e, destination.length_reg, AX, false);
        return;
    }
    if (op->op == VIEW && op->slice_plan) {
        Storage destination = e->function->storage[op->dst];
        if ((e->coverage && !op->native_outcome_list_owner) || (op->slice_plan == SLICE_BORROW ? !destination.borrowed_list :
            !destination.list_home || !destination.unique_owner))
            fatal("static scalar snapshot escaped its native layout");
        unsigned width = element_bytes(element(instruction_type(op->imm)));
        if (op->slice_plan == SLICE_BORROW &&
            (op->imm & (OMIT_START | OMIT_END)) == (OMIT_START | OMIT_END)) {
            unsigned dst = displacement(e, op->dst);
            borrowed_span_words(e, op->a, width);
            frame_access(e, 0x89, AX, dst);
            frame_access(e, 0x89, DX, dst + 8);
            if (destination.length_reg) move_scalar(e, destination.length_reg, DX, false);
            return;
        }
        unsigned reserve = op->scratch ? 0 : 16;
        if (reserve > e->function->call_stack_bytes || e->temporary_stack) fatal("invalid local scalar snapshot bounds");
        adjust_frame(e, reserve, true);
        e->temporary_stack = reserve;
        if (reserve)
            for (int j = 0; j < 2; ++j) {
                load_scalar(e, AX, op->b + j);
                encode(e, 0x48, 0x89);
                address_bytes(e, SP, AX, (unsigned)j * 8);
            }
        else if (displacement(e, op->b + 1) != displacement(e, op->b) + 8)
            fatal("noncontiguous local scalar snapshot bounds");
        location(e, op->token);
        runtime_context(e, op);
        address(e, SI, op->dst);
        if (op->native_owner_move) {
            Storage source=e->function->storage[op->a];
            if (op->slice_plan!=SLICE_COPY || !source.unique_owner || !source.list_home ||
                source.borrowed_list || source.slice_home) fatal("invalid native range owner transfer");
            address(e,DX,op->a);
            if (reserve) encode(e,0x48,0x89,0xe1);
            else address(e,CX,op->b);
            load_constant(e,8,(unsigned)op->imm);
            invoke_helper(e,op,rt_take_unique_range);
        } else {
            borrowed_span_words(e, op->a, width);
            move_scalar(e, CX, DX, false);
            move_scalar(e, DX, AX, false);
            if (reserve) encode(e, 0x49, 0x89, 0xe0);
            else address(e, 8, op->b);
            load_constant(e, 9, (unsigned)op->imm);
            invoke_helper(e, op, op->slice_plan == SLICE_COPY ? rt_snapshot_unique_span : rt_view_borrowed_words);
        }
        adjust_frame(e, reserve, false);
        e->temporary_stack = 0;
        check(e, op->target);
        if (destination.length_reg)
            frame_access(e, 0x8b, destination.length_reg, displacement(e, op->dst) + 8);
        return;
    }
    if (op->op == VIEW && e->function->storage[op->dst].borrowed_list) {
        Storage source = e->function->storage[op->a], destination = e->function->storage[op->dst];
        if (!source.borrowed_list || borrowed_fixed_count(source) || e->coverage) fatal("invalid borrowed scalar subview");
        if (!source.packed || !destination.packed)
            fatal("noncontiguous borrowed list layout");
        if ((op->imm & (OMIT_START | OMIT_END)) == (OMIT_START | OMIT_END)) {
            unsigned dst = displacement(e, op->dst);
            borrowed_span_words(e, op->a, element_bytes(element(instruction_type(op->imm))));
            frame_access(e, 0x89, AX, dst);
            frame_access(e, 0x89, DX, dst + 8);
            if (destination.length_reg) move_scalar(e, destination.length_reg, DX, false);
            return;
        }
        unsigned reserve = op->scratch ? 0 : 16;
        if (reserve > e->function->call_stack_bytes || e->temporary_stack) fatal("invalid borrowed slice bounds");
        adjust_frame(e, reserve, true);
        e->temporary_stack = reserve;
        if (reserve)
            for (int j = 0; j < 2; ++j) {
                load_scalar(e, AX, op->b + j);
                encode(e, 0x48, 0x89);
                address_bytes(e, SP, AX, (unsigned)j * 8);
            }
        else {
            unsigned first = displacement(e, op->b);
            if (displacement(e, op->b + 1) != first + 8)
                fatal("noncontiguous borrowed slice bounds");
        }
        location(e, op->token);
        runtime_context(e, op);
        address(e, SI, op->dst);
        address(e, DX, op->a);
        if (reserve) encode(e, 0x48, 0x89, 0xe1);
        else address(e, CX, op->b);
        load_constant(e, 8, (unsigned)op->imm);
        unsigned width = source.slice_width;
        size_t routine = width == 1 ? rt_view_borrowed_contiguous8 :
                         width == 2 ? rt_view_borrowed_contiguous16 :
                         width == 4 ? rt_view_borrowed_contiguous32 :
                         width == 8 ? rt_view_borrowed_contiguous64 : 0;
        if (!routine) fatal("invalid static borrowed element width");
        invoke_helper(e, op, routine);
        adjust_frame(e, reserve, false);
        e->temporary_stack = 0;
        check(e, op->target);
        if (destination.length_reg) frame_access(e, 0x8b, destination.length_reg, displacement(e, op->dst) + 8);
        return;
    }
    if (op->op == VIEW && !e->coverage && op->scratch) {
        unsigned first = displacement(e, op->b);
        if (displacement(e, op->b + 1) != first + 8)
            fatal("noncontiguous packed slice bounds");
        location(e, op->token);
        runtime_context(e, op);
        address(e, SI, op->dst);
        address(e, DX, op->a);
        address(e, CX, op->b);
        load_constant(e, 8, (unsigned)op->imm);
        size_t routine = rt_view_words;
        if (e->function->storage[op->dst].slice_home) {
            Storage source = e->function->storage[op->a];
            if (!source.list_home && !source.slice_home) fatal("invalid compact slice source");
            Storage destination = e->function->storage[op->dst];
            if (!source.packed || !destination.packed)
                fatal("noncontiguous scalar slice layout");
            routine = source.slice_home ? (transfer ? rt_move_view_slice : rt_view_slice) :
                                          (transfer ? rt_move_view_packed : rt_view_packed);
        }
        invoke_helper(e, op, routine);
        check(e, op->target);
        unsigned length = e->function->storage[op->dst].length_reg;
        if (length) frame_access(e, 0x8b, length, displacement(e, op->dst) + 16);
        return;
    }
    if (typed_runtime_scalar(op)) {
        if (op->op == TIME_SLOT) {
            if (op->a) load_scalar(e, SI, op->a);
            else load_constant(e, SI, 0);
        }
        runtime_context(e, op);
        size_t routine;
        switch (op->op) {
        case CPU_HERE:
            load_constant(e, SI, (unsigned)op->imm);
            routine = rt_cpu_here_native;
            break;
        case THREAD_AVAILABLE: routine = rt_available_native; break;
        case RANDOM_VALUE:
            location(e, op->token);
            routine = rt_random_native;
            break;
        case TIME_SLOT:
            location(e, op->token);
            load_constant(e, DX, (unsigned)op->imm);
            routine = rt_time_native;
            break;
        default: fatal("invalid native runtime scalar");
        }
        invoke_helper(e, op, routine);
        if (op->op == RANDOM_VALUE || op->op == TIME_SLOT) {
            encode(e, 0x85, 0xd2);
            branch(e, 0x85, op->target);
        }
        if (op->dst) store_scalar(e, op->dst, AX);
        return;
    }
    if (typed_scalar_kernel(op)) {
        load_scalar(e, SI, op->a);
        runtime_scalar_context(e, op, op->b, op->c);
        if (op->op == POWER_MOD) location(e, op->token);
        load_constant(e, 8, (unsigned)op->imm);
        invoke_helper(e, op, op->op == POWER_MOD ? rt_pow_mod_native : rt_fma_native);
        if (op->op == POWER_MOD) {
            encode(e, 0x85, 0xd2);
            branch(e, 0x85, op->target);
        }
        store_scalar(e, op->dst, AX);
        return;
    }
    if (typed_unit_scale(op)) {
        bool real = floating(op->imm & 255);
        load_scalar(e, SI, op->a);
        runtime_scalar_context(e, op, op->b, op->c);
        if (!real) location(e, op->token);
        load_constant(e, 8, (unsigned)op->imm);
        invoke_helper(e, op, real ? rt_unit_scale_real : rt_unit_scale_integer);
        if (!real) {
            encode(e, 0x85, 0xd2);
            branch(e, 0x85, op->target);
        }
        store_scalar(e, op->dst, AX);
        return;
    }
    if (typed_integer_input(op)) {
        location(e, op->token);
        runtime_context(e, op);
        size_t routine = rt_input_int;
        if (op->op == INPUT_INT) load_constant(e, SI, (unsigned)op->imm);
        else if (op->b) {
            Storage source = e->function->storage[op->a], suffix = e->function->storage[op->b];
            bool whole_suffix = suffix.text_home && !text_range_home(suffix) && !suffix.text_wide;
            if (whole_suffix && source.text_home && !text_range_home(source) && !source.text_wide) {
                routine = rt_unit_parse_whole;
                whole_text_pointer(e, SI, op->a);
                whole_text_pointer(e, DX, op->b);
                load_constant(e, CX, (unsigned)op->imm);
            } else {
                // Even legacy byte-string storage enters the parser as
                // a typed pointer and count, never a universal slot.
                if (source.text_wide || suffix.text_wide)
                    fatal("unit parser requires a byte string");
                if (source.text_home) text_span_words(e, op->a, SI, DX);
                else {
                    unsigned base = displacement(e, op->a);
                    frame_access(e, 0x8b, SI, base);
                    frame_access(e, 0x8b, DX, base + 16);
                }
                if (whole_suffix) {
                    whole_text_pointer(e, CX, op->b);
                    routine = rt_unit_parse_native;
                    load_constant(e, 8, (unsigned)op->imm);
                } else {
                    if (suffix.text_home) text_span_words(e, op->b, CX, 8);
                    else {
                        unsigned base = displacement(e, op->b);
                        frame_access(e, 0x8b, CX, base);
                        frame_access(e, 0x8b, 8, base + 16);
                    }
                    routine = rt_unit_parse_spans;
                    load_constant(e, 9, (unsigned)op->imm);
                }
            }
        } else if (text_range_home(e->function->storage[op->a]) ||
                   (e->function->storage[op->a].text_home && e->function->storage[op->a].text_wide)) {
            routine = rt_parse_int;
            text_span_words(e, op->a, SI, DX);
            if (e->function->storage[op->a].text_wide) fatal("integer parser requires a byte string");
            load_constant(e, CX, (unsigned)op->imm);
        } else if (e->function->storage[op->a].text_home) {
            routine = rt_parse_whole_int;
            whole_text_pointer(e, SI, op->a);
            load_constant(e, DX, (unsigned)op->imm);
        } else {
            routine = rt_parse_int;
            unsigned src = displacement(e, op->a);
            frame_access(e, 0x8b, SI, src);
            frame_access(e, 0x8b, DX, src + 16);
            load_constant(e, CX, (unsigned)op->imm);
        }
        invoke_helper(e, op, routine);
        encode(e, 0x85, 0xd2);
        branch(e, 0x85, op->target);
        store_scalar(e, op->dst, AX);
        return;
    }
    if (op->op == PRINT && e->function->storage[op->a].text_home && wide_string((Type)op->imm)) {
        location(e, op->token);
        runtime_context(e, op);
        text_span_words(e, op->a, SI, DX);
        invoke_helper(e, op, rt_print_native16);
        check(e, op->target);
        return;
    }
    if (op->op == PRINT && text_range_home(e->function->storage[op->a])) {
        location(e, op->token);
        runtime_context(e, op);
        text_span_words(e, op->a, SI, DX);
        invoke_helper(e, op, e->threaded && (op->imm & END_PRINT) ? rt_thread_print_span_end : rt_print_text_span);
        check(e, op->target);
        return;
    }
    if (op->op == PRINT && (e->function->storage[op->a].text_home)) {
        location(e, op->token);
        runtime_context(e, op);
        whole_text_pointer(e, SI, op->a);
        invoke_helper(e, op, e->threaded && (op->imm & END_PRINT) ? rt_thread_print_whole_end : rt_print_whole);
        check(e, op->target);
        return;
    }
    if (op->op == PRINT && e->function->storage[op->a].header_list_home) {
        location(e, op->token);
        runtime_context(e, op);
        address(e, SI, op->a);
        invoke_helper(e, op, wide_string(element(instruction_type(op->imm))) ? rt_print_header_list16 : rt_print_header_list);
        check(e, op->target);
        return;
    }
    if (op->op==PRINT && native_nested_header_home(e->function->storage[op->a])) {
        location(e,op->token);
        runtime_context(e,op);
        address(e,SI,op->a);
        invoke_helper(e,op,wide_string(list_leaf(instruction_type(op->imm))) ?
                      rt_print_nested_header_list16 : rt_print_nested_header_list);
        check(e,op->target);
        return;
    }
    if (op->op == PRINT && native_nested_list_home(e->function->storage[op->a])) {
        if (op->imm & END_PRINT) fatal("invalid native nested print");
        location(e, op->token);
        runtime_context(e, op);
        bool borrowed = e->function->storage[op->a].borrowed_list;
        if (borrowed) packed_span(e, op->a);
        else address(e, SI, op->a);
        static const size_t printers[] = {
            rt_print_nested_bool, rt_print_nested_i8, rt_print_nested_u8, rt_print_nested_i16,
            rt_print_nested_u16, rt_print_nested_i32, rt_print_nested_u32, rt_print_nested_i64,
            rt_print_nested_u64, rt_print_nested_f32, rt_print_nested_f64
        };
        static const size_t span_printers[] = {
            rt_print_nested_span_bool, rt_print_nested_span_i8, rt_print_nested_span_u8,
            rt_print_nested_span_i16, rt_print_nested_span_u16, rt_print_nested_span_i32,
            rt_print_nested_span_u32, rt_print_nested_span_i64, rt_print_nested_span_u64,
            rt_print_nested_span_f32, rt_print_nested_span_f64
        };
        Type item = unqualified(element(element(instruction_type(op->imm)))) & ~WRAP;
        if (item < BOOL || item > F64) fatal("invalid native nested print type");
        invoke_helper(e, op, (borrowed ? span_printers : printers)[item - BOOL]);
        check(e, op->target);
        return;
    }
    if (op->op == PRINT && (e->function->storage[op->a].list_home || e->function->storage[op->a].slice_home ||
                            e->function->storage[op->a].fixed_array)) {
        if (op->imm & END_PRINT) fatal("invalid packed print");
        location(e, op->token);
        runtime_context(e, op);
        packed_span(e, op->a);
        static const size_t printers[] = {
            rt_print_packed_bool, rt_print_packed_i8, rt_print_packed_u8, rt_print_packed_i16,
            rt_print_packed_u16, rt_print_packed_i32, rt_print_packed_u32, rt_print_packed_i64,
            rt_print_packed_u64, rt_print_packed_f32, rt_print_packed_f64
        };
        Type item = unqualified(element(instruction_type(op->imm))) & ~WRAP;
        if (item < BOOL || item > F64) fatal("invalid packed print type");
        invoke_helper(e, op, printers[item - BOOL]);
        check(e, op->target);
        return;
    }
    if (typed_scalar_print(op)) {
        if (op->pins) preserve_pins(e, op->pins, false);
        load_scalar(e, SI, op->a);
        location(e, op->token);
        context(e);
        Type type = unqualified((Type)op->imm);
        size_t routine = rt_print_flag;
        if (integer(type) || floating(type)) {
            routine = floating(type) ? rt_print_float : rt_print_word;
            load_constant(e, DX, floating(type) ? type == F32 : !unsigned_type(type));
        }
        invoke_helper(e, op, routine);
        check(e, op->target);
        return;
    }
    static const size_t helpers[] = {
        [TEXT] = rt_text, [CONVERT] = rt_convert,
        [MATH] = rt_math, [CONCAT] = rt_concat,
        [TEXT_EXTEND] = rt_text_extend, [TEXT_REPEAT] = rt_text_repeat,
        [TEXT_JOIN] = rt_text_join,
        [TEXT16] = rt_text16, [TRANSCODE] = rt_transcode,
        [DISPLAY] = rt_display, [NEW_LIST] = rt_list, [APPEND] = rt_append, [GET] = rt_get,
        [SET] = rt_set, [VIEW] = rt_view, [LENGTH] = rt_length, [REVERSE] = rt_reverse,
        [POP] = rt_pop, [CLONE] = rt_clone, [STACK_ARGS] = rt_stack_args,
        [ARRAY_STORAGE] = rt_array,
        [POINTER_VIEW] = rt_project_address, [POINTER_EQUAL] = rt_project_equal,
        [POINTER_GET] = rt_project_get, [POINTER_SET] = rt_project_set,
        [FAIL] = rt_fail, [CATCH] = rt_catch,
        [EXTEND] = rt_extend, [INSERT] = rt_insert, [REMOVE] = rt_remove,
        [INPUT] = rt_input, [OPEN_VIEW] = rt_open_view,
        [VIEW_LIST] = rt_view_list, [VIEW_AT] = rt_view_at,
        [ROW_NEW] = rt_rows_new, [ROW_CLEAR] = rt_rows_clear, [ROW_CLONE] = rt_rows_clone,
        [ROW_GET] = rt_rows_get, [ROW_SET] = rt_rows_set, [ROW_APPEND] = rt_rows_append,
        [ROW_EXTEND] = rt_rows_extend, [ROW_INSERT] = rt_rows_insert, [ROW_REMOVE] = rt_rows_remove,
        [ROW_REVERSE] = rt_rows_reverse, [ROW_ORDER] = rt_rows_order, [ROW_SORT] = rt_rows_sort,
        [TASK_AWAIT] = rt_task_await_managed_raw,
        [PAR_UNIQUE] = rt_parallel_unique,
        [CHARGE_WORK] = rt_charge_work,
        [TAIL_DEPTH] = rt_tail_depth,
        [DB_NEW] = rt_db_new, [DB_BEGIN] = rt_db_begin, [DB_COMMIT] = rt_db_commit,
        [DB_READ] = rt_db_read, [DB_WRITE] = rt_db_write, [DB_ONLY] = rt_db_only,
        [DB_CAP] = rt_db_cap, [DB_OPEN] = rt_db_open,
        [TABLE_NEW] = rt_table_first, [TABLE_PUT] = rt_table_put, [TABLE_GET] = rt_table_get,
        [TABLE_REMOVE] = rt_table_remove, [TABLE_CLEAR] = rt_table_clear, [TABLE_STEP] = rt_table_step,
        [TABLE_READ] = rt_table_read, [TABLE_REPLACE] = rt_table_replace, [TABLE_COLLECT] = rt_table_collect,
        [TABLE_EQUAL] = rt_table_equal, [TABLE_UPDATE] = rt_table_update, [TABLE_COMBINE] = rt_table_combine
    };
    bool status = true;
    switch (op->op) {
    case COV_MATCH:
        return;
    case TRIAL: {
        TrialSite *site = op->trial;
        if (site->action == TRIAL_PIN) return;
        unsigned alternatives = site->action == TRIAL_EVENT ? site->event : site->alternatives;
        uint64_t schema = op->imm | (uint64_t)site->action << 8 | (uint64_t)site->flags << 16 |
                          (uint64_t)alternatives << 24 | (uint64_t)site->ordinal << 40;
        if ((site->action == TRIAL_NOTE || site->action == SIM_OUTPUT) && e->function->storage[op->a].text_home) {
            runtime_context(e, op);
            text_span_words(e, op->a, SI, DX);
            load_constant(e, CX, site->action == TRIAL_NOTE ? site->ordinal : schema);
            load_constant(e, 8, site->slot);
            invoke_helper(e, op, site->action == TRIAL_NOTE ? rt_trial_note_span : rt_trial_sim_output_span);
            return;
        }
        runtime_context(e, op);
        if (op->dst) address(e, 6, op->dst);
        if (site->action == DRAW_PATTERN) {
            load_constant(e, DX, site->ordinal);
            load_constant(e, CX, site->slot);
            literal_address(e, 8, (const char *)site->pattern, trial_pattern_bytes(*site->pattern));
            invoke_helper(e, op, rt_trial_pattern);
            return;
        }
        if (op->a) address(e, DX, op->a);
        if (op->b) address(e, CX, op->b);
        if (site->action == DRAW_SEQUENCE) {
            TrialSequence layout = *site->sequence;
            layout.site = site->ordinal;
            if (site->parent) layout.parent = site->parent->ordinal + 1;
            literal_address(e, 8, (const char *)&layout, sizeof(layout));
        } else load_constant(e, 8, schema);
        load_constant(e, 9, site->slot);
        if (site->action >= DRAW_RANDOM) {
            invoke_helper(e, op, rt_trial_sim);
            if (op->reasons) check(e, op->target);
        } else invoke_helper(e, op, site->action == DRAW_SEQUENCE ? rt_trial_sequence : rt_trial_operation);
        return;
    }
    case COV_SAMPLE: {
        unsigned count = (unsigned)op->imm;
        unsigned reserve = (unsigned)typed_argument_bytes(count);
        if (!count || count > SAMPLE_FIELDS || reserve > e->function->call_stack_bytes || e->temporary_stack)
            fatal("invalid native sample packet: count=%u reserve=%u available=%u temporary=%u", count, reserve, e->function->call_stack_bytes, e->temporary_stack);
        // All sample components have already been projected to numeric
        // scalars, lengths or union tag words. Pass only those words.
        adjust_frame(e, reserve, true);
        e->temporary_stack = reserve;
        for (unsigned j = 0; j < count; ++j) {
            load_scalar(e, AX, op->a + (int)j);
            encode(e, 0x48, 0x89);
            address_bytes(e, SP, AX, j * 8);
        }
        runtime_context(e, op);
        encode(e, 0x48, 0x89, 0xe6); // RSI = scalar packet
        cover_sample(e, op);
        invoke_helper(e, op, rt_cover_sample);
        adjust_frame(e, reserve, false);
        e->temporary_stack = 0;
        return;
    }
    case LABEL: {
        unsigned alignment = e->frame_mode == FULL_FRAME && !e->function->function->optimize_size ?
                             native_loop_alignment(op) : 0;
        if (alignment) align_loop(e, alignment);
        mark(e, op->target);
        return;
    }
    case JUMP: case PROPAGATE:
        branch(e, 0, op->target);
        return;
    case FAIL:
        if (typed_outcome_payload(op)) {
            Type payload = typed_outcome_payload(op);
            if (e->function->outcome_leaf) {
                uint16_t tag;
                if (!outcome_row_tag(native_outcome_result(e->function),
                    (OutcomeAlternative){.payload = payload, .family = typed_outcome_family(op)}, &tag))
                    fatal("leaf typed outcome absent from return row");
                location(e, op->token); // Diagnostic source, only on the failing edge.
                leaf_outcome_return(e, tag, payload, op->a);
                return;
            }
            move_outcome_fields_mask(e, payload, op->a, 0, PAYLOAD_FROM_SLOTS, op->outcome_local_loans);
            store_outcome_tag(e, active_outcome_tag(e, typed_outcome_family(op), payload));
            if (e->function->diagnostic_stride) {
                location(e, op->token);
                publish_active_outcome(e, op);
                branch(e, 0, op->target);
            } else signal_failure(e, op, (Reason)(uint32_t)op->imm);
            return;
        }
        if (op->a && (op->imm == P_CUSTOM || op->imm == E_CUSTOM)) {
            unsigned home = e->function->storage[op->a].text_home;
            if (home == TEXT_HOME_LITERAL || home == TEXT_HOME_STATIC || home == TEXT_HOME_OWNED) {
                location(e, op->token);
                runtime_context(e, op);
                bool move = home == TEXT_HOME_OWNED && op->a > e->function->arguments && !op->target &&
                            !op->pins && !e->function->resources && !e->function->pointers &&
                            !e->function->needs_cleanup;
                if (move) address(e, SI, op->a);
                else whole_text_pointer(e, SI, op->a);
                load_constant(e, DX, op->imm);
                if (move) invoke_helper(e, op, rt_fail_move_header);
                else if (home == TEXT_HOME_OWNED) invoke_helper(e, op, rt_fail_owned_header);
                else invoke_helper(e, op, rt_fail_static_header);
                branch(e, 0, op->target);
                return;
            }
        }
        if (op->a || op->imm == P_CUSTOM || op->imm == E_CUSTOM) break;
        signal_failure(e, op, (Reason)op->imm);
        return;
    case CATCH:
        if (typed_outcome_payload(op)) {
            bool managed = managed_outcome_payload(typed_outcome_payload(op));
            unsigned pins = managed || !e->plain_typed_catches ? op->pins : 0;
            if (pins) preserve_pins(e, pins, false);
            store_outcome_tag(e, 0);
            if (op->dst && managed)
                move_outcome_fields(e, typed_outcome_payload(op), op->dst, 0, PAYLOAD_TAKE_OWNERS);
            if (e->plain_typed_catches) {
                // Closed, non-cleanup program: the dynamic diagnostic
                // payload and secondary diagnostic have never been written.
                // Only the ordinary legacy status bridge needs resetting.
                state_operand(e, 0xc7, 0, 0);
                word(e, OK);
                state_operand(e, 0xc7, 0, 8);
                word(e, R_OK);
            } else {
                context(e);
                helper(e, rt_catch_discard);
            }
            if (pins) preserve_pins(e, pins, true);
            // Publish scalar register homes after any helper's clobbers.
            if (op->dst) move_outcome_fields(e, typed_outcome_payload(op), op->dst, 0, PAYLOAD_TO_SLOTS);
            return;
        }
        if (typed_outcome_frame(e->function)) store_outcome_tag(e, 0);
        if (!op->dst) {
            runtime_context(e, op);
            invoke_helper(e, op, rt_catch_discard);
            return;
        }
        if (op->native_static_reason) {
            if (e->reason_span_mode != REASON_SPANS_NATIVE_HEADERS ||
                e->function->storage[op->dst].text_home != TEXT_HOME_STATIC)
                fatal("unproven native static reason header");
            runtime_context(e,op);
            address(e,SI,op->dst);
            invoke_helper(e,op,rt_catch_native_static_header);
            return;
        }
        if (e->function->storage[op->dst].text_home == TEXT_HOME_SPAN) {
            runtime_context(e,op);
            address(e,SI,op->dst);
            invoke_helper(e,op,e->reason_span_mode == REASON_SPANS_NATIVE_HEADERS ? rt_catch_native_header_span :
                              e->reason_span_mode == REASON_SPANS_HEADERS ? rt_catch_static_header_span : rt_catch_code_span);
            return;
        }
        status = false;
        break;
    case IF_CPU:
        state_operand(e, op->imm < 256 ? 0xf6 : 0xf7, 0, FACILITIES_OFFSET);
        if (op->imm < 256) byte(e, (unsigned char)op->imm);
        else word(e, (uint32_t)op->imm);
        branch(e, 0x84, op->target);
        return;
    case IF_TAG:
        state_operand(e, 0x83, 7, 0);
        byte(e, (unsigned char)op->a);
        branch(e, 0x84, op->target);
        return;
    case IF_REASON:
        if (typed_outcome_payload(op)) {
            load_outcome_tag(e, AX);
            encode(e, 0x3d);
            word(e, active_outcome_tag(e, typed_outcome_family(op), typed_outcome_payload(op)));
            if (op->outcome_variant) {
                Label *different = allocate(sizeof(Label));
                branch(e, 0x85, different);
                runtime_context(e, op);
                invoke_helper(e, op, rt_native_outcome_variant);
                encode(e, 0x3d);
                word(e, op->outcome_variant);
                branch(e, 0x84, op->target);
                mark(e, different);
            } else branch(e, 0x84, op->target);
        } else {
            Label *skip = NULL;
            if (e->function->outcome_active.count && (op->a == E_CUSTOM || op->a == P_CUSTOM)) {
                skip = allocate(sizeof(Label));
                load_outcome_tag(e, AX);
                encode(e, 0x85, 0xc0);
                branch(e, 0x85, skip);
            }
            state_operand(e, 0x83, 7, 8);
            byte(e, (unsigned char)op->a);
            branch(e, 0x84, op->target);
            if (skip) mark(e, skip);
        }
        return;
    case FINISH:
        if (op->a && typed_result_packet(e->function)) {
            // The caller owns a flat payload of native words. An ignored
            // result has no storage and needs no destruction for static text.
            result_address(e);
            encode(e, 0x48, 0x85, 0xf6);
            Label *discard = allocate(sizeof(Label));
            branch(e, 0x84, discard);
            for (int j = 0; j < e->function->results; ++j) {
                int slot = op->a + j;
                uint64_t bit = UINT64_C(1) << j;
                unsigned offset = (unsigned)typed_argument_packet_offset(e->function->typed_product_lists, (size_t)j);
                if (e->function->typed_product_lists & bit) {
                    unsigned source = displacement(e, slot);
                    frame_access(e, 0x8b, AX, source);
                    encode(e, 0x48, 0x89);
                    address_bytes(e, SI, AX, offset);
                    frame_access(e, 0x8b, AX, source + sizeof(uint64_t));
                    encode(e, 0x48, 0x89);
                    address_bytes(e, SI, AX, offset + sizeof(uint64_t));
                    // Transfer both packed words, leaving the callee empty.
                    encode(e, 0x31, 0xc0);
                    frame_access(e, 0x89, AX, source);
                    frame_access(e, 0x89, AX, source + sizeof(uint64_t));
                    continue;
                }
                if (e->function->typed_product_text & bit) whole_text_pointer(e, AX, slot);
                else load_scalar(e, AX, slot);
                encode(e, 0x48, 0x89);
                address_bytes(e, SI, AX, offset);
                if (e->function->typed_product_owned & bit) {
                    // Ownership crosses the ABI exactly once. The frame's
                    // ordinary unique cleanup must not free that word.
                    encode(e, 0x31, 0xc0);
                    store_scalar(e, slot, AX);
                }
            }
            mark(e, discard);
        } else if (op->a && e->function->outcome_header_result) {
            Storage source=e->function->storage[op->a];
            unsigned mode=e->function->outcome_header_result;
            if (!source.header_list_home || source.header_list_alias ||
                (source.header_list_static!=(mode==OUTCOME_TEXT_STATIC)) ||
                source.header_literal!=(mode>=HEADER_PATTERN_BASE ? mode-HEADER_PATTERN_BASE+1 : 0))
                fatal("native header success escaped its static layout");
            result_address(e);
            encode(e,0x48,0x85,0xf6);
            Label *discard=allocate(sizeof(Label));
            branch(e,0x84,discard);
            encode(e,0x48,0x89,0xf7);
            address(e,SI,op->a);
            if (source.header_literal) {
                load_constant(e,DX,source.header_literal-1);
                helper(e,rt_move_header_list_except);
            } else helper(e,source.header_list_static ? rt_move_unique_packed : rt_move_header_list);
            mark(e,discard);
        } else if (op->a && (e->function->typed_list_result || e->function->typed_table_result || e->function->typed_piece_result)) {
            Storage source = e->function->storage[op->a];
            if (e->function->typed_piece_result) {
                if (!source.view_list_home || !source.view_list_borrowed_source ||
                    !source.view_list_unique || source.view_list_alias) fatal("invalid native piece result");
            } else if (!source.list_home || source.borrowed_list != e->function->typed_list_borrowed_result || source.slice_home)
                fatal("invalid packed collection result");
            if (e->function->typed_list_unique_result && !source.unique_owner)
                fatal("native scalar list result is not a unique owner");
            if (e->function->typed_table_result && !table_result_matches(e->function, source))
                fatal("native table result is not a unique owner");
            if (e->function->typed_register_span_result) {
                borrowed_span_words(e, op->a, source.slice_width);
                move_scalar(e, CX, DX, false);
                move_scalar(e, DX, AX, false);
                branch(e, 0, e->leave);
                return;
            }
            if (op->pins) preserve_pins(e, op->pins, false);
            result_address(e);
            encode(e, 0x48, 0x85, 0xf6);
            Label *discard = allocate(sizeof(Label));
            branch(e, 0x84, discard);
            if (e->function->typed_list_borrowed_result) {
                borrowed_span_words(e, op->a, source.slice_width);
                encode(e, 0x48, 0x89, 0x06);
                encode(e, 0x48, 0x89, 0x56, 0x08);
                mark(e, discard);
                if (op->pins) preserve_pins(e, op->pins, true);
                branch(e, 0, e->leave);
                return;
            }
            encode(e, 0x48, 0x89, 0xf7);
            address(e, SI, op->a);
            if (e->function->typed_table_result == TABLE_RESULT_OWNED_TEXT) {
                load_constant(e, DX, e->function->result);
                helper(e, native_table_owned_keys(source) ? rt_move_native_owned_text_table :
                                                          rt_move_native_owned_item_table);
            } else helper(e, (e->function->typed_table_result || e->function->typed_list_unique_result ||
                              e->function->typed_piece_result) ?
                              rt_move_unique_packed : rt_move_packed);
            mark(e, discard);
            if (op->pins) preserve_pins(e, op->pins, true);
        } else if (op->a && e->function->typed_text_result) {
            unsigned kind = e->function->typed_text_result, home = e->function->storage[op->a].text_home;
            bool header_span = kind == TEXT_HOME_SPAN && (home == TEXT_HOME_STATIC || home == TEXT_HOME_LITERAL);
            if (home != kind && !header_span && !(kind == TEXT_HOME_STATIC && home == TEXT_HOME_LITERAL)) fatal("invalid whole text result");
            if (op->pins) preserve_pins(e, op->pins, false);
            result_address(e);
            encode(e, 0x48, 0x85, 0xf6);
            Label *discard = allocate(sizeof(Label));
            branch(e, 0x84, discard);
            if (kind == TEXT_HOME_OWNED || kind == TEXT_HOME_SLICE) {
                encode(e, 0x48, 0x89, 0xf7);
                address(e, SI, op->a);
                if (e->function->typed_text_unique_result && !e->function->storage[op->a].unique_owner)
                    fatal("unique whole-text result escaped its owner layout");
                helper(e, kind == TEXT_HOME_SLICE ? rt_move_slice :
                          e->function->typed_text_unique_result ? rt_move_unique_whole_text : rt_move_whole_text);
            } else if (kind == TEXT_HOME_SPAN) {
                text_span_words(e, op->a, AX, DX);
                encode(e, 0x48, 0x89, 0x06);
                encode(e, 0x48, 0x89, 0x56, 0x08);
            } else {
                whole_text_pointer(e, AX, op->a);
                encode(e, 0x48, 0x89, 0x06);
            }
            mark(e, discard);
            if (op->pins) preserve_pins(e, op->pins, true);
        } else if (op->a) {
            runtime_context(e, op);
            result_address(e);
            address(e, 2, op->a);
            load_constant(e, CX, (unsigned)value_slots(op->imm));
            invoke_helper(e, op, rt_result);
        }
        branch(e, 0, e->leave);
        return;
    case BORROW_VIEW:
        address(e, AX, op->a);
        encode(e, 0x48, 0x8d, 0x0d);
        patch(e)->data = method_table(e, op);
        store_view(e, op->dst);
        return;
    case VIEW_AT:
        if (op->imm || op->reasons) break;
        load_scalar(e, AX, op->b);
        encode(e, 0x48, 0xc1, 0xe0, 4);
        frame_access(e, 0x03, AX, displacement(e, op->a));
        encode(e, 0x48, 0x8b, 0x48, 8, 0x48, 0x8b, 0x00);
        store_view(e, op->dst);
        return;
    case DB_RESTRICT: case DB_PROTECT:
        if (op->reasons) location(e, op->token);
        runtime_context(e, op);
        address(e, 6, op->dst);
        address(e, 2, op->a);
        encode(e, 0x48, 0x8d, 0x0d);
        patch(e)->instance = op->callee;
        encode(e, 0x41, 0xb8);
        if (op->op == DB_PROTECT) {
            word(e, (unsigned)op->imm);
            encode(e, 0x41, 0xb9);
        }
        word(e, frame_size(op->callee));
        invoke_helper(e, op, op->op == DB_PROTECT ? rt_db_protect : rt_db_restrict);
        if (op->reasons) check(e, op->target);
        return;
    case SAVE_DUTIES:
        frame_access(e, 0x8b, AX, e->function->frame_bytes + FRAME_DUTIES);
        store_scalar(e, op->dst, AX);
        return;
    case UNWIND_DUTIES:
        runtime_context(e, op);
        load_scalar(e, SI, op->dst);
        invoke_helper(e, op, rt_unwind);
        if (e->function->diagnostic_stride && e->function->outcome_active.count)
            remap_native_diagnostic(e, op);
        return;
    case ACQUIRE:
        if (op->resource->record->worker) {
            if (!e->function->reachable || op->inactive) return;
            if (!e->threaded) fatal("thread cleanup needs a thread-capable image");
        }
        runtime_context(e, op);
        address(e, 6, op->dst);
        address(e, 2, op->a);
        if (op->resource->record->worker && !op->resource->diagnostic_stride) {
            encode(e, 0x48, 0x8d, 0x0d);
            Patch *cleanup = patch(e);
            cleanup->helper = true;
            cleanup->data = rt_thread_cleanup;
        }
        else if (op->resource->diagnostic_stride) {
            encode(e, 0x48, 0x8d, 0x0d);
            Patch *reference = patch(e);
            reference->label = native_cleanup_thunk(e, op);
            reference->local_address = true;
        }
        else {
            encode(e, 0x48, 0x8d, 0x0d);
            patch(e)->instance = op->resource->cleanup;
        }
        invoke_helper(e, op, rt_track);
        return;
    case CONSUME:
        runtime_context(e, op);
        address(e, 6, op->dst);
        invoke_helper(e, op, rt_consume);
        return;
    case OPEN_NODES: case CLOSE_NODES:
        runtime_context(e, op);
        address(e, SI, op->dst);
        invoke_helper(e, op, op->op == OPEN_NODES ? (op->imm ? rt_nodes_open_owned : rt_nodes_open) : rt_nodes_close);
        return;
    case NODE_NEW: case POOL_NEW:
        if (op->pins) preserve_pins(e, op->pins, false);
        if (op->op == NODE_NEW) address(e, SI, op->a);
        else load_scalar(e, SI, op->a);
        location(e, op->token);
        context(e);
        if (op->node_layout) {
            literal_address(e, DX, (const char *)op->node_layout, node_layout_bytes(op->node_layout->count));
            load_constant(e, CX, op->imm);
            invoke_helper(e, op, rt_node_new_owned);
        } else {
            load_constant(e, DX, op->imm);
            invoke_helper(e, op, rt_node_new);
        }
        encode(e, 0x85, 0xd2);
        branch(e, 0x85, op->target);
        store_scalar(e, op->dst, AX);
        return;
    case NODE_FREE: case ARENA_RESET:
        if (op->pins) preserve_pins(e, op->pins, false);
        load_scalar(e, SI, op->a);
        context(e);
        invoke_helper(e, op, op->op == ARENA_RESET ? rt_arena_reset :
                            op->imm ? rt_node_free_owned : rt_node_free);
        return;
    case NODE_READ_VALUE: case NODE_WRITE_VALUE:
        if (op->op == NODE_READ_VALUE) {
            runtime_scalar_context(e, op, op->a, 0);
            address(e, SI, op->dst);
        } else {
            if (op->pins) preserve_pins(e, op->pins, false);
            load_scalar(e, SI, op->a);
            context(e);
            address(e, DX, op->b);
        }
        load_constant(e, CX, op->imm);
        invoke_helper(e, op, op->op == NODE_READ_VALUE ? rt_node_read : rt_node_write);
        return;
    case ENTER_SCOPE:
        if (op->imm == SCOPE_AUTHORITY || op->imm == SCOPE_FUEL) {
            location(e, op->token);
            runtime_context(e, op);
            address(e, SI, op->dst);
            address(e, DX, op->a);
            address(e, CX, op->b);
            invoke_helper(e, op, op->imm == SCOPE_FUEL ? rt_enter_fuel : rt_authority);
        } else {
            runtime_scalar_context(e, op, op->a, 0);
            location(e, op->token);
            address(e, SI, op->dst);
            load_constant(e, CX, op->imm);
            invoke_helper(e, op, placed_scope((unsigned)op->imm) && e->numa ? rt_numa_enter : rt_enter_region);
        }
        check(e, op->target);
        return;
    case EXIT_SCOPE:
        runtime_context(e, op);
        address(e, SI, op->dst);
        invoke_helper(e, op, rt_exit_scope);
        return;
    case GROUP_ENTER: case GROUP_ADD: case GROUP_EXIT: {
        if (op->op == GROUP_EXIT) location(e, op->token);
        runtime_context(e, op);
        address(e, SI, op->dst);
        address(e, DX, op->a);
        bool native_group = op->group->diagnostic_stride != 0;
        if (op->op == GROUP_ENTER && native_group) {
            unsigned offset = op->group->diagnostic_offset + 4 * op->group->diagnostic_stride;
            frame_access(e, 0x8d, AX, op->group->diagnostic_offset);
            frame_access(e, 0x89, AX, offset);
            load_constant(e, AX, op->group->diagnostic_stride);
            frame_access(e, 0x89, AX, offset + WHOLE_SLOT_SIZE);
            encode(e, 0x48, 0x8d, 0x05);
            bool managed = false, headers=false;
            for (unsigned j = 0; j < op->group->count; ++j) {
                managed |= native_thread_owned_result(op->group->entries[j]);
                headers |= op->group->entries[j]->outcome_header_result!=0;
            }
            runtime_reference(e, sim_threads(e->function) ? rt_sim_thread_join_native_outcome_words :
                              headers ? rt_thread_join_native_header_outcome_words :
                              managed ? rt_thread_join_native_managed_outcome_words : rt_thread_join_native_outcome_words);
            frame_access(e, 0x89, AX, offset + 2 * WHOLE_SLOT_SIZE);
            frame_access(e, 0x8d, CX, offset);
        } else if (op->op == GROUP_ENTER) encode(e, 0x48, 0x8b, 0x4f, THREAD_JOIN_OFFSET);
        invoke_helper(e, op, op->op == GROUP_ENTER ? (native_group ? rt_group_enter_native_outcomes : rt_group_enter) :
                             op->op == GROUP_EXIT ? (native_group ? rt_group_exit_native_outcomes : rt_group_exit) : rt_group_add);
        if (op->op == GROUP_EXIT) {
            if (native_group) remap_native_diagnostic(e, op);
            check(e, op->target);
        }
        return;
    }
    case PAR_FOR: {
        if (!e->function->reachable || op->inactive) return;
        if (!e->threaded) fatal("parallel code needs a thread-capable image");
        location(e, op->token);
        bool words = op->callee->parallel_word_packet;
        unsigned inputs = (unsigned)call_inputs(op);
        unsigned count = words ? (unsigned)parallel_packet_words(op) : inputs;
        unsigned reserve = words ? (unsigned)typed_argument_bytes(count + parallel_output_words(op)) : 0;
        if (words) {
            if (reserve > e->function->call_stack_bytes || e->temporary_stack || op->pins)
                fatal("invalid native parallel arguments");
            adjust_frame(e, reserve, true);
            e->temporary_stack = reserve;
            uint64_t pairs = typed_pair_arguments(op->callee);
            for (unsigned j = 0; j < inputs; ++j) {
                unsigned offset = (unsigned)typed_argument_packet_offset(pairs, j);
                if (typed_list_argument(op->callee, (int)j)) {
                    borrowed_span_words(e, op->a + (int)j, typed_list_width(op->callee, (int)j));
                    encode(e, 0x48, 0x89);
                    address_bytes(e, SP, AX, offset);
                    encode(e, 0x48, 0x89);
                    address_bytes(e, SP, DX, offset + WHOLE_SLOT_SIZE);
                } else {
                    load_scalar(e, AX, op->a + (int)j);
                    encode(e, 0x48, 0x89);
                    address_bytes(e, SP, AX, offset);
                }
            }
            if (op->callee->parallel_output_packet) {
                Storage output = e->function->storage[op->dst];
                if (!output.fixed_array && (!output.unique_owner || output.borrowed_list || output.slice_home))
                    fatal("native parallel output lost its statically unique owner");
                borrowed_span_words(e, op->dst, element_bytes(element(instruction_type(op->imm))));
                encode(e, 0x48, 0x89);
                address_bytes(e, SP, AX, count * WHOLE_SLOT_SIZE);
                encode(e, 0x48, 0x89);
                address_bytes(e, SP, DX, (count + 1) * WHOLE_SLOT_SIZE);
            } else if (op->dst) {
                load_scalar(e, AX, op->dst);
                encode(e, 0x48, 0x89);
                address_bytes(e, SP, AX, count * WHOLE_SLOT_SIZE);
            }
        }
        runtime_context(e, op);
        if (words) {
            if (op->dst) {
                encode(e, 0x48, 0x8d);
                address_bytes(e, SP, SI, count * WHOLE_SLOT_SIZE);
            } else load_constant(e, SI, 0);
            encode(e, 0x48, 0x89, 0xe2);
        } else {
            address(e, SI, op->dst);
            address(e, DX, op->a);
        }
        encode(e, 0x48, 0x8d, 0x0d);
        patch(e)->instance = op->callee;
        size_t stack = op->callee->stack_bound;
        encode(e, 0x49, 0xb8);
        word(e, count);
        word(e, stack && stack < MAX_STACK ? (unsigned)stack : MAX_STACK);
        encode(e, 0x49, 0xb9);
        word(e, (unsigned)op->imm);
        word(e, (unsigned)(op->imm >> 32));
        invoke_helper(e, op, op->callee->parallel_output_packet ? rt_thread_parallel_output_words :
                           words ? rt_thread_parallel_words : rt_thread_parallel);
        if (words) {
            if (op->dst && !op->callee->parallel_output_packet) {
                Label *failed = allocate(sizeof(Label));
                encode(e, 0x85, 0xc0);
                branch(e, 0x85, failed);
                encode(e, 0x48, 0x8b);
                address_bytes(e, SP, AX, count * WHOLE_SLOT_SIZE);
                store_scalar(e, op->dst, AX);
                encode(e, 0x31, 0xc0);
                mark(e, failed);
            }
            adjust_frame(e, reserve, false);
            e->temporary_stack = 0;
        }
        check(e, op->target);
        return;
    }
    case SCHED_OPEN: case SCHED_CLOSE: {
        const TaskRuntimeHelpers *task = &task_helpers[e->word_tasks];
        bool simulated = sim_threads(e->function) != 0;
        if (op->op == SCHED_OPEN) {
            runtime_scalar_context(e, op, op->a, 0);
            location(e, op->token);
            address(e, SI, op->dst);
            if (simulated) {
                unsigned diagnostic_reg = op->trial ? 9 : CX;
                if (op->trial) {
                    load_constant(e, CX, op->trial->ordinal);
                    load_constant(e, 8, op->trial->slot);
                }
                if (e->word_tasks == TASK_RUNTIME_NATIVE_OUTCOMES) {
                    if (op->group->diagnostic_stride) {
                        unsigned offset = op->group->diagnostic_offset + 4 * op->group->diagnostic_stride;
                        frame_access(e, 0x8d, AX, op->group->diagnostic_offset);
                        frame_access(e, 0x89, AX, offset);
                        load_constant(e, AX, op->group->diagnostic_stride);
                        frame_access(e, 0x89, AX, offset + 8);
                        frame_access(e, 0x8d, diagnostic_reg, offset);
                    } else load_constant(e, diagnostic_reg, 0);
                }
            } else {
                load_constant(e, CX, (unsigned)op->imm);
                if (e->word_tasks == TASK_RUNTIME_NATIVE_OUTCOMES) {
                    if (op->group->diagnostic_stride) frame_access(e, 0x8d, 8, op->group->diagnostic_offset);
                    else load_constant(e, 8, 0);
                    load_constant(e, 9, op->group->diagnostic_stride);
                }
            }
            invoke_helper(e, op, simulated ? (e->word_tasks == TASK_RUNTIME_NATIVE_OUTCOMES ?
                          (op->trial ? rt_sim_open_native_outcomes : rt_sim_enter_native_outcomes) :
                          (op->trial ? rt_sim_open : rt_sim_enter)) : task->open);
        } else {
            location(e, op->token);
            runtime_context(e, op);
            address(e, SI, op->dst);
            invoke_helper(e, op, simulated ? (e->word_tasks == TASK_RUNTIME_NATIVE_OUTCOMES ?
                          rt_sim_close_native_outcomes : rt_sim_close) : task->close);
            if (e->function->diagnostic_stride) {
                Label *ready = allocate(sizeof(Label));
                encode(e, 0x85, 0xc0);
                branch(e, 0x84, ready);
                remap_native_diagnostic(e, op);
                mark(e, ready);
            }
        }
        check(e, op->target);
        return;
    }
    case TASK_AWAIT: {
        if (task_native_diagnostics(op->callee)) { typed_task_await(e, op); return; }
        if (!op->callee->task_word_packet) break;
        if (!e->function->storage[op->a].raw_handle) fatal("boxed task handle reached native await");
        const TaskRuntimeHelpers *task = &task_helpers[e->word_tasks];
        bool simulated = sim_threads(e->function) != 0;
        if (op->callee->typed_text_unique_result) {
            if ((!simulated && e->word_tasks != TASK_RUNTIME_OWNED_TEXT && e->word_tasks != TASK_RUNTIME_TYPED_DROPS &&
                              e->word_tasks != TASK_RUNTIME_WORD_TYPED_DROPS && e->word_tasks != TASK_RUNTIME_NATIVE_OUTCOMES) ||
                (op->dst && (e->function->storage[op->dst].text_home != TEXT_HOME_OWNED ||
                             !e->function->storage[op->dst].unique_owner)))
                fatal("invalid unique text task result");
            location(e, op->token);
            runtime_context(e, op);
            if (op->dst) address(e, SI, op->dst);
            else load_constant(e, SI, 0);
            address(e, DX, op->a);
            invoke_helper(e, op, simulated ? (e->word_tasks == TASK_RUNTIME_NATIVE_OUTCOMES ?
                          rt_sim_await_native_unique_text_raw : rt_sim_await_unique_text_raw) :
                          e->word_tasks == TASK_RUNTIME_TYPED_DROPS ? rt_task_await_typed_unique_text_raw : task->await);
            check(e, op->target);
            return;
        }
        size_t packet = simulated ? (e->word_tasks == TASK_RUNTIME_NATIVE_OUTCOMES ?
            rt_sim_await_native_packet_raw : rt_sim_await_packet_raw) : task->await_packet;
        size_t scalar = simulated ? (e->word_tasks == TASK_RUNTIME_NATIVE_OUTCOMES ?
            rt_sim_await_native_word_raw : rt_sim_await_word_raw) : task->await_word;
        unsigned results = worker_packet_results(op->callee);
        if (results != 1) {
            bool save = op->dst && results;
            unsigned reserve = save ? (unsigned)typed_argument_packet_bytes(0, results) : 0;
            if (reserve > e->function->call_stack_bytes || e->temporary_stack || !packet)
                fatal("invalid native task result packet");
            adjust_frame(e, reserve, true);
            e->temporary_stack = reserve;
            location(e, op->token);
            runtime_context(e, op);
            if (save) encode(e, 0x48, 0x89, 0xe6);
            else load_constant(e, SI, 0);
            address(e, DX, op->a);
            load_constant(e, CX, results);
            invoke_helper(e, op, packet);
            if (save) {
                Label *failed = allocate(sizeof(Label));
                encode(e, 0x85, 0xc0);
                branch(e, 0x85, failed);
                for (int j = 0; j < op->callee->results; ++j) {
                    encode(e, 0x48, 0x8b);
                    address_bytes(e, SP, AX, (unsigned)j * WHOLE_SLOT_SIZE);
                    store_scalar(e, op->dst + j, AX);
                }
                encode(e, 0x31, 0xc0);
                mark(e, failed);
            }
            adjust_frame(e, reserve, false);
            e->temporary_stack = 0;
            check(e, op->target);
            return;
        }
        location(e, op->token);
        runtime_context(e, op);
        address(e, SI, op->a);
        if (!scalar) fatal("scalar await without native task layout");
        invoke_helper(e, op, scalar);
        encode(e, 0x85, 0xd2);
        branch(e, 0x85, op->target);
        if (op->dst) {
            if (op->callee->typed_text_result == TEXT_HOME_STATIC &&
                e->function->storage[op->dst].text_home != TEXT_HOME_STATIC)
                fatal("native task literal result lacks a static header home");
            store_scalar(e, op->dst, AX);
        }
        return;
    }
    case TASK_SPAWN: {
        Instance *worker = op->callee;
        unsigned layout = (unsigned)worker->arguments | (worker_packet_results(worker) << 16);
        bool typed_failure = task_native_diagnostics(worker);
        if (typed_failure) layout |= TASK_STATE | TASK_LAYOUT_REASON_VALUES;
        else if (worker->task_word_packet && worker->task_reason_values)
            layout |= worker->task_reason_owned ? TASK_LAYOUT_REASON_VALUES : TASK_LAYOUT_REASON_HEADERS;
        if ((owned_type(worker->result) && worker->typed_text_result != TEXT_HOME_STATIC) ||
            (record(worker->result) && !worker->task_word_packet) ||
            worker->needs_cleanup || has_pending_tasks(worker) ||
            (worker->reason_mask & ((1u << E_CUSTOM) | (1u << P_CUSTOM)) &&
             (!worker->task_word_packet || worker->task_reason_owned))) layout |= TASK_STATE;
        bool simulated = sim_threads(e->function) != 0;
        unsigned packet_reserve = 0, argument_bytes = 0;
        if (worker->task_word_packet) {
            argument_bytes = (unsigned)typed_argument_packet_bytes(0, (size_t)worker->arguments);
            packet_reserve = argument_bytes + (worker->outcome_header_result ? NATIVE_HEADER_ENTRY_BYTES :
                simulated && (worker->typed_text_unique_result || typed_failure) ? THREAD_RESULT_ENTRY_BYTES : 0);
            if (packet_reserve > e->function->call_stack_bytes || e->temporary_stack) fatal("invalid scalar task packet");
            adjust_frame(e, packet_reserve, true);
            e->temporary_stack = packet_reserve;
            for (int j = 0; j < worker->arguments; ++j) {
                if (typed_text_argument(worker, j)) {
                    unsigned home = e->function->storage[op->a + j].text_home;
                    if (home != TEXT_HOME_LITERAL && home != TEXT_HOME_STATIC)
                        fatal("native worker string argument lacks its static header home");
                    whole_text_pointer(e, AX, op->a + j);
                } else load_scalar(e, AX, op->a + j);
                encode(e, 0x48, 0x89);
                address_bytes(e, SP, AX, (unsigned)j * WHOLE_SLOT_SIZE);
            }
        }
        location(e, op->token);
        runtime_context(e, op);
        address(e, SI, op->dst);
        if (worker->task_word_packet) encode(e, 0x48, 0x89, 0xe2);
        else address(e, DX, op->a);
        encode(e, 0x48, 0x8d, 0x0d);
        patch(e)->instance = worker;
        if (typed_failure && worker->outcome_header_result) {
            encode(e,0x48,0x89);
            address_bytes(e,SP,CX,argument_bytes);
            native_plan_address(e,AX,worker,false);
            encode(e,0x48,0x89);
            address_bytes(e,SP,AX,argument_bytes+WHOLE_SLOT_SIZE);
            encode(e,0x48,0x8d,0x05);
            runtime_reference(e,native_header_result_transfer(worker));
            encode(e,0x48,0x89);
            address_bytes(e,SP,AX,argument_bytes+2*WHOLE_SLOT_SIZE);
            encode(e,0x48,0x8d);
            address_bytes(e,SP,CX,argument_bytes);
        } else if (simulated && typed_failure) {
            encode(e, 0x48, 0x89);
            address_bytes(e, SP, CX, argument_bytes);
            native_plan_address(e, AX, worker, false);
            encode(e, 0x48, 0x89);
            address_bytes(e, SP, AX, argument_bytes + WHOLE_SLOT_SIZE);
            encode(e, 0x48, 0x8d);
            address_bytes(e, SP, CX, argument_bytes);
        } else if (simulated && worker->typed_text_unique_result) {
            encode(e, 0x48, 0x89);
            address_bytes(e, SP, CX, argument_bytes);
            encode(e, 0x48, 0x8d, 0x05);
            runtime_reference(e, rt_task_transfer_unique_text);
            encode(e, 0x48, 0x89);
            address_bytes(e, SP, AX, argument_bytes + WHOLE_SLOT_SIZE);
            encode(e, 0x48, 0x8d);
            address_bytes(e, SP, CX, argument_bytes);
        }
        encode(e, 0x41, 0xb8);
        word(e, layout);
        if (simulated) {
            size_t reserve = task_stack_reserve(false);
            size_t stack = worker->stack_bound > MAX_STACK - reserve ? MAX_STACK : worker->stack_bound + reserve;
            load_constant(e, 9, stack);
        }
        if (typed_failure && !simulated && !worker->outcome_header_result) {
            native_plan_address(e, 9, worker, false);
        } else if (!simulated && (e->word_tasks == TASK_RUNTIME_TYPED_DROPS ||
                           e->word_tasks == TASK_RUNTIME_WORD_TYPED_DROPS ||
                           e->word_tasks == TASK_RUNTIME_NATIVE_OUTCOMES) && worker->task_word_packet) {
            if (worker->typed_text_unique_result) {
                encode(e, 0x4c, 0x8d, 0x0d);
                runtime_reference(e, rt_task_transfer_unique_text);
            } else encode(e, 0x45, 0x31, 0xc9);
        }
        const TaskRuntimeHelpers *task = &task_helpers[e->word_tasks];
        if (!e->function->storage[op->dst].raw_handle) fatal("boxed task handle reached native spawn");
        size_t helper = typed_failure && worker->outcome_header_result ?
            (simulated ? rt_sim_spawn_native_header_outcome_raw : rt_task_spawn_native_header_outcome_raw) :
            typed_failure ? (simulated ?
            (worker->typed_text_unique_result ? rt_sim_spawn_native_owned_text_outcome_raw :
             native_worker_list_result(worker) ? rt_sim_spawn_native_owned_list_outcome_raw : rt_sim_spawn_native_outcome_raw) :
            (worker->typed_text_unique_result ? rt_task_spawn_native_owned_text_outcome_raw :
             native_worker_list_result(worker) ? rt_task_spawn_native_owned_list_outcome_raw : rt_task_spawn_native_outcome_raw)) :
            simulated ? (worker->typed_text_unique_result ?
                          (e->word_tasks == TASK_RUNTIME_NATIVE_OUTCOMES ? rt_sim_spawn_native_owned_words_raw : rt_sim_spawn_typed_words_raw) :
                          worker->task_word_packet ? (e->word_tasks == TASK_RUNTIME_NATIVE_OUTCOMES ?
                            rt_sim_spawn_native_words_raw : rt_sim_spawn_words_raw) : rt_sim_spawn_raw) :
            worker->task_word_packet ? task->spawn_word : task->spawn;
        if (!helper) fatal("task arguments do not match scheduler layout");
        invoke_helper(e, op, helper);
        if (worker->task_word_packet) {
            adjust_frame(e, packet_reserve, false);
            e->temporary_stack = 0;
        }
        check(e, op->target);
        return;
    }
    case THREAD_START: {
        Instance *worker = op->callee;
        size_t words = thread_packet_words(worker);
        unsigned arguments = worker->thread_word_packet ? (unsigned)typed_argument_bytes(words) : 0;
        unsigned descriptor = arguments + (op->b ? THREAD_OPTIONS_BYTES : 0);
        bool typed_failure = thread_native_diagnostics(worker);
        unsigned reserve = descriptor + (worker->outcome_header_result && sim_threads(e->function) ? NATIVE_HEADER_ENTRY_BYTES :
            (native_thread_owned_result(worker) || typed_failure) ? THREAD_RESULT_ENTRY_BYTES : 0);
        if (reserve > e->function->call_stack_bytes || e->temporary_stack)
            fatal("invalid native thread arguments");
        adjust_frame(e, reserve, true);
        e->temporary_stack = reserve;
        if (worker->thread_word_packet) {
            uint64_t pairs = thread_launch_pair_arguments(worker);
            for (int j = 0; j < worker->arguments; ++j) {
                unsigned offset = (unsigned)typed_argument_packet_word(pairs, (size_t)j) * WHOLE_SLOT_SIZE;
                if (typed_list_argument(worker, j)) {
                    Storage source = e->function->storage[op->a + j];
                    if (!source.fixed_array && (!source.packed || !source.list_home || source.slice_home ||
                        (!source.borrowed_list && !source.unique_owner)))
                        fatal("native thread argument lacks its proven caller span");
                    borrowed_span_words(e, op->a + j, typed_list_width(worker, j));
                    encode(e, 0x48, 0x89);
                    address_bytes(e, SP, AX, offset);
                    encode(e, 0x48, 0x89);
                    address_bytes(e, SP, DX, offset + WHOLE_SLOT_SIZE);
                    continue;
                }
                if (typed_text_argument(worker, j)) {
                    unsigned home = e->function->storage[op->a + j].text_home;
                    if (home != TEXT_HOME_LITERAL && home != TEXT_HOME_STATIC)
                        fatal("native worker string argument lacks its static header home");
                    whole_text_pointer(e, AX, op->a + j);
                } else load_scalar(e, AX, op->a + j);
                encode(e, 0x48, 0x89);
                address_bytes(e, SP, AX, offset);
            }
        }
        if (op->b) {
            text_span_words(e, op->b, AX, DX);
            encode(e, 0x48, 0x89);
            address_bytes(e, SP, AX, arguments);
            encode(e, 0x48, 0x89);
            address_bytes(e, SP, DX, arguments + WHOLE_SLOT_SIZE);
            for (int j = 1; j < 3; ++j) {
                load_scalar(e, AX, op->b + j);
                encode(e, 0x48, 0x89);
                address_bytes(e, SP, AX, arguments + (unsigned)(j + 1) * WHOLE_SLOT_SIZE);
            }
        }
        location(e, op->token);
        runtime_context(e, op);
        address(e, SI, op->dst);
        if (worker->thread_word_packet) encode(e, 0x48, 0x89, 0xe2);
        else address(e, DX, op->a);
        encode(e, 0x48, 0x8d, 0x0d);
        patch(e)->instance = op->callee;
        if (typed_failure || native_thread_owned_result(worker)) {
            encode(e, 0x48, 0x89);
            address_bytes(e, SP, CX, descriptor);
            if (typed_failure) native_plan_address(e, AX, worker, false);
            else {
                encode(e, 0x48, 0x8d, 0x05);
                runtime_reference(e, native_thread_list_result(worker) ? rt_thread_transfer_unique_list : rt_task_transfer_unique_text);
            }
            encode(e, 0x48, 0x89);
            address_bytes(e, SP, AX, descriptor + WHOLE_SLOT_SIZE);
            if (worker->outcome_header_result && sim_threads(e->function)) {
                encode(e,0x48,0x8d,0x05);
                runtime_reference(e,native_header_result_transfer(worker));
                encode(e,0x48,0x89);
                address_bytes(e,SP,AX,descriptor+2*WHOLE_SLOT_SIZE);
            }
            encode(e, 0x48, 0x8d);
            address_bytes(e, SP, CX, descriptor);
        }
        size_t stack = op->callee->stack_bound;
        encode(e, 0x49, 0xb8);
        unsigned argument_layout = (unsigned)words;
        if (native_thread_span_packet(worker)) {
            unsigned j = (unsigned)__builtin_ctzll(worker->typed_list_arguments);
            unsigned index = (unsigned)typed_argument_packet_word(thread_launch_pair_arguments(worker), j);
            argument_layout = thread_span_launch_layout((unsigned)words, index, typed_list_width(worker, (int)j));
        }
        word(e, argument_layout | (worker_packet_results(worker) << 16) |
                (worker->thread_word_packet ? TASK_WORDS : 0) |
                (native_thread_owned_result(worker) && !typed_failure ? TASK_STATE : 0));
        word(e, stack && stack < MAX_STACK ? (unsigned)stack : MAX_STACK);
        if (op->b) {
            encode(e, 0x4c, 0x8d);
            address_bytes(e, SP, 9, arguments);
        } else encode(e, 0x45, 0x31, 0xc9);
        if (typed_failure && worker->outcome_header_result && sim_threads(e->function))
            helper(e,rt_sim_thread_start_native_header_outcome_words);
        else if (typed_failure) helper(e, sim_threads(e->function) ?
            (worker->typed_text_unique_result ? rt_sim_thread_start_native_owned_text_outcome_words :
             native_worker_list_result(worker) ? rt_sim_thread_start_native_owned_list_outcome_words : rt_sim_thread_start_native_outcome_words) :
            rt_thread_start_native_outcome_words);
        else if (worker->typed_list_take_arguments)
            helper(e, rt_thread_start_taken_span_words);
        else if (native_thread_span_packet(worker))
            helper(e, e->typed_thread_results ? rt_thread_start_typed_span_words : rt_thread_start_span_words);
        else encode(e, 0xff, 0x57, THREAD_SPAWN_OFFSET);
        adjust_frame(e, reserve, false);
        e->temporary_stack = 0;
        if (op->pins) preserve_pins(e, op->pins, true);
        check(e, op->target);
        return;
    }
    case THREAD_JOIN: {
        if (thread_native_diagnostics(op->callee)) { typed_task_await(e, op); return; }
        if (op->callee->thread_word_packet && native_thread_owned_result(op->callee)) {
            if (op->dst) {
                Storage out = e->function->storage[op->dst];
                bool valid = native_thread_list_result(op->callee) ?
                    out.packed && out.list_home && !out.borrowed_list && !out.slice_home :
                    out.text_home == TEXT_HOME_OWNED;
                if (!valid || !out.unique_owner) fatal("invalid unique thread result");
            }
            location(e, op->token);
            runtime_context(e, op);
            if (op->dst) address(e, SI, op->dst);
            else load_constant(e, SI, 0);
            address(e, DX, op->a);
            encode(e, 0xff, 0x57, THREAD_JOIN_OFFSET);
            if (op->pins) preserve_pins(e, op->pins, true);
            check(e, op->target);
            return;
        }
        bool words = op->callee->thread_word_packet;
        unsigned results = worker_packet_results(op->callee);
        unsigned reserve = words && op->dst ? (unsigned)typed_argument_packet_bytes(0, results) : 0;
        if (words) {
            if (reserve > e->function->call_stack_bytes || e->temporary_stack)
                fatal("invalid native thread result");
            adjust_frame(e, reserve, true);
            e->temporary_stack = reserve;
        }
        location(e, op->token);
        runtime_context(e, op);
        if (words) {
            if (reserve) encode(e, 0x48, 0x89, 0xe6);
            else load_constant(e, SI, 0);
        } else address(e, SI, op->dst);
        address(e, DX, op->a);
        encode(e, 0xff, 0x57, THREAD_JOIN_OFFSET);
        if (op->pins) preserve_pins(e, op->pins, true);
        if (reserve) {
            if (op->callee->typed_text_result == TEXT_HOME_STATIC &&
                e->function->storage[op->dst].text_home != TEXT_HOME_STATIC)
                fatal("native thread literal result lacks a static header home");
            Label *failed = allocate(sizeof(Label));
            encode(e, 0x85, 0xc0);
            branch(e, 0x85, failed);
            for (unsigned j = 0; j < results; ++j) {
                encode(e, 0x48, 0x8b);
                address_bytes(e, SP, AX, j * WHOLE_SLOT_SIZE);
                store_scalar(e, op->dst + (int)j, AX);
            }
            encode(e, 0x31, 0xc0);
            mark(e, failed);
        }
        if (words) {
            adjust_frame(e, reserve, false);
            e->temporary_stack = 0;
        }
        check(e, op->target);
        return;
    }
    case INVOKE:
        location(e, op->token);
        if (op->callee->compact_call) {
            if (op->tail || op->dispatch) fatal("invalid compact call edge");
            scalar_direct_invoke(e, op);
            return;
        }
        if (op->tail) {
            tail_call(e, op);
            return;
        }
        if (op->callee->typed_arguments) {
            if (typed_register_packet(e, op)) {
                typed_call_destination(e, op);
                call_instance(e, op->callee);
                typed_call_tag(e, op);
                finish_typed_call(e, op);
                typed_register_success(e, op);
                return;
            }
            bool direct = typed_argument_direct(e->function, op);
            unsigned argument_bytes = direct ? 0 : (unsigned)typed_argument_packet_bytes(typed_pair_arguments(op->callee),
                                                                                         (size_t)op->callee->arguments);
            bool forward_product = forwarded_product_finish(e, op) != NULL;
            if (op->native_product_forward && !forward_product)
                fatal("proved product forwarding escaped its native return");
            bool product = typed_result_packet(op->callee) && op->dst && !forward_product;
            unsigned reserve = argument_bytes + (product ? (unsigned)typed_argument_packet_bytes(op->callee->typed_product_lists, (unsigned)op->callee->results) : 0);
            if (reserve > e->function->call_stack_bytes || e->temporary_stack ||
                (op->dispatch && (op->dispatch->base || !op->callee->typed_plain_packet)))
                fatal("invalid typed argument frame");
            adjust_frame(e, reserve, true);
            e->temporary_stack = reserve;
            if (!direct) {
                for (int j = 0; j < op->callee->arguments; ++j) {
                    int slot = op->a + j;
                    unsigned offset = (unsigned)typed_argument_packet_offset(typed_pair_arguments(op->callee), (size_t)j);
                    if (typed_owner_pair_argument(op->callee,j)) {
                        Storage source_home=e->function->storage[slot];
                        if (typed_header_argument(op->callee,j) ? !source_home.header_list_home : !native_row_home(source_home))
                            fatal("native collection argument lacks a proven packet");
                        unsigned source=displacement(e,slot);
                        frame_access(e,0x8b,AX,source);
                        frame_access(e,0x8b,DX,source+WHOLE_SLOT_SIZE);
                        encode(e,0x48,0x89);
                        address_bytes(e,SP,AX,offset);
                        encode(e,0x48,0x89);
                        address_bytes(e,SP,DX,offset+WHOLE_SLOT_SIZE);
                        continue;
                    }
                    if (typed_list_argument(op->callee, j) && !typed_list_take_argument(op->callee, j)) {
                        bool fixed = typed_fixed_argument(op->callee, j);
                        if (fixed) borrowed_span_pointer(e, slot);
                        else borrowed_span_words(e, slot, typed_list_width(op->callee, j));
                        encode(e, 0x48, 0x89);
                        address_bytes(e, SP, AX, offset);
                        if (!fixed) {
                            encode(e, 0x48, 0x89);
                            address_bytes(e, SP, DX, offset + sizeof(uint64_t));
                        }
                        continue;
                    }
                    if (typed_text_span_argument(op->callee, j)) {
                        text_span_words(e, slot, AX, DX);
                        encode(e, 0x48, 0x89);
                        address_bytes(e, SP, AX, offset);
                        encode(e, 0x48, 0x89);
                        address_bytes(e, SP, DX, offset + sizeof(uint64_t));
                        continue;
                    }
                    typed_single_word(e, op->callee, j, slot);
                    encode(e, 0x48, 0x89);
                    address_bytes(e, SP, AX, offset);
                }
            }
            runtime_context(e, op);
            if (!op->callee->typed_register_result && !op->callee->typed_register_span_result) {
                if (forward_product) result_address(e);
                else if (product) {
                    encode(e, 0x48, 0x8d);
                    address_bytes(e, SP, SI, argument_bytes);
                } else if ((op->callee->typed_text_result || op->callee->typed_list_result || op->callee->typed_table_result ||
                            op->callee->typed_piece_result || op->callee->outcome_header_result || typed_result_packet(op->callee)) && !op->dst)
                    load_constant(e, SI, 0);
                else address(e, SI, op->dst);
            }
            if (op->callee->typed_register_arguments) {
                if (direct) address(e, AX, op->a);
                else encode(e, 0x48, 0x89, 0xe0);
                encode(e, 0x48, 0x8b, 0x10);
                if (op->callee->typed_register_arguments == 2) encode(e, 0x48, 0x8b, 0x48, 8);
            } else if (direct) address(e, DX, op->a);
            else encode(e, 0x48, 0x89, 0xe2);
            typed_call_destination(e, op);
            if (op->dispatch && op->dispatch->index != UINT32_MAX) {
                encode(e, 0x48, 0x8b, 0x47, TARGETS_OFFSET, 0xff, 0x90);
                word(e, op->dispatch->index * 8);
            } else call_instance(e, op->callee);
            if (product && op->pins) preserve_pins(e, op->pins, true);
            if (product) {
                Label *failed = allocate(sizeof(Label));
                encode(e, 0x85, 0xc0);
                branch(e, 0x85, failed);
                // Move any owned leaves first, so helper clobbers cannot
                // destroy scalar register homes published by this result.
                uint64_t managed = op->callee->typed_product_owned | op->callee->typed_product_lists;
                for (uint64_t bits = managed; bits; bits &= bits - 1) {
                    unsigned index = (unsigned)__builtin_ctzll(bits);
                    unsigned offset = (unsigned)typed_argument_packet_offset(op->callee->typed_product_lists, index);
                    address(e, DI, op->dst + (int)index);
                    encode(e, 0x48, 0x8d);
                    address_bytes(e, SP, SI, argument_bytes + offset);
                    helper(e, op->callee->typed_product_lists & (UINT64_C(1) << index) ?
                              rt_move_unique_packed : rt_move_unique_whole_text);
                }
                for (int j = 0; j < op->callee->results; ++j) {
                    if (managed & (UINT64_C(1) << j)) continue;
                    int slot = op->dst + j;
                    unsigned offset = (unsigned)typed_argument_packet_offset(op->callee->typed_product_lists, (size_t)j);
                    encode(e, 0x48, 0x8b);
                    address_bytes(e, SP, AX, argument_bytes + offset);
                    store_scalar(e, slot, AX);
                }
                encode(e, 0x31, 0xc0);
                mark(e, failed);
            }
            adjust_frame(e, reserve, false);
            e->temporary_stack = 0;
            if (op->pins && !product) preserve_pins(e, op->pins, true);
            typed_call_tag(e, op);
            finish_typed_call(e, op);
            typed_register_success(e, op);
            return;
        }
        runtime_context(e, op);
        if (!op->callee->native_frame_register_result) address(e, 6, op->dst);
        address(e, 2, op->a);
        typed_call_destination(e, op);
        if (op->dispatch && !op->dispatch->base && op->dispatch->index != UINT32_MAX) {
            encode(e, 0x48, 0x8b, 0x47, TARGETS_OFFSET, 0xff, 0x90);
            word(e, op->dispatch->index * 8);
        } else if (op->dispatch && op->dispatch->base) {
            encode(e, 0x48, 0x8b, 0x4a, 0x10, 0x48, 0x63, 0x81);
            word(e, op->dispatch->index * 4);
            encode(e, 0x48, 0x01, 0xc8, 0xff, 0xd0);
        } else call_instance(e, op->callee);
        if (op->pins) preserve_pins(e, op->pins, true);
        typed_call_tag(e, op);
        check(e, op->target);
        if (op->callee->native_frame_register_result && op->dst)
            store_scalar(e, op->dst, DX);
        typed_register_success(e, op);
        return;
    case DB_CAP: case DB_ONLY: case OPEN_VIEW: case LENGTH:
    case TABLE_STEP: case TABLE_CLEAR: case TABLE_EQUAL:
    case TEXT: case TEXT16: case COMPARE: case SUBSTRING: case POINTER_EQUAL:
        status = false;
        break;
    default: break;
    }
    if (op->op >= sizeof(helpers) / sizeof(*helpers)) fatal("no native lowering");
    size_t selected;
    if (op->op == STRING_OP && e->function->storage[op->dst].view_list_home) {
        Type text = unqualified(op->imm >> 8);
        unsigned source = e->function->storage[op->a].text_home;
        if (source == TEXT_HOME_SLICE)
            fatal("view list source needs a header or a proven borrowed span");
        unsigned group = e->function->storage[op->dst].view_list_unique ? 4 :
                         e->function->storage[op->dst].view_list_borrowed_source ? 3 :
                         source == TEXT_HOME_OWNED ? 1 : source ? 2 : 0;
        unsigned encoding = wide_string(text) ? 2 : text == UTF8 ? 1 : 0;
        if ((op->imm & 255) == SPLIT) {
            static const size_t splits[][4] = {
                {rt_split_view_list, rt_split_view_list_target, rt_split_view_list_auto, rt_split_view_list16},
                {rt_split_view_list_header_owned, rt_split_view_list_header_owned_target, rt_split_view_list_header_owned_auto, rt_split_view_list_header16_owned},
                {rt_split_view_list_header_static, rt_split_view_list_header_static_target, rt_split_view_list_header_static_auto, rt_split_view_list_header16_static},
                {rt_split_borrowed_view_list_header, rt_split_borrowed_view_list_header_target, rt_split_borrowed_view_list_header_auto, rt_split_borrowed_view_list_header16},
                {rt_split_unique_view_list_header, rt_split_unique_view_list_header_target, rt_split_unique_view_list_header_auto, rt_split_unique_view_list_header16}
            };
            static const size_t span_splits[][4] = {
                {rt_split_view_list_span_borrowed, rt_split_view_list_span_borrowed_target, rt_split_view_list_span_borrowed_auto, rt_split_view_list_span_borrowed16},
                {rt_split_borrowed_view_list_span, rt_split_borrowed_view_list_span_target, rt_split_borrowed_view_list_span_auto, rt_split_borrowed_view_list_span16},
                {rt_split_unique_view_list_span, rt_split_unique_view_list_span_target, rt_split_unique_view_list_span_auto, rt_split_unique_view_list_span16}
            };
            unsigned variant = encoding == 2 ? 3 : text_variant(e, narrow_helper(e, op));
            selected = source == TEXT_HOME_SPAN ? span_splits[group - 2][variant] : splits[group][variant];
        } else {
            static const size_t lines[][3] = {
                {rt_lines_view_list, rt_lines_view_list8, rt_lines_view_list16},
                {rt_lines_view_list_header_owned, rt_lines_view_list_header8_owned, rt_lines_view_list_header16_owned},
                {rt_lines_view_list_header_static, rt_lines_view_list_header8_static, rt_lines_view_list_header16_static},
                {rt_lines_borrowed_view_list_header, rt_lines_borrowed_view_list_header8, rt_lines_borrowed_view_list_header16},
                {rt_lines_unique_view_list_header, rt_lines_unique_view_list_header8, rt_lines_unique_view_list_header16}
            };
            static const size_t span_lines[][3] = {
                {rt_lines_view_list_span_borrowed, rt_lines_view_list_span_borrowed8, rt_lines_view_list_span_borrowed16},
                {rt_lines_borrowed_view_list_span, rt_lines_borrowed_view_list_span8, rt_lines_borrowed_view_list_span16},
                {rt_lines_unique_view_list_span, rt_lines_unique_view_list_span8, rt_lines_unique_view_list_span16}
            };
            selected = source == TEXT_HOME_SPAN ? span_lines[group - 2][encoding] : lines[group][encoding];
        }
    } else if (op->op == GET && e->function->storage[op->a].view_list_home) {
        unsigned home = e->function->storage[op->dst].text_home;
        if (e->function->storage[op->a].view_list_borrowed_source) {
            if (home != TEXT_HOME_SPAN) fatal("borrowed view element escaped its native span");
            selected = rt_get_borrowed_view_span;
        } else selected = home == TEXT_HOME_SPAN ? rt_get_view_span : rt_get_view_list;
    } else if (op->op == STRING_OP && (op->imm & 255) == JOIN && e->function->storage[op->a].view_list_home) {
        bool wide = wide_string((op->imm >> 8) & ~LIST);
        bool header = e->function->storage[op->dst].text_home == TEXT_HOME_OWNED;
        bool unique = header && e->function->storage[op->dst].unique_owner;
        if (e->function->storage[op->a].view_list_borrowed_source) {
            if (!header) fatal("borrowed view join escaped its native header");
            selected = unique ? (wide ? rt_join_unique_borrowed_view_list_header16 : rt_join_unique_borrowed_view_list_header) :
                                (wide ? rt_join_borrowed_view_list_header16 : rt_join_borrowed_view_list_header);
        } else selected = unique ? (wide ? rt_join_unique_view_list_header16 : rt_join_unique_view_list_header) :
                          header ? (wide ? rt_join_view_list_header16 : rt_join_view_list_header) :
                                   (wide ? rt_join_view_list16 : rt_join_view_list);
    } else selected = select_helper(e, op, helpers[op->op]);
    if (e->word_tasks) {
        const TaskRuntimeHelpers *task = &task_helpers[e->word_tasks];
        if (op->op == TASK_AWAIT) selected = task->await;
    }
    if (op->op == TASK_AWAIT) {
        if (!e->function->storage[op->a].raw_handle) fatal("boxed task handle reached managed await");
        selected = task_helpers[e->word_tasks].await;
    }
    if (op->op == TASK_AWAIT && sim_threads(e->function)) selected = rt_sim_await_raw;
    if (op->op == STACK_ARGS && op->contract) selected = rt_stack_rows;
    if (op->op == SET && (op->imm & STREAM_STORE)) selected = rt_stream;
    if (!selected) fatal("no native lowering");
    if (op->op == STRING_OP || op->op == REDUCE || op->op == COUNT || op->op == TABLE_GET || row_operation(op))
        status = op->reasons != 0;
    if (status) location(e, op->token);
    if (op->op == GET && e->function->storage[op->a].view_list_home) {
        if (op->pins) preserve_pins(e, op->pins, false);
        load_scalar(e, AX, op->b);
        context(e);
        address(e, SI, op->dst);
        address(e, DX, op->a);
        move_scalar(e, CX, AX, false);
        load_constant(e, 8, (unsigned)op->imm);
        invoke_helper(e, op, selected);
        check(e, op->target);
        return;
    }
    unsigned depth = path_indices(op);
    bool output = op->op == POP || op->op == REMOVE;
    if (depth) {
        runtime_context(e, op);
        address(e, 6, output ? op->a : op->dst);
        address(e, 2, op->c);
        load_constant(e, CX, op->imm >> 32);
        load_constant(e, 8, instruction_type(op->imm) + depth * LIST_LEVEL);
        invoke_helper(e, op, rt_list_path);
        encode(e, 0x48, 0x85, 0xc0);
        branch(e, 0x84, op->target);
    }
    bool split_view = op->op == STRING_OP && (op->imm & 255) == SPLIT && e->function->storage[op->dst].view_list_home;
    if (split_view) {
        if (op->pins) preserve_pins(e, op->pins, false);
        load_scalar(e, AX, op->c);
        context(e);
    } else runtime_context(e, op);
    if (depth && !output) encode(e, 0x48, 0x89, 0xc6);
    else address(e, 6, op->dst);
    if (op->op == TEXT || op->op == TEXT16)
        literal_units(e, 2, op->text, op->imm, op->op == TEXT16 ? 2 : 1);
    else if (op->op == ROW_NEW) row_literal(e, op);
    else if (op->op == ARRAY_STORAGE && op->contract) {
        row_literal(e, op);
        encode(e, 0x49, 0x89, 0xd1);
        address(e, 2, op->a);
    }
    else if (op->op == STACK_ARGS && op->contract) {
        row_literal(e, op);
        frame_access(e, 0x89, DX, op->scratch);
        address(e, 2, op->a);
    } else if (depth && output) encode(e, 0x48, 0x89, 0xc2);
    else if (op->op == STRING_OP && e->function->storage[op->dst].view_list_home &&
             e->function->storage[op->a].text_home && !text_range_home(e->function->storage[op->a]))
        whole_text_pointer(e, DX, op->a);
    else address(e, 2, op->a);
    bool join_view = op->op == STRING_OP && (op->imm & 255) == JOIN && e->function->storage[op->a].view_list_home;
    if (split_view || join_view || (op->op == STRING_OP && (op->imm & 255) == LINES && e->function->storage[op->dst].view_list_home)) {
        if (split_view || join_view) text_span_words(e, op->b, CX, 8);
        if (split_view) {
            move_scalar(e, 9, AX, false);
        }
        invoke_helper(e, op, selected);
        check(e, op->target);
        return;
    }
    if (op->op == TEXT_FORMAT) {
        literal_address(e, 9, op->text, op->imm & TEXT_PARTS);
        frame_access(e, 0x8d, CX, op->scratch);
    } else if (op->op == ARRAY_STORAGE && (op->imm & PACK_OWNED)) load_constant(e, CX, 0);
    else if (op->op == STACK_ARGS || op->op == ARRAY_STORAGE) frame_access(e, 0x8d, CX, op->scratch);
    else address(e, 1, op->b);
    if (op->op == ARRAY_STORAGE) {
        load_constant(e, 8, op->imm);
        if (!op->contract) load_constant(e, 9, 0);
    } else if (op->op == STACK_ARGS) {
        load_constant(e, 8, op->imm);
        load_constant(e, 9, op->spreads);
    } else load_constant(e, 8, op->op == OPEN_VIEW ? (unsigned)value_slots(op->imm) : (uint32_t)op->imm);
    if (op->op == STRING_OP || op->op == INTRINSIC || op->op == POWER_MOD || op->op == UNIT_SCALE)
        address(e, 9, op->c);
    if (op->op == TABLE_NEW) load_constant(e, 9, (uint32_t)(op->imm >> 32));
    if (probes_table(op->op)) {
        unsigned width = table_group(e->cpu, e->profile, op->inactive || op->narrow, capped_vector(op->encoding));
        unsigned probe = width == 64 ? rt_probe64 : width == 32 ? rt_probe32 : width == 16 ? rt_probe16 : rt_probe8;
        if (width == 64) e->features |= ISA_AVX512F | ISA_AVX512BW;
        else if (width == 32) e->features |= ISA_AVX2;
        encode(e, 0x4c, 0x8d, 0x0d);
        Patch *pointer = patch(e);
        pointer->helper = true;
        pointer->data = probe;
    }
    invoke_helper(e, op, selected);
    if (status) check(e, op->target);
    unsigned length = e->function->storage[op->dst].length_reg;
    if (length) frame_access(e, 0x8b, length, displacement(e, op->dst) + 16);
}

static bool last_copy(Encoder *e, Instruction *op) {
    Instruction *drop = op->next;
    return op->op == COPY && !op->native && drop && drop->op == DROP &&
           op->a && op->a == drop->dst && op->a != op->dst && owned_type(op->imm) &&
           (!e->function->storage[op->dst].view_list_home || !e->function->storage[op->dst].view_list_alias) &&
           (!e->function->storage[op->dst].borrowed_list || e->function->storage[op->a].borrowed_list) &&
           (e->function->storage[op->dst].text_home != TEXT_HOME_SPAN ||
            (e->function->storage[op->a].text_home != TEXT_HOME_OWNED &&
             e->function->storage[op->a].text_home != TEXT_HOME_VALUE &&
             e->function->storage[op->a].text_home != TEXT_HOME_SLICE)) &&
           e->frame_mode == FULL_FRAME && !e->reporting && op->profile == drop->profile &&
           !op->target && !drop->target && !op->reasons && !drop->reasons &&
           !op->inactive && !drop->inactive &&
           ((!op->pins && !drop->pins) || (op->pins==drop->pins && string((Type)op->imm) &&
            e->function->storage[op->dst].text_home == TEXT_HOME_OWNED &&
            e->function->storage[op->dst].unique_owner &&
            e->function->storage[op->a].text_home == TEXT_HOME_OWNED &&
            e->function->storage[op->a].unique_owner) || (op->pins==drop->pins &&
            (op->imm & LIST) && list_depth((Type)op->imm)==1 &&
            (integer(element((Type)op->imm)) || floating(element((Type)op->imm)) ||
             unqualified(element((Type)op->imm))==BOOL) &&
            e->function->storage[op->dst].list_home && e->function->storage[op->dst].unique_owner &&
            e->function->storage[op->a].list_home && e->function->storage[op->a].unique_owner));
}

static bool last_slice(Encoder *e, Instruction *op) {
    Instruction *drop = op->next;
    return op->op == VIEW && op->scratch && e->function->storage[op->dst].slice_home &&
           drop && drop->op == DROP && op->a && op->a == drop->dst && op->a != op->dst &&
           (e->function->storage[op->a].list_home || e->function->storage[op->a].slice_home) &&
           e->frame_mode == FULL_FRAME && !e->reporting && op->profile == drop->profile &&
           !drop->target && !drop->reasons && !op->inactive && !drop->inactive && !op->pins && !drop->pins;
}

static bool last_repeat(Encoder *e, Instruction *op) {
    if (e->frame_mode != FULL_FRAME || e->reporting || !repeat_last_use_shape(op)) return false;
    Storage src = e->function->storage[op->a], dst = e->function->storage[op->dst];
    return src.text_home == TEXT_HOME_OWNED && src.unique_owner &&
           dst.text_home == TEXT_HOME_OWNED && dst.unique_owner;
}

static bool last_validation(Encoder *e, Instruction *op) {
    if (e->frame_mode != FULL_FRAME || e->reporting || !validation_last_use_shape(op)) return false;
    Storage src = e->function->storage[op->a], dst = e->function->storage[op->dst];
    return src.text_home == TEXT_HOME_OWNED && src.unique_owner &&
           dst.text_home == TEXT_HOME_OWNED && dst.unique_owner;
}

static Instruction *operation(Encoder *e, Instruction *op) {
    if (!e->coverage) {
        if (empty_duty_pair(op)) return op->next;
        Instruction *forward = forwarded_product_finish(e, op);
        if (!forward) forward = forwarded_register_finish(e, op);
        bool transfer = last_copy(e, op) || last_slice(e, op) || last_repeat(e, op) || last_validation(e, op);
        emit_operation(e, op, transfer);
        return forward ? forward : transfer ? op->next : op;
    }
    bool unique = false;
    if ((op->op == COPY || op->op == TEXT_REPEAT || op->op == STRING_OP) &&
        op->dst > 0 && op->dst < e->function->slots && op->a > 0 && op->a < e->function->slots) {
        Storage home = e->function->storage[op->dst];
        unique = (home.unique_owner && (home.text_home == TEXT_HOME_OWNED ||
                 (op->op == COPY && home.list_home && !home.borrowed_list && !home.slice_home))) ||
                 (op->op == COPY && home.header_list_home && !home.header_list_alias);
    }
    bool transfer = unique && (last_copy(e, op) || last_repeat(e, op) || last_validation(e, op));
    Instruction *active = cover_before(e, op);
    emit_operation(e, active, transfer);
    cover_after(e, op);
    return op;
}

static void cold_paths(Encoder *e) {
    for (Cold *c = e->cold; c; c = c->next) {
        Instruction *op = c->op;
        e->encoding = op->encoding;
        mark(e, &c->start);
        if (c->upper_dirty) zero_upper(e, op, "on slow path");
        if (c->reason) signal_failure(e, op, c->reason);
        else {
            location(e, op->token);
            address(e, SI, op->dst);
            load_scalar(e, DX, op->a);
            if (op->op == SET || op->op == ROW_SET) {
                load_scalar(e, CX, op->b);
                runtime_context(e, op);
                load_constant(e, 8, (unsigned)op->imm);
                invoke_helper(e, op, e->function->storage[op->dst].slice_home ? rt_set_slice :
                                      e->function->storage[op->dst].list_home ? rt_set_packed :
                                     op->op == ROW_SET ? rt_rows_set_bits :
                                     op->imm & STREAM_STORE ? rt_stream_bits : rt_set_bits);
            } else {
                runtime_context(e, op);
                load_constant(e, CX, (unsigned)op->imm);
                invoke_helper(e, op, e->function->storage[op->dst].slice_home ? rt_push_slice :
                                      e->function->storage[op->dst].unique_owner ? rt_push_unique_packed :
                                      e->function->storage[op->dst].list_home ? rt_push_packed : rt_push_bits);
            }
            check(e, op->target);
            branch(e, 0, &c->resume);
        }
    }
    e->cold = NULL;
}

static void clear_upper(Encoder *e, Instruction *op) {
    if (e->upper_dirty && op->next && op->next->profile != op->profile) {
        e->features |= ISA_AVX;
        zero_upper(e, op, "at target boundary");
    }
}

static Instruction *profile_operations(Encoder *e, Instruction *op) {
    unsigned original = e->cpu, required = e->features;
    uint8_t profile = op->profile;
    bool guarded = profile & PROFILE_GUARDED;
    e->profile = !guarded && original == 1 ? PROFILE_DEFAULT : profile;
    e->cpu = profile_level(e->profile);
    e->features = 0;
    do {
        op = operation(e, op);
        if (!op->next || op->next->profile != profile) break;
        op = op->next;
    } while (true);
    clear_upper(e, op);
    if (e->features & ~profile_features(e->profile))
        error(op->token, "instruction unavailable in CPU variant %s", profile_text(op->profile));
    if (!guarded) required |= e->features;
    e->features = required;
    e->cpu = original;
    e->profile = 0;
    return op;
}

static void operations(Encoder *e, Instance *i) {
    for (Instruction *op = cover_order(i, e->coverage); op; op = op->next) {
        if (op->profile) op = profile_operations(e, op);
        else {
            op = operation(e, op);
            clear_upper(e, op);
        }
    }
}

void upper_report(Program *program, Instance *instance) {
    Instance *i = native_body(instance);
    for (Instruction *op = i->first; op; op = op->next) {
        if (!vector_op(op) || vector_bytes(op->imm & 255) < 32) continue;
        Encoder e = {.cpu = program->library ? 1 : program->cpu, .function = i,
                     .frame_base = uses_pin(i, PIN_BX) ? SP : BX, .reporting = true,
                     .word_tasks = program->task_word_packets, .typed_thread_results = program->typed_thread_results};
        e.frame_mode = native_frame(i);
        if (e.frame_mode >= BORROWED_ARGUMENTS) e.frame_base = SP;
        operations(&e, i);
        for (Cold *c = e.cold; c; c = c->next)
            if (c->upper_dirty) zero_upper(&e, c->op, "on slow path");
        return;
    }
}

static void account_stack(Encoder *e, unsigned budget, bool enter) {
    if (e->threaded || uses_pin(e->function, PIN_STATE)) fatal("invalid accounted stack frame");
    // R12 points to State. The entry leaf guard established nonoverflow;
    // every exit restores exactly this charge before returning to the caller.
    encode(e, 0x49, 0x81, enter ? 0x44 : 0x6c, 0x24, STACK_OFFSET);
    word(e, budget);
}

static void typed_register_homes(Encoder *e, Instance *i) {
    unsigned incoming[] = {DX, CX}, target[] = {0, 0};
    uint64_t pairs = typed_pair_arguments(i);
    for (int j = 1; j <= i->arguments; ++j) {
        Storage slot = i->storage[j];
        size_t word = typed_argument_packet_word(pairs, (size_t)j - 1);
        if (word >= i->typed_register_arguments) fatal("invalid typed register home");
        unsigned src = incoming[word];
        if (typed_list_argument(i, j - 1) || typed_text_span_argument(i, j - 1) || typed_owner_pair_argument(i,j-1)) {
            frame_access(e, 0x89, src, displacement(e, j));
            if (!typed_fixed_argument(i, j - 1)) {
                if (word + 1 >= i->typed_register_arguments) fatal("invalid typed register span");
                frame_access(e, 0x89, incoming[word + 1], displacement(e, j) + sizeof(uint64_t));
                target[word + 1] = slot.length_reg;
            }
        } else {
            if (slot.reg == IMMEDIATE) fatal("invalid typed argument register");
            if (slot.offset || slot.zero_offset) frame_access(e, 0x89, src, displacement(e, j));
            target[word] = slot.reg;
        }
    }
    // Store all memory homes before overwriting either incoming register.
    // Then perform a simultaneous register move, including a two-cycle.
    PacketScalarOrder order = packet_register_order(target[0], target[1], DX, CX);
    if (order == SCALAR_SWAP) {
        move_scalar(e, AX, DX, false);
        move_scalar(e, DX, CX, false);
        move_scalar(e, CX, AX, false);
    } else if (order == SCALAR_CX_FIRST) {
        move_scalar(e, target[1], CX, false);
        move_scalar(e, CX, DX, false);
    } else {
        if (target[0]) move_scalar(e, target[0], DX, false);
        if (target[1]) move_scalar(e, target[1], CX, false);
    }
}

// RDX/RCX carry the input and the result pointer/count. Only caller
// scratch registers are used. The existing guard retains the declared
// bound, but no frame or result-buffer address needs to be materialized.
static void constant_span_leaf(Encoder *e, ConstantSpanLeaf plan, unsigned budget) {
    if (!e->function->static_stack) leaf_guard(e, budget);
    if (plan.sliced) {
        if (!plan.lo) plan.flags |= OMIT_START;
        if (plan.flags & OMIT_START) {
            if (!(plan.flags & OMIT_END)) {
                load_constant(e, AX, plan.hi);
                encode(e, 0x48, 0x39, 0xc8);       // cmp rax, rcx
                encode(e, 0x48, 0x0f, 0x47, 0xc1); // cmova rax, rcx
                move_scalar(e, CX, AX, false);
            }
        } else {
            load_constant(e, AX, plan.lo);
            encode(e, 0x48, 0x39, 0xc8);
            encode(e, 0x48, 0x0f, 0x47, 0xc1);
            if (plan.flags & OMIT_END) {
                encode(e, 0x48, 0x29, 0xc1); // sub rcx, rax
                Label *empty = allocate(sizeof(Label));
                branch(e, 0x84, empty);
                encode(e, 0x48, 0x8d, 0x14, (__builtin_ctz(plan.width) << 6) | 2);
                mark(e, empty);
            } else {
                load_constant(e, SI, plan.hi);
                encode(e, 0x48, 0x39, 0xce);
                encode(e, 0x48, 0x0f, 0x47, 0xf1);
                encode(e, 0x48, 0x29, 0xc6); // sub rsi, rax
                Label *empty = allocate(sizeof(Label)), *done = allocate(sizeof(Label));
                branch(e, 0x86, empty);
                encode(e, 0x48, 0x8d, 0x14, (__builtin_ctz(plan.width) << 6) | 2);
                move_scalar(e, CX, SI, false);
                branch(e, 0, done);
                mark(e, empty);
                load_constant(e, CX, 0);
                mark(e, done);
            }
        }
    }
    encode(e, 0x8b, 0x07, 0xc3); // mov eax,[rdi]; ret
}

static void function(Encoder *e, Instance *i) {
    e->function = i;
    e->encoding = i->function->optimize_size ? ENCODE_SHORT : 0;
    e->frame_mode = e->coverage ? FULL_FRAME : native_frame(i);
    bool leaf = e->frame_mode != FULL_FRAME;
    bool accounted = e->frame_mode == ACCOUNTED_SPILLS && !i->static_stack;
    bool borrow = e->frame_mode >= BORROWED_ARGUMENTS;
    e->frame_base = borrow || uses_pin(i, PIN_BX) ? SP : BX;
    unsigned frame = e->frame_mode == BORROWED_ARGUMENTS ? 0 : i->frame_bytes;
    unsigned budget = frame_size(i);
    Function *f = i->function;
    Limits limits = {
        .heap = f->heap ? f->heap_limit : UINT32_MAX,
        .stack = f->stack ? f->stack_limit : MAX_STACK,
        .depth = f->recursion ? f->depth_limit : UINT32_MAX,
        .depth_reason = f->reason_mask & (1u << E_DEEP) ? E_DEEP : P_DEPTH
    };
    if (budget > MAX_STACK) error(f->name, "frame exceeds native stack budget");
    ConstantSpanLeaf span;
    if (e->frame_mode == LEAF_SPILLS && constant_span_leaf_plan(i, &span)) {
        constant_span_leaf(e, span, budget);
        return;
    }
    Label *done = leaf ? NULL : allocate(sizeof(Label));
    e->leave = allocate(sizeof(Label));
    e->status_leave = NULL;
    if (leaf && !i->static_stack) leaf_guard(e, budget);
    if (i->tail_slots) {
        size_t first = e->code.size;
        if (i->tail_outcomes) {
            // The original R8/R9 payload destinations remain in their
            // native ABI registers; the seventh C argument is capacity.
            byte(e, 0x68);
            word(e, i->tail_slots | ((unsigned)__builtin_popcountll(i->tail_text_cells) << 16) |
                   ((unsigned)__builtin_popcountll(i->tail_list_cells)<<24));
            encode(e, 0x48, 0x8d, 0x0d, 10, 0, 0, 0, 0xe8);
            runtime_reference(e, i->tail_collection_packet && (i->tail_text_cells || i->tail_list_cells) ?
                rt_native_collection_outcome_tail_begin : i->tail_text_cells ?
                rt_native_text_outcome_tail_begin : rt_native_outcome_tail_begin);
            encode(e, 0x48, 0x83, 0xc4, 8, 0xc3);
        } else {
            encode(e, 0x41, 0xb8);
            word(e, i->tail_slots);
            encode(e, 0x48, 0x8d, 0x0d, 5, 0, 0, 0, 0xe9);
            runtime_reference(e, i->typed_plain_packet ? rt_word_tail_begin : rt_tail_begin);
        }
        if (e->code.size - first != tail_prefix(i)) fatal("invalid tail entry offset");
    }
    if (saved_frame_base(i)) byte(e, 0x53);
    if (!leaf_state_in_di(i)) encode(e, 0x41, 0x54);
    if (saved_result_register(i, leaf)) encode(e, 0x41, 0x55);
    if (i->saved >= 1) byte(e, 0x55);
    if (i->saved >= 2) encode(e, 0x41, 0x56);
    if (i->saved >= 3) encode(e, 0x41, 0x57);
    unsigned header = e->frame_mode == BORROWED_ARGUMENTS ? 0 : frame_header(i, leaf);
    if (!leaf_state_in_di(i)) encode(e, 0x49, 0x89, 0xfc);
    if (!i->typed_register_result && !i->typed_register_span_result && !i->outcome_leaf) encode(e, 0x49, 0x89, 0xf5);
    if (i->arguments && !i->typed_register_arguments) encode(e, 0x48, 0x89, 0xd3);
    if (accounted) account_stack(e, budget, true);
    if (!leaf) {
        load_constant(e, SI, budget);
        adjust_frame(e, header, true);
        if (typed_outcome_indirect(i)) {
            if (i->tail_slots && !i->tail_outcomes) fatal("typed outcome cannot use a legacy tail frame");
            encode(e, 0x4c, 0x89);
            address_bytes(e, SP, 8, FRAME_HEADER);
        }
        if (i->tail_slots) {
            encode(e, 0x48, 0x89);
            address_bytes(e, SP, CX, tail_exchange_offset(i));
        }
        if (i->diagnostic_result_stride) {
            encode(e, 0x4c, 0x89);
            address_bytes(e, SP, 9, FRAME_HEADER + (typed_outcome_indirect(i) ? 16 : 0));
        }
        encode(e, 0x48, 0x89, 0xe2);
        if (f->heap || f->stack || f->recursion) {
            encode(e, 0x48, 0x8d, 0x0d);
            patch(e)->data = e->data.size;
            append(&e->data, &limits, sizeof(limits));
            helper(e, rt_reserve);
        } else helper(e, rt_reserve_default);
        check(e, done);
    }
    adjust_frame(e, leaf ? frame + header : frame, true);
    if (!borrow && i->arguments && !i->typed_register_arguments) encode(e, 0x48, 0x89, 0xde);
    if (frame && e->frame_base == BX) encode(e, 0x48, 0x89, 0xe3);
    _Static_assert(SLOT_SIZE == 32, "two 16-byte stores per frame slot");
    unsigned text_slots = i->whole_slots + i->unique_whole_slots + i->static_text_slots + 2 * (i->packed_slots + i->view_list_slots + i->unique_packed_slots + i->header_list_slots + i->nested_list_slots + i->owned_text_table_slots) + i->borrowed_span_words;
    if (leaf) {
        if (!borrow && i->arguments && !i->typed_arguments) {
            frame_access(e, 0x8d, DI, SLOT_SIZE);
            load_constant(e, CX, i->arguments * (SLOT_SIZE / 8));
            encode(e, 0xf3, 0x48, 0xa5);
        }
    } else if (!i->arguments && i->full_slots == 1 && !text_slots && !f->optimize_size) {
        encode(e, 0x0f, 0x57, 0xc0, 0x0f, 0x11);
        frame_bytes(e, 0, 0);
        encode(e, 0x0f, 0x11);
        frame_bytes(e, 0, 16);
    } else if (i->full_slots || text_slots) {
        encode(e, 0x48, 0x89, 0xe7);
        if (i->arguments && !i->typed_arguments) {
            load_constant(e, DX, i->arguments);
            load_constant(e, CX, i->full_slots);
            if (i->tail_slots) {
                frame_access(e, 0x8b, 8, i->frame_bytes + tail_exchange_offset(i));
                helper(e, rt_tail_enter);
            } else helper(e, i->receiver_result ? rt_take_arguments : rt_enter);
            if (text_slots) {
                frame_access(e, 0x8d, DI, (unsigned)whole_slot_offset(i->full_slots, 0));
                load_constant(e, AX, 0);
                load_constant(e, CX, text_slots);
                encode(e, 0xf3, 0x48, 0xab);
            }
        } else {
            load_constant(e, AX, 0);
            load_constant(e, CX, frame_zero_words(i->full_slots, text_slots));
            encode(e, 0xf3, 0x48, 0xab);
        }
    }
    if (i->arrays) {
        for (Instruction *op = i->first; op; op = op->next) {
            if (op->op != ARRAY_STORAGE || (op->imm & PACK_OWNED) || i->storage[op->dst].fixed_array) continue;
            frame_access(e, 0xc7, 0, op->scratch + ALLOCATION_ALIGNMENT - ALLOCATION_HEADER);
            word(e, 0);
        }
    }
    if (uses_pin(i, PIN_STATE)) frame_access(e, 0x89, 12, frame - 16);
    if (uses_pin(i, PIN_RESULT)) frame_access(e, 0x89, 13, frame - 8);
    if (i->typed_register_arguments) typed_register_homes(e, i);
    else for (int j = 1; j <= i->arguments; ++j) {
        Storage slot = i->storage[j];
        unsigned reg = slot.reg;
        if (i->typed_arguments) {
            if (e->frame_mode == TYPED_BORROWED_SPILLS && typed_text_argument(i, j - 1)) continue;
            unsigned base = e->frame_mode == TYPED_BORROWED_SPILLS ? BX : SI;
            unsigned offset = (unsigned)typed_argument_packet_offset(typed_pair_arguments(i), (size_t)j - 1);
            if (typed_text_take_argument(i, j - 1)) {
                if (slot.text_home != TEXT_HOME_OWNED || !slot.unique_owner)
                    fatal("taken text parameter escaped its native owner home");
                // Enter succeeded; move one header pointer. On entry
                // failure the caller still owns its independent value.
                encode(e, 0x48, 0x8b);
                address_bytes(e, base, AX, offset);
                encode(e, 0x48, 0x8b, 0x10);
                frame_access(e, 0x89, DX, displacement(e, j));
                encode(e, 0x31, 0xd2);
                encode(e, 0x48, 0x89, 0x10);
                continue;
            }
            if (typed_list_take_argument(i, j - 1)) {
                if (!slot.list_home || !slot.unique_owner || slot.borrowed_list || slot.slice_home)
                    fatal("taken list parameter escaped its native owner home");
                // Frame entry succeeded. Take the independent caller
                // temporary, leaving its scheduled cleanup an empty home.
                encode(e, 0x48, 0x8b);
                address_bytes(e, base, AX, offset);
                encode(e, 0x48, 0x8b, 0x10);
                encode(e, 0x48, 0x8b, 0x48, 8);
                frame_access(e, 0x89, DX, displacement(e, j));
                frame_access(e, 0x89, CX, displacement(e, j) + sizeof(uint64_t));
                encode(e, 0x31, 0xd2);
                encode(e, 0x48, 0x89, 0x10);
                encode(e, 0x48, 0x89, 0x50, 8);
                if (slot.length_reg) move_scalar(e, slot.length_reg, CX, false);
                continue;
            }
            if (typed_list_argument(i, j - 1) || typed_text_span_argument(i, j - 1) || typed_owner_pair_argument(i,j-1)) {
                encode(e, 0x48, 0x8b);
                address_bytes(e, base, AX, offset);
                frame_access(e, 0x89, AX, displacement(e, j));
                if (typed_fixed_argument(i, j - 1)) continue;
                encode(e, 0x48, 0x8b);
                address_bytes(e, base, AX, offset + sizeof(uint64_t));
                frame_access(e, 0x89, AX, displacement(e, j) + sizeof(uint64_t));
                if (slot.length_reg) move_scalar(e, slot.length_reg, AX, false);
                continue;
            }
            bool memory = slot.offset || slot.zero_offset;
            if (!reg && !memory) continue;
            if (reg == IMMEDIATE) fatal("invalid typed argument register");
            unsigned target = memory ? AX : reg;
            encode(e, target >= 8 ? 0x4c : 0x48, 0x8b);
            address_bytes(e, base, target, offset);
            if (memory) frame_access(e, 0x89, AX, displacement(e, j));
            if (reg && memory) move_scalar(e, reg, AX, false);
        } else {
            if (!reg) continue;
            frame_access(e, 0x8b, reg, displacement(e, j));
        }
    }
    if (typed_outcome_frame(i)) store_outcome_tag(e, 0);
    if (i->diagnostic_stride) initialize_diagnostic_destination(e);
    if (e->coverage) cover_entry(e);
    operations(e, i);
    mark(e, e->leave);
    if (leaf) {
        if (!i->outcome_leaf) state_operand(e, 0x8b, AX, 0);
        if (e->status_leave) mark(e, e->status_leave);
        if (accounted) account_stack(e, budget, false);
    } else {
        context(e);
        e->encoding = f->optimize_size ? ENCODE_SHORT : 0;
        if (e->cleanup && i->unique_whole_slots) {
            Label *clean = allocate(sizeof(Label));
            state_operand(e, 0x8b, AX, 0);
            encode(e, 0x85, 0xc0);
            branch(e, 0x84, clean);
            load_constant(e, SI, 0);
            helper(e, rt_unwind);
            mark(e, clean);
            context(e);
            e->cleanup = false;
        }
        if (i->unique_packed_slots) {
            unsigned offset = (unsigned)packed_slot_offset(i->full_slots, i->whole_slots, i->packed_slots + i->view_list_slots);
            bool owned_rows=false;
            if (i->row_plan) for (int j=i->arguments+1;j<i->slots;++j)
                owned_rows |= unique_row_home(i->row_plan[j]) && native_row_owns_headers(native_row_layout(i->row_plan[j]));
            if (!owned_rows) {
                frame_access(e, 0x8d, DI, offset);
                load_constant(e, SI, i->unique_packed_slots);
                helper(e, rt_release_unique_packed_frame);
            } else {
                unsigned end=offset+2*WHOLE_SLOT_SIZE*i->unique_packed_slots;
                for (int j=1;j<i->slots;++j) {
                    Storage home=i->storage[j];
                    bool grouped=(home.list_home && home.unique_owner) || (home.view_list_home && home.view_list_unique) ||
                        (home.header_list_home && home.header_list_static && !home.header_list_alias);
                    if (!grouped || home.offset<offset || home.offset>=end ||
                        native_table_owns_text(home) || native_nested_list_home(home)) continue;
                    address(e,DI,j);
                    if (unique_row_home(i->row_plan[j]) && native_row_owns_headers(native_row_layout(i->row_plan[j]))) {
                        row_literal_data(e,i->row_plan[j].row_layout);
                        move_scalar(e,SI,DX,false);
                        helper(e,native_nested_header_home(i->row_plan[j]) ? rt_drop_nested_header_rows :
                            native_recursive_row_layout(native_row_layout(i->row_plan[j])) ? rt_drop_recursive_rows : rt_drop_native_header_rows);
                    } else helper(e,rt_drop_unique_packed);
                }
            }
            context(e);
        }
        if (i->header_list_slots) {
            bool patterned=false;
            for (int j=i->arguments+1;j<i->slots;++j) {
                Storage home=i->storage[j];
                patterned |= home.header_list_home && !home.header_list_static && !home.header_list_alias && home.header_literal;
            }
            if (!patterned) {
                unsigned offset = (unsigned)packed_slot_offset(i->full_slots, i->whole_slots,
                    i->packed_slots + i->view_list_slots + i->unique_packed_slots);
                frame_access(e, 0x8d, DI, offset);
                load_constant(e, SI, i->header_list_slots);
                helper(e, rt_release_header_list_frame);
            } else for (int j=i->arguments+1;j<i->slots;++j) {
                Storage home=i->storage[j];
                if (!home.header_list_home || home.header_list_static || home.header_list_alias) continue;
                address(e,DI,j);
                if (home.header_literal) {
                    load_constant(e,SI,home.header_literal-1);
                    helper(e,rt_drop_header_list_except);
                } else helper(e,rt_drop_header_list);
            }
            context(e);
        }
        if (i->nested_list_slots) {
            unsigned offset = (unsigned)packed_slot_offset(i->full_slots, i->whole_slots,
                i->packed_slots + i->view_list_slots + i->unique_packed_slots + i->header_list_slots);
            frame_access(e, 0x8d, DI, offset);
            load_constant(e, SI, i->nested_list_slots);
            helper(e, rt_release_nested_list_frame);
            context(e);
        }
        if (i->owned_text_table_slots) {
            for (int j = i->arguments + 1; j < i->slots; ++j) {
                Storage slot = i->storage[j];
                if (!native_table_owns_text(slot) || slot.borrowed_list) continue;
                frame_access(e, 0x8d, DI, displacement(e, j));
                load_constant(e, SI, native_table_home(slot));
                helper(e, native_table_owned_items(slot) ? rt_drop_native_owned_item_table : rt_drop_native_owned_text_table);
            }
            context(e);
        }
        bool unique_only = i->unique_whole_slots && !i->full_slots && !i->whole_slots &&
                           !i->packed_slots && !i->view_list_slots;
        unsigned unique_offset = (unsigned)whole_slot_offset(i->full_slots,
            i->whole_slots + 2 * (i->packed_slots + i->view_list_slots + i->unique_packed_slots + i->header_list_slots + i->nested_list_slots + i->owned_text_table_slots));
        if (i->unique_whole_slots && !unique_only) {
            frame_access(e, 0x8d, DI, unique_offset);
            load_constant(e, SI, i->unique_whole_slots);
            helper(e, rt_release_unique_whole_frame);
            context(e);
        }
        if (i->view_list_slots) {
            encode(e, 0x48, 0x89, e->frame_base == SP ? 0xe6 : 0xde);
            load_constant(e, DX, i->full_slots);
            if (!e->cleanup && !i->packed_slots) {
                if (i->whole_slots) {
                    load_constant(e, CX, i->whole_slots);
                    load_constant(e, 8, i->view_list_slots);
                    helper(e, rt_leave_view_lists_whole);
                } else {
                    load_constant(e, CX, i->view_list_slots);
                    helper(e, rt_leave_view_lists_plain);
                }
            } else {
                load_constant(e, CX, i->whole_slots);
                load_constant(e, 8, i->packed_slots);
                load_constant(e, 9, i->view_list_slots);
                helper(e, rt_leave_view_lists);
            }
        } else if (i->packed_slots) {
            encode(e, 0x48, 0x89, e->frame_base == SP ? 0xe6 : 0xde);
            if (!i->full_slots) {
                if (e->cleanup || (i->arguments && !i->typed_arguments)) fatal("invalid descriptor-free list frame");
                load_constant(e, DX, i->whole_slots);
                load_constant(e, CX, i->packed_slots);
                helper(e, rt_leave_packed_only);
            } else {
                load_constant(e, DX, i->full_slots);
                load_constant(e, CX, i->whole_slots);
                load_constant(e, 8, i->packed_slots);
                helper(e, e->cleanup ? rt_leave_packed : rt_leave_packed_plain);
            }
        } else if (!i->full_slots) {
            if (e->cleanup || (i->arguments && !i->typed_arguments)) fatal("invalid descriptor-free frame");
            if (unique_only) {
                frame_access(e, 0x8d, SI, unique_offset);
                load_constant(e, DX, i->unique_whole_slots);
                helper(e, rt_leave_unique_owned);
            } else if (i->whole_slots) {
                encode(e, 0x48, 0x89, e->frame_base == SP ? 0xe6 : 0xde);
                load_constant(e, DX, i->whole_slots);
                helper(e, rt_leave_owned);
            } else helper(e, rt_leave_empty);
        } else {
            encode(e, 0x48, 0x89, e->frame_base == SP ? 0xe6 : 0xde);
            load_constant(e, DX, i->full_slots);
            if (i->whole_slots) {
                load_constant(e, CX, i->whole_slots);
                helper(e, e->cleanup ? rt_leave_whole : rt_leave_whole_plain);
            } else helper(e, e->cleanup ? rt_leave : rt_leave_plain);
        }
        if (i->diagnostic_result_stride) {
            Label *ready = allocate(sizeof(Label));
            encode(e, 0x85, 0xc0);
            branch(e, 0x84, ready);
            context(e);
            frame_access(e, 0x8b, SI, i->frame_bytes + FRAME_HEADER + (typed_outcome_indirect(i) ? 16 : 0));
            helper(e, rt_native_diagnostics_transfer);
            if (typed_outcome_return(i)) remap_native_diagnostic(e, NULL);
            mark(e, ready);
        }
        typed_outcome_exit(e, i);
        if ((i->typed_plain_packet || i->native_frame_register_result) && i->typed_register_result)
            encode(e, 0x4c, 0x89, 0xea); // mov rdx, r13
    }
    adjust_frame(e, leaf ? frame + header : frame, false);
    if (!leaf) {
        mark(e, done);
        adjust_frame(e, header, false);
    }
    restore_registers(e, i);
    byte(e, 0xc3);
    cold_paths(e);
    if (e->leaf_failure) {
        mark(e, e->leaf_failure);
        if (accounted) account_stack(e, budget, false);
        context(e);
        adjust_frame(e, frame + header, false);
        restore_registers(e, i);
        byte(e, 0xe9);
        runtime_reference(e, rt_fail_code);
    }
    emit_native_cleanup_thunks(e);
    if (e->coverage) cover_exits(e);
}

enum { PATCH_DATA, PATCH_HELPER, PATCH_CALL };

static bool restore_fragment(Encoder *part, Instance *i) {
    if (i->diagnostic_stride || i->native_cleanup_entry || i->tail_outcomes) return false;
    if (!i->reuse || !i->reuse->code.size) return false;
    Reader r = reader(i->reuse->code);
    if (read_number(&r, 7) != (unsigned)(part->scalar | (part->tagged << 1) | (part->compact_call << 2))) return false;
    unsigned alignment = (unsigned)read_number(&r, 64);
    if (alignment && alignment != 16 && alignment != 32 && alignment != 64) return false;
    Buffer code = read_blob(&r);
    Buffer data = read_blob(&r);
    unsigned features = (unsigned)read_number(&r, ISA_ALL);
    if (r.invalid || !code.size || (r.left && code.size < 4) || (features & ~ISA_ALL) ||
        (features & ~profile_features(part->cpu))) return false;
    Instance *body = native_body(i);
    Instruction *order = body->no_calls ? NULL : native_order(body);
    size_t count = 0;
    for (Instruction *op = order; op; op = op->next) if (op->callee || op->op == ACQUIRE) ++count;
    Instruction **calls = count ? allocate(count * sizeof(*calls)) : NULL;
    size_t next = 0;
    for (Instruction *op = order; op; op = op->next) {
        if ((op->op == ACQUIRE && op->resource->cleanup) || (op->callee && op->op != THREAD_JOIN && op->op != TASK_AWAIT))
            calls[next++] = op;
    }
    Patch *head = NULL, **tail = &head;
    while (r.left && !r.invalid) {
        Patch *p = allocate(sizeof(Patch));
        p->offset = read_number(&r, code.size - 4);
        unsigned kind = (unsigned)read_number(&r, PATCH_CALL);
        if (kind == PATCH_CALL) {
            if (!next) return false;
            Instruction *op = calls[--next];
            p->instance = op->op == ACQUIRE ? op->resource->cleanup : op->callee;
            if (!part->scalar && op->tail == TAIL_CALL && p->instance->tail_slots) p->data = tail_prefix(p->instance);
        } else if (kind == PATCH_HELPER) {
            p->helper = true;
            p->data = read_number(&r, RT_COUNT - 1);
            const RuntimeImage *image = runtime_image(part);
            if (!p->data || !image->helpers[p->data] ||
                (part->cpu >= 3 && image->avx2[p->data] && !(features & ISA_AVX2))) return false;
        } else {
            if (!data.size) return false;
            p->data = read_number(&r, data.size - 1);
        }
        *tail = p;
        tail = &p->next;
    }
    if (!finished(&r) || next) return false;
    part->code = code;
    part->data = data;
    part->features = features;
    part->alignment = alignment;
    part->patches = head;
    i->reused_code = true;
    return true;
}

static void save_fragment(Encoder *part, Instance *i) {
    if (!i->reuse || part->tables || part->data.size + part->code.size > (16u << 20)) return;
    Buffer b = {0};
    put_number(&b, part->scalar | (part->tagged << 1) | (part->compact_call << 2));
    put_number(&b, part->alignment);
    put_blob(&b, part->code.data, part->code.size);
    put_blob(&b, part->data.data, part->data.size);
    put_number(&b, part->features);
    for (Patch *p = part->patches; p; p = p->next) {
        if (p->label || p->short_jump || p->global) return;
        put_number(&b, p->offset);
        put_number(&b, p->instance ? PATCH_CALL : p->helper ? PATCH_HELPER : PATCH_DATA);
        if (!p->instance) put_number(&b, p->data);
    }
    i->reuse->code = b;
}

static void encode_instance(Program *p, Instance *i) {
    if (!i->retained) return;
    uint64_t started = p->timings ? nanos() : 0;
    Encoder *part = allocate(sizeof(Encoder));
    i->fragment = part;
    part->cpu = p->library ? 1 : p->cpu;
    part->compact_call = !p->scalar_image && i->compact_call;
    part->scalar = p->scalar_image || part->compact_call || (p->exports && p->exports[i->ordinal].scalar);
    part->tagged = part->scalar && i->exported && export_outcomes(i->function);
    part->scalar_input_offset = p->scalar_input_offset;
    if (p->coverage) part->coverage = cover_plan(p->coverage, i);
    part->threaded = p->threaded;
    part->word_tasks = p->task_word_packets;
    part->typed_thread_results = p->typed_thread_results;
    part->numa = p->numa;
    part->plain_typed_catches = p->plain_typed_catches;
    part->reason_span_mode=p->reason_span_mode;
    part->auto_text = !p->explicit_target && part->cpu >= 3;
    Instance *body = native_body(i);
    if (part->auto_text) {
        for (Instruction *op = body->first; op; op = op->next) {
            if (op->inactive || op->profile || op->narrow || !text_kernel(op)) continue;
            i->reads_cpu |= DETECT_DISPATCH;
            break;
        }
    }
    if (!part->coverage && !i->function->trial && !sim_threads(i) && restore_fragment(part, i)) {
        if (started) i->encoding_ns = nanos() - started;
        return;
    }
    if (i->thread_entry) {
        bool simulated = sim_threads(i) != 0;
        thread_slot(part, simulated ? (p->has_native_task_outcomes ? rt_sim_native_start : rt_sim_start) :
                    p->typed_thread_results ? (p->native_thread_words ? rt_thread_start_typed_words : rt_thread_start_typed) :
                    (p->native_thread_words ? rt_thread_start_words : rt_thread_start), THREAD_SPAWN_OFFSET);
        thread_slot(part, simulated ? (p->has_native_task_outcomes ? rt_sim_native_join : rt_sim_join) :
                    p->typed_thread_results ? (p->native_thread_words ? rt_thread_join_typed_words : rt_thread_join_typed) :
                    (p->native_thread_words ? rt_thread_join_words : rt_thread_join), THREAD_JOIN_OFFSET);
    }
    if (part->scalar) scalar_function(part, body);
    else function(part, body);
    JumpTable *tables = part->jumps;
    resolve_branches(part);
    if (p->listing && tables) check_jump_tables(part, tables);
    if (!part->coverage && !i->function->trial && !sim_threads(i) && !i->diagnostic_stride && !i->native_cleanup_entry)
        save_fragment(part, i);
    if (started) i->encoding_ns = nanos() - started;
}

static void join(Encoder *e, Instance *i) {
    Encoder *part = i->fragment;
    if (part->alignment) padding(&e->code, part->alignment);
    else if (!i->function->optimize_size && !i->function->section) padding(&e->code, 16);
    if (part->data.size) padding(&e->data, 8);
    i->address = e->code.size;
    e->footprint->instructions += part->code.size;
    for (Patch *fix = part->patches; fix; fix = fix->next) {
        Patch *out = allocate(sizeof(Patch));
        *out = *fix;
        out->offset += e->code.size;
        if (!out->helper && !out->instance && !out->global) out->data += e->data.size;
        out->next = e->patches;
        e->patches = out;
    }
    for (Table *table = part->tables; table; table = table->next) {
        Table *out = allocate(sizeof(Table));
        *out = *table;
        out->offset += e->data.size;
        out->next = e->tables;
        e->tables = out;
    }
    append(&e->code, part->code.data, part->code.size);
    append(&e->data, part->data.data, part->data.size);
}

static uint64_t mix(uint64_t hash, uint64_t word_value) {
    return (hash ^ word_value) * UINT64_C(0x9e3779b185ebca87);
}

static uint64_t contents(uint64_t hash, Buffer b) {
    size_t n = 0;
    while (n + sizeof(uint64_t) <= b.size) {
        uint64_t word_value;
        memcpy(&word_value, b.data + n, sizeof(word_value));
        hash = mix(hash, word_value);
        n += sizeof(word_value);
    }
    while (n < b.size) hash = mix(hash, b.data[n++]);
    return mix(hash, b.size);
}

static uint64_t fragment_hash(Encoder *part) {
    uint64_t h = contents(contents(part->features, part->code), part->data);
    for (Patch *p = part->patches; p; p = p->next) {
        h = mix(h, p->offset);
        h = mix(h, p->instance ? (uintptr_t)p->instance : p->data * 4 + 2 * p->global + p->helper);
    }
    return h ^ (h >> 32);
}

static bool identical(Encoder *a, Encoder *b) {
    if (a->features != b->features || a->alignment != b->alignment ||
        a->code.size != b->code.size || a->data.size != b->data.size ||
        memcmp(a->code.data, b->code.data, a->code.size) ||
        (a->data.size && memcmp(a->data.data, b->data.data, a->data.size))) return false;
    Patch *x = a->patches, *y = b->patches;
    while (x && y) {
        if (x->offset != y->offset || x->instance != y->instance ||
            x->helper != y->helper || x->global != y->global || x->data != y->data) return false;
        x = x->next;
        y = y->next;
    }
    return !x && !y;
}

static Function *placement_key(Function *f) {
    return f->placement || f->section ? f : NULL;
}

static Instance *equivalent(Instance **entries, size_t mask, Instance *i) {
    Encoder *part = i->fragment;
    if (part->tables || i->recursive || i->function->recursion) return NULL;
    Function *key = placement_key(i->function);
    uint64_t hash = fragment_hash(part);
    size_t at = (key ? mix(hash, key->ordinal) : hash) & mask;
    while (entries[at]) {
        Instance *prior = entries[at];
        if (key == placement_key(prior->function) && identical(prior->fragment, part)) return prior;
        at = (at + 1) & mask;
    }
    entries[at] = i;
    return NULL;
}

static void resolve_targets(Encoder *e, Program *p) {
    if (!p->cpu_tables) return;
    size_t start = e->code.size;
    e->resolve_cpu = allocate(sizeof(Label));
    mark(e, e->resolve_cpu);
    for (Dispatch *d = p->cpu_dispatches; d; d = d->next) {
        if (d->index == UINT32_MAX) continue;
        if (d->index > INT32_MAX / 8) fatal("too many CPU dispatch tables");
        encode(e, 0x48, 0x8d, 0x05);
        patch(e)->instance = d->targets[d->count - 1];
        for (size_t j = d->count - 1; j--;) {
            encode(e, 0x48, 0x8d, 0x0d);
            patch(e)->instance = d->targets[j];
            encode(e, 0xf7, 0xc6);
            word(e, profile_filter(d->targets[j]->profile));
            encode(e, 0x48, 0x0f, 0x45, 0xc1);
        }
        if (p->library) {
            encode(e, 0x48, 0x89, 0xc1, 0x31, 0xc0, 0xf0, 0x48, 0x0f, 0xb1, 0x8f);
        } else encode(e, 0x48, 0x89, 0x87);
        word(e, d->index * 8);
    }
    byte(e, 0xc3);
    for (Instance *i = p->instances; i; i = i->next) {
        Dispatch *d = i->entry_dispatch;
        if (!d || !i->reachable) continue;
        d->adapter = allocate(sizeof(Label));
        mark(e, d->adapter);
        encode(e, 0x48, 0x8b, 0x47, TARGETS_OFFSET, 0xff, 0xa0);
        word(e, d->index * 8);
    }
    e->footprint->instructions += e->code.size - start;
    list_region(p, start, e->code.size, "_resolve_cpu");
}

static Token *function_site(Function *f) {
    return f->implicit && f->body && f->body->a ? f->body->a->token : f->name;
}

static void link_instance(Program *p, Encoder *e, Instance **entries, size_t mask, Instance *i) {
    if (!i->retained) return;
    if (i->reachable) {
        e->features |= i->fragment->features;
        e->reads_cpu |= i->reads_cpu;
    }
    if (i->reused_code) ++p->encoded_hits;
    i->folded = equivalent(entries, mask, i);
    if (i->folded) {
        i->address = i->folded->address;
        p->footprint.merged += i->fragment->code.size + i->fragment->data.size;
    } else {
        join(e, i);
        if (p->listing) {
            Token *site = function_site(i->function);
            const char *name = i->function->name->text;
            list_function(p, i->address, e->code.size, name, site);
            list_data(p, e->data.size - i->fragment->data.size, e->data.size, name, site);
        }
    }
}

static bool plain_typed_catches(Program *p) {
    if (p->library || p->coverage || p->testing || p->trials || p->contexts ||
        p->has_context || p->has_tasks || p->threaded || p->cpu_regions || p->has_native_managed_outcomes) return false;
    bool typed = false;
    for (Instance *i = p->instances; i && !typed; i = i->next)
        typed = i->retained && typed_outcome_body(native_body(i));
    if (!typed) return false;
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->retained) continue;
        Instance *body = native_body(i);
        if (i->external_imports || i->external_variant || i->exported || body->resources ||
            body->needs_cleanup || body->legacy_custom_mask) return false;
        for (Instruction *op = body->first; op; op = op->next)
            if ((op->op == FAIL && !typed_outcome_payload(op) &&
                 (op->imm == E_CUSTOM || op->imm == P_CUSTOM)) ||
                op->op == ACQUIRE || op->op == ENTER_SCOPE || op->op == EXIT_SCOPE ||
                op->op == SCHED_OPEN || op->op == GROUP_ENTER || op->op == UNWIND_DUTIES)
                return false;
    }
    return true;
}

static Encoder emit_program(Program *p) {
    p->plain_typed_catches = plain_typed_catches(p);
    parallel(p, encode_instance);
    Encoder e = {.dispatches = p->dispatches, .cpu = p->library ? 1 : p->cpu, .footprint = &p->footprint,
                 .threaded = p->threaded, .numa = p->numa, .global_bytes = p->global_bytes, .word_tasks = p->task_word_packets};
    if (p->scalar_input_offset)
        e.global_bytes = p->scalar_input_offset + ((sizeof(ScalarInput) + 7u) & ~(size_t)7u);
    char *profile = p->scalar_image ? format("qs unverified x86-64-v%u", p->cpu) :
                    format("Quicksand 0.1 linux-amd64 development unverified panic=result x86-64-v%u", p->cpu);
    append(&e.data, profile, strlen(profile) + 1);
    list_data(p, 0, e.data.size, "profile", NULL);
    if (!p->library) {
        unsigned char reserved[sizeof(Elf64_Ehdr) + 4 * sizeof(Elf64_Phdr)] = {0};
        p->footprint.headers = sizeof(reserved) - (p->scalar_image + !e.global_bytes) * sizeof(Elf64_Phdr);
        append(&e.code, reserved, p->footprint.headers);
    }
    size_t capacity = 16;
    while (capacity < (size_t)p->instance_count * 2) capacity *= 2;
    Instance **entries = allocate(capacity * sizeof(*entries));
    Instance **order = link_order(p);
    size_t index = 0;
    for (CodeSection *s = p->sections ? p->sections->first : NULL; s; s = s->next) {
        padding(&e.code, s->alignment);
        s->offset = e.code.size;
        while (index < s->limit) link_instance(p, &e, entries, capacity - 1, order[index++]);
        s->size = e.code.size - s->offset;
    }
    while (index < (size_t)p->instance_count) link_instance(p, &e, entries, capacity - 1, order[index++]);
    resolve_targets(&e, p);
    return e;
}

typedef struct {
    const char *name;
    Type type;
    unsigned offset;
    uint8_t drop_kind;
    const RowLayout *row_layout;
} RootField;

static void root_fields(Buffer *fields, Type nominal, Type type, unsigned offset, int logical,
                        const char *name, bool hidden, const uint8_t *physical_modes) {
    hidden |= (type & TAINT) != 0;
    if (native_outcome_list_payload(type)) {
        RootField field = {.name = hidden ? "" : name, .type = (native_outcome_row_list(type) || nested_header_list_type(type)) ? UNKNOWN : type, .offset = offset,
                           .drop_kind = native_outcome_list_borrowed(nominal, logical) ? NATIVE_DIAGNOSTIC_DROP_NONE :
                nested_scalar_list_type(type) ? NATIVE_DIAGNOSTIC_DROP_NESTED_LIST :
                (native_header_list_type(type) && native_outcome_text_mode(nominal, logical) == OUTCOME_TEXT_OWNED) ?
                    NATIVE_DIAGNOSTIC_DROP_HEADER_LIST : NATIVE_DIAGNOSTIC_DROP_LIST};
        if (nested_header_list_type(type)) {
            field.row_layout=(const RowLayout *)native_outcome_nested_header_layout(nominal,logical);
            field.drop_kind=NATIVE_DIAGNOSTIC_DROP_HEADER_ROWS;
        } else if (native_outcome_row_list(type)) {
            const RowLayout *layout=(const RowLayout *)record(element(type))->outcome_row_layout;
            if (native_row_owns_headers(layout)) {
                field.row_layout=layout;
                field.drop_kind=NATIVE_DIAGNOSTIC_DROP_HEADER_ROWS;
            }
        }
        if (native_header_list_type(type)) {
            unsigned literal=native_outcome_header_literal(nominal,logical);
            if (literal) field.drop_kind=NATIVE_DIAGNOSTIC_DROP_LITERAL_HEADER_BASE+literal-1;
        }
        append(fields, &field, sizeof(field));
        return;
    }
    if (string(type)) {
        bool owned = (physical_modes ? physical_modes[logical] : native_outcome_text_mode(nominal, logical)) == OUTCOME_TEXT_OWNED;
        if (hidden && !owned) return;
        RootField field = {.name = hidden ? "" : name, .type = type, .offset = offset,
                           .drop_kind = owned ? NATIVE_DIAGNOSTIC_DROP_TEXT : NATIVE_DIAGNOSTIC_DROP_NONE};
        append(fields, &field, sizeof(field));
        return;
    }
    Type scalar = unit_storage(type);
    if (integer(scalar) || floating(scalar) || unqualified(scalar) == BOOL) {
        if (hidden) return;
        RootField field = {.name = name, .type = scalar, .offset = offset};
        append(fields, &field, sizeof(field));
        return;
    }
    Record *r = record(type);
    if (!r) fatal("invalid root outcome field");
    for (int j = 0; j < r->count; ++j) {
        Field f = r->fields[j];
        bool private = hidden || (f.name && private_name(f.name));
        if (private && !managed_outcome_payload(f.type)) continue;
        const char *part = f.name ? f.name->text : format("out%d", j);
        root_fields(fields, nominal, f.type, offset + native_outcome_field_offset(type, j), logical + f.offset,
                    name ? format("%s.%s", name, part) : part, private, physical_modes);
    }
}

static bool entry_typed_outcome(Instance *i) {
    return typed_outcome_return(i) || (i->entry_dispatch && i->entry_dispatch->physical_outcomes);
}

static unsigned root_diagnostic_stride(Instance *i) {
    unsigned stride = i->diagnostic_result_stride;
    if (i->entry_dispatch && i->entry_dispatch->diagnostic_stride > stride)
        stride = i->entry_dispatch->diagnostic_stride;
    return stride;
}

static unsigned root_payload_bytes(Instance *i) {
    unsigned bytes = 0;
    if (!entry_typed_outcome(i)) return 0;
    OutcomeRow row = native_outcome_result(i);
    for (size_t j = 0; j < row.count; ++j) {
        if (!row.items[j].payload) continue;
        unsigned size = native_outcome_payload_layout(row.items[j].payload).bytes;
        if (size > bytes) bytes = size;
    }
    return bytes;
}

static unsigned root_stack_extra(Instance *i) {
    unsigned stride = root_diagnostic_stride(i);
    size_t bytes = stride ? 2 * (size_t)stride :
                   (typed_outcome_indirect(i) || (i->entry_dispatch && i->entry_dispatch->physical_outcomes)) ?
                   native_diagnostic_bytes(root_payload_bytes(i)) : 0;
    if (bytes > MAX_STACK) error(i->function->name, "root native diagnostics exceed the stack ceiling");
    return (unsigned)((bytes + STACK_GRANULE - 1u) & ~(size_t)(STACK_GRANULE - 1u));
}

static Buffer native_outcome_plan_for(Instance *i, bool active, Type physical_type, unsigned physical_family, unsigned physical_variant) {
    OutcomeRow row = active ? i->outcome_active : native_outcome_result(i);
    unsigned payload = 0;
    for (size_t j = 0; j < row.count; ++j) {
        if (!row.items[j].payload) continue;
        unsigned bytes = native_outcome_payload_layout(row.items[j].payload).bytes;
        if (bytes > payload) payload = bytes;
    }
    size_t count = 0;
    for (size_t j = 0; j < row.count; ++j)
        count += row.items[j].payload && (!physical_variant ||
                 (row.items[j].payload == physical_type && row.items[j].family == physical_family));
    const uint8_t *modes = native_outcome_variant_modes(physical_type, physical_variant);
    if (physical_variant && (!active || count != 1 || !modes)) fatal("invalid physical outcome plan");
    NativeDiagnosticPlan plan = {.payload_bytes = payload, .stack_extra = active ? physical_variant : root_stack_extra(i),
                           .secondary_bytes = active ? i->diagnostic_result_stride : root_diagnostic_stride(i), .scope_bytes = i->diagnostic_scope_stride,
                           .success_type = unit_storage(i->result),
                           .count = (uint16_t)count, .register_result = i->outcome_register,
                           .success_drop_kind = active ? NATIVE_DIAGNOSTIC_DROP_NONE :
                               i->typed_text_unique_result ? NATIVE_DIAGNOSTIC_DROP_TEXT :
                               i->outcome_header_result ? (i->outcome_header_result==OUTCOME_TEXT_STATIC ? NATIVE_DIAGNOSTIC_DROP_LIST :
                               i->outcome_header_result==OUTCOME_TEXT_OWNED ? NATIVE_DIAGNOSTIC_DROP_HEADER_LIST :
                               NATIVE_DIAGNOSTIC_DROP_LITERAL_HEADER_BASE+i->outcome_header_result-HEADER_PATTERN_BASE) :
                               native_worker_list_result(i) ? NATIVE_DIAGNOSTIC_DROP_LIST : NATIVE_DIAGNOSTIC_DROP_NONE};
    Buffer blob = {0};
    append(&blob, &plan, sizeof(plan));
    NativeDiagnosticAlternative *entries = allocate(count * sizeof(*entries));
    append(&blob, entries, count * sizeof(*entries));
    size_t index = 0;
    for (size_t j = 0; j < row.count; ++j) {
        OutcomeAlternative item = row.items[j];
        if (!item.payload || (physical_variant && (item.payload != physical_type || item.family != physical_family))) continue;
        NativeDiagnosticAlternative *entry = &entries[index];
        entry->plan_offset = (uint32_t)(sizeof(plan) + index++ * sizeof(*entry));
        if (!outcome_row_tag(row, item, &entry->tag)) fatal("invalid native typed outcome tag");
        entry->payload_type = item.payload;
        entry->payload_bytes = native_outcome_payload_layout(item.payload).bytes;
        const char *name = type_string(item.payload);
        entry->name_offset = (uint32_t)blob.size;
        entry->name_length = (uint32_t)strlen(name);
        append(&blob, name, entry->name_length);
        Buffer fields = {0};
        root_fields(&fields, item.payload, item.payload, 0, 0, NULL, false, modes);
        size_t n = fields.size / sizeof(RootField);
        if (n > UINT16_MAX) error(i->function->name, "too many root diagnostic fields");
        entry->fields = (uint16_t)n;
        NativeDiagnosticField *wire = allocate(n * sizeof(*wire));
        const RootField *source = (const RootField *)(const void *)fields.data;
        for (size_t k = 0; k < n; ++k) {
            size_t length = strlen(source[k].name);
            if (length > UINT16_MAX) error(i->function->name, "root diagnostic field name too long");
            wire[k] = (NativeDiagnosticField){.offset = source[k].offset, .name_offset = (uint32_t)blob.size,
                .name_length = (uint16_t)length, .type = (uint8_t)((string(source[k].type) || native_header_list_type(source[k].type)) ?
                unqualified(source[k].type) : unqualified(source[k].type) & ~WRAP), .drop_kind = source[k].drop_kind};
            append(&blob, source[k].name, length);
            if (source[k].row_layout) {
                const RowLayout *layout=source[k].row_layout;
                padding(&blob,_Alignof(RowLayout));
                append(&blob,layout,row_layout_size(layout->count,layout->slots));
            }
        }
        padding(&blob, _Alignof(NativeDiagnosticField));
        entry->fields_offset = (uint32_t)blob.size;
        if (n) append(&blob, wire, n * sizeof(*wire));
        if (blob.size > UINT32_MAX) error(i->function->name, "root outcome diagnostic table too large");
    }
    memcpy(blob.data + sizeof(plan), entries, count * sizeof(*entries));
    return blob;
}

static Buffer native_outcome_plan(Instance *i, bool active) {
    return native_outcome_plan_for(i, active, UNKNOWN, 0, 0);
}

static unsigned launch_profile(Program *p) {
    _Static_assert(MAX_STACK % STACK_GRANULE == 0 && (START_CPU_MASK | START_READER) < STACK_GRANULE,
                   "startup flags fit in stack alignment bits");
    size_t peak = 0;
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->reachable || (i != p->main && !i->function->test && !i->external_variant)) continue;
        if (!i->stack_bound || i->stack_bound >= MAX_STACK) {
            peak = MAX_STACK;
            break;
        }
        if (i->stack_bound > peak) peak = i->stack_bound;
    }
    unsigned size = ((unsigned)peak + STACK_GRANULE - 1u) & ~(STACK_GRANULE - 1u);
    unsigned extra = 0;
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->reachable || (i != p->main && !i->function->test) ||
            (p->trials && i->function->test) ||
            (!entry_typed_outcome(i) && !root_diagnostic_stride(i))) continue;
        unsigned need = root_stack_extra(i);
        if (need > extra) extra = need;
    }
    // The launcher holds native diagnostics beside the program's
    // guarded stack. Reserve the largest scratch requirement, then
    // pass each launch only its own scratch interval plus its budget.
    p->native_root_stack_extra = extra;
    size += extra;
    return size | p->cpu | (p->reads_input ? START_READER : 0);
}

static unsigned launch_helper(Encoder *e, bool words) {
    if (e->reads_cpu & DETECT_TOPOLOGY) return words ? rt_machine_word_launch : rt_machine_launch;
    if (e->reads_cpu & DETECT_PROCESSOR) return words ? rt_processor_word_launch : rt_processor_launch;
    return e->reads_cpu & DETECT_DISPATCH ? (words ? rt_dispatch_word_launch : rt_dispatch_launch) :
                                           (words ? rt_word_launch : rt_launch);
}

static unsigned trial_helper(Encoder *e) {
    if (e->reads_cpu & DETECT_TOPOLOGY) return rt_trial_machine;
    if (e->reads_cpu & DETECT_PROCESSOR) return rt_trial_processor;
    return e->reads_cpu & DETECT_DISPATCH ? rt_trial_dispatch : rt_trial_launch;
}

static void entry_reference(Encoder *e, Instance *i) {
    if (i->entry_dispatch) patch(e)->label = i->entry_dispatch->adapter;
    else patch(e)->instance = i;
}

static void entry_address(Encoder *e, Instance *i) {
    encode(e, 0x48, 0x8d, 0x3d);
    entry_reference(e, i);
}

static void trial_entry(Encoder *e, Instance *i, Label *reset) {
    Label *entry = allocate(sizeof(Label)), *start = allocate(sizeof(Label));
    branch(e, 0, start);
    mark(e, entry);
    encode(e, 0x57, 0xe8);
    patch(e)->label = reset;
    encode(e, 0x5f, 0xe9);
    entry_reference(e, i);
    mark(e, start);
    encode(e, 0x48, 0x8d, 0x3d);
    patch(e)->label = entry;
}

static void launch(Encoder *e, Instance *i, Program *p, Label *reset) {
    Function *f = i->function;
    if (reset) trial_entry(e, i, reset);
    else {
        initialize_atomics(e, p);
        entry_address(e, i);
    }
    bool controlled = p->trials && f->test;
    bool typed_root = entry_typed_outcome(i) || root_diagnostic_stride(i);
    if (controlled) {
        TrialHeader header = trial_header(p, i);
        if (typed_root) {
            size_t stride = (native_diagnostic_bytes(root_payload_bytes(i)) + 15u) & ~(size_t)15u;
            if (root_diagnostic_stride(i) > stride) stride = root_diagnostic_stride(i);
            if (stride > MAX_STACK) error(f->name, "native trial diagnostic exceeds the stack ceiling");
            header.diagnostic_stride = (unsigned)stride;
            Buffer metadata = {0};
            append(&metadata, &header, sizeof(header));
            Buffer plan = native_outcome_plan(i, false);
            append(&metadata, plan.data, plan.size);
            literal_address(e, SI, (const char *)metadata.data, metadata.size);
        } else literal_address(e, SI, (const char *)&header, sizeof(header));
    } else if (typed_root) {
        if (i != p->main && !f->test)
            unsupported(f->name, "typed outcome in this constrained launcher");
        native_plan_address(e, SI, i, false);
    } else if (f->all_variants) {
        char *name = format("%s [%s]", f->name->text, profile_text(i->profile));
        literal_address(e, 6, name, strlen(name));
    } else if (f->test) literal_address(e, 6, f->name->text, f->name->length);
    else encode(e, 0x31, 0xf6);
    byte(e, 0xba);
    word(e, f->all_variants ? profile_filter(i->profile) : !f->implicit && i->result == I32);
    encode(e, 0x4c, 0x89, 0xf1, 0x49, 0x89, 0xe0);
    unsigned own_extra = typed_root && !controlled ? root_stack_extra(i) : 0;
    if (own_extra > p->native_root_stack_extra) fatal("unreserved native launcher scratch");
    unsigned unused = p->native_root_stack_extra - own_extra;
    if (unused) {
        encode(e, 0x48, 0x81, 0xe9);
        word(e, unused);
    }
    if (typed_root && !controlled) {
        if (f->test) {
            const char *name = f->all_variants ? format("%s [%s]", f->name->text, profile_text(i->profile)) : f->name->text;
            literal_address(e, 9, name, strlen(name));
        } else load_constant(e, 9, 0);
    } else if (e->resolve_cpu) {
        encode(e, 0x4c, 0x8d, 0x0d);
        patch(e)->label = e->resolve_cpu;
    } else if (e->reads_cpu) encode(e, 0x45, 0x31, 0xc9);
    bool detected_typed = typed_root && !controlled && e->reads_cpu;
    if (detected_typed) {
        // The first six arguments retain their normal launch registers;
        // the detected-only resolver and mode occupy two aligned words.
        adjust_frame(e, 16, true);
        if (e->resolve_cpu) {
            encode(e, 0x48, 0x8d, 0x05);
            patch(e)->label = e->resolve_cpu;
        } else encode(e, 0x31, 0xc0);
        encode(e, 0x48, 0x89);
        address_bytes(e, SP, AX, 0);
        load_constant(e, AX, e->reads_cpu);
        encode(e, 0x48, 0x89);
        address_bytes(e, SP, AX, 8);
    }
    helper(e, controlled ? trial_helper(e) : typed_root ? native_outcome_launch_helper(p, detected_typed) :
              launch_helper(e, i == p->main && i->typed_plain_packet));
    if (detected_typed) adjust_frame(e, 16, false);
    encode(e, 0x09, 0xc3);
    if (!controlled && cover_detailed(p)) {
        cover_record(e, p, i);
        helper(e, rt_cover_record);
        encode(e, 0x09, 0xc3);
    }
}

static void headers(Encoder *e, size_t entry, size_t data_offset) {
    size_t data_address = data_offset + e->data_gap;
    Elf64_Ehdr header = {
        .e_ident = {ELFMAG0, ELFMAG1, ELFMAG2, ELFMAG3, ELFCLASS64, ELFDATA2LSB, EV_CURRENT},
        .e_type = ET_DYN, .e_machine = EM_X86_64, .e_version = EV_CURRENT, .e_entry = entry,
        .e_phoff = sizeof(Elf64_Ehdr), .e_ehsize = sizeof(Elf64_Ehdr),
        .e_phentsize = sizeof(Elf64_Phdr), .e_phnum = data_offset ? 2 : 1
    };
    Elf64_Phdr segments[4] = {
        {.p_type = PT_LOAD, .p_flags = PF_R | PF_X, .p_filesz = data_offset,
         .p_memsz = data_offset, .p_align = PAGE},
        {.p_type = PT_LOAD, .p_flags = PF_R, .p_offset = data_offset, .p_vaddr = data_address,
         .p_paddr = data_address, .p_filesz = e->data.size, .p_memsz = e->data.size, .p_align = PAGE}
    };
    if (!data_offset) segments[0].p_filesz = segments[0].p_memsz = e->code.size;
    if (e->global_bytes) {
        size_t address = global_address(e);
        segments[header.e_phnum++] = (Elf64_Phdr){
            .p_type = PT_LOAD, .p_flags = PF_R | PF_W, .p_offset = address, .p_vaddr = address,
            .p_paddr = address, .p_memsz = e->global_bytes, .p_align = PAGE
        };
    }
    segments[header.e_phnum++] = (Elf64_Phdr){.p_type = PT_GNU_STACK, .p_flags = PF_R | PF_W, .p_align = 16};
    memcpy(e->code.data, &header, sizeof(header));
    memcpy(e->code.data + sizeof(header), segments, header.e_phnum * sizeof(Elf64_Phdr));
}

static void small_jump(Encoder *e, unsigned opcode, Label *target) {
    byte(e, (unsigned char)opcode);
    Patch *p = allocate(sizeof(Patch));
    p->offset = e->code.size;
    p->label = target;
    p->short_jump = true;
    p->next = e->patches;
    e->patches = p;
    byte(e, 0);
}

static void buffer_address(Encoder *e, const void *text, size_t length) {
    encode(e, 0x48, 0x8d, 0x35);
    patch(e)->data = e->data.size;
    append(&e->data, text, length);
    if (length < 128) encode(e, 0x6a, length, 0x5a);
    else {
        byte(e, 0xba);
        word(e, (uint32_t)length);
    }
}

void scalar_read_helper(Encoder *e) {
    helper(e, rt_scalar_read_integer);
}

void scalar_failure(Encoder *e, Token *site, Reason reason) {
    char *message = reason == R_ABSENT ? format("none at line %u\n", site->line) :
                    format("%s at line %u: %s\n", reason < P_COUNT ? "panic" : "err",
                           site->line, reason_name(reason));
    buffer_address(e, message, strlen(message));
    helper(e, rt_terminate);
}

void scalar_print(Encoder *e, Instruction *op, Instruction *literal, Label *failure) {
    if (literal) {
        encode(e, 0x6a, 1, 0x5f);
        buffer_address(e, literal->text, literal->imm);
        helper(e, rt_output_zf);
        branch(e, 0x85, failure);
        return;
    }
    load_scalar(e, DI, op->a);
    Type type = unqualified(op->imm);
    if (type == BOOL) helper(e, rt_print_bool);
    else {
        bool flag = floating(type) ? type == F32 : !unsigned_type(type);
        if (flag) encode(e, 0x6a, 1, 0x5e);
        else encode(e, 0x31, 0xf6);
        helper(e, floating(type) ? rt_print_real : rt_print_integer);
    }
    encode(e, 0x85, 0xc0);
    branch(e, 0x88, failure);
}

static void guard_cpu(Encoder *e, Label *report) {
    bool avx = e->features & (ISA_WIDE | ISA_FMA);
    bool zmm = e->features & (ISA_AVX512F | ISA_AVX512BW | ISA_AVX512VL);
    unsigned basic = (e->features & ISA_POPCNT ? 1u << 23 : 0) |
                     (e->features & ISA_FMA ? 1u << 12 : 0) |
                     (avx ? 7u << 26 : 0);
    unsigned extended = (e->features & ISA_AVX512VL ? 1u << 31 : 0) |
                        (e->features & ISA_AVX512BW ? 1u << 30 : 0) |
                        (e->features & ISA_BMI2 ? 1u << 8 : 0) |
                        (zmm ? 1u << 16 : 0) | (e->features & ISA_AVX2 ? 1u << 5 : 0) |
                        (e->features & ISA_TZCNT ? 1u << 3 : 0);
    Label *missing = allocate(sizeof(Label)), *ready = allocate(sizeof(Label));
    if (basic) {
        encode(e, 0x6a, 1, 0x58, 0x0f, 0xa2, 0xf7, 0xd1, 0xf7, 0xc1);
        word(e, basic);
        small_jump(e, 0x75, missing);
    }
    if (avx) {
        encode(e, 0x31, 0xc9, 0x0f, 0x01, 0xd0, 0xf7, 0xd0, 0xa8, zmm ? 0xe6 : 6);
        small_jump(e, 0x75, missing);
    }
    if (extended) {
        encode(e, 0x31, 0xc0, 0x0f, 0xa2, 0x83, 0xf8, 7);
        small_jump(e, 0x72, missing);
        encode(e, 0x31, 0xc9, 0x6a, 7, 0x58, 0x0f, 0xa2, 0xf7, 0xd3);
        if (extended > 255) {
            encode(e, 0xf7, 0xc3);
            word(e, extended);
        } else encode(e, 0xf6, 0xc3, extended);
        small_jump(e, 0x75, missing);
    }
    if (e->features & ISA_LZCNT) {
        byte(e, 0xb8);
        word(e, 0x80000000);
        encode(e, 0x0f, 0xa2, 0x3d);
        word(e, 0x80000001);
        small_jump(e, 0x72, missing);
        byte(e, 0xb8);
        word(e, 0x80000001);
        encode(e, 0x0f, 0xa2, 0xf6, 0xc1, 0x20);
        small_jump(e, 0x74, missing);
    }
    small_jump(e, 0xeb, ready);
    mark(e, missing);
    char *message = format("qs: UnsupportedCpu (x86-64-v%u, unverified)\n", e->cpu);
    buffer_address(e, message, strlen(message));
    small_jump(e, 0xeb, report);
    mark(e, ready);
}

static Label *startup(Encoder *e, bool output, Label *exit) {
    if (!output && !e->features) return NULL;
    Label *report = allocate(sizeof(Label)), *ready = allocate(sizeof(Label));
    if (e->features) guard_cpu(e, report);
    if (output) {
        encode(e, 0x31, 0xd2, 0x52, 0x52, 0x52, 0x6a, 1, 0x48, 0x89, 0xe6);
        encode(e, 0x6a, 13, 0x58, 0x89, 0xc7, 0x6a, 8, 0x41, 0x5a, 0x0f, 0x05);
        encode(e, 0x85, 0xc0);
        small_jump(e, 0x74, ready);
        char *failed = exit ? format("qs unverified x86-64-v%u: output setup failed\n", e->cpu)
                            : "qs: cannot initialize output handling\n";
        buffer_address(e, failed, strlen(failed));
    } else small_jump(e, 0xeb, ready);
    mark(e, report);
    encode(e, 0x6a, 2, 0x5f);
    helper(e, rt_output_zf);
    encode(e, 0xff, 0xcf);
    if (exit) mark(e, exit);
    encode(e, 0x6a, 0x3c, 0x58, 0x0f, 0x05);
    mark(e, ready);
    return report;
}

static Buffer direct_executable(Program *p, Output *head, unsigned status) {
    Encoder e = {.cpu = p->cpu, .footprint = &p->footprint, .global_bytes = p->global_bytes};
    unsigned char elf[sizeof(Elf64_Ehdr) + 3 * sizeof(Elf64_Phdr)] = {0};
    size_t bytes = p->global_bytes ? sizeof(elf) : sizeof(elf) - sizeof(Elf64_Phdr);
    append(&e.code, elf, bytes);
    padding(&e.code, 16);
    size_t entry = e.code.size;
    while (head && !head->bytes.size) head = head->next;
    if (!head) {
        char *profile = format("qs unverified x86-64-v%u", p->cpu);
        append(&e.data, profile, strlen(profile) + 1);
    }
    Label done = {0};
    Label *report = startup(&e, head != NULL, &done);
    initialize_atomics(&e, p);
    list_data(p, 0, e.data.size, head ? "profile and startup" : "profile", NULL);
    for (Output *o = head; o; o = o->next) {
        if (!o->bytes.size) continue;
        size_t data = e.data.size;
        encode(&e, 0x6a, 1, 0x5f);
        buffer_address(&e, o->bytes.data, o->bytes.size);
        helper(&e, rt_output_zf);
        small_jump(&e, 0x74, &o->resume);
        char *message = format("err at line %u: WriteFailed\n", o->token->line);
        buffer_address(&e, message, strlen(message));
        list_data(p, data, e.data.size, "output and error", o->token);
        if (e.code.size - report->position <= 126) small_jump(&e, 0xeb, report);
        else branch(&e, 0, report);
        mark(&e, &o->resume);
    }
    if (status) encode(&e, 0x6a, status, 0x5f);
    else encode(&e, 0x31, 0xff);
    if (done.bound && e.code.size - done.position <= 126) small_jump(&e, 0xeb, &done);
    else encode(&e, 0x6a, 0x3c, 0x58, 0x0f, 0x05);
    p->footprint.direct = true;
    p->footprint.headers = bytes;
    p->footprint.instructions = e.code.size - entry;
    list_function(p, entry, e.code.size, "_start", function_site(p->main->function));
    p->artifact = (Artifact){.kind = EXECUTABLE, .entry = entry, .data = link_runtime(p, &e, DIRECT_IMAGE),
                             .bss = p->global_bytes};
    headers(&e, entry, 0);
    return checked_image(p, e.code);
}

static void require_coverage(Encoder *e, Program *p) {
    for (unsigned j = 0;; ++j) {
        unsigned offset;
        const char *message = cover_requirement(p, j, &offset);
        if (!message) break;
        Label *met = allocate(sizeof(Label));
        encode(e, 0x80, 0xbc, 0x24);
        word(e, offset);
        byte(e, 0);
        branch(e, 0x85, met);
        buffer_address(e, message, strlen(message));
        encode(e, 0x6a, 2, 0x5f);
        helper(e, rt_output_zf);
        encode(e, 0xbb, 1, 0, 0, 0);
        mark(e, met);
    }
}

Buffer executable(Program *p) {
    if (p->arch != ARCH_AMD64) return risc_executable(p);
    if (!p->main && !p->testing) fatal("no main function or executable top-level statements");
    trial_prepare(p);
    Output *head = NULL;
    unsigned status;
    if (!p->coverage && !p->sections && static_output(p, &head, &status)) return direct_executable(p, head, status);
    p->scalar_image = !p->coverage && scalar_program(p);
    Encoder e = emit_program(p);
    size_t startup_literals = e.data.size;
    if (p->scalar_image) {
        size_t entry = e.code.size;
        startup(&e, p->main->reason_mask != 0, NULL);
        initialize_atomics(&e, p);
        call_instance(&e, p->main);
        if (!p->main->function->implicit && p->main->result == I32) encode(&e, 0x89, 0xc7);
        else encode(&e, 0x31, 0xff);
        encode(&e, 0x6a, 0x3c, 0x58, 0x0f, 0x05);
        p->footprint.startup = e.code.size - entry;
        list_region(p, entry, e.code.size, "_start");
        list_data(p, startup_literals, e.data.size, "startup", NULL);
        p->artifact = (Artifact){.kind = EXECUTABLE, .entry = entry, .data = link_runtime(p, &e, DIRECT_IMAGE),
                                 .bss = e.global_bytes};
        headers(&e, entry, 0);
        finish_sections(p, &e.code);
        return checked_image(p, e.code);
    }
    const RuntimeImage *image = runtime_image(&e);
    if (cover_detailed(p) && e.cpu >= 3 && image->avx2[rt_cover_record]) e.features |= ISA_AVX2;
    unsigned entry_helper = p->main && (entry_typed_outcome(p->main) || root_diagnostic_stride(p->main)) ?
                            native_outcome_launch_helper(p, e.reads_cpu != 0) :
                            p->trials ? trial_helper(&e) : launch_helper(&e, p->main && p->main->typed_plain_packet);
    unsigned slots = trial_slots(p, p->coverage ? cover_slots(p) : p->cpu_tables);
    unsigned start_helper = slots ? rt_target_startup : rt_startup;
    if (e.cpu >= 3 && (image->avx2[start_helper] || image->avx2[entry_helper]))
        e.features |= ISA_AVX2;
    padding(&e.code, 16);
    size_t entry = e.code.size;
    startup(&e, true, NULL);
    byte(&e, 0xbf);
    word(&e, launch_profile(p));
    if (slots) {
        byte(&e, 0xbe);
        word(&e, slots);
    }
    helper(&e, start_helper);
    encode(&e, 0x48, 0x85, 0xc0);
    Label *unavailable = allocate(sizeof(Label));
    encode(&e, 0xbb, 1, 0, 0, 0);
    branch(&e, 0x84, unavailable);
    encode(&e, 0x48, 0x89, 0xc4);
    encode(&e, 0x49, 0x89, 0xd6);
    encode(&e, 0x31, 0xdb);
    Label *reset = p->trials && p->global_bytes ? allocate(sizeof(Label)) : NULL;
    if (p->testing) {
        for (Module *m = p->modules; m; m = m->next)
            for (Function *f = m->functions; f; f = f->next) {
                if (!f->test) continue;
                for (Instance *i = f->specializations; i; i = i->sibling)
                    if (i->reachable) launch(&e, i, p, reset);
            }
        if (p->coverage && !cover_detailed(p)) {
            encode(&e, 0x85, 0xdb);
            branch(&e, 0x85, unavailable);
            require_coverage(&e, p);
        }
        if (p->notebook_tests && p->main) {
            encode(&e, 0x85, 0xdb);
            branch(&e, 0x85, unavailable);
            launch(&e, p->main, p, NULL);
        }
    } else launch(&e, p->main, p, NULL);
    mark(&e, unavailable);
    encode(&e, 0x89, 0xdf, 0xb8, 0x3c, 0, 0, 0, 0x0f, 0x05, 0x0f, 0x0b);
    if (reset) {
        mark(&e, reset);
        initialize_atomics(&e, p);
        byte(&e, 0xc3);
    }
    p->footprint.startup = e.code.size - entry;
    list_region(p, entry, e.code.size, "_start");
    list_data(p, startup_literals, e.data.size, "startup", NULL);
    size_t data_offset = link_runtime(p, &e, NATIVE_IMAGE);
    p->artifact = (Artifact){.kind = EXECUTABLE, .entry = entry, .data = data_offset, .bss = p->global_bytes};
    headers(&e, entry, data_offset);
    finish_sections(p, &e.code);
    return checked_image(p, e.code);
}

static void export_owner(Encoder *e, Buffer *machine_slots) {
    encode(e, 0x48, 0x8d, 0x3d);
    append(machine_slots, &e->code.size, sizeof(size_t));
    word(e, 0);
    helper(e, rt_export_owner);
}

static void check_export_thread(Encoder *e, Function *f, Buffer *machine_slots) {
    Label *valid = allocate(sizeof(Label));
    export_owner(e, machine_slots);
    encode(e, 0x84, 0xc0);
    branch(e, 0x85, valid);
    encode(e, 0x48, 0xb8);
    word(e, wrong_thread_tag(f));
    word(e, f->name->line);
    encode(e, 0x48, 0x83, 0xc4, 0x28, 0xc3);
    mark(e, valid);
}

static void floating_mode(Encoder *e, bool restore, unsigned offset) {
    Label *done = allocate(sizeof(*done));
    _Static_assert(offsetof(ForeignFrame, original) == 0 && offsetof(ForeignFrame, standard) == 4, "MXCSR slots");
    if (!restore) {
        encode(e, 0x0f, 0xae);
        address_bytes(e, SP, 3, offset);
    }
    byte(e, 0x81);
    address_bytes(e, SP, 7, offset);
    word(e, 0x1f80);
    branch(e, 0x84, done);
    if (!restore) {
        byte(e, 0xc7);
        address_bytes(e, SP, 0, offset + 4);
        word(e, 0x1f80);
    }
    encode(e, 0x0f, 0xae);
    address_bytes(e, SP, 2, restore ? offset : offset + 4);
    mark(e, done);
}

static void foreign_wrapper(Encoder *e, Instance *i, ForeignExport *code, Buffer *machine_slots) {
    static const unsigned gp[] = {DI, SI, DX, CX, 8, 9};
    adjust_frame(e, code->reserve, true);
    for (unsigned j = 0; j < code->gp; ++j) {
        encode(e, gp[j] >= 8 ? 0x4c : 0x48, 0x89);
        address_bytes(e, SP, gp[j], offsetof(ForeignFrame, words) + j * 8);
    }
    for (unsigned j = 0; j < code->fp; ++j) {
        encode(e, 0x66, 0x0f, 0xd6);
        address_bytes(e, SP, j, offsetof(ForeignFrame, words) + (FOREIGN_GP + j) * 8);
    }
    if (code->floating) floating_mode(e, false, 0);
    if (i->function->single_thread) export_owner(e, machine_slots);
    entry_address(e, i);
    if (i->function->single_thread) encode(e, 0x31, 0xd2, 0x84, 0xc0, 0x48, 0x0f, 0x44, 0xfa);
    encode(e, 0x48, 0x89, 0xe6, 0x48, 0x8d);
    address_bytes(e, SP, DX, code->reserve + 8);
    literal_address(e, CX, code->typed_plan ? (const char *)code->typed_plan : (const char *)code->plan, code->bytes);
    if (i->reads_cpu) {
        encode(e, 0x4c, 0x8d, 0x0d);
        append(machine_slots, &e->code.size, sizeof(size_t));
        word(e, 0);
        if (e->resolve_cpu) {
            encode(e, 0x4c, 0x8d, 0x05);
            patch(e)->label = e->resolve_cpu;
        } else encode(e, 0x45, 0x31, 0xc0);
    }
    unsigned detect = code->word_packet ?
        (e->reads_cpu & DETECT_TOPOLOGY ? rt_machine_word_foreign :
         e->reads_cpu & DETECT_PROCESSOR ? rt_processor_word_foreign : rt_dispatch_word_foreign) :
        (e->reads_cpu & DETECT_TOPOLOGY ? rt_machine_foreign :
         e->reads_cpu & DETECT_PROCESSOR ? rt_processor_foreign : rt_dispatch_foreign);
    unsigned typed_detect = e->reads_cpu & DETECT_TOPOLOGY ? rt_machine_typed_foreign :
        e->reads_cpu & DETECT_PROCESSOR ? rt_processor_typed_foreign : rt_dispatch_typed_foreign;
    helper(e, code->typed_plan ? (i->reads_cpu ? typed_detect : rt_typed_foreign) : i->reads_cpu ? detect :
              code->word_packet ? rt_word_foreign : rt_foreign);
    if (code->floating) floating_mode(e, true, 0);
    if (code->typed_plan ? code->typed_plan->memory : code->plan->memory) {
        encode(e, 0x48, 0x8b);
        address_bytes(e, SP, AX, offsetof(ForeignFrame, words));
    } else {
        unsigned integer_reg = AX, real_reg = 0;
        for (unsigned j = 0; j < 2 && code->result[j]; ++j) {
            unsigned offset = offsetof(ForeignFrame, result) + j * 8;
            if (code->result[j] == FOREIGN_REAL) {
                encode(e, 0xf3, 0x0f, 0x7e);
                address_bytes(e, SP, real_reg++, offset);
            } else {
                Type type = unqualified(i->result) & ~WRAP;
                if (!code->typed_plan && !code->plan->outcomes && (type == I8 || type == I16)) {
                    encode(e, 0x0f, type == I8 ? 0xbe : 0xbf);
                } else encode(e, 0x48, 0x8b);
                address_bytes(e, SP, integer_reg, offset);
                integer_reg = DX;
            }
        }
    }
    adjust_frame(e, code->reserve, false);
    byte(e, 0xc3);
}

static void wrapper(Encoder *e, Instance *instance, ForeignExport *code, Buffer *machine_slots) {
    Function *f = instance->function;
    padding(&e->code, 16);
    instance->wrapper = e->code.size;
    if (code->plan || code->typed_plan) {
        foreign_wrapper(e, instance, code, machine_slots);
        return;
    }
    adjust_frame(e, code->reserve, true);
    if (code->scalar) {
        scalar_boundary(e, instance, false);
        if (code->floating) floating_mode(e, false, code->reserve - 8);
        call_instance(e, instance);
        if (code->floating) floating_mode(e, true, code->reserve - 8);
        scalar_boundary(e, instance, true);
        adjust_frame(e, code->reserve, false);
        byte(e, 0xc3);
        return;
    }
    static const unsigned regs[] = {7, 6, 2, 1, 8, 9};
    for (int j = 0; j < f->count; ++j) {
        unsigned reg = regs[j];
        if (reg >= 8) byte(e, 0x44);
        encode(e, 0x89, 0x44 | ((reg & 7) << 3), 0x24, j * 4 + (instance->reads_cpu ? 8 : 0));
    }
    if (f->single_thread) check_export_thread(e, f, machine_slots);
    entry_address(e, instance);
    if (instance->reads_cpu) encode(e, 0x48, 0x8d, 0x74, 0x24, 8, 0xba);
    else encode(e, 0x48, 0x89, 0xe6, 0xba);
    word(e, (unsigned)f->count);
    uint8_t order[R_COUNT];
    function_reason_order(f, order);
    literal_address(e, 1, (const char *)order, P_COUNT);
    encode(e, 0x41, 0xb8);
    word(e, export_outcomes(f));
    if (instance->reads_cpu) {
        encode(e, 0x4c, 0x8d, 0x0d);
        append(machine_slots, &e->code.size, sizeof(size_t));
        word(e, 0);
        if (e->resolve_cpu) {
            encode(e, 0x48, 0x8d, 0x05);
            patch(e)->label = e->resolve_cpu;
        } else encode(e, 0x31, 0xc0);
        encode(e, 0x48, 0x89, 0x04, 0x24);
    }
    unsigned detect = e->reads_cpu & DETECT_TOPOLOGY ? rt_machine_export :
                      e->reads_cpu & DETECT_PROCESSOR ? rt_processor_export : rt_dispatch_export;
    helper(e, instance->reads_cpu ? detect : rt_export);
    encode(e, 0x48, 0x83, 0xc4, 0x28, 0xc3);
}

static void cpu_callers(Program *p) {
    Instance **work = allocate((size_t)p->instance_count * sizeof(*work));
    unsigned count = 0;
    for (Instance *i = p->instances; i; i = i->next)
        if (i->reachable && i->reads_cpu) work[count++] = i;
    for (unsigned j = 0; j < count; ++j) {
        Instance *callee = work[j];
        for (unsigned n = 0; n < callee->caller_count; ++n) {
            Instruction *op = callee->callers[n].op;
            if (op && op->inactive) continue;
            Instance *caller = callee->callers[n].instance;
            if (!caller->reachable || caller->reads_cpu) continue;
            caller->reads_cpu = DETECT_PROCESSOR;
            work[count++] = caller;
        }
    }
}

Buffer library_code(Program *p, Buffer *machine_slots) {
    Encoder e = emit_program(p);
    if (e.features) fatal("library code requires unavailable CPU dispatch");
    if (e.reads_cpu) cpu_callers(p);
    for (Instance *i = p->instances; i; i = i->next) {
        if (!i->exported) continue;
        size_t constants = e.data.size;
        wrapper(&e, i, p->exports + i->ordinal, machine_slots);
        if (p->listing) {
            Token *site = i->function->name;
            const char *name = format("export.%s", site->text);
            list_function(p, i->wrapper, e.code.size, name, site);
            list_data(p, (constants + 7) & ~(size_t)7, e.data.size, name, site);
        }
    }
    p->artifact.data = link_runtime(p, &e, LIBRARY_IMAGE);
    p->artifact.bss = !machine_slots->size ? 0 : e.reads_cpu ?
                      sizeof(MachineSnapshot) + p->cpu_tables * sizeof(uintptr_t) : sizeof(uintptr_t);
    return e.code;
}
