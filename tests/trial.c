#include "launch.h"
#include "sim.h"
#include "trial_layout.h"
#include "unicode.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int rt_trial_launch(Entry, const unsigned char *, unsigned, Launch, uintptr_t *);
void rt_trial_operation(State *, Value *, Value *, Value *, uint64_t, unsigned);
void rt_trial_sequence(State *, Value *, Value *, Value *, const unsigned char *, unsigned);
void rt_trial_pattern(State *, Value *, unsigned, unsigned, const unsigned char *);

enum { SLOT = 7, CASES = 256, CAPACITY = 512 };

static void draw_sequence(State *s, Type type, unsigned index) {
    TrialSequence layout = {.site = index, .type = type, .flags = DRAW_LOW | DRAW_HIGH};
    Value values[2] = {0};
    Value minimum = number(1), maximum_size = number(40);
    rt_trial_sequence(s, values, &minimum, &maximum_size, (const unsigned char *)&layout, SLOT);
    Value v = values[0];
    assert(values[1].bits == 1 && v.length > 0 && v.length <= 40);
    if (type & LIST) {
        assert(v.stride == 2);
        for (int64_t j = 0; j < v.length; ++j) {
            int64_t x = signed_bits(list_value(v, j, I16).bits);
            assert(x >= INT16_MIN && x <= INT16_MAX);
        }
    } else {
        for (size_t at = 0; at < (size_t)v.length;) {
            uint32_t scalar;
            size_t left = (size_t)v.length - at;
            size_t width = type == UTF16 ? decode_utf16(data(v) + 2 * at, left, &scalar) :
                                          decode_utf8(data(v) + at, left, &scalar);
            assert(width && scalar <= 0x10ffff && (scalar < 0xd800 || scalar > 0xdfff));
            at += width;
        }
    }
    release(v);
}

static void pattern(State *s) {
    static const struct {
        TrialPattern layout;
        TrialRule rules[4];
        TrialRange ranges[2];
    } program = {
        {UTF8, 4, 2},
        {
            {RULE_GLYPH, 0, 0, 1, 0, 25},
            {RULE_GLYPH, 1, 1, 1, 0, 15},
            {RULE_SPLIT, 0, 1, 2, 0, 1},
            {RULE_REPEAT, 2, 0, 3, 1, 40}
        },
        {{'a', 26}, {0x1f600, 16}}
    };
    unsigned char unaligned[sizeof(program) + 1];
    memcpy(unaligned + 1, &program, sizeof(program));
    Value values[2] = {0};
    rt_trial_pattern(s, values, 4, SLOT, unaligned + 1);
    Value text = values[0];
    assert(values[1].bits == 1);
    assert(text.length > 0 && text.length <= 160);
    unsigned count = 0;
    for (size_t at = 0; at < (size_t)text.length;) {
        uint32_t code;
        size_t width = decode_utf8(data(text) + at, (size_t)text.length - at, &code);
        assert(width && ((code >= 'a' && code <= 'z') || (code >= 0x1f600 && code <= 0x1f60f)));
        at += width;
        ++count;
    }
    assert(count >= 1 && count <= 40);
    release(text);
}

static int sample(State *s, Value *dest, Value *args) {
    assert(!dest && !args);
    Value lower = number((uint64_t)-11), upper = number(30), values[2] = {0};
    uint64_t schema = I8 | (DRAW_VALUE << 8) | ((DRAW_LOW | DRAW_HIGH) << 16);
    rt_trial_operation(s, values, &lower, &upper, schema, SLOT);
    if (!values[1].bits) return OK;
    int64_t x = signed_bits(values[0].bits);
    assert(x >= -11 && x <= 30);
    draw_sequence(s, UTF8, 1);
    draw_sequence(s, UTF16, 2);
    draw_sequence(s, LIST | I16, 3);
    pattern(s);
    rt_trial_operation(s, NULL, NULL, NULL, (TRIAL_EVENT << 8) | (UINT64_C(5) << 40), SLOT);
    ++s->targets[0];
    if (s->targets[1])
        rt_trial_operation(s, NULL, NULL, NULL, (TRIAL_REJECT << 8) | (UINT64_C(6) << 40), SLOT);
    return OK;
}

static int launch(FILE *input, FILE *output, uintptr_t *targets) {
    rewind(input);
    rewind(output);
    TrialHeader header = {.version = TRIAL_VERSION, .index = 42, .slot = SLOT, .events = 1,
                          .flags = 8, .site_count = 7, .input = fileno(input), .output = fileno(output)};
    Launch layout = {.slots = SLOT + 1};
    int result = rt_trial_launch(sample, (const unsigned char *)&header, 0, layout, targets);
    assert(!targets[SLOT]);
    rewind(output);
    TrialResult ready;
    assert(fread(&ready, sizeof(ready), 1, output) == 1);
    assert(ready.message == TRIAL_READY && ready.index == 42 && ready.version == TRIAL_VERSION);
    return result;
}

static unsigned read_result(FILE *output, TrialDraw *draws, unsigned flags) {
    TrialResult result;
    assert(fread(&result, sizeof(result), 1, output) == 1);
    assert(result.message == TRIAL_RESULT && result.index == 42 && result.version == TRIAL_VERSION);
    assert(result.status == OK && result.flags == flags && result.draws > 0 && result.draws <= CAPACITY);
    assert(result.events == 1 && !result.notes && !result.reason && !result.secondary_length);
    assert(fread(draws, sizeof(*draws), result.draws, output) == result.draws);
    for (unsigned j = 0; j < result.draws; ++j) {
        assert(draws[j].low <= draws[j].value && draws[j].value <= draws[j].high);
        assert(draws[j].site <= 4);
    }
    uint64_t event;
    assert(fread(&event, sizeof(event), 1, output) == 1);
    assert(event == (flags != TRIAL_DIVERGED));
    return result.draws;
}

enum { SIM_WORKERS = 48, SIM_ROUNDS = 16, SIM_BLOCK_TASKS = 9, SIM_ARGUMENT = 1 | (1 << 16) };

static int sim_inner(State *s, Value *result, Value *args) {
    assert(!s->frame && !s->stack);
    uint64_t value = args->bits;
    Frame frame = {.stack_limit = s->stack_limit};
    s->frame = &frame;
    s->line = 1000 + (unsigned)value;
    Trial *trial = (Trial *)s->targets[SLOT];
    sim_sleep(s, 0, *trial_clock(trial) + (value % 7 + 1));
    assert(s->frame == &frame && s->line == 1000 + (unsigned)value);
    assert(!allocate_value(s, result, 1, LIST | I32));
    Value item = number(value * 3);
    assert(!rt_append(s, result, &item, NULL, LIST | I32));
    sim_point(s, 1);
    assert(s->frame == &frame && s->line == 1000 + (unsigned)value);
    s->frame = NULL;
    return OK;
}

static int sim_outer(State *s, Value *result, Value *args) {
    Value handle = {0};
    if (args->bits % 2) {
        Value settings[] = {bytes("worker", 6), number(65536), number(args->bits % 16)};
        uint64_t layout = SIM_ARGUMENT | (UINT64_C(32768) << 32);
        assert(!rt_sim_start(s, &handle, args, sim_inner, layout, settings));
        assert(!rt_sim_join(s, result, &handle));
    } else {
        assert(!rt_sim_spawn(s, &handle, args, sim_inner, SIM_ARGUMENT, 65536));
        assert(!rt_sim_await(s, result, &handle));
    }
    assert(!handle.bits);
    return OK;
}

/* Counts the workers that slept for delay, which then end, or fail. */
typedef struct { unsigned count; bool fails; uint64_t delay; } Late;

static int sim_late(State *s, Value *result, Value *args) {
    assert(result);
    Late *late = (Late *)(uintptr_t)args->bits;
    sim_sleep(s, 2, *trial_clock((Trial *)s->targets[SLOT]) + late->delay);
    ++late->count;
    return late->fails ? failure(s, E_ENCODING) : OK;
}

static int sim_block(State *s, Value *result, Value *args) {
    assert(result);
    Frame frame = {.stack_limit = s->stack_limit}, *outer = s->frame;
    s->frame = &frame;
    Late soon = {.delay = 3}, *slow = (Late *)(uintptr_t)args->bits;
    Value block = {0}, node = {0}, count = number(2), short_task = number((uintptr_t)&soon), handle = {0}, thread = {0};
    unsigned before = slow->count;
    assert(!rt_sim_enter(s, &block, &count, &node));
    for (unsigned j = 0; j < 5; ++j) assert(!rt_sim_spawn(s, &handle, &short_task, sim_late, SIM_ARGUMENT, 65536));
    assert(!rt_sim_start(s, &thread, args, sim_late, SIM_ARGUMENT | (UINT64_C(32768) << 32), NULL));
    // The block waits for its tasks, not for the thread.
    assert(!rt_sim_close(s, &block, &node));
    assert(!block.bits && !frame.duties && soon.count == 5 && slow->count == before);
    assert(!rt_sim_join(s, NULL, &thread) && slow->count > before);
    // A block that another failure ends waits as well.
    Value start = number(frame.duties);
    assert(!rt_sim_enter(s, &block, &count, &node));
    assert(!rt_sim_spawn(s, &handle, &short_task, sim_late, SIM_ARGUMENT, 65536));
    assert(failure(s, E_DENIED) == ERROR);
    rt_unwind(s, &start);
    assert(s->tag == ERROR && s->problem == E_DENIED && soon.count == 6 && !frame.duties);
    s->tag = s->problem = 0;
    // The first task that failed, in the order of their start, is the one reported.
    Late broken = {.delay = 1, .fails = true};
    Value failing = number((uintptr_t)&broken);
    assert(!rt_sim_enter(s, &block, &count, &node));
    assert(!rt_sim_spawn(s, &handle, &short_task, sim_late, SIM_ARGUMENT, 65536));
    assert(!rt_sim_spawn(s, &handle, &failing, sim_late, SIM_ARGUMENT, 65536));
    assert(rt_sim_close(s, &block, &node) == ERROR && s->problem == E_ENCODING);
    assert(soon.count == 7 && broken.count == 1 && !frame.duties);
    s->tag = s->problem = 0;
    count.bits = 0;
    assert(rt_sim_enter(s, &block, &count, &node) == ERROR && s->problem == E_DENIED && !frame.duties);
    s->tag = s->problem = 0;
    s->frame = outer;
    return OK;
}

static int sim_case(State *s, Value *out, Value *args) {
    assert(!out && !args);
    Frame frame = {.stack_limit = MAX_STACK};
    s->frame = &frame;
    s->line = 51;
    Value node = {0}, count = number(16), scheduler = {0};
    assert(!rt_sim_open(s, &scheduler, &count, &node, 0, SLOT));
    assert(s->simulation && frame.duties);
    Value handles[SIM_WORKERS] = {0};
    for (unsigned j = 0; j < SIM_WORKERS; ++j) {
        Value input = number(j);
        assert(!rt_sim_spawn(s, handles + j, &input, sim_outer, SIM_ARGUMENT, 65536));
        assert(s->line == 51 && s->frame == &frame);
    }
    for (unsigned j = SIM_WORKERS; j; --j) {
        Value result = {0};
        assert(!rt_sim_await(s, &result, handles + j - 1));
        assert(result.length == 1 && list_value(result, 0, I32).bits == (j - 1) * 3);
        assert(s->line == 51 && s->frame == &frame);
        release(result);
    }
    assert(*trial_clock((Trial *)s->targets[SLOT]) == 7);
    Late slow = {.delay = 1000};
    Value waiting = {0}, result = {0}, input = number((uintptr_t)&slow);
    assert(!rt_sim_spawn(s, &waiting, &input, sim_late, SIM_ARGUMENT, 65536));
    assert(!sim_block(s, &result, &input));
    Value nested = {0};
    assert(!rt_sim_spawn(s, &nested, &input, sim_block, SIM_ARGUMENT, 65536));
    assert(!rt_sim_await(s, &result, &nested));
    assert(!rt_sim_await(s, &result, &waiting) && slow.count == 3);
    assert(!rt_sim_close(s, &scheduler, &node));
    assert(!s->simulation && !frame.duties && !s->heap);
    s->frame = NULL;
    return OK;
}

static void sim_cases(FILE *input, FILE *output) {
    rewind(input);
    rewind(output);
    TrialRequest request = {.command = TRIAL_GENERATE};
    for (unsigned j = 0; j < SIM_ROUNDS; ++j) {
        request.seed = trial_mix(j);
        assert(fwrite(&request, sizeof(request), 1, input) == 1);
    }
    request.command = TRIAL_PASS;
    assert(fwrite(&request, sizeof(request), 1, input) == 1);
    rewind(input);
    TrialHeader header = {.version = TRIAL_VERSION, .index = 8, .slot = SLOT, .site_count = 1,
                          .input = fileno(input), .output = fileno(output), .tracing = 1};
    uintptr_t targets[SLOT + 3] = {0};
    Launch layout = {.slots = SLOT + 3};
    assert(!rt_trial_launch(sim_case, (const unsigned char *)&header, 0, layout, targets));
    assert(!targets[SLOT] && !targets[SLOT + 1] && !targets[SLOT + 2]);
    rewind(output);
    TrialResult result;
    assert(fread(&result, sizeof(result), 1, output) == 1 && result.message == TRIAL_READY);
    for (unsigned j = 0; j < SIM_ROUNDS; ++j) {
        assert(fread(&result, sizeof(result), 1, output) == 1);
        assert(result.message == TRIAL_RESULT && !result.status && !result.flags);
        assert(result.tasks == 2 * SIM_WORKERS + 2 * SIM_BLOCK_TASKS + 2 && result.draws && result.observations);
        for (unsigned i = 0; i < result.draws; ++i) {
            TrialDraw draw;
            assert(fread(&draw, sizeof(draw), 1, output) == 1);
            assert(draw.flags == (U64 | (DRAW_SCHEDULE << 8)));
            assert(draw.low <= draw.value && draw.value <= draw.high);
        }
        assert(!(result.observations & 1));
        for (unsigned i = 0; i < result.observations; i += 2) {
            uint64_t step[2];
            assert(fread(step, sizeof(step), 1, output) == 1);
            assert(step[0] >> 56 == OBS_SCHEDULE && step[1] <= result.tasks);
        }
    }
}

void trial_tests(void) {
    FILE *input = tmpfile(), *output = tmpfile();
    assert(input && output);
    assert(!setvbuf(output, NULL, _IONBF, 0));
    sim_cases(input, output);
    rewind(input);
    rewind(output);
    uintptr_t targets[SLOT + 1] = {0};
    TrialDraw draws[CAPACITY], replay[CAPACITY];
    TrialRequest request = {.command = TRIAL_GENERATE, .size = 100};
    TrialRequest finish = {.command = TRIAL_PASS};
    for (unsigned j = 0; j < CASES; ++j) {
        request.ordinal = j;
        request.seed = trial_mix(j);
        assert(fwrite(&request, sizeof(request), 1, input) == 1);
    }
    assert(fwrite(&finish, sizeof(finish), 1, input) == 1);
    assert(!launch(input, output, targets));
    assert(targets[0] == CASES);
    for (unsigned j = 0; j < CASES; ++j) request.count = read_result(output, draws, 0);
    rewind(input);
    request.command = TRIAL_CONFIRM;
    assert(fwrite(&request, sizeof(request), 1, input) == 1);
    assert(fwrite(draws, sizeof(*draws), request.count, input) == request.count);
    assert(fwrite(&finish, sizeof(finish), 1, input) == 1);
    assert(!launch(input, output, targets));
    assert(targets[0] == CASES);
    assert(read_result(output, replay, 0) == request.count);
    assert(!memcmp(replay, draws, request.count * sizeof(*draws)));
    rewind(input);
    request.command = TRIAL_REPLAY;
    draws[0].low++;
    assert(fwrite(&request, sizeof(request), 1, input) == 1);
    assert(fwrite(draws, sizeof(*draws), request.count, input) == request.count);
    assert(fwrite(&finish, sizeof(finish), 1, input) == 1);
    assert(!launch(input, output, targets));
    assert(read_result(output, replay, TRIAL_DIVERGED) == 1);
    rewind(input);
    targets[1] = 1;
    request.command = TRIAL_GENERATE;
    request.count = 0;
    assert(fwrite(&request, sizeof(request), 1, input) == 1);
    assert(fwrite(&finish, sizeof(finish), 1, input) == 1);
    assert(!launch(input, output, targets));
    read_result(output, replay, TRIAL_DECLINED);
    assert(targets[0] == CASES);
    for (unsigned j = 0; j < 3; ++j) {
        rewind(input);
        request = (TrialRequest){.command = TRIAL_REPLAY};
        if (j == 0) request.command = UINT32_MAX;
        if (j == 1) request.count = TRIAL_DRAWS + 1;
        if (j == 2) request.size = TRIAL_SIZE + 1;
        assert(fwrite(&request, sizeof(request), 1, input) == 1);
        assert(launch(input, output, targets) == 125);
        assert(targets[0] == CASES);
    }
    assert(!fclose(input) && !fclose(output));
}
