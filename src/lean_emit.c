#include "lean_model.h"
#include "quartz.h"
#include <inttypes.h>
#include <stdarg.h>

void lean_write(Buffer *b, const char *fmt, ...) {
    char local[512];
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(local, sizeof(local), fmt, args);
    va_end(args);
    if (n < 0) fatal("cannot encode Lean export");
    if ((size_t)n < sizeof(local)) {
        append(b, local, (size_t)n);
        return;
    }
    char *full = allocate((size_t)n + 1);
    va_start(args, fmt);
    int count = vsnprintf(full, (size_t)n + 1, fmt, args);
    va_end(args);
    if (count != n) fatal("cannot encode Lean export");
    append(b, full, (size_t)n);
}

void lean_string(Buffer *b, const char *text) {
    append(b, "\"", 1);
    for (const unsigned char *c = (const unsigned char *)text; *c; ++c) {
        if (*c < 32 || *c == 127) lean_write(b, "\\x%02x", *c);
        else {
            if (*c == '"' || *c == '\\') append(b, "\\", 1);
            append(b, c, 1);
        }
    }
    append(b, "\"", 1);
}

static const char *boolean(bool x) {
    return x ? "true" : "false";
}

const char *lean_shape(Type type, Token *site) {
    Type t = unqualified(type);
    if (integer(t))
        return format("(.int %u %s %s)", width(t), boolean(!unsigned_type(t)), boolean(t & WRAP));
    if (byte_string(t)) return ".bytes";
    if (t == BOOL) return ".bool";
    if (t == VOID || t == NEVER) return ".unit";
    error(site, "Lean export does not model type '%s'", type_string(type));
}

static const char *tag(unsigned kind) {
    switch (kind) {
    case OK: return ".ok";
    case NONE: return ".none";
    case ERROR: return ".err";
    case PANIC: return ".panic";
    default: fatal("invalid outcome in Lean export");
    }
}

static const char *problem(Reason r) {
    if (r == P_CUSTOM) return "CustomPanic";
    if (r == E_CUSTOM) return "CustomError";
    return reason_name(r);
}

static void failure(Buffer *b, Reason r, int custom) {
    if (!r || r >= R_COUNT) fatal("invalid failure in Lean export");
    lean_write(b, ".fail ");
    if (r == R_ABSENT) lean_write(b, ".none");
    else lean_write(b, "(%s (reason \"%s\"))", tag(families(1u << r)), problem(r));
    lean_write(b, " %d", custom);
}

static const char *math_name(Instruction *i) {
    static const char *const names[] = {
        [ADD] = "add", [SUB] = "sub", [MUL] = "mul", [FLOOR_DIV] = "floorDiv", [MOD] = "mod",
        [LEFT] = "left", [RIGHT] = "right", [BIT_AND] = "and", [BIT_OR] = "or", [BIT_XOR] = "xor",
        [NEG] = "neg", [INVERT] = "invert", [NOT] = "not", [POS] = "pos"
    };
    unsigned index = (i->imm >> 8) & 255;
    if (index >= sizeof(names) / sizeof(*names) || !names[index])
        error(i->token, "Lean export does not model this arithmetic operation");
    return names[index];
}

static const char *comparison(Instruction *i) {
    static const char *const names[] = {"eq", "ne", "lt", "le", "gt", "ge"};
    unsigned index = (i->imm >> 8) & 255;
    if (index < EQ || index > GE) error(i->token, "Lean export does not model this comparison");
    return names[index - EQ];
}

static void literal(Buffer *b, Instruction *i) {
    if (i->imm > (8u << 20)) error(i->token, "Lean literal exceeds the export limit");
    lean_write(b, ".literal %d { bytes := #[", i->dst);
    for (size_t j = 0; j < i->imm; ++j) lean_write(b, "%s%u", j ? "," : "", (unsigned char)i->text[j]);
    lean_write(b, "] }");
}

static bool is_transfer(Opcode op) {
    switch (op) {
    case LABEL: case IF_TRUE: case IF_FALSE: case IF_COMPARE: case IF_TAG: case IF_REASON: case JUMP:
        return true;
    default: return false;
    }
}

static void operation(LeanModel *m, Instruction *i, size_t dest) {
    if (typed_outcome_payload(i) || (i->op == INVOKE && typed_outcome_return(i->callee)))
        error(i->token, "Lean export does not yet model native typed outcome payloads");
    Buffer *b = &m->code;
    Token *site = i->token;
    int dst = i->dst, x = i->a, y = i->b;
    Type t = instruction_type(i->imm);
    switch (i->op) {
    case LABEL:
        lean_write(b, "%s", i->lean_condition ? ".passed" : ".skip");
        break;
    case KEEP_ALIVE: case READ_BINDING: case WRITE_BINDING: case MUTATE_BINDING:
    case END_BINDING: case MOVE_BINDING: case PIN: case UNPIN: case DROP:
        lean_write(b, ".skip");
        break;
    case CONSTANT:
        lean_write(b, ".literal %d { bits := %" PRIu64 " }", dst, i->imm);
        break;
    case TEXT: literal(b, i); break;
    case COPY:
        lean_write(b, ".copy %d %d", dst, x);
        break;
    case PROOF_OLD:
        lean_write(b, ".old %d %d", dst, x);
        break;
    case LENGTH:
        lean_write(b, ".length %d %d", dst, x);
        break;
    case CONVERT:
        lean_write(b, ".convert %d %d %s %s", dst, x, lean_shape(i->imm & 255, site),
                   lean_shape((Type)(i->imm >> 8), site));
        break;
    case MATH:
        lean_write(b, ".math %d %d %d .%s %s", dst, x, y, math_name(i), lean_shape(t, site));
        break;
    case COMPARE:
        lean_write(b, ".compare %d %d %d .%s %s", dst, x, y, comparison(i), lean_shape(t, site));
        break;
    case IF_COMPARE:
        lean_write(b, ".ifCompare %d %d .%s %s %zu", x, y, comparison(i), lean_shape(t, site), dest);
        break;
    case IF_TRUE: case IF_FALSE:
        lean_write(b, ".branch %d %s %zu", x, boolean(i->op == IF_TRUE), dest);
        break;
    case IF_TAG:
        lean_write(b, ".ifTag %s %zu", tag((unsigned)x), dest);
        break;
    case IF_REASON:
        lean_write(b, ".ifReason \"%s\" %zu", problem(x), dest);
        break;
    case JUMP:
        lean_write(b, ".jump %zu", dest);
        break;
    case FAIL:
        failure(b, (Reason)i->imm, x);
        break;
    case CATCH:
        lean_write(b, ".handle %d", dst);
        break;
    case PROPAGATE:
        lean_write(b, ".propagate");
        break;
    case INVOKE:
        if (i->dispatch || !i->callee || i->writes_receiver || !m->ids[i->callee->ordinal])
            error(site, "Lean export requires a direct call with a scalar result");
        lean_write(b, ".invoke %d %d %d %u", dst, x, i->callee->arguments, m->ids[i->callee->ordinal] - 1);
        break;
    case PRINT:
        lean_write(b, ".emit %d %s", x, lean_shape(t, site));
        break;
    case PROOF_SITE:
        lean_write(b, ".claim %u", m->count + m->predicates++);
        break;
    case FINISH:
        lean_write(b, ".finish %d", x);
        break;
    default:
        error(site, "Lean export does not model this operation");
    }
}

static const char *requirement(Reason r) {
    switch (r) {
    case P_PRE: case P_POST: case P_ASSERT: case P_INVARIANT: return proof_kind(r);
    case R_ABSENT: return "none";
    default: return problem(r);
    }
}

static void bound(Buffer *b, const char *type, char term, RangeFact value) {
    lean_write(b, "(%" PRId64 " ≤ Shape.read %s %c ∧ Shape.read %s %c ≤ %" PRId64 ")",
               value.lo, type, term, type, term, value.hi);
}

static void premise(Buffer *b, Instruction *op, Reason r, const OperandRanges *inputs, const char *type) {
    Type t = op->imm & 255;
    Operator k = op->imm >> 8;
    if (r == P_ZERO) {
        lean_write(b, "    (fun _ y => Shape.read %s y ≠ 0)", type);
    } else if (r == P_SHIFT) {
        lean_write(b, "    (fun _ y => y.bits.toNat < %u)", width(t));
    } else {
        bool unary = r == P_CAST || k == NEG;
        lean_write(b, "    (fun x %c => ", unary ? '_' : 'y');
        RangeFact limit = limits_of(t);
        bound(b, type, 'x', bounded_fact(inputs->left, limit));
        if (!unary) {
            lean_write(b, " ∧\n     ");
            RangeFact right = bounded_fact(inputs->right, limit);
            if (k == LEFT)
                lean_write(b, "%" PRId64 " ≤ y.bits.toNat ∧ y.bits.toNat ≤ %" PRId64, right.lo, right.hi);
            else bound(b, type, 'y', right);
        }
        lean_write(b, ")");
    }
}

static void certificate(LeanModel *m, LeanRoutine *owner, Instruction *op, size_t pc, Reason r, const char *name) {
    if (op->inactive || !(op->discharged & (1u << r))) return;
    const OperandRanges *inputs = operand_ranges(owner->instance, op, pc);
    if (!inputs) return;
    Type t = op->imm & 255;
    if (!representable(t)) return;
    Operator k = op->imm >> 8;
    if (op->op == MATH) {
        if (r == P_OVERFLOW && k != ADD && k != SUB && k != MUL && k != NEG && k != FLOOR_DIV && k != LEFT)
            return;
        if (r != P_OVERFLOW && r != P_ZERO && r != P_SHIFT) return;
    } else if (op->op != CONVERT || r != P_CAST) return;

    const char *type = lean_shape(t, op->token);
    Buffer *b = &m->statements;
    ++m->certificates;
    lean_write(b, "theorem %s_from_ranges (bounds : Within model %s_goal\n", name, name);
    if (r == P_CAST) lean_write(b, "    (fun x _ => .convert %s %s x)\n", type, lean_shape(op->imm >> 8, op->token));
    else lean_write(b, "    (.math .%s %s)\n", math_name(op), type);
    premise(b, op, r, inputs, type);
    lean_write(b, ") :\n    %s := by\n  apply byBounds bounds\n  intro x y h\n", name);
    if (r == P_ZERO || r == P_SHIFT)
        lean_write(b, "  exact %s (op := .%s) (t := %s) (x := x) (y := y) (Or.%s rfl) h\n",
                   r == P_ZERO ? "nonzeroSafe" : "shiftSafe", math_name(op), type,
                   k == FLOOR_DIV || k == LEFT ? "inl" : "inr");
    else if (r == P_OVERFLOW && k == MUL)
        lean_write(b, "  apply checkedSafe\n  apply fitProduct h <;> simp [Shape.fits, Shape.lower, Shape.upper]\n");
    else if (r == P_OVERFLOW && k == FLOOR_DIV)
        lean_write(b, "  apply divisionSafe (t := %s) (x := x) (y := y) <;>\n"
                      "    simp only [Shape.lower, Shape.upper] <;> omega\n", type);
    else if (r == P_OVERFLOW && k == LEFT)
        lean_write(b, "  apply leftSafe (t := %s) (x := x) (y := y) h <;>\n"
                      "    simp [Shape.fits, Shape.lower, Shape.upper, Shape.width]\n", type);
    else lean_write(b, "  apply checkedSafe\n  simp only [Shape.fits, Shape.lower, Shape.upper]\n  omega\n");
}

static void statement(LeanModel *m, LeanRoutine *owner, Instruction *op, size_t pc, Reason r) {
    Buffer *b = &m->statements;
    bool predicate = op->op == PROOF_SITE;
    const char *kind = requirement(r);
    LeanCondition *condition = op->op == LABEL || op->op == FAIL ? op->lean_condition : NULL;
    Token *site = condition ? condition->site : op->token;
    const char *name = format("%s_%s_%u", owner->name, kind, ++m->goals);
    lean_write(b, "def %s_goal : Goal := ⟨%u, %u, %u, %u, \"%s\", ",
               name, owner->index, m->sites, site->line, site->column, kind);
    if (predicate) lean_write(b, ".predicate");
    else lean_write(b, ".excludes %s \"%s\"", tag(families(1u << r)), problem(r));
    lean_write(b, "⟩\ndef %s : Prop := Holds model %s_goal\n", name, name);
    if (predicate) {
        condition = allocate(sizeof(*condition));
        condition->reason = r;
        condition->site = op->token;
        condition->unreachable = op->obligation->state == UNREACHED_GOAL;
    } else if (condition) {
        condition->unreachable = condition->passed->inactive && (!condition->failed || condition->failed->inactive);
    }
    if (condition) {
        condition->id = m->sites;
        condition->name = name;
        if (m->last_condition) m->last_condition->next = condition;
        else m->conditions = condition;
        m->last_condition = condition;
    }
    const char *state = predicate ? proof_state(op->obligation->state) :
                        condition && condition->unreachable ? "unreachable" :
                        condition && !condition->failed ? "discharged by constant evaluation" :
                        condition && op->inactive ? "discharged by control flow" :
                        op->inactive ? "unreachable" :
                        op->discharged & (1u << r) ? "discharged by range analysis" :
                        op->handled & (1u << r) ? "runtime, handled" : "runtime";
    lean_write(b, "def %s_analysis : String := \"%s\"\n", name, state);
    if (!predicate) certificate(m, owner, op, pc, r, name);
    else if (op->obligation->state == QUARTZ_CHECKED)
        quartz_lean(b, name, op->obligation->quartz);
    lean_write(b, "\n");
}

static unsigned observe(LeanModel *m, LeanRoutine *owner, Instruction *op, size_t pc) {
    if (owner->ghost) return 0;
    if ((op->op == LABEL || op->op == FAIL) && op->lean_condition) {
        LeanCondition *condition = op->lean_condition;
        if (condition->id) return condition->id;
        ++m->sites;
        statement(m, owner, op, pc, condition->reason);
    } else if (op->op == PROOF_SITE) {
        ++m->sites;
        statement(m, owner, op, pc, op->obligation->reason);
    } else {
        unsigned reasons = op->reasons | op->discharged;
        if (!reasons) return 0;
        ++m->sites;
        for (unsigned mask = reasons; mask; mask &= mask - 1)
            statement(m, owner, op, pc, (Reason)__builtin_ctz(mask));
    }
    return m->sites;
}

void lean_definition(LeanModel *m, LeanRoutine *r) {
    Instance *i = r->instance;
    Token *site = i->function->name;
    Buffer *b = &m->code;
    Obligation *g = r->ghost;
    if (i->function->heap || i->function->stack || i->function->recursion)
        error(site, "Lean export does not model explicit resource limits");
    if (i->arguments != i->function->count || i->results > 1 || i->needs_cleanup || i->recursive || !i->first)
        error(site, "Lean export requires a nonrecursive function with scalar arguments and result");
    lean_write(b, "def %s_body : Routine where\n  inputs := #[", r->name);
    if (!g) {
        for (int j = 0; j < i->arguments; ++j)
            lean_write(b, "%s%s", j ? ", " : "", lean_shape(i->args[j], site));
    }
    lean_write(b, "]\n  result := %s\n  slots := %d\n  body := #[\n",
               g ? ".bool" : lean_shape(i->result, site), g ? g->limit : i->slots);
    Instruction *head = g ? g->first : i->first;
    size_t count = 0;
    for (Instruction *op = head; op; op = op->next) {
        ++count;
        if (op->op == LABEL && g) op->target->position = count;
    }
    size_t *mapping = NULL;
    Obligation *claim = g ? NULL : i->proofs;
    if (claim) {
        mapping = allocate((count + 1) * sizeof(*mapping));
        Obligation *item = claim;
        size_t inserted = 0;
        for (size_t pc = 1; pc <= count; ++pc) {
            while (item && item->pc < pc) {
                ++inserted;
                item = item->next;
            }
            mapping[pc] = pc + inserted;
        }
    }
    size_t pc = 0;
    for (Instruction *op = head; op; op = op->next) {
        while (claim && claim->pc == pc) {
            Instruction note = {.op = PROOF_SITE, .token = claim->site, .obligation = claim};
            lean_write(b, "    ⟨");
            operation(m, &note, 0);
            lean_write(b, ", 0, %u, %u⟩,\n", observe(m, r, &note, pc), note.token->line);
            claim = claim->next;
        }
        ++pc;
        size_t dest = op->target ? op->target->position : 0;
        if (op->target && (!dest || dest > count || (op->op == LABEL && dest != pc)))
            error(op->token, "unresolved branch in Lean model");
        if (mapping && dest) dest = mapping[dest];
        lean_write(b, "    ⟨");
        if (g && g->quartz && op->op == IF_FALSE && op->target == g->quartz->premise_end)
            lean_write(b, ".premise %d %zu", op->a, dest);
        else operation(m, op, dest);
        lean_write(b, ", %zu, %u, %u⟩%s\n", is_transfer(op->op) ? 0 : dest,
                   observe(m, r, op, pc - 1), op->token->line, op->next || g ? "," : "");
    }
    if (claim) error(claim->site, "unresolved Lean obligation position");
    if (g) lean_write(b, "    ⟨.finish %d, 0, 0, 0⟩\n", g->result);
    lean_write(b, "  ]\n\n");
}
