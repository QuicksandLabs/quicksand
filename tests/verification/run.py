import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
import inspect
from pathlib import Path
import re
import socket
import tempfile
import subprocess
import sys

try:
    from .proof_cache import ProofCache
except ImportError:
    from proof_cache import ProofCache

ROOT = Path(__file__).resolve().parents[2]
TOOLS = ("lean", "esbmc", "eva", "wp")
FRAMAC = ["frama-c", "-machdep", "x86_64", "-cpp-extra-args=-Isrc"]
RELOCATION = "tests/verification/relocation.c"

INVENTORY = (
    ("Adjacent cleanup-duty cancellation", "Lean abstract head/other-cell/state preservation for an uninterrupted fresh-node track/consume pair; bounded C checks of native duty push, arbitrary removal, reinsert and ordered pop with adjacent canaries; native linked-node backpointer maintenance and independent chains",
     "Prove the compiler adjacency, liveness and arbitrary-length chain invariants"),
    ("Unique region and node allocation backing", "Bounded C block geometry and disjoint live scoped extent/free buddy marker checks; native pointer chain invariants at each removal position; direct C pool, nested arena and node lifetime tests with poisoned unused reference words",
     "Refine allocator fragmentation, regional lifetime and every managed field ownership transition against the source checker"),
    ("Lexing and parsing", "C/Python and fuzz regression tests", "Formal syntax model and parser refinement"),
    ("Type, effect and ownership checking", "Conformance and negative tests; Lean soundness model for variable-edge propagation, exact dimension equality, fixed-input guard contract and idempotent admission; bounded C production relation-row mark/read and nonaliasing, positional spread arity bounds, named output assignment masks, outcome forwarding/replacement bits and quantity point-operation rules, Lean ordered tuple-label compatibility, continuing-branch definite assignment, latent task outcomes, and contravariant callable-field application within homogeneous records; Lean borrow qualifier preservation and bounded C shared pointer-type projection; copy snapshot frontier arithmetic; bounded header-cell index and relative bounds with no ownership mutation and unique cell replacement with failure preservation", "Refine the complete C solver, shape decomposition, defaulting, effects, ownership and source soundness against the model"),
    ("Numeric semantics and range analysis", "Lean arithmetic models, replay, bounded C division harness",
     "Relate all IR transfers and emitted arithmetic to the source model"),
    ("Native instruction selection and code layout", "Bounded C encoding and relocation harnesses; EVA and WP checks of three byte-pointer/direct-call relocation functions",
     "Prove register assignment, complete lowering, ELF assembly and cross-target execution"),
    ("Independent final x86-64 image", "Optional pinned Rattle ELF parser and decoder; kernel-checked exact canonical literal, closed checked arithmetic and positive-int noinline identity, checked increment, binary addition, subtraction, multiplication and conditional minimum/maximum source/image certificates and conditional total model execution theorem; portable decoding, movable loaded mapping, one or three mapped stack words, actual nested CALL/RET, ADD/SUB/IMUL/MOVSXD, CMP/JGE/JLE/JMP and Linux exit syscall; malformed and wrong-result rejection",
     "Discharge initial stack growth and environmental assumptions, extend beyond these restricted source and control-flow fragments, and prove compiler correctness; C16 remains open"),
    ("Typed native frame storage", "Lean slot-boundary, packed-list and variable-length slice slot disjointness, scalar call register and stack bounds, zero-fill, descriptor-free frame and copy/move reference-count, static-pointer region, text-growth and affix arithmetic, discarded-outcome models; bounded C frame, direct fixed-array payload, scalar access bounds and bounded live-interval branch-entry checks, packed-list and contiguous slice slots, scalar call placement/stack, text-length and affix arithmetic, direct C and emitted ABI tests",
     "Prove slot classification, pointer lifetime and cleanup against actual emitted code"),
    ("Owning list cell transfers and directed element loans", "Production header-pointer list append, replacement, removal, insertion, byte/wide search and small-sort insertion checks; native two-word nested scalar-list payload moves, destruction, allocation-failure-safe explicit nested clone, last-use extraction model, checked indexed updates, insertion, removal and reversal; native ABI and allocation-failure tests; bounded constant-position disjointness for directed element loans across successful versus failed replacement",
     "Prove the complete CFG lifetime and index analysis (including removal and ownership reanchoring, escaping and cross-call loans), all nested shapes and exact emitted code; allocator reserve contracts, full sort, all other Value paths and full C17/C19 remain open"),
    ("Typed text repetition", "Lean ownership-origin soundness and retain arithmetic; bounded C ownership-edge closure over all two/three-node graphs, checked multiplication and doubling-copy progress; runtime unique-owner repetition and last-use transfer tests, legacy alias, empty, unit-growth and allocation failure tests; Frama-C EVA length boundaries",
     "Prove complete pointer ownership, calling contract and exact byte copies"),
    ("Whole-text join layout", "Lean cumulative length and copy bounds; bounded C checked accumulation and span alias rebasing; native tests of growth, aliases and failure",
     "Prove pointer ownership and actual byte copies end to end"),
    ("Typed variable-width argument packets", "Bounded C packet-offset, alignment and mixed-rest payload/register-save extent checks; bounded accepted stack-result interval paths requiring fresh packet formation and call before each modeled result read; native mixed list, text and scalar calls; Lean and bounded C contiguous borrowed-span byte access and borrowed subview projection; owned result transfer and absence tests",
     "Prove caller/callee native packet ownership and byte correspondence"),
    ("Flat typed record outcomes", "Production declared-row tag ordinals/remapping, register payload packing and aligned caller scratch are bounded C checks; RISC cross-word scalar packing, aligned byte-piece bounds, and caller-scratch capacity forwarding and static header dependency reachability are bounded C checks; typed nested-list packet take/discard and inner allocation release are bounded C checks; native root diagnostics, typed error and panic matching/forwarding, direct C comparison of every built-in caught reason span and static custom header span with source bytes and cleared state, bounded C proof of shared reason-name byte lengths including unknown codes, C declaration-order and register/indirect ABI tests", "Prove whole-language alternative inference, managed payload lifetimes, all targets and source-to-emitted outcome correctness"),
    ("Native scalar element addresses and static snapshots", "Bounded C equivalence of unsigned native bounds test with scalar index semantics and cell byte extents; explicit bounded local snapshot interval conflict and production CFG owner-move/invalidation and initialized-source worklist equivalence to fixed relation closure with symbolic events; direct C native borrowed/copy span tests and bounded production unique snapshots across widths 1/2/4/8, caller-owned and self sources, invalid bounds, empty ranges and allocation failure; bounded production unique scalar extension from a disjoint span across reservation success/failure; emitted scalar and whole/projected record pointer widths, byte-range disjointness and bounded representation-component closure models, disjoint fixed-array reverse swaps and termination arithmetic, reference C tests of raw scalar span sorting across widths and allocator refusal, native call and repeated snapshot regressions", "Prove complete CFG source provenance, alias and lifetime decisions, generalized row addresses, all target ABIs and every emitted instruction"),
    ("Whole-text result layout", "Lean disjoint ABI and local layout graph indices; bounded origin/result dependency closure and static/owned/owned-slice classification; native ownership-transfer, caller slice ABI and absence tests",
     "Prove selected result source lifetime and caller storage transfer end to end"),
    ("Whole-text argument provenance", "Bounded C checks of production origin, layout-group and call-dependency closure against independent graph reachability; bounded intersection of immortal argument claims over up to three direct/unsupported callers including no callers; bounded three-node dependency scheduling and cycle rejection against independent reachability and grounded simultaneous propagation; native tests of whole and view callers and dynamic or mutable argument rejection; bounded two-header private argument-entry and fixed sibling exchange transfer with abstract unique destruction, frame-entry failure and typed outcome transfer, independent native unique-frame destructor checks",
     "Prove IR producer classification, call-edge completeness and borrowed lifetime end to end"),
    ("Cache and incremental builds", "Cold/warm equivalence tests and artifact validation",
     "Sound invalidation and validated reuse relative to clean compilation"),
    ("Allocator and row representation", "Lean layout models, bounded ESBMC C layout harnesses, contiguous stack-row cursor composition and nested managed-cell width checks, bounded native lazy array interior page and boundary byte extent arithmetic; production native fixed heap owner construction and failure preservation (up to four scalar initializers, zero-fill up to eight bytes), and direct C tests",
     "Relate full allocator, ownership, lifetimes and row operations to the models"),
    ("Runtime text, collections and I/O", "C and executable regression tests, native scalar Swiss table cell layout and bounded preflight capacity and static loan region control models, 400,000-operation differential checks; Lean output-buffer arithmetic and bounded C width-aware text allocation/terminator size and native transcode parity, bounded Unicode scalar encode/decode, scalar-preserving reversal/involution for two scalars, encoding-preserving unit edits for two scalars, and compile-time text view tag erasure preserving encoding width, taint and list depth, bounded C full-width nonnegative absolute borrowed-window inline arithmetic equivalence, conservative contiguous-window interval extent with full-width lengths and bounded signed endpoints, native text view list payload, source span and cell-offset bounds, Lean shared-owner reference ledger and bounded use of production reference-count helpers for list alias, transfer and escaped-view transitions, arbitrary UTF-8 prefix canonical validation, bounded two-scalar Unicode trim semantics and windows and case expansion arithmetic, span-fit, scalar cell decoding and contiguous slice-layout checks, owned byte-text nested window and reference transfer arithmetic, UTF-16 contiguous window and surrogate boundary model, native format packet and capacity checks, bounded backward-control-flow closure and forward definite-owner liveness for local text loans, contiguous borrowed-span pointer and length bounds, bounded production scalar span rebinding across two caller origins and in-place bounds failure preservation, explicit scalar clone and modeled private argument handoff before/after frame-entry failure using production result movement and unique frame cleanup, bounded contiguous quantity suffix comparison and symbolic 64-bit quotient rounding bounds and two-word contiguous byte/UTF-16 text-span search and nonoverlapping counts with code-unit width selected by the typed operation, shared case and trim kernels, wide affix byte bounds and checked nonoverlapping replacement lengths; Frama-C EVA on fourteen length boundary/failure cases, ACSL replacement-length contract with WP pending; contiguous scalar-cell index, count and extrema and mutation index/span bounds, extension span model, bounded lexicographic contiguous scalar comparison",
     "Specify and verify runtime state, bounds, failure paths and host contracts"),
    ("Concurrency and task runtime", "Deterministic, sanitizer and race regression tests; Lean scalar packet size and result offset arithmetic; bounded C production packed argument offsets, result count and 8-byte scalar payload bounds, independent scalar thread-rest and slice span launch encoding and checked workspace payload extent, scalar parallel pointer/count packet offsets, accumulator and disjoint output pair bounds and shared chunk partition coverage for relative lengths and spans through 128; direct mixed native and managed task tests, scalar parallel ABI and legacy/native lane-pool reuse tests, one-word handle canaries, scope-preserving failed await, compact reason code layout and optional custom payload bounds",
     "Memory model, scheduler assumptions and concurrent ownership"),
)


def print_inventory():
    print("Verification inventory (coverage, not a pass report)")
    for component, evidence, gap in INVENTORY:
        print(f"{component}: {evidence}. Open: {gap}.")
    print("Row layout detail:")
    print("  Model: Lean layout arithmetic; not a refinement proof of the C implementation.")
    print("  Direct C tests: production row helpers, boundary and overflow examples.")
    print("  Bounded C check: production row_payload and row_capacity with symbolic 64-bit inputs,")
    print("    for pitch 24 and quantum 8, or block 16 and pitch 320; budgets up to MAX_HEAP.")
    print("  Open: all legal layouts, memory operations, and their relation to the model.")


def commands(tool, large):
    if tool == "lean":
        yield ["lean", "-DwarningAsError=true", "tests/verification/Arithmetic.lean"]
        yield ["lean", "-DwarningAsError=true", "tests/verification/PrincipalConstraints.lean"]
        yield ["lean", "-DwarningAsError=true", "tests/verification/DutyCancellation.lean"]
        yield [sys.executable, "-B", "tests/verification/replay.py"]
    elif tool == "esbmc":
        size = 32 if large else 8
        common = ["esbmc", "-Isrc", "--64", "--overflow-check", "--unwind", str(size + 2), "--quiet"]
        checked = [*common, "--unsigned-overflow-check"]
        yield [*checked, "-D", f"RELOCATION_BYTES={size}", RELOCATION]
        yield [*checked, "tests/verification/risc.c"]
        yield [*checked, "tests/verification/heap.c"]
        yield [*checked, "tests/verification/rows.c"]
        for block in (0, 1, 4):
            yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
                   "--unwind", "4", "--quiet", "-D", f"HEADER_ROW_BLOCK={block}",
                   "tests/verification/native_header_rows.c"]
        for move in (0, 1):
            yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
                   "--unwind", "4", "--unwindsetname", "__memcpy_impl:0:10", "--quiet", "--multi-property",
                   "-D", f"ROW_OWNERSHIP_MOVE={move}", "tests/verification/native_header_row_ownership.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
               "--unwind", "4", "--unwindsetname", "__memcpy_impl:0:64,__memmove_impl:0:20,__memmove_impl:1:20",
               "--quiet", "-D", "ROW_SNAPSHOT_FAILURE=0", "tests/verification/native_header_row_snapshot.c"]
        yield [*checked, "--multi-property", "tests/verification/contiguous_row_cursor.c"]
        yield [*checked, "--multi-property", "tests/verification/borrowed_parameter_rebind.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
               "--unwind", "12", "--quiet", "--multi-property", "tests/verification/rest_borrow_lifetime.c"]
        yield [*checked, "--multi-property", "tests/verification/native_list_take.c"]
        for zero in (0, 1):
            yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
                   "--unwind", "10", "--quiet", "--multi-property", "-D", f"FIXED_ZERO={zero}",
                   "tests/verification/native_fixed_owner.c"]
        yield [*checked, "tests/verification/frames.c"]
        for remove in range(4):
            yield [*checked, "-D", f"DUTY_REMOVE={remove}", "tests/verification/duty_chain.c"]
        for remove in range(3):
            yield [*checked, "-D", f"NODE_REMOVE={remove}", "tests/verification/node_chain.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
               "--unwind", str(14 if large else 12), "--quiet", "--multi-property",
               "-D", f"ALIAS_PCS={6 if large else 5}", "tests/verification/risc_copy_alias.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check", "--unwind",
               str(6 if large else 5), "--quiet", "-D", f"ORIGIN_SLOTS={4 if large else 3}", "tests/verification/text_origins.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check", "--unwind", "4",
               "--quiet", "--multi-property", "tests/verification/static_arguments.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check", "--unwind", "5",
               "--quiet", "--multi-property", "tests/verification/static_argument_graph.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check", "--unwind",
               str(7 if large else 6), "--quiet", "-D", f"ARGUMENT_NODES={4 if large else 3}", "tests/verification/argument_layout.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check", "--unwind", "6",
               "--quiet", "--multi-property", "-D", f"JOIN_PARTS={4 if large else 3}", "tests/verification/text_join.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check", "--unwind", "20",
               "--quiet", "tests/verification/text_short_copy.c"]
        yield [*checked, "tests/verification/text_result.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check", "--unwind",
               str(18 if large else 10), "--quiet", "--multi-property", "-D",
               f"PACKET_SLOTS={16 if large else 8}", "tests/verification/argument_packets.c"]
        yield [*checked, "tests/verification/scalar_cells.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check", "--unwind", "4",
               "--quiet", "tests/verification/layout_components.c"]
        yield [*checked, "--multi-property", "-D", f"WINDOW_LIMIT={16 if large else 8}", "tests/verification/borrowed_windows.c"]
        yield [*checked, "--multi-property", "-D", f"TEXT_WINDOW_LIMIT={16 if large else 8}", "tests/verification/borrowed_text_windows.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check", "--unwind",
               str(16 if large else 12), "--quiet", "--multi-property", "-D",
               f"LOAN_OPS={7 if large else 5}", "tests/verification/text_loans.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check", "--unwind",
               str(16 if large else 12), "--quiet", "--multi-property", "-D",
               f"LOAN_DAG={7 if large else 5}", "tests/verification/text_loan_forward.c"]
        yield [*checked, "--multi-property", "-D", f"LOAN_OPS={7 if large else 5}", "tests/verification/text_owner_flow.c"]
        yield [*checked, "--multi-property", "-D", f"FORMAT_PART_LIMIT={16 if large else 8}", "tests/verification/formats.c"]
        for boolean in (0,1):
            yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
                   "--unwind", "12", "--quiet", "-D", f"FORMAT_BOOL={boolean}",
                   "tests/verification/native_list_format.c"]
        for width in (0, 1, 2, 4, 8):
            yield [*checked, "--multi-property", "-D", f"SLICE_WIDTH={width}", "tests/verification/slices.c"]
        search_bytes = 8 if large else 4
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
               "--unwind", str(search_bytes + 2), "--quiet", "-D", f"SEARCH_BYTES={search_bytes}",
               "tests/verification/search.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
               "--unwind", str(search_bytes + 2), "--quiet", "-D", f"SEARCH_BYTES={search_bytes}",
               "-D", "SEARCH_WIDTH=2", "tests/verification/search.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
               "--unwind", str(search_bytes + 2), "--quiet", "-D", f"SEARCH_CELLS={search_bytes}",
               "tests/verification/scalar_search.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
               "--unwind", str(search_bytes + 2), "--quiet", "-D", f"COMPARE_CELLS={search_bytes}",
               "tests/verification/scalar_compare.c"]
        yield [*checked, "tests/verification/scalar_mutation.c"]
        yield [*checked, "tests/verification/snapshot_lifetime.c"]
        for width in (1, 2, 4, 8):
            yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
                   "--unwind", "18", "--quiet", "-D", f"SNAPSHOT_WIDTH={width}",
                   "tests/verification/packed_span_snapshot.c"]
            yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
                   "--unwind", "18", "--quiet", "-D", f"SNAPSHOT_WIDTH={width}",
                   "tests/verification/packed_span_move.c"]
        yield [*checked, "tests/verification/pointer_ranges.c"]
        yield [*checked, "tests/verification/native_table_layout.c"]
        yield [*checked, "tests/verification/native_table_update.c"]
        yield [*checked, "tests/verification/native_table_loan.c"]
        yield [*checked, "tests/verification/native_table_result_mode.c"]
        yield [*checked, "tests/verification/native_text_header_transfer.c"]
        yield [*checked, "tests/verification/table_origin_mask.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
               "--unwind", "16", "--quiet", "tests/verification/snapshot_graph.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
               "--unwind", "12", "--quiet", "tests/verification/snapshot_source_live.c"]
        yield [*common, "tests/verification/floordiv.c"]
        yield [*checked, "tests/verification/type_relation.c"]
        yield [*checked, "--multi-property", "tests/verification/unicode_encoding.c"]
        for encoding in (8, 16):
            yield [*checked, f"-D REVERSE_ENCODING={encoding}", "tests/verification/text_reverse.c"]
        for encoding in (8, 16):
            yield [*checked, "--multi-property", "-D", f"EDIT_ENCODING={encoding}", "tests/verification/text_edit.c"]
        yield [*checked, "tests/verification/text_view_types.c"]
        yield [*checked, "tests/verification/text_view_list_layout.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
               "--unwind", str(10 if large else 8), "--quiet",
               "-D", f"VIEW_OWNERSHIP_STEPS={8 if large else 6}", "tests/verification/text_view_list_ownership.c"]
        yield [*checked, "tests/verification/unique_packed_ownership.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
               "--multi-property", "--unwind", "6", "--quiet", "tests/verification/native_print_owner.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
               "--multi-property", "--unwind", "6", "--quiet", "tests/verification/native_deferred_alias.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
               "--multi-property", "--unwind", "6", "--quiet", "tests/verification/native_deferred_text.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
               "--multi-property", "--unwind", "6", "--quiet", "tests/verification/native_linear_list_transfer.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
               "--multi-property", "--unwind", "6", "--quiet", "tests/verification/native_piece_call.c"]
        for failure in (0, 1):
            yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
                   "--multi-property", "--unwind", "10", "--quiet",
                   "-D", f"EXTEND_FAILURE={failure}", "tests/verification/packed_span_extension.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check", "--unwind", "6",
               "--quiet", "tests/verification/unique_text_ownership.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check", "--unwind", "6",
               "--quiet", "tests/verification/native_argument_text.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check", "--unwind", "6",
               "--quiet", "tests/verification/work_budget.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check", "--unwind", "6",
               "--quiet", "tests/verification/header_list_ownership.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check", "--unwind", "6",
               "--quiet", "tests/verification/list_element_loan.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
               "--unwind", "6", "--quiet", "--multi-property", "tests/verification/value_owner_pair.c"]
        for take in (0, 1):
            yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check", "--unwind", "10",
                   "--quiet", "-D", f"NESTED_TAKE={take}", "tests/verification/nested_list_ownership.c"]
        for mode in range(6):
            yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check", "--unwind", "10",
                   "--quiet", "-D", f"NESTED_UPDATE_MODE={mode}", "tests/verification/nested_list_update.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check", "--unwind", "10",
               "--quiet", "tests/verification/header_list_index.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check", "--unwind", "10",
               "--quiet", "tests/verification/header_list_set.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check", "--unwind", "12",
               "--quiet", "tests/verification/header_list_take.c"]
        for mode in range(6):
            yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check", "--unwind", "10",
                   "--quiet", "-D", f"HEADER_INSERT_MODE={mode}", "tests/verification/header_list_insert.c"]
        for width in (1, 2):
            yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check", "--unwind", "10",
                   "--quiet", "-D", f"HEADER_SEARCH_WIDTH={width}", "tests/verification/header_list_search.c"]
            yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check", "--unwind", "10",
                   "--quiet", "-D", f"HEADER_SORT_WIDTH={width}", "tests/verification/header_list_sort.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check", "--unwind", "6",
               "--quiet", "tests/verification/outcome_layout.c"]
        yield [*checked, "tests/verification/principal_spread.c"]
        yield [*checked, "tests/verification/principal_outputs.c"]
        yield [*checked, "tests/verification/principal_effects.c"]
        yield [*checked, "tests/verification/unit_point.c"]
        yield [*checked, "tests/verification/unit_rounding.c"]
        unit_cells = 8 if large else 4
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
               "--unwind", str(2 * unit_cells + 2), "--quiet", "-D", f"UNIT_CELLS={unit_cells}",
               "tests/verification/unit_parse.c"]
        yield [*checked, "tests/verification/borrow_pointer.c"]
        yield [*checked, "tests/verification/copy_snapshot.c"]
        yield [*checked, "tests/verification/task_layout.c"]
        yield [*checked, "--multi-property", "tests/verification/thread_span_layout.c"]
        yield [*checked, "--multi-property", "tests/verification/parallel_packet_layout.c"]
        yield [*checked, "--multi-property", "tests/verification/lazy_array_layout.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
               "--unwind", str(max(size + 2, 18)), "--quiet", "--multi-property", "tests/verification/task_reason.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
               "--unwind", "10", "--quiet", "--multi-property", "tests/verification/native_outcome_ownership.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
               "--unwind", "10", "--quiet", "--multi-property", "tests/verification/native_outcome_list_ownership.c"]
        for take in range(2):
            yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
                   "--unwind", "10", "--quiet", "--multi-property", "-D", f"NESTED_OUTCOME_TAKE={take}",
                   "tests/verification/native_outcome_nested_ownership.c"]
        for move in range(2):
            yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
                   "--unwind", "7", "--quiet", "--multi-property", "-D", f"HEADER_PATTERN_MOVE={move}",
                   "tests/verification/header_list_pattern.c"]
        for mode in range(3):
            yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
                   "--unwind", "10", "--quiet", "--multi-property", "-D", f"HEADER_OUTCOME_MODE={mode}",
                   "tests/verification/native_outcome_header_ownership.c"]
        for width in (1, 2):
            for mode in range(4):
                yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
                       "--unwind", "20", "--quiet", "--multi-property", "-D", f"HEADER_CLONE_WIDTH={width}",
                       "-D", f"HEADER_CLONE_FAILURE={mode}", "tests/verification/header_list_clone.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
               "--unwind", "4", "--unwindsetname", "__memcpy_impl:0:12", "--quiet", "--multi-property",
               "-D", "HEADER_SNAPSHOT_FAILURE=0", "tests/verification/header_list_snapshot.c"]
        for mode in (1, 2, 3):
            yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
                   "--unwind", "4", "--unwindsetname", "__memcpy_impl:0:12", "--quiet",
                   "-D", f"HEADER_SNAPSHOT_FAILURE={mode}", "tests/verification/header_list_snapshot.c"]
        for mode in range(4):
            yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
                   "--unwind", "10" if mode >= 2 else "5", "--quiet", "--multi-property", "-D", f"NESTED_PATH_PUSH={mode}",
                   "tests/verification/nested_scalar_path.c"]
        for mode in range(4):
            yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
                   "--unwind", "8", "--quiet", "--multi-property", "-D", f"CLONE_FAILURE={mode}",
                   "tests/verification/nested_list_clone.c"]
        for span in range(2):
            yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
                   "--unwind", "5", "--quiet", "--multi-property", "-D", f"NESTED_BORROW_SPAN={span}",
                   "tests/verification/nested_list_borrow.c"]
        for failure in range(5):
            yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
                   "--unwind", "5", "--quiet", "--multi-property", "-D", f"SNAPSHOT_FAIL={failure}",
                   "-D", f"SNAPSHOT_FINAL_DROP={int(large)}", "tests/verification/nested_list_snapshot.c"]
        for failure in ((0,1,2,3,4) if large else (2,4)):
            yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
                   "--unwind", "5", "--quiet", "--multi-property", "-D", f"SNAPSHOT_FAIL={failure}",
                   "-D", f"SNAPSHOT_FINAL_DROP={int(large)}", "-D", "SNAPSHOT_SPAN=1",
                   "tests/verification/nested_list_snapshot.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
               "--unwind", "12", "--quiet", "--multi-property", "tests/verification/risc_outcome_layout.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
               "--unwind", "5", "--quiet", "--multi-property", "tests/verification/risc_outcome_header_origin.c"]
        for mode in range(4):
            yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
                   "--unwind", "6", "--quiet", "--multi-property", "-D", f"OUTCOME_MODE={mode}",
                   "tests/verification/outcome_text_origin.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check", "--unwind", "26",
               "--quiet", "--multi-property", "tests/verification/reason_names.c"]
        yield [*checked, "--multi-property", "tests/verification/utf8_validation.c"]
        for encoding in (8, 16):
            yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check",
                   "--unwind", "10", "--quiet", "-D", f"TRIM_ENCODING={encoding}", "tests/verification/native_trim.c"]
        yield [*checked, "tests/verification/text_replace.c"]
        yield [*checked, "tests/verification/text_repeat.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check", "--unwind",
               str(6 if large else 4), "--quiet", "-D", f"OWNERSHIP_NODES={3 if large else 2}",
               "tests/verification/text_ownership.c"]
        yield ["esbmc", "-Isrc", "--64", "--overflow-check", "--unsigned-overflow-check", "--unwind",
               str(18 if large else 10), "--quiet", "-D", f"LIFETIME_TARGETS={8 if large else 4}",
               "tests/verification/fixed_lifetime.c"]
        for width in (0, 1, 2, 4, 8):
            yield [*checked, "-D", f"DIRECT_WIDTH={width}", "tests/verification/direct_array.c"]
        yield [*checked, "--multi-property", "tests/verification/cleanup_order.c"]
        yield [*checked, "--multi-property", "tests/verification/native_cleanup_frame.c"]
    elif tool == "eva":
        yield [*FRAMAC, "-eva", "-eva-precision", "4", "-eva-slevel", "65536", RELOCATION]
        yield [*FRAMAC, "-eva", "-eva-precision", "2", "-eva-slevel", "64",
               "-warn-unsigned-overflow", "tests/verification/text_replace_contract.c"]
        yield [*FRAMAC, "-eva", "-eva-precision", "2", "-eva-slevel", "64",
               "-warn-unsigned-overflow", "tests/verification/text_repeat_contract.c"]
    elif tool == "wp":
        yield [*FRAMAC, "-wp", "-wp-rte", "-rte-no-pointer-call", "-no-warn-unaligned-pointer",
               "-wp-split", "-wp-par", "2", "-wp-fct",
               "write_encoded32,put_displacement32,put_relative32", "-wp-prover", "qed,z3",
               "-wp-timeout", "20", "-wp-cache", "update", "-wp-cache-dir", "build/wp-cache", RELOCATION]


def verified(tool, output):
    if tool == "lean":
        return not re.search(r"\b(?:error|warning):", output)
    if tool == "esbmc":
        counts = re.findall(r"\*\* 0 of (\d+) properties failed, (\d+) passed", output)
        return (len(counts) == 1 and int(counts[0][0]) > 0 and counts[0][0] == counts[0][1]
                and "VERIFICATION SUCCESSFUL" in output and "VERIFICATION FAILED" not in output)
    if re.search(r"\b(?:Warning|Error):|got status (?:unknown|invalid)", output):
        return False
    if tool == "eva":
        return (re.findall(r"(\d+) alarms? generated by the analysis", output) == ["0"] and
                "100% of the logical properties reached have been proven" in output)
    if tool == "wp":
        counts = re.findall(r"Proved goals:\s*(\d+)\s*/\s*(\d+)", output)
        return (len(counts) == 1 and int(counts[0][0]) > 0 and counts[0][0] == counts[0][1]
                and all(f"annotating function {name}" in output for name in
                        ("write_encoded32", "put_displacement32", "put_relative32")))
    return False


def run_command(work, cache=None):
    tool, command, large = work
    log = [" ".join(command)]
    key = cache.key(command) if cache is not None and tool == "esbmc" else None
    old = cache.read(key) if key is not None else None
    if old is not None and verified(tool, old):
        log.append("Reused verified ESBMC result")
        log.extend(line.strip() for line in old.splitlines() if "properties failed" in line)
        return True, log
    try:
        result = subprocess.run(command, cwd=ROOT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                timeout=1800 if large else 600, text=True)
    except (OSError, subprocess.TimeoutExpired) as error:
        log.append(str(error))
        return False, log
    if result.returncode or not verified(tool, result.stdout):
        log.extend([result.stdout, f"Verification incomplete for {tool}"])
        return False, log
    if key is not None and cache.key(command) == key:
        cache.write(key, result.stdout)
    for line in result.stdout.splitlines():
        if "properties failed" in line or "Proved goals:" in line or "alarms generated" in line:
            log.append(line.strip())
    return True, log


def run_checked_command(work, cache=None):
    tool, command, _ = work
    if tool == "wp":
        try:
            with tempfile.TemporaryDirectory(prefix="qs-wp-") as folder:
                address = str(Path(folder) / "socket")
                with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as server, \
                     socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as client:
                    server.bind(address)
                    server.listen(1)
                    client.connect(address)
                    connection, _ = server.accept()
                    connection.close()
        except (AttributeError, OSError) as error:
            return False, [" ".join(command), f"Verification incomplete for wp: Why3 local socket unavailable: {error}"]
    return run_command(work, cache)


def claim_cache_command(command, directory, audit=False):
    """ESBMC's native per-claim cache is supported only in multi-property mode."""
    if command[0] != "esbmc" or "--multi-property" not in command:
        return command
    options = [*command, "--proof-cache", str(directory)]
    return [*options, "--proof-cache-verify"] if audit else options


def native_claim_cache_available(audit=False):
    try:
        help_text = subprocess.check_output(["esbmc", "--help"], text=True, stderr=subprocess.STDOUT,
                                            timeout=10)
    except (OSError, subprocess.SubprocessError):
        return False
    return "--proof-cache <dir>" in help_text and (not audit or "--proof-cache-verify" in help_text)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--tool", action="append", choices=TOOLS)
    parser.add_argument("--large", action="store_true")
    parser.add_argument("--jobs", type=int, default=1)
    parser.add_argument("--inventory", action="store_true", help="list verification coverage and open obligations")
    parser.add_argument("--cache-dir", type=Path, help="reuse completed ESBMC checks by tool, source and GOTO-model fingerprint")
    parser.add_argument("--claim-cache-dir", type=Path, help="ESBMC native sliced-claim cache for multi-property checks")
    parser.add_argument("--audit-claim-cache", action="store_true", help="re-solve cached claims and verify their verdicts")
    parser.add_argument("--progress", action="store_true", help="report each finished task while other proofs continue")
    args = parser.parse_args()
    if args.inventory:
        if args.tool or args.large or args.cache_dir or args.claim_cache_dir or args.audit_claim_cache or args.progress:
            parser.error("--inventory cannot be combined with proof execution options")
        print_inventory()
        return 0
    if args.jobs < 1:
        parser.error("--jobs must be positive")
    if args.audit_claim_cache and (not args.claim_cache_dir or args.cache_dir):
        parser.error("--audit-claim-cache requires --claim-cache-dir without whole-result --cache-dir")
    selected = tuple(dict.fromkeys(args.tool or TOOLS))
    if args.claim_cache_dir and ("esbmc" not in selected or not native_claim_cache_available(args.audit_claim_cache)):
        parser.error("this ESBMC does not support the requested native claim-cache mode")
    work = [(tool, command, args.large) for tool in selected for command in commands(tool, args.large)]
    if args.claim_cache_dir:
        directory = args.claim_cache_dir.resolve()
        directory.mkdir(parents=True, exist_ok=True)
        work = [(tool, claim_cache_command(command, directory, args.audit_claim_cache), large)
                for tool, command, large in work]
    cache = ProofCache(ROOT, args.cache_dir, inspect.getsource(run_command)) if args.cache_dir and "esbmc" in selected else None
    with ThreadPoolExecutor(max_workers=min(args.jobs, len(work))) as pool:
        if args.progress:
            results = [None] * len(work)
            pending = {pool.submit(run_checked_command, item, cache): index for index, item in enumerate(work)}
            for future in as_completed(pending):
                index = pending[future]
                ok, log = results[index] = future.result()
                print(f"proof {index + 1}/{len(work)} {'PASS' if ok else 'FAIL'}: {log[0]}",
                      file=sys.stderr, flush=True)
        else:
            results = list(pool.map(lambda item: run_checked_command(item, cache), work))
    for ok, log in results:
        print("\n".join(log), file=sys.stdout if ok else sys.stderr, flush=True)
    return int(not all(ok for ok, _ in results))


if __name__ == "__main__":
    sys.exit(main())
