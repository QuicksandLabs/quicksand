#include "launch.h"
#include "trial_layout.h"
#include "sim.h"
#include "unicode.h"
#define QS_DIAGNOSTIC_ROW_LISTS 1
#define QS_DIAGNOSTIC_NESTED_HEADER_LISTS 1
#include "native_diagnostic_report.h"
#include "outcome_entry.h"

struct Trial {
    TrialHeader header;
    TrialRequest request;
    TrialResult result;
    unsigned cursor, pin_end, output, expected_output;
    uint64_t instant, random, faults, scheduling, choice;
    uintptr_t *trace;
    TrialDraw supplied[TRIAL_DRAWS], draws[TRIAL_DRAWS];
    uint64_t events[TRIAL_EVENTS];
    unsigned char notes[TRIAL_NOTES], required[TRIAL_PROBES];
    unsigned char matched[4 * TRIAL_DRAWS];
    unsigned budgets[TRIAL_DRAWS];
    uint64_t observations[];
};

int rt_cover_record(uint64_t *counters, unsigned count, int fd, uint64_t layout);

static bool trial_read(int fd, void *dest, size_t bytes_left) {
    unsigned char *p = dest;
    while (bytes_left) {
        long n = linux_call(0, fd, (long)p, (long)bytes_left, 0, 0, 0);
        if (n == -4) continue;
        if (n <= 0) return false;
        p += n;
        bytes_left -= (size_t)n;
    }
    return true;
}

static bool trial_write(int fd, const void *source, size_t size) {
    return !size || write_all(fd, bytes((void *)source, (int64_t)size));
}

static uint64_t trial_real(Type t, unsigned edge, uint64_t random) {
    double f;
    switch (edge) {
    case 0: f = 0.0; break;
    case 1: f = 1.0; break;
    case 2: f = -1.0; break;
    case 3: f = t == F32 ? 0x1.fffffep127 : 0x1.fffffffffffffp1023; break;
    case 4: f = t == F32 ? -0x1.fffffep127 : -0x1.fffffffffffffp1023; break;
    case 5: f = t == F32 ? 0x1p-126 : 0x1p-1022; break;
    case 6: f = -0.0; break;
    default:
        if (t == F32) {
            uint32_t bits = (uint32_t)random;
            float small;
            __builtin_memcpy(&small, &bits, sizeof(small));
            f = small;
        } else f = real_bits(random);
        break;
    }
    return bits_real(f);
}

static bool trial_nested(uint32_t flags) {
    unsigned action = (flags >> 8) & 255;
    return action == DRAW_ELEMENT || action == DRAW_RULE;
}

static uint64_t trial_generate(Trial *trial, TrialDraw *draw, Type type) {
    unsigned action = (draw->flags >> 8) & 255;
    if (action == DRAW_FAULT || action == DRAW_RANDOM || action == DRAW_SCHEDULE) return trial->choice;
    uint64_t random = trial_mix(trial->request.seed + (uint64_t)trial->result.draws * UINT64_C(0x9e3779b97f4a7c15));
    unsigned ordinal = trial->request.ordinal;
    unsigned column = trial->result.draws - 1;
    bool nested = trial_nested(draw->flags);
    unsigned edge = trial_edge(ordinal, column, nested, random);
    if (floating(type)) return trial_real(type, edge, random);
    return trial_sample_integer(type, draw->low, draw->high, ordinal, column, nested, edge, random);
}

static bool trial_exact(unsigned command) {
    return command == TRIAL_REPLAY || command == TRIAL_CONFIRM;
}

static void trial_error(Trial *trial, unsigned site, unsigned flag) {
    if (flag == TRIAL_DIVERGED && !(trial->result.flags & TRIAL_DIVERGED))
        trial->result.divergence = trial->result.draws;
    if (!trial->result.flags) trial->result.site = site;
    trial->result.flags |= flag;
}

static uint64_t trial_pin(Trial *trial, TrialDraw *draw, Type type) {
    TrialDraw *pin = NULL;
    if (trial_nested(draw->flags)) {
        if (trial->cursor < trial->pin_end) pin = trial->supplied + trial->cursor++;
    } else {
        trial->cursor = trial->pin_end = 0;
        for (unsigned j = 0; j < trial->request.count;) {
            TrialDraw *field = trial->supplied + j++;
            if (field->pinned_elements > trial->request.count - j) {
                trial_error(trial, draw->site, TRIAL_IMPOSSIBLE);
                return draw->low;
            }
            if (field->site == draw->site) {
                pin = field;
                trial->cursor = j;
                trial->pin_end = j + field->pinned_elements;
                break;
            }
            j += field->pinned_elements;
        }
    }
    if (!pin) return trial_generate(trial, draw, type);
    if (pin->site != draw->site || pin->value < draw->low || pin->value > draw->high) {
        trial_error(trial, draw->site, TRIAL_IMPOSSIBLE);
        return draw->low;
    }
    return pin->value;
}

static uint64_t trial_select(Trial *trial, TrialDraw *draw, Type type) {
    unsigned command = trial->request.command;
    unsigned position = trial->result.draws - 1;
    if (command == TRIAL_SHRINK || command == TRIAL_MUTATE) {
        while (trial->cursor < trial->request.count) {
            TrialDraw *next = trial->supplied + trial->cursor;
            if (next->site == draw->site && next->flags == draw->flags) break;
            if (!trial_nested(next->flags) || trial_nested(draw->flags)) break;
            ++trial->cursor;
        }
        position = trial->cursor;
        if (trial_nested(draw->flags) && position < trial->request.count &&
            (trial->supplied[position].site != draw->site || trial->supplied[position].flags != draw->flags))
            return trial_generate(trial, draw, type);
        ++trial->cursor;
    }
    if (command == TRIAL_PINNED) return trial_pin(trial, draw, type);
    if (position < trial->request.count) {
        TrialDraw *given = trial->supplied + position;
        if (given->site == draw->site && given->flags == draw->flags) {
            if (trial_exact(command) && (given->low != draw->low || given->high != draw->high ||
                given->value < draw->low || given->value > draw->high))
                trial_error(trial, draw->site, TRIAL_DIVERGED);
            if (given->value < draw->low) return draw->low;
            if (given->value > draw->high) return draw->high;
            return given->value;
        }
    }
    if (trial_exact(command)) trial_error(trial, draw->site, TRIAL_DIVERGED);
    return trial_generate(trial, draw, type);
}

static uint64_t trial_next(Trial *trial, unsigned site, uint32_t flags, uint64_t lo, uint64_t hi) {
    if (trial->result.draws == TRIAL_DRAWS) trial_error(trial, site, TRIAL_EXHAUSTED);
    if (trial->result.flags) return 0;
    Type type = flags & 255;
    TrialDraw *draw = trial->draws + trial->result.draws++;
    *draw = (TrialDraw){.low = lo, .high = hi, .site = site, .flags = flags};
    draw->value = trial_select(trial, draw, type);
    if (trial->trace) {
        unsigned action = (flags >> 8) & 255;
        if (action != DRAW_SCHEDULE) {
            TrialDimension dimension = action == DRAW_RANDOM ? OBS_RANDOM :
                                       action == DRAW_FAULT ? OBS_FAULT : OBS_PROPERTY;
            trial_observe(trial, dimension, site, draw->value);
        }
    }
    return trial_order(type, draw->value);
}

void trial_observe(Trial *trial, TrialDimension kind, unsigned site, uint64_t value) {
    uintptr_t *cursor = trial->trace;
    if (!cursor) return;
    if (cursor[1] - cursor[0] < 2 * sizeof(uint64_t)) {
        cursor[0] = cursor[1];
        return;
    }
    uint64_t *out = (uint64_t *)cursor[0];
    out[0] = ((uint64_t)kind << 56) | site;
    out[1] = value;
    cursor[0] = (uintptr_t)(out + 2);
}

uint64_t *trial_clock(Trial *trial) {
    return &trial->instant;
}

void trial_launched(Trial *trial, unsigned tasks) {
    trial->result.tasks = tasks;
}

unsigned trial_schedule(Trial *trial, unsigned site, uint64_t signature, unsigned count) {
    uint64_t sample = trial_mix(trial->request.seed ^ (UINT64_C(0x184b1dd5c4d2f607) + trial->scheduling++));
    uint64_t low = signature & ~UINT64_C(65535);
    trial->choice = low + (uint64_t)(((__uint128_t)sample * count) >> 64);
    uint64_t next = trial_next(trial, site, U64 | (DRAW_SCHEDULE << 8), low, low + count - 1);
    return trial->result.flags ? (unsigned)(trial->scheduling % count) : (unsigned)(next - low);
}

static void trial_output_bytes(Trial *trial, unsigned site, const unsigned char *text, size_t length) {
    if (!trial->trace) return;
    if (length > TRIAL_OUTPUT - trial->output) {
        trial_error(trial, site, TRIAL_EXHAUSTED);
        return;
    }
    unsigned char *output = (unsigned char *)(trial->observations + TRIAL_TRACE + 1) + trial->output;
    unsigned count = (unsigned)length;
    bool mismatch = false;
    if (trial->request.command == TRIAL_CONFIRM) {
        mismatch = trial->output + count > trial->expected_output;
        for (unsigned j = 0; !mismatch && j < count; ++j) mismatch = output[j] != text[j];
    } else if (count) move_bytes(output, text, count);
    trial->output += count;
    trial_observe(trial, OBS_OUTPUT, site, ((uint64_t)count << 1) | mismatch);
}

int rt_trial_sim_output_span(State *s, const unsigned char *bytes, size_t length, uint64_t schema, unsigned slot) {
    Trial *trial = (Trial *)s->targets[slot];
    unsigned site = (unsigned)(schema >> 40);
    trial_output_bytes(trial, site, bytes, length);
    if ((schema >> 16) & 1) rt_sim_point(s, site);
    return OK;
}

int rt_trial_sim(State *s, Value *dest, Value *a, Value *b, uint64_t schema, unsigned slot) {
    Trial *trial = (Trial *)s->targets[slot];
    unsigned site = (unsigned)(schema >> 40);
    unsigned action = (schema >> 8) & 255;
    if (action == SIM_OUTPUT) {
        trial_output_bytes(trial, site, data(*a), (size_t)a->length);
        if ((schema >> 16) & 1) rt_sim_point(s, site);
        return OK;
    }
    if (action == SIM_SLEEP) {
        if (a->bits > INT64_MAX - trial->instant) return failure(s, P_OVERFLOW);
        rt_sim_sleep(s, site, trial->instant + a->bits);
        trial_observe(trial, OBS_CLOCK, site, trial->instant);
        return OK;
    }
    rt_sim_point(s, site);
    if (action == SIM_STEP) return OK;
    uint64_t bits = trial->instant;
    if (action == DRAW_RANDOM) {
        uint64_t sample = trial_mix(trial->request.seed ^ (UINT64_C(0xb79f3abbc1d947ce) + trial->random++));
        trial->choice = trial_order(I32, (uint64_t)(int64_t)(int32_t)sample);
        bits = trial_next(trial, site, I32 | (DRAW_RANDOM << 8),
                          trial_order(I32, -negative_limit(I32)), trial_order(I32, maximum(I32)));
    } else if (action == DRAW_FAULT) {
        uint64_t sample = trial_mix(trial->request.seed ^ (UINT64_C(0xc146b0ea478c9d35) + trial->faults++));
        bool enabled = (trial_mix(trial->request.seed ^ b->bits) & 1) != 0;
        uint64_t required = a->bits == (UINT64_C(1) << 63);
        trial->choice = required || (enabled && (sample >> 1) < a->bits);
        bits = trial_next(trial, site, BOOL | (DRAW_FAULT << 8), required, a->bits != 0);
    } else trial_observe(trial, OBS_CLOCK, site, bits);
    replace(dest, number(bits));
    return OK;
}

static void trial_draw(Trial *trial, Value *dest, Value *lower, Value *upper, uint64_t schema) {
    Type t = schema & 255;
    unsigned site = (unsigned)(schema >> 40);
    unsigned action = (schema >> 8) & 255;
    unsigned flags = (schema >> 16) & 255;
    uint64_t lo = 0, hi = UINT64_MAX;
    if (action == DRAW_CHOICE) hi = ((schema >> 24) & 65535) - 1;
    else if (t == BOOL) hi = 1;
    else if (integer(t)) {
        uint64_t minimum = trial_order(t, -negative_limit(t));
        uint64_t maximum_key = trial_order(t, maximum(t));
        lo = flags & DRAW_LOW ? trial_order(t, lower->bits) : minimum;
        hi = flags & DRAW_HIGH ? trial_order(t, upper->bits) : maximum_key;
        if ((flags & DRAW_EXCLUSIVE_LOW) && lo++ == maximum_key) trial_error(trial, site, TRIAL_IMPOSSIBLE);
        if ((flags & DRAW_EXCLUSIVE_HIGH) && hi-- == minimum) trial_error(trial, site, TRIAL_IMPOSSIBLE);
        if (lo > hi) trial_error(trial, site, TRIAL_IMPOSSIBLE);
    }
    uint64_t bits = trial_next(trial, site, (uint32_t)schema & 65535, lo, hi);
    replace(dest, (Value){.bits = bits});
    replace(dest + 1, (Value){.bits = !trial->result.flags});
}

static size_t trial_text(Trial *trial, const TrialSequence *layout, Value result, size_t at, size_t left) {
    Type t = layout->type;
    unsigned max = 255;
    if (layout->count) max = layout->count - 1;
    else if (t == ASCII) max = 127;
    else if (t == UTF8) max = left == 1 ? 127 : left == 2 ? 2047 : left == 3 ? 0xf7ff : 0x10f7ff;
    else if (t == UTF16) max = left == 1 ? 0xf7ff : 0x10f7ff;
    uint32_t code = (uint32_t)trial_next(trial, layout->site, U32 | (DRAW_ELEMENT << 8), 0, max);
    if (layout->count) code = layout->alphabet[code];
    if (code >= 0xd800) code += 0x800;
    if (t == UTF16) return encode_utf16(data(result) + at * 2, code);
    if (t == UTF8) return encode_utf8(data(result) + at, code);
    data(result)[at] = (unsigned char)code;
    return 1;
}

static void trial_list(Trial *trial, const TrialSequence *layout, Value result, size_t length) {
    Type type = element(layout->type);
    uint64_t lo = integer(type) ? trial_order(type, -negative_limit(type)) : 0;
    uint64_t hi = integer(type) ? trial_order(type, maximum(type)) : type == BOOL ? 1 : UINT64_MAX;
    for (size_t j = 0; j < length && !trial->result.flags; ++j) {
        uint64_t value = trial_next(trial, layout->site, type | (DRAW_ELEMENT << 8), lo, hi);
        store_element(&result, (int64_t)j, number(value), type);
    }
}

void rt_trial_sequence(State *s, Value *dest, Value *lower, Value *upper, const unsigned char *info, unsigned slot) {
    TrialSequence layout;
    move_bytes(&layout, info, sizeof(layout));
    Trial *trial = (Trial *)s->targets[slot];
    int64_t lo = layout.flags & DRAW_LOW ? signed_bits(lower->bits) : 0;
    unsigned size = layout.parent ? trial->budgets[layout.parent - 1] : trial->request.size;
    int64_t hi = layout.flags & DRAW_HIGH ? signed_bits(upper->bits) : size;
    if (layout.flags & DRAW_EXCLUSIVE_LOW) ++lo;
    if (layout.flags & DRAW_EXCLUSIVE_HIGH) --hi;
    if (lo < 0) lo = 0;
    if (hi < lo && !(layout.flags & DRAW_HIGH)) hi = lo;
    if (hi < lo) trial_error(trial, layout.site, TRIAL_IMPOSSIBLE);
    if (hi >= TRIAL_DRAWS) trial_error(trial, layout.site, TRIAL_EXHAUSTED);
    size_t count = trial_next(trial, layout.site, U32 | (DRAW_LENGTH << 8), (uint64_t)lo, (uint64_t)hi);
    if (layout.length_only) {
        trial->budgets[layout.site] = count ? size / (unsigned)count : 0;
        replace(dest, number(count));
        replace(dest + 1, number(!trial->result.flags));
        return;
    }
    Value result = {0};
    if (!trial->result.flags && allocate_value(s, &result, count, layout.type))
        trial_error(trial, layout.site, TRIAL_EXHAUSTED);
    if (!trial->result.flags) {
        if (layout.type & LIST) trial_list(trial, &layout, result, count);
        else {
            for (size_t at = 0; at < count && !trial->result.flags;)
                at += trial_text(trial, &layout, result, at, count - at);
        }
    }
    if (trial->result.flags) release(result);
    else {
        result.length = (int64_t)count;
        replace(dest, result);
    }
    replace(dest + 1, number(!trial->result.flags));
}

typedef struct {
    unsigned index, repeat;
} TrialPending;

static size_t trial_expand(Trial *trial, const unsigned char *source, TrialPattern layout, unsigned site) {
    trial_next(trial, site, U32 | (DRAW_PATTERN << 8), 0, 0);
    unsigned root = layout.rules - 1;
    unsigned pending = trial_rule(source, root).minimum;
    unsigned remaining = TRIAL_DRAWS - trial->result.draws;
    unsigned budget = pending + trial->request.size;
    if (budget > remaining) budget = remaining;
    if (pending > budget) trial_error(trial, site, TRIAL_EXHAUSTED);
    TrialPending stack[TRIAL_PATTERN_DEPTH + 2] = {{root, 1}};
    unsigned depth = 1;
    size_t bytes = 0;
    while (depth && !trial->result.flags) {
        if (depth > TRIAL_PATTERN_DEPTH) {
            trial_error(trial, site, TRIAL_EXHAUSTED);
            break;
        }
        TrialPending *top = stack + depth - 1;
        unsigned index = top->index;
        if (!--top->repeat) --depth;
        TrialRule rule = trial_rule(source, index);
        pending -= rule.minimum;
        if (rule.kind == RULE_EMPTY) continue;
        if (rule.kind == RULE_SEQUENCE) {
            pending += rule.minimum;
            stack[depth++] = (TrialPending){rule.right, 1};
            stack[depth++] = (TrialPending){rule.left, 1};
            continue;
        }
        uint32_t flags = U32 | (DRAW_RULE << 8) | (index << 16);
        unsigned available = --budget - pending;
        if (rule.kind == RULE_GLYPH) {
            uint32_t key = (uint32_t)trial_next(trial, site, flags, 0, rule.high);
            if (trial->result.flags) break;
            uint32_t code = trial_glyph(source, rule, key);
            unsigned char *dest = trial->matched + bytes;
            bytes += layout.type == UTF16 ? 2 * encode_utf16(dest, code) : encode_utf8(dest, code);
        } else if (rule.kind == RULE_SPLIT) {
            unsigned a = trial_rule(source, rule.left).minimum;
            unsigned b = trial_rule(source, rule.right).minimum;
            bool right = trial_next(trial, site, flags, a > available, b <= available);
            pending += right ? b : a;
            stack[depth++] = (TrialPending){right ? rule.right : rule.left, 1};
        } else {
            unsigned cost = trial_rule(source, rule.left).minimum;
            unsigned limit = available / cost;
            if (limit > rule.high) limit = rule.high;
            unsigned count = (unsigned)trial_next(trial, site, flags, rule.low, limit);
            pending += count * cost;
            if (count) stack[depth++] = (TrialPending){rule.left, count};
        }
    }
    return bytes;
}

void rt_trial_pattern(State *s, Value *dest, unsigned site, unsigned slot, const unsigned char *source) {
    TrialPattern layout;
    move_bytes(&layout, source, sizeof(layout));
    Trial *trial = (Trial *)s->targets[slot];
    size_t bytes = trial_expand(trial, source, layout, site);
    size_t count = layout.type == UTF16 ? bytes / 2 : bytes;
    Value result = {0};
    if (!trial->result.flags && allocate_value(s, &result, count, layout.type))
        trial_error(trial, site, TRIAL_EXHAUSTED);
    if (!trial->result.flags) {
        if (bytes) move_bytes(data(result), trial->matched, bytes);
        result.length = (int64_t)count;
        replace(dest, result);
    }
    replace(dest + 1, number(!trial->result.flags));
}

static inline void trial_note_bytes(Trial *trial, const unsigned char *bytes, size_t length, unsigned site) {
    if (length < TRIAL_NOTES - trial->result.notes) {
        move_bytes(trial->notes + trial->result.notes, bytes, length);
        trial->result.notes += (unsigned)length;
        trial->notes[trial->result.notes++] = '\n';
    } else trial_error(trial, site, TRIAL_EXHAUSTED);
}

void rt_trial_note_span(State *s, const unsigned char *bytes, size_t length, unsigned site, unsigned slot) {
    trial_note_bytes((Trial *)s->targets[slot], bytes, length, site);
}

void rt_trial_operation(State *s, Value *dest, Value *a, Value *b, uint64_t schema, unsigned slot) {
    Trial *trial = (Trial *)s->targets[slot];
    unsigned site = (unsigned)(schema >> 40);
    unsigned action = (schema >> 8) & 255;
    if (action == TRIAL_EVENT) {
        unsigned event = (schema >> 24) & 65535;
        if (trial->events[event] == INT64_MAX) trial_error(trial, site, TRIAL_EXHAUSTED);
        else ++trial->events[event];
        trial_observe(trial, OBS_EVENT, site, event);
    } else if (action == TRIAL_REJECT) trial_error(trial, site, TRIAL_DECLINED);
    else if (action == TRIAL_NOTE) trial_note_bytes(trial, data(*a), (size_t)a->length, site); else trial_draw(trial, dest, a, b, schema);
}

static bool trial_execute(Trial *trial, Entry entry, Launch layout, Machine *machine,
                          uintptr_t *targets, CpuResolver resolve, const NativeDiagnosticPlan *plan, unsigned char *scratch) {
    TrialHeader h = trial->header;
    TrialResult *result = &trial->result;
    trial->cursor = trial->pin_end = 0;
    *result = (TrialResult){.version = TRIAL_VERSION, .index = h.index, .message = TRIAL_RESULT, .events = h.events};
    trial->instant = trial->random = trial->faults = trial->scheduling = 0;
    for (unsigned j = 0; j < h.events; ++j) trial->events[j] = 0;
    if (h.flags) move_bytes(trial->required, targets + h.offset, h.flags);
    if (h.tracing) {
        trial->expected_output = trial->output;
        trial->output = 0;
        trial->trace = targets + h.slot + 1;
        trial->trace[0] = (uintptr_t)trial->observations;
        trial->trace[1] = (uintptr_t)(trial->observations + TRIAL_TRACE + 1);
    }
    State state;
    launch_state(&state, layout, machine, targets, resolve);
    if (plan) {
        NativeDiagnosticTarget target = {scratch, scratch + h.diagnostic_stride, h.diagnostic_stride, h.diagnostic_stride};
        unsigned char *payload = scratch + sizeof(NativeDiagnosticPacket);
        NativeOutcomePair completed = {0};
        if (plan->register_result)
            completed = ((NativeDiagnosticRegisterEntry)(uintptr_t)entry)(&state, NULL, NULL, 0, payload, &target);
        else completed.tag = ((NativeDiagnosticIndirectEntry)(uintptr_t)entry)(&state, NULL, NULL, 0, payload, &target);
        if (completed.tag >= OUTCOME_ERROR_TAG) {
            const NativeDiagnosticAlternative *item = native_outcome_alternative(plan, (unsigned)completed.tag);
            if (!item) return false;
            if (plan->register_result) __builtin_memcpy(payload, &completed.payload, item->payload_bytes);
            state.tag = outcome_tag_family(item->tag);
            state.problem = state.tag == PANIC ? P_CUSTOM : E_CUSTOM;
            return_native_reason(&state.reason, plan, item->tag, scratch);
            result->status = state.tag;
        } else result->status = (unsigned)completed.tag;
    } else result->status = (unsigned)entry(&state, NULL, NULL);
    launch_join(&state);
    if (h.tracing) {
        if (trial->trace[0] == trial->trace[1]) trial_error(trial, 0, TRIAL_EXHAUSTED);
        else result->observations = (unsigned)((trial->trace[0] - (uintptr_t)trial->observations) / sizeof(uint64_t));
    }
    if (trial_exact(trial->request.command) && result->draws != trial->request.count &&
        !(result->flags & TRIAL_DIVERGED)) {
        trial_error(trial, result->draws < trial->request.count ? trial->supplied[result->draws].site : 0,
                    TRIAL_DIVERGED);
        ++result->divergence;
    }
    const unsigned char *reason = NULL, *secondary_reason = NULL;
    if (result->status) {
        size_t length;
        if (state.reason.form == REASON_NATIVE && plan) {
            unsigned char *buffer = scratch + 2 * (size_t)h.diagnostic_stride;
            NativeDiagnosticText text = {.data = buffer, .capacity = TRIAL_MESSAGE};
            const NativeDiagnosticPacket *packet = native_reason_packet(state.reason);
            if (!packet || !packet->alternative) return false;
            result->outcome = packet->alternative->payload_type;
            native_diagnostic_text(&text, packet);
            reason = buffer;
            length = text.count;
        } else {
            Value legacy = reason_view(state.problem, &state.reason);
            reason = data(legacy);
            length = (size_t)legacy.length;
        }
        result->problem = state.problem;
        result->line = state.line;
        result->reason = length > TRIAL_MESSAGE ? TRIAL_MESSAGE : (unsigned)length;
        if (length > TRIAL_MESSAGE) result->flags |= TRIAL_TRUNCATED;
        if (state.secondary.tag) {
            Diagnostic other = state.secondary;
            if (other.reason.form == REASON_NATIVE && plan) {
                unsigned char *buffer = scratch + 2 * (size_t)h.diagnostic_stride + TRIAL_MESSAGE;
                NativeDiagnosticText text = {.data = buffer, .capacity = TRIAL_MESSAGE};
                const NativeDiagnosticPacket *packet = native_reason_packet(other.reason);
                if (!packet || !packet->alternative) return false;
                result->secondary_outcome = packet->alternative->payload_type;
                native_diagnostic_text(&text, packet);
                secondary_reason = buffer;
                length = text.count;
            } else {
                Value legacy = reason_view(other.problem, &other.reason);
                secondary_reason = data(legacy);
                length = (size_t)legacy.length;
            }
            result->secondary = other.tag;
            result->secondary_problem = other.problem;
            result->secondary_line = other.line;
            result->secondary_length = length > TRIAL_MESSAGE ? TRIAL_MESSAGE : (unsigned)length;
            if (length > TRIAL_MESSAGE) result->flags |= TRIAL_TRUNCATED;
            if (other.more) result->flags |= TRIAL_MORE;
        }
    } else result->notes = 0;
    if (h.flags && (result->status || result->flags || trial->request.command == TRIAL_SHRINK ||
                    trial->request.command == TRIAL_CONFIRM))
        move_bytes(targets + h.offset, trial->required, h.flags);
    bool sent = trial_write(h.output, result, sizeof(*result)) &&
                trial_write(h.output, trial->draws, result->draws * sizeof(TrialDraw)) &&
                trial_write(h.output, trial->events, h.events * sizeof(uint64_t)) &&
                trial_write(h.output, trial->observations, result->observations * sizeof(uint64_t)) &&
                trial_write(h.output, trial->notes, result->notes) &&
                trial_write(h.output, reason, result->reason) &&
                trial_write(h.output, secondary_reason, result->secondary_length);
    if (!launch_release(&state) || !sent) return false;
    return !h.probes || !rt_cover_record(targets + h.offset, h.probes, h.output, h.layout);
}

static int trial_run(Entry entry, const unsigned char *info, unsigned mode, Launch layout,
                     uintptr_t *targets, Machine *machine, CpuResolver resolve) {
    TrialHeader header;
    move_bytes(&header, info, sizeof(header));
    if (header.version != TRIAL_VERSION || header.events > TRIAL_EVENTS || header.site_count > TRIAL_DRAWS ||
        header.slot >= layout.slots || header.offset > header.slot ||
        header.tracing > 1 || (header.tracing && layout.slots - header.slot < 3) ||
        header.probes > TRIAL_PROBES || header.flags > TRIAL_PROBES || (header.probes && header.flags) ||
        header.diagnostic_stride > MAX_STACK || header.diagnostic_stride % WHOLE_SLOT_SIZE) return 125;
    unsigned counters = header.slot - header.offset;
    if ((header.flags + 7) / 8 > counters || header.probes + (header.probes + 511) / 512 > counters) return 125;
    bool skip = machine && mode && !(machine->facilities & mode);
    TrialResult ready = {.version = TRIAL_VERSION, .index = header.index, .message = skip ? TRIAL_SKIP : TRIAL_READY};
    if (!trial_write(header.output, &ready, sizeof(ready))) return 125;
    if (skip) return 0;
    size_t bytes = sizeof(Trial) + (header.tracing ? (TRIAL_TRACE + 1) * sizeof(uint64_t) + TRIAL_OUTPUT : 0);
    size_t scratch_offset = (bytes + 15u) & ~(size_t)15u;
    const NativeDiagnosticPlan *plan = NULL;
    if (header.diagnostic_stride) {
        plan = (const NativeDiagnosticPlan *)(const void *)(info + sizeof(header));
        if (native_diagnostic_bytes(plan->payload_bytes) > header.diagnostic_stride ||
            plan->secondary_bytes > header.diagnostic_stride ||
            (plan->register_result && plan->payload_bytes > WHOLE_SLOT_SIZE)) return 125;
        bytes = scratch_offset + 2 * (size_t)header.diagnostic_stride + 2 * TRIAL_MESSAGE;
    }
    long space = linux_call(9, 0, (long)bytes, 3, 34, -1, 0);
    if (space <= 0) {
        if (!space) linux_call(11, 0, (long)bytes, 0, 0, 0, 0);
        return 125;
    }
    Trial *trial = (Trial *)space;
    trial->header = header;
    targets[header.slot] = (uintptr_t)trial;
    int code = 125;
    while (trial_read(header.input, &trial->request, sizeof(trial->request))) {
        TrialRequest request = trial->request;
        if (request.command == TRIAL_PASS || request.command == TRIAL_FAIL) {
            code = request.command == TRIAL_FAIL;
            break;
        }
        if (request.command > TRIAL_MUTATE || request.size > TRIAL_SIZE || request.count > TRIAL_DRAWS ||
            !trial_read(header.input, trial->supplied, request.count * sizeof(TrialDraw)))
            break;
        if (!trial_execute(trial, entry, layout, machine, targets, resolve, plan,
                           plan ? (unsigned char *)trial + scratch_offset : NULL)) break;
    }
    targets[header.slot] = 0;
    if (header.tracing) targets[header.slot + 1] = targets[header.slot + 2] = 0;
    if (linux_call(11, space, (long)bytes, 0, 0, 0, 0) < 0) return 125;
    return code;
}

int rt_trial_launch(Entry entry, const unsigned char *info, unsigned mode, Launch layout, uintptr_t *targets) {
    return trial_run(entry, info, mode, layout, targets, NULL, NULL);
}

int rt_trial_dispatch(Entry entry, const unsigned char *info, unsigned mode, Launch layout,
                      uintptr_t *targets, CpuResolver resolve) {
    Machine machine;
    machine.facilities = cpu_facilities();
    return trial_run(entry, info, mode, layout, targets, &machine, resolve);
}

int rt_trial_processor(Entry entry, const unsigned char *info, unsigned mode, Launch layout,
                       uintptr_t *targets, CpuResolver resolve) {
    Machine machine;
    snapshot_processor(&machine);
    return trial_run(entry, info, mode, layout, targets, &machine, resolve);
}

int rt_trial_machine(Entry entry, const unsigned char *info, unsigned mode, Launch layout,
                     uintptr_t *targets, CpuResolver resolve) {
    Machine machine;
    snapshot_machine(&machine);
    return trial_run(entry, info, mode, layout, targets, &machine, resolve);
}
