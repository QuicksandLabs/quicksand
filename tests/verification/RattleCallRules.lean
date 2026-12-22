-- SPDX-License-Identifier: Apache-2.0
-- Instruction rules for near calls and returns using the pinned Rattle model.
-- Based on Rattle instructions/proof infrastructure (Copyright 2026 Anthropic PBC).
import RattleExecution
import RattleExitPlan

namespace X86.User.WpEnv
open X86.Insn
variable {s : WpEnv} {a : IntRegs} {x : InstrState} {g : Gpr}

theorem Sets.movImm32 {v : Bits 32} :
    Sets (.move (.mov .b32 (.reg (.low g) (.imm v)))) g (fun _ => Bits.zext 64 v) := by
  rintro _ _ _ _ k r _ rfl
  exact ⟨rfl, _, rfl, k _⟩

theorem Sets.mov32 {src : Gpr} :
    Sets (.move (.mov .b32 (.reg (.low g) (.reg (.low src))))) g
      (fun t => Bits.zext 64 (Bits.zext 32 (t.get src))) := by
  rintro _ _ _ _ k r _ rfl
  exact ⟨rfl, _, rfl, k _⟩

theorem Ordinary.noShadow {r : Regs} (o : Ordinary s.config r) :
    r.shadowActive = false := by
  have cet := o.system.noCet
  have zero : Bits.bit (0#64) 0 = false := by decide
  simp [Regs.shadowActive, Regs.shadowEnabled, Regs.cetControl, o.inUser, cet, CetControl.ofBits, zero]

theorem Runs.unlessShownDone {r : Regs} {m : Sem Unit} {choice : Choice} {Q}
    (done : m s.env r = .ret ((), r)) (k : Q () r x) :
    s.Runs (X86.Sem.unlessShown choice m) r x Q := by
  unfold X86.Sem.unlessShown X86.Sem.shows
  refine .bind (.lift ?_)
  refine ⟨trivial, fun b _ => ?_⟩
  cases b
  · change s.Runs m r x Q
    exact .done done k
  · exact k

variable {sp : U64} (plain : Plain x.saved.user) (restarts : s.Restarts x)
  (aligned : sp.toNat % 8 = 0) (low : sp.toNat < 2 ^ 47)
include plain restarts aligned low

theorem Computes.callRelative {offset : U64} {old} {Q : IntRegs → Contents → Prop}
    (rsp : a.gpr.get .rsp = sp + 8#64)
    (targetLow : (a.rip + offset).toNat < 2 ^ 47)
    (held : PointsTo s.space s.footprint x.mem .write sp.toNat old)
    (size : old.length = 8)
    (k : Q { (a.set .rsp sp) with rip := a.rip + offset } (s.space.store x.mem sp.toNat a.rip.toBytes)) :
    s.Computes (.branch (.call .b64 offset)) a x Q := by
  rintro r o rfl
  refine .bind (.done rfl ?_)
  change s.Runs (Branch.run (.call .b64 offset)) r x _
  unfold Branch.run relativeTarget
  refine .bind (.bind (.done rfl (.done rfl ?_)))
  change s.Runs (callTo .b64 (r.rip + offset) (offset != 0#64)) r x _
  have early : X86.Sem.beforeFault (X86.Sem.checkTarget (r.rip + offset))
      (X86.Sem.whenShown .badCallChecksStack (X86.Sem.void (X86.Sem.stackSlot 64 1))) s.env r =
      .ret ((), r) := by
    have linear := o.linearCode (env := s.env) (canonical_low targetLow)
    have checked : X86.Sem.checkTarget (r.rip + offset) s.env r = .ret ((), r) := by
      exact bind_done linear rfl
    simp only [X86.Sem.beforeFault, X86.Sem.onFault, X86.Sem.attempt]
    change (Prog.bind _ _) = _
    simp only [bind, X86.Sem.detach, X86.Sem.lift]
    rw [checked]
    rfl
  unfold callTo pushReturn
  refine .bind (.bind (.done rfl ?_))
  simp only [Ordinary.noShadow o, Bool.and_false, Bool.false_eq_true, if_false]
  refine .bind (.unlessShownDone early ?_)
  obtain rfl : r.gpr.get .rsp + -8#64 = sp := by
    rw [show r.gpr.get .rsp = _ from rsp, ← BitVec.sub_eq_add_neg, BitVec.add_sub_cancel]
  unfold X86.Sem.pushValue X86.Sem.stackSlot
  refine .bind (.bind (.done (stackOffset o) ?_))
  refine .mono (.storeSlot plain restarts aligned low o held size ?_) fun _ _ _ => .bind
  refine .done (moveStack o) ?_
  have o' : Ordinary s.config { r with gpr := r.gpr.set .rsp (r.gpr.get .rsp + -8#64) } := by
    exact ⟨{ o.user with }, o.system, o.hidden⟩
  simp only [show (-Bits.ofNat 64 (Size.b64.bits / 8)) = -8#64 by rfl]
  unfold popAtFault
  refine .bind (.bind (.done rfl ?_))
  rw [o'.long]
  simp only [Bool.not_true, Bool.and_false]
  refine .done rfl ?_
  refine .jump (target := r.rip + offset) o' targetLow ?_
  exact ⟨rfl, _, rfl, k⟩

theorem Computes.retNear {v : U64} {Q : IntRegs → Contents → Prop}
    (rsp : a.gpr.get .rsp = sp)
    (targetLow : v.toNat < 2 ^ 47)
    (held : PointsTo s.space s.footprint x.mem .read sp.toNat v.toBytes)
    (k : Q { (a.set .rsp (sp + 8#64)) with rip := v } x.mem) :
    s.Computes (.branch (.ret .b64 0#16)) a x Q := by
  rintro r o rfl
  refine .bind (.done rfl ?_)
  change s.Runs (Branch.run (.ret .b64 0#16)) r x _
  unfold Branch.run popReturn
  refine .bind (.bind (.done rfl ?_))
  simp only [Ordinary.noShadow o, Bool.false_eq_true, if_false]
  subst rsp
  unfold X86.Sem.popValue
  refine .bind (.done (stackOffset o) (.bind ?_))
  rw [BitVec.add_zero]
  refine .mono (.loadSlot plain restarts aligned low o held ?_) fun _ _ _ => .bind
  refine .bind (.done (moveStack o) ?_)
  refine .done rfl ?_
  have o' : Ordinary s.config { r with gpr := r.gpr.set .rsp (r.gpr.get .rsp + 8#64) } :=
    ⟨{ o.user with }, o.system, o.hidden⟩
  refine .bind (.jump (target := v) o' targetLow ?_)
  refine .done (moveStack (o'.setRip v)) ?_
  simp only [show Bits.zext 64 (0#16) = 0#64 by rfl, BitVec.add_zero, Table.set_get]
  exact ⟨trivial, _, rfl, k⟩

end X86.User.WpEnv
