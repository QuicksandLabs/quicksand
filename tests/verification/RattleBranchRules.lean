-- SPDX-License-Identifier: Apache-2.0
import RattleBinarySum

namespace X86.User.WpEnv
open X86.Insn
variable {s : WpEnv} {a : IntRegs} {x : InstrState} {Q : IntRegs → Contents → Prop}

theorem Computes.cmpReg32 {dst src : Gpr}
    (k : Q { a with flags := (compareFlags (Bits.zext 32 (a.gpr.get dst))
      (Bits.zext 32 (a.gpr.get src)) a.flags) } x.mem) :
    s.Computes (.arithmetic (.cmp .b32 (.reg (.low dst) (.reg (.low src))))) a x Q := by
  rintro r _ rfl
  exact ⟨rfl, _, rfl, k⟩

theorem Computes.jmpRelative {offset : U64} (low : (a.rip + offset).toNat < 2 ^ 47)
    (k : Q { a with rip := a.rip + offset } x.mem) :
    s.Computes (.branch (.jmp .b64 offset)) a x Q := by
  rintro r o rfl
  refine .bind (.done rfl ?_)
  change s.Runs (Branch.run (.jmp .b64 offset)) r x _
  unfold Branch.run relativeTarget jumpTo
  refine .bind (.bind (.done rfl (.done rfl ?_)))
  exact .jump (target := r.rip + offset) o low ⟨rfl, _, rfl, k⟩

theorem signedGE32All (x y : BitVec 32) (f : Flags) :
    Cond.greaterOrEqual.holds (compareFlags x y f) = decide (y.toInt ≤ x.toInt) := by
  change ((x-y).msb == (((x ^^^ y) &&& (x ^^^ (x-y))).msb)) = decide (y.toInt ≤ x.toInt)
  rw [BitVec.msb_and, BitVec.msb_xor, BitVec.msb_xor]
  have xl : -(2^31 : Int) ≤ (x : BitVec 32).toInt := BitVec.le_toInt x
  have yl : -(2^31 : Int) ≤ (y : BitVec 32).toInt := BitVec.le_toInt y
  have xu : (x : BitVec 32).toInt < (2^31 : Int) := BitVec.toInt_lt
  have yu : (y : BitVec 32).toInt < (2^31 : Int) := BitVec.toInt_lt
  change _ = decide ((y : BitVec 32).toInt ≤ (x : BitVec 32).toInt)
  simp only [BitVec.msb_eq_toInt]
  by_cases hx : (x : BitVec 32).toInt < 0 <;> by_cases hy : (y : BitVec 32).toInt < 0
  · have d : ((x-y) : BitVec 32).toInt = (x : BitVec 32).toInt - (y : BitVec 32).toInt := by
      rw [BitVec.toInt_sub]
      exact Int.bmod_eq_of_le (by omega) (by omega)
    by_cases h : (x : BitVec 32).toInt - (y : BitVec 32).toInt < 0
    · simp [hx,hy,d,h,show ¬ (y : BitVec 32).toInt ≤ (x : BitVec 32).toInt by omega]
    · simp [hx,hy,d,h,show (y : BitVec 32).toInt ≤ (x : BitVec 32).toInt by omega]
  · have h : ¬ (y : BitVec 32).toInt ≤ (x : BitVec 32).toInt := by omega
    simp [hx,hy,h]
  · have h : (y : BitVec 32).toInt ≤ (x : BitVec 32).toInt := by omega
    simp [hx,hy,h]
  · have d : ((x-y) : BitVec 32).toInt = (x : BitVec 32).toInt - (y : BitVec 32).toInt := by
      rw [BitVec.toInt_sub]
      exact Int.bmod_eq_of_le (by omega) (by omega)
    by_cases h : (x : BitVec 32).toInt - (y : BitVec 32).toInt < 0
    · simp [hx,hy,d,h,show ¬ (y : BitVec 32).toInt ≤ (x : BitVec 32).toInt by omega]
    · simp [hx,hy,d,h,show (y : BitVec 32).toInt ≤ (x : BitVec 32).toInt by omega]

theorem signedGE32 (a b : Int) (ha : -2147483648 ≤ a) (hb : -2147483648 ≤ b)
    (ba : a ≤ 2147483647) (bb : b ≤ 2147483647) (f : Flags) :
    Cond.greaterOrEqual.holds (compareFlags (Bits.ofInt 32 a) (Bits.ofInt 32 b) f) = decide (b ≤ a) := by
  rw [signedGE32All]
  have av : (BitVec.ofInt 32 a).toInt = a := BitVec.toInt_ofInt_eq_self (by decide) (by omega) (by omega)
  have bv : (BitVec.ofInt 32 b).toInt = b := BitVec.toInt_ofInt_eq_self (by decide) (by omega) (by omega)
  change decide ((BitVec.ofInt 32 b).toInt ≤ (BitVec.ofInt 32 a).toInt) = decide (b ≤ a)
  rw [av, bv]

theorem signedLE32 (a b : Int) (ha : -2147483648 ≤ a) (hb : -2147483648 ≤ b)
    (ba : a ≤ 2147483647) (bb : b ≤ 2147483647) (f : Flags) :
    Cond.lessOrEqual.holds (compareFlags (Bits.ofInt 32 a) (Bits.ofInt 32 b) f) = decide (a ≤ b) := by
  let x := Bits.ofInt 32 a
  let y := Bits.ofInt 32 b
  let flags := compareFlags x y f
  have ge : Cond.greaterOrEqual.holds flags = decide (b ≤ a) := signedGE32 a b ha hb ba bb f
  have av : x.toInt = a := BitVec.toInt_ofInt_eq_self (by decide) (by omega) (by omega)
  have bv : y.toInt = b := BitVec.toInt_ofInt_eq_self (by decide) (by omega) (by omega)
  have ze : flags.zf = decide (a = b) := by
    change ((x-y) == 0#32) = decide (a = b)
    by_cases h : a = b
    · simp [x,y,h]
    · have neq : x-y ≠ 0#32 := by
        intro hz
        have eq : x = y := by
          have sum := congrArg (fun z : BitVec 32 => z + y) hz
          simp [BitVec.sub_eq_add_neg, BitVec.add_assoc, BitVec.add_left_neg] at sum
          exact sum
        exact h (av.symm.trans (congrArg BitVec.toInt eq |>.trans bv))
      simp [neq,h]
  have le : Cond.lessOrEqual.holds flags = (flags.zf || !Cond.greaterOrEqual.holds flags) := by
    cases hs : flags.sf <;> cases ho : flags.of <;> simp [Cond.holds,hs,ho]
  rw [le,ze,ge]
  by_cases eq : a = b <;> by_cases ge' : b ≤ a <;> simp [eq,ge'] <;> omega

end X86.User.WpEnv

namespace Quicksand.FinalImage
open X86 X86.Insn X86.User X86.User.Linux X86.User.WpEnv

def cmpReg32 (dst src : Gpr) : Instr :=
  .arithmetic (.cmp .b32 (.reg (.low dst) (.reg (.low src))))

def jmpRel (d : U64) : Instr := .branch (.jmp .b64 d)

namespace CallEnds
variable {ω : Type} {n : Nat} {X : ExitSetting ω} {I : CallImage n}
  {offset size target : Nat} {g : Table Gpr U64} {old : Fin n → List Byte}

theorem jump (slot : Fin n) {rel : U64}
    (code : portableAt I.file offset [(size, jmpRel rel)])
    (destination : I.ip (offset+size) + rel = I.ip target)
    (inside : target ≤ I.file.size)
    (k : CallEnds X I target g old) : CallEnds X I offset g old := by
  intro flags v m
  refine (m slot).compute code fun _ _ _ _ _ => .jmpRelative ?_ ?_
  · change (I.ip (offset+size) + rel).toNat < _
    rw [destination]
    exact I.ipLow inside
  · change ExitHalts X ⟨g, I.ip (offset+size) + rel, flags⟩ v
    rw [destination]
    exact k flags v m

theorem cmpJcond (slot : Fin n) {dst src : Gpr} {a b : Int} {rel : U64}
    (cond : Cond) (taken : Prop) [Decidable taken]
    (code : portableAt I.file offset [(3, cmpReg32 dst src), (2, .branch (.jcc cond .b64 rel))])
    (destination : I.ip (offset+3+2) + rel = I.ip target)
    (inside : target ≤ I.file.size)
    (first : Bits.zext 32 (g.get dst) = Bits.ofInt 32 a)
    (second : Bits.zext 32 (g.get src) = Bits.ofInt 32 b)
    (comparison : ∀ f, cond.holds (compareFlags (Bits.ofInt 32 a) (Bits.ofInt 32 b) f) = decide taken)
    (yes : taken → CallEnds X I target g old)
    (no : ¬taken → CallEnds X I (offset+3+2) g old) :
    CallEnds X I offset g old := by
  intro flags v m
  have compared := comparison flags
  refine (m slot).compute code fun _ _ _ _ _ => .cmpReg32 ?_
  change ExitHalts X ⟨g, I.ip (offset+3), compareFlags (Bits.zext 32 (g.get dst))
    (Bits.zext 32 (g.get src)) flags⟩ v
  refine (m slot).compute code.2.2 fun _ _ _ _ _ => .jcc ?_ ?_ ?_
  · change (I.ip (offset+3+2) + rel).toNat < _
    rw [destination]
    exact I.ipLow inside
  · intro yesBranch
    change cond.holds (compareFlags (Bits.zext 32 (g.get dst))
      (Bits.zext 32 (g.get src)) flags) = true at yesBranch
    rw [first, second, compared] at yesBranch
    change ExitHalts X ⟨g, I.ip (offset+3+2) + rel, _⟩ v
    rw [destination]
    exact yes (of_decide_eq_true yesBranch) _ v m
  · intro skipped
    change cond.holds (compareFlags (Bits.zext 32 (g.get dst))
      (Bits.zext 32 (g.get src)) flags) = false at skipped
    rw [first, second, compared] at skipped
    exact no (of_decide_eq_false skipped) _ v m


end CallEnds
end Quicksand.FinalImage
