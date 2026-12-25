#include "native_snapshot_move.h"
#include "instruction_slots.h"
#include "text_origin.h"

/* A last-use range can reuse an independently owned scalar allocation.
 * The closed proof below prevents re-entry after a move and excludes
 * borrowed aliases, cursor escapes, mutable calls and non-scalar homes.
 * All decisions are made after layout and before effect/heap solving. */
static bool unique_scalar_home(Storage slot) {
    return slot.list_home && slot.packed && slot.unique_owner && !slot.borrowed_list &&
           !slot.slice_home && !slot.fixed_array && !native_table_home(slot) &&
           !native_nested_list_home(slot) && !slot.header_list_home && !slot.view_list_home;
}

static bool scalar_sequence(Type type) {
    Type item=element(type);
    return (type&LIST) && list_depth(type)==1 &&
           (integer(item) || floating(item) || unqualified(item)==BOOL);
}

static bool owner_copy(Instance *fn,Instruction *op) {
    return op->op==COPY && op->a>0 && op->a<fn->slots && op->dst>0 && op->dst<fn->slots &&
           scalar_sequence((Type)op->imm) && unique_scalar_home(fn->storage[op->a]) &&
           unique_scalar_home(fn->storage[op->dst]);
}

static bool owner_transfer(Instruction *op) {
    Instruction *drop=op->next;
    return op->a==op->dst || (drop && drop->op==DROP && drop->dst==op->a &&
        !op->target && !op->reasons && !drop->target && !drop->reasons &&
        op->profile==drop->profile && !op->inactive && !drop->inactive &&
        !op->pins && !drop->pins && !op->resource && !drop->resource);
}

static bool in_group(TextOrigin *groups,int slots,int root,int start,int count) {
    if (!start || !count) return false;
    if (start<0 || start>=slots || count<0 || count>slots-start) return true;
    for (int j=0;j<count;++j)
        if (text_origin_root(groups,start+j)==root) return true;
    return false;
}

/* A loop before the range may build the source; after a successful
 * move no edge may re-enter that part of the function. Edges among the
 * already checked suffix are allowed, since it has no origin reads. */
static bool no_reentry_after(Instruction *view,size_t *budget) {
    for (Instruction *op=view;op;op=op->next) {
        if (!*budget) return false;
        --*budget;
        if (!op->target || op->op==LABEL) continue;
        Instruction *at=view->next;
        while (at && (at->op!=LABEL || at->target!=op->target)) {
            if (!*budget) return false;
            --*budget;
            at=at->next;
        }
        if (!at) return false;
    }
    return true;
}

static bool dead_origin(Instance *fn,Instruction *view,TextOrigin *groups,size_t *budget,bool final) {
    int root=text_origin_root(groups,view->a);
    if (root==text_origin_root(groups,view->dst) ||
        (final && fn->storage[view->a].offset==fn->storage[view->dst].offset) ||
        view->contract || path_indices(view) || view->c ||
        in_group(groups,fn->slots,root,view->b,2)) return false;
    bool past=false;
    for (Instruction *op=fn->first;op;op=op->next) {
        if (!*budget) return false;
        --*budget;
        if (op==view) { past=true; continue; }
        if (op->op==DROP || op->op==LABEL || op->op==IF_TAG || op->op==IF_REASON) continue;
        bool dst=in_group(groups,fn->slots,root,op->dst,instruction_output_slots(op));
        bool a=in_group(groups,fn->slots,root,op->a,instruction_input_slots(op));
        int bn=op->op==VIEW?2:op->op==DB_WRITE?(int)op->imm:
               op->b&&vector_op(op)?vector_slots(op,2):1;
        int cn=path_indices(op)?(int)path_indices(op):op->c&&vector_op(op)?vector_slots(op,3):1;
        bool b=in_group(groups,fn->slots,root,op->b,bn);
        bool c=in_group(groups,fn->slots,root,op->c,cn);
        if (!dst && !a && !b && !c) continue;
        /* Every success edge after the range must leave this origin
         * dead, except for its scheduled (now empty) destruction. */
        if (past || b || c || op->pins || op->resource || op->contract || path_indices(op)) return false;
        if (op->op==COPY && dst && a && owner_copy(fn,op) && owner_transfer(op)) continue;
        if (op->op==NEW_LIST && dst && !a && scalar_sequence(instruction_type(op->imm))) continue;
        if (op->native_fixed_owner && dst && !a) continue;
        if (op->op==CLONE && (dst!=a) && scalar_sequence((Type)op->imm)) continue;
        if (op->op==VIEW && a && !dst && op->slice_plan==SLICE_COPY) continue;
        if (op->op==VIEW && dst && !a && op->slice_plan==SLICE_COPY) continue;
        if (dst && !a && (op->op==APPEND || op->op==SET) &&
            scalar_sequence(instruction_type(op->imm))) continue;
        if (a && !dst && (op->op==GET || op->op==LENGTH || op->op==CHECK_INDEX ||
                         op->op==PREFETCH || op->op==PRINT || op->op==REDUCE)) continue;
        return false;
    }
    return past;
}

/* The provisional fixed-owner layout is permitted only for a range
 * that can transfer the old allocation. This avoids introducing a
 * second allocation merely to fit the result ABI. The final emitter
 * proof repeats this test after actual physical frame placement. */
bool native_snapshot_move_available(Instance *fn, Instruction *view, size_t *budget) {
    if (!fn->storage || fn->resources || fn->needs_cleanup || fn->has_handlers ||
        fn->pointers || fn->pin_slots || fn->tail_loop || fn->tail_slots ||
        fn->directives || fn->recursive || view->op != VIEW || view->slice_plan != SLICE_COPY ||
        view->a <= 0 || view->dst <= 0 || view->a == view->dst ||
        view->pins || view->resource || view->inactive ||
        !unique_scalar_home(fn->storage[view->a]) || !unique_scalar_home(fn->storage[view->dst])) return false;
    TextOrigin *groups = allocate((size_t)fn->slots * sizeof(*groups));
    for (int j = 0; j < fn->slots; ++j) groups[j].parent = j;
    for (Instruction *op = fn->first; op; op = op->next)
        if (owner_copy(fn, op)) text_origin_link(groups, op->a, op->dst);
    return dead_origin(fn, view, groups, budget, false) && no_reentry_after(view, budget);
}

void select_native_snapshot_moves(Program *program) {
    if (program->arch!=ARCH_AMD64 || program->coverage || program->testing ||
        program->contexts || program->has_tasks || program->cpu_regions || program->library) return;
    for (Instance *fn=program->instances;fn;fn=fn->next) {
        // A native taken thread argument belongs to the child's own
        // allocator. Its closed body cannot expose that allocation to
        // any other worker; the same dead-origin proof is sufficient.
        if (program->threaded && !(native_thread_list_result(fn) && fn->typed_list_take_arguments)) continue;
        if (!fn->storage || fn->lowered || fn->resources || fn->needs_cleanup || fn->has_handlers ||
            fn->pointers || fn->pin_slots || fn->tail_loop || fn->tail_slots || fn->directives || fn->recursive) continue;
        bool any=false;
        for (Instruction *op=fn->first;op;op=op->next)
            if (op->op==VIEW && op->slice_plan==SLICE_COPY && op->a>0 && op->dst>0 &&
                op->a!=op->dst && unique_scalar_home(fn->storage[op->a]) &&
                unique_scalar_home(fn->storage[op->dst])) { any=true; break; }
        if (!any) continue;
        size_t budget=(size_t)program->proof_budget*16;
        TextOrigin *groups=allocate((size_t)fn->slots*sizeof(*groups));
        for (int j=0;j<fn->slots;++j) groups[j].parent=j;
        for (Instruction *op=fn->first;op;op=op->next)
            if (owner_copy(fn,op)) text_origin_link(groups,op->a,op->dst);
        bool removed=false;
        unsigned kept=0;
        for (Instruction *op=fn->first;op;op=op->next) {
            if (op->op==VIEW && op->slice_plan==SLICE_COPY && op->a>0 && op->dst>0 &&
                op->a!=op->dst && !op->pins && !op->resource && !op->inactive &&
                unique_scalar_home(fn->storage[op->a]) && unique_scalar_home(fn->storage[op->dst]) &&
                dead_origin(fn,op,groups,&budget,true) && no_reentry_after(op,&budget)) {
                op->native_owner_move=true;
                removed |= (op->reasons&(1u<<E_MEMORY))!=0;
                op->discharged |= op->reasons&(1u<<E_MEMORY);
                op->reasons &= ~(1u<<E_MEMORY);
            }
            kept |= op->reasons & ~op->handled;
        }
        if (removed && !(kept & (1u<<E_MEMORY))) fn->reason_mask &= ~(1u<<E_MEMORY);
    }
}
