#include "risc_frame.h"
#include "listing.h"
#include "native_output.h"
#include "native_placement.h"
#include <elf.h>
#include <unistd.h>

enum {
    LINUX_WRITE = 64, LINUX_EXIT = 93, LINUX_SIGACTION = 134, LINUX_SIGPIPE = 13,
    LINUX_EINTR = 4, LINUX_MMAP = 222, READ_WRITE = 3, PRIVATE_ANONYMOUS = 34
};

static void writer(Risc *e) {
    r_bind(e, &e->writer);
    Label *loop = r_label(), *failed = r_label(), *done = r_label();
    r_move(e, RR_A3, RR_A0);
    r_branch(e, RC_EQ, RR_A2, RR_ZERO, done);
    r_bind(e, loop);
    r_move(e, RR_A0, RR_A3);
    r_syscall(e, LINUX_WRITE);
    r_load(e, RR_T0, (uint64_t)-LINUX_EINTR);
    r_branch(e, RC_EQ, RR_A0, RR_T0, loop);
    r_branch(e, RC_GE, RR_ZERO, RR_A0, failed);
    r_binary(e, ADD, RR_A1, RR_A1, RR_A0);
    r_binary(e, SUB, RR_A2, RR_A2, RR_A0);
    r_branch(e, RC_NE, RR_A2, RR_ZERO, loop);
    r_bind(e, done);
    r_load(e, RR_A0, 0);
    r_return(e);
    r_bind(e, failed);
    r_load(e, RR_A0, 1);
    r_return(e);
    list_region(e->program, e->writer.position, e->code.size, "rt_output");
}

void r_message(Risc *e, unsigned fd, const void *bytes, size_t length) {
    size_t at = e->data.size;
    append(&e->data, bytes, length);
    r_load(e, RR_A0, fd);
    r_address(e, RR_A1, at);
    r_load(e, RR_A2, length);
    r_call(e, &e->writer);
}

static void report(Risc *e, const char *text) {
    r_message(e, 2, text, strlen(text));
    r_load(e, RR_A0, 1);
    r_jump(e, &e->exit);
}

static void handle_output(Risc *e) {
    size_t first = e->data.size;
    uint64_t action[] = {1, 0, 0, 0};
    uint64_t pad = 0;
    if (first % 8) append(&e->data, &pad, 8 - first % 8);
    r_load(e, RR_A0, LINUX_SIGPIPE);
    r_address(e, RR_A1, e->data.size);
    append(&e->data, action, sizeof(action));
    r_load(e, RR_A2, 0);
    r_load(e, RR_A3, 8);
    r_syscall(e, LINUX_SIGACTION);
    Label *ready = r_label();
    r_branch(e, RC_EQ, RR_A0, RR_ZERO, ready);
    report(e, "qs: cannot initialize output handling\n");
    r_bind(e, ready);
    list_data(e->program, first, e->data.size, "output setup", NULL);
}

static void direct(Risc *e, Output *head, unsigned status) {
    size_t start = e->code.size;
    while (head && !head->bytes.size) head = head->next;
    if (head) handle_output(e);
    for (Output *o = head; o; o = o->next) {
        if (!o->bytes.size) continue;
        size_t at = e->data.size;
        r_message(e, 1, o->bytes.data, o->bytes.size);
        r_branch(e, RC_EQ, RR_A0, RR_ZERO, &o->resume);
        report(e, format("err at line %u: WriteFailed\n", o->token->line));
        r_bind(e, &o->resume);
        list_data(e->program, at, e->data.size, "output and error", o->token);
    }
    r_load(e, RR_A0, status);
    r_bind(e, &e->exit);
    r_syscall(e, LINUX_EXIT);
    Function *f = e->program->main->function;
    Token *site = f->implicit && f->body && f->body->a ? f->body->a->token : f->name;
    list_function(e->program, start, e->code.size, "_start", site);
    e->helper_start = e->code.size;
    if (head) writer(e);
    e->program->footprint.direct = true;
}

void r_output_entry(Risc *e, Label *print, Label *report, bool prints, bool reports) {
    if (!prints || !reports) {
        r_bind(e, prints ? print : report);
        return;
    }
    Label *start = r_label();
    r_bind(e, report);
    r_load(e, RR_T4, STDERR_FILENO);
    r_jump(e, start);
    r_bind(e, print);
    r_load(e, RR_T4, STDOUT_FILENO);
    r_bind(e, start);
}

static void decimal_output(Risc *e) {
    size_t entry = e->code.size;
    r_output_entry(e, &e->decimal, &e->report_decimal, e->prints, e->reports);
    Label *next = r_label(), *write = r_label(), *positive = r_label();
    r_step(e, RR_SP, RR_SP, -32);
    r_memory(e, false, 8, RR_LR, RR_SP, 24);
    r_step(e, RR_T3, RR_SP, 24);
    r_load(e, RR_T2, 10);
    r_branch(e, RC_EQ, RR_A1, RR_ZERO, positive);
    r_binary(e, SUB, RR_A0, RR_ZERO, RR_A0);
    r_bind(e, positive);
    r_bind(e, next);
    r_binary(e, R_UDIV, RR_T0, RR_A0, RR_T2);
    if (e->arm) r_msub(e, RR_T1, RR_T0, RR_T2, RR_A0);
    else r_binary(e, R_UREM, RR_T1, RR_A0, RR_T2);
    r_step(e, RR_T3, RR_T3, -1);
    r_step(e, RR_T1, RR_T1, '0');
    r_move(e, RR_A0, RR_T0);
    r_memory(e, false, 1, RR_T1, RR_T3, 0);
    r_branch(e, RC_NE, RR_A0, RR_ZERO, next);
    r_branch(e, RC_EQ, RR_A1, RR_ZERO, write);
    r_load(e, RR_T1, '-');
    r_step(e, RR_T3, RR_T3, -1);
    r_memory(e, false, 1, RR_T1, RR_T3, 0);
    r_bind(e, write);
    if (e->prints && e->reports) r_move(e, RR_A0, RR_T4);
    else r_load(e, RR_A0, e->reports ? STDERR_FILENO : STDOUT_FILENO);
    r_move(e, RR_A1, RR_T3);
    r_step(e, RR_A2, RR_SP, 24);
    r_binary(e, SUB, RR_A2, RR_A2, RR_T3);
    r_call(e, &e->writer);
    r_memory(e, true, 8, RR_LR, RR_SP, 24);
    r_step(e, RR_SP, RR_SP, 32);
    r_return(e);
    list_region(e->program, entry, e->code.size, "rt_decimal");
}

static void map_stack(Risc *e) {
    Label *success = r_label();
    r_load(e, RR_A0, 0);
    r_load(e, RR_A1, MAX_STACK + STACK_RECOVERY);
    r_load(e, RR_A2, READ_WRITE);
    r_load(e, RR_A3, PRIVATE_ANONYMOUS);
    r_load(e, RR_A4, UINT64_MAX);
    r_load(e, RR_A5, 0);
    r_syscall(e, LINUX_MMAP);
    r_branch(e, RC_GE, RR_A0, RR_ZERO, success);
    size_t first = e->data.size;
    report(e, "qs: cannot allocate program stack\n");
    list_data(e->program, first, e->data.size, "stack setup", NULL);
    r_bind(e, success);
    r_step(e, RR_LIMIT, RR_A0, STACK_RECOVERY);
    r_step(e, RR_SP, RR_LIMIT, MAX_STACK);
}

void r_startup(Risc *e) {
    size_t start = e->code.size;
    if (e->writes) handle_output(e);
    if (e->guard) map_stack(e);
    for (Module *m = e->program->modules; m; m = m->next) {
        for (AtomicCell *cell = m->atomics; cell; cell = cell->next) {
            if (!cell->retained || !cell->initial) continue;
            r_load(e, RR_T1, cell->initial);
            r_global(e, RR_T0, cell->offset);
            r_memory(e, false, cell->type == BOOL ? 1 : width(cell->type) / 8, RR_T1, RR_T0, 0);
        }
    }
    Instance *main = e->program->main;
    r_call(e, &r_callee(e, main)->entry);
    if (e->recover) r_branch(e, RC_NE, RR_A7, RR_ZERO, &e->failed);
    if (main->function->implicit || main->result != I32) r_load(e, RR_A0, 0);
    r_bind(e, &e->exit);
    r_syscall(e, LINUX_EXIT);
    list_region(e->program, start, e->code.size, "_start");
    e->startup_end = e->code.size;
}

static void failure_result(Risc *e, RFailure *failure) {
    Reason reason = failure->reason;
    unsigned line = failure->token->line;
    if (failure->tag) {
        r_load(e, RR_A5, line);
        r_load(e, RR_A6, failure->tag);
        r_load(e, RR_A7, outcome_tag_family(failure->tag));
        if (failure->landing) r_jump(e, failure->landing);
        else r_return(e);
        return;
    }
    unsigned tag = reason == R_ABSENT ? NONE : reason < P_COUNT ? PANIC : ERROR;
    const char *prefix = tag == NONE ? format("none at line %u", line) :
                         format("%s at line %u: ", tag == PANIC ? "panic" : "err", line);
    size_t first = e->data.size;
    size_t bytes = strlen(prefix);
    r_address(e, RR_A3, first);
    append(&e->data, prefix, bytes);
    r_load(e, RR_A2, bytes);
    if (reason == P_CUSTOM || reason == E_CUSTOM) {
        r_move(e, RR_A5, RR_T0);
        r_move(e, RR_A4, RR_T1);
    } else {
        const char *name = reason_name(reason);
        r_address(e, RR_A5, e->data.size);
        bytes = strlen(name);
        append(&e->data, name, bytes + 1);
        r_load(e, RR_A4, bytes);
    }
    r_load(e, RR_A6, reason);
    r_load(e, RR_A7, tag);
    if (failure->landing) r_jump(e, failure->landing);
    else r_return(e);
    list_data(e->program, first, e->data.size, "failure", failure->token);
}

static void failures(Risc *e) {
    size_t start = e->code.size;
    for (RFailure *failure = e->failures; failure; failure = failure->next) {
        r_bind(e, &failure->label);
        if (e->recover) {
            failure_result(e, failure);
            continue;
        }
        Reason reason = failure->reason;
        unsigned line = failure->token->line;
        char *text = reason == R_ABSENT ? format("none at line %u\n", line) :
                     format("%s at line %u: %s\n", reason < P_COUNT ? "panic" : "err", line, reason_name(reason));
        size_t length = strlen(text), pos = e->data.size;
        r_address(e, RR_A1, pos);
        append(&e->data, text, length);
        r_load(e, RR_A2, length);
        if (failure->next) r_jump(e, &e->failed);
        list_data(e->program, pos, e->data.size, "failure", failure->token);
    }
    r_bind(e, &e->failed);
    Label *done = r_label();
    if (e->recover) {
        r_report_outcome(e, done);
        r_move(e, RR_A1, RR_A3);
    }
    r_load(e, RR_A0, 2);
    r_call(e, &e->writer);
    if (e->recover) {
        r_move(e, RR_A1, RR_A5);
        r_move(e, RR_A2, RR_A4);
        r_load(e, RR_A0, 2);
        r_call(e, &e->writer);
        size_t first = e->data.size;
        r_message(e, 2, "\n", 1);
        list_data(e->program, first, e->data.size, "newline", NULL);
    }
    r_bind(e, done);
    r_load(e, RR_A0, 1);
    r_jump(e, &e->exit);
    list_region(e->program, start, e->code.size, "rt_terminate");
}

void r_runtime(Risc *e) {
    e->helper_start = e->code.size;
    if (e->failures || e->recover) failures(e);
    if (e->prints || e->reports) decimal_output(e);
    if (e->prints_real || e->reports_real) r_real_output(e);
    if (e->prints_wide) r_wide_output(e);
    for (unsigned j = 0; j < 2; ++j)
        if (e->searches[j]) r_search_helper(e, j + 1);
    if (e->powers) r_product(e);
    if (e->writes || e->guard || e->failures || e->recover) writer(e);
}

Buffer risc_executable(Program *p) {
    if (!p->main && !p->testing) fatal("no main function or executable top-level statements");
    if (p->coverage || p->testing || p->sections)
        fatal("instrumentation, test execution and custom sections are unavailable on %s", arch_name(p->arch));
    Risc e = {.program = p, .arm = p->arch == ARCH_AARCH64};
    Output *head = NULL;
    unsigned status;
    bool constant = static_output(p, &head, &status);
    if (!constant) {
        r_reserve_payload(&e);
        unsigned limited = 0;
        for (Instance *i = p->instances; i; i = i->next) limited += i->retained && i->function->recursion;
        if (limited) {
            if (p->global_bytes > INT32_MAX - 16 - 8 * limited) fatal("too many recursion limits");
            e.depth_at = (p->global_bytes + 7) & ~7u;
            p->global_bytes = (unsigned)(e.depth_at + 8 * limited);
            e.depth_end = p->global_bytes;
        }
    }
    unsigned char elf[sizeof(Elf64_Ehdr) + 3 * sizeof(Elf64_Phdr)] = {0};
    append(&e.code, elf, sizeof(elf) - (p->global_bytes ? 0 : sizeof(Elf64_Phdr)));
    char *mark = format("qs unverified %s", arch_name(p->arch));
    append(&e.data, mark, strlen(mark) + 1);
    list_data(p, 0, e.data.size, "profile", NULL);
    size_t entry = e.code.size;
    if (constant) direct(&e, head, status);
    else {
        r_prepare(&e);
        r_startup(&e);
        Instance **order = link_order(p);
        for (int j = 0; j < p->instance_count; ++j)
            if (order[j]->retained) r_function(&e, r_callee(&e, order[j]));
        r_runtime(&e);
    }
    return r_image(&e, entry);
}
