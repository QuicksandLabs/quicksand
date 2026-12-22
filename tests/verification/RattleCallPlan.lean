-- SPDX-License-Identifier: Apache-2.0
-- Composes checked Rattle instruction rules over a mapped private stack.
import RattleCallRules

namespace Quicksand.FinalImage
open X86 X86.User X86.User.Linux X86.User.WpEnv

structure CallImage (n : Nat) where
  file : File
  base : Nat
  bottom : Nat
  aligned : bottom % 8 = 0
  low : bottom + 8 * n < 2 ^ 47
  codeBeforeStack : base + file.size ≤ bottom

namespace CallImage
variable {n : Nat} (I : CallImage n)

def addr (j : Nat) : U64 := Bits.ofNat 64 (I.bottom + 8*j)

theorem addrNat {j : Nat} (inside : j ≤ n) : (I.addr j).toNat = I.bottom + 8*j :=
  Nat.mod_eq_of_lt (by have := I.low; omega)

theorem addrNext (j : Nat) : I.addr j + 8#64 = I.addr (j+1) := by
  simp [addr, Nat.mul_add, BitVec.ofNat_add, BitVec.add_assoc]

def slot (j : Fin n) : LiteralImage where
  file := I.file
  base := I.base
  sp := I.addr j.val
  slotAligned := by rw [I.addrNat (Nat.le_of_lt j.isLt)]; have := I.aligned; omega
  slotLow := by rw [I.addrNat (Nat.le_of_lt j.isLt)]; have := I.low; have := j.isLt; omega
  codeBeforeSlot := by rw [I.addrNat (Nat.le_of_lt j.isLt)]; have := I.codeBeforeStack; omega

def ip (offset : Nat) : U64 := Bits.ofNat 64 (I.base + offset)

theorem ipNat {offset : Nat} (inside : offset ≤ I.file.size) : (I.ip offset).toNat = I.base + offset :=
  Nat.mod_eq_of_lt (by have := I.low; have := I.codeBeforeStack; omega)

theorem ipLow {offset : Nat} (inside : offset ≤ I.file.size) : (I.ip offset).toNat < 2^47 := by
  rw [I.ipNat inside]
  have := I.low
  have := I.codeBeforeStack
  omega

end CallImage

variable {ω : Type} {n : Nat} {X : ExitSetting ω} {I : CallImage n} {v : View interface State}
  {old : Fin n → List Byte}

def CallHolds (X : ExitSetting ω) (I : CallImage n) (old : Fin n → List Byte)
    (v : View interface State) : Prop :=
  ∀ j, ExitHolds X (I.slot j) (old j) v

def replaceWord {n : Nat} (old : Fin n → List Byte) (j : Fin n) (w : U64) (k : Fin n) : List Byte :=
  if k = j then w.toBytes else old k

theorem CallHolds.store (m : CallHolds X I old v) (j : Fin n) (w : U64) :
    CallHolds X I (replaceWord old j w)
      { v with mem := v.kernel.space.store v.mem (I.addr j.val).toNat w.toBytes } := by
  intro k
  by_cases eq : k = j
  · subst k
    simpa [replaceWord, CallImage.slot] using (m j).store w
  · have disjoint : (I.addr k.val).toNat + (old k).length ≤ (I.addr j.val).toNat ∨
        (I.addr j.val).toNat + w.toBytes.length ≤ (I.addr k.val).toNat := by
      rw [I.addrNat (Nat.le_of_lt j.isLt), I.addrNat (Nat.le_of_lt k.isLt),
        (m k).size, length_toBytes]
      have ne : k.val ≠ j.val := fun e => eq (Fin.ext e)
      omega
    have kept := m k
    have written := (m j).store w
    simp only [replaceWord, if_neg eq]
    exact { kept with
      code := written.code
      read := kept.read.store_outside kept.apart disjoint
      write := kept.write.store_outside kept.apart disjoint }

def CallEnds (X : ExitSetting ω) (I : CallImage n) (offset : Nat)
    (g : Table Gpr U64) (old : Fin n → List Byte) : Prop :=
  ∀ flags v, CallHolds X I old v → ExitHalts X ⟨g, I.ip offset, flags⟩ v

namespace CallEnds
variable {offset size target : Nat} {g : Table Gpr U64} {insn : Instr}

theorem set (slot : Fin n) {reg : Gpr} {value : Table Gpr U64 → U64}
    (code : portableAt I.file offset [(size, insn)])
    (rule : Sets insn reg value)
    (k : CallEnds X I (offset+size) (g.set reg (value g)) old) :
    CallEnds X I offset g old := by
  intro flags v m
  exact (m slot).compute code fun _ _ _ _ _ =>
    rule _ _ _ _ fun f => k f v m

theorem call (slot : Fin n) {rel : U64}
    (code : portableAt I.file offset [(size, .branch (.call .b64 rel))])
    (rsp : g.get .rsp = I.addr slot.val + 8#64)
    (destination : I.ip (offset+size) + rel = I.ip target)
    (inside : target ≤ I.file.size)
    (k : CallEnds X I target (g.set .rsp (I.addr slot.val))
      (replaceWord old slot (I.ip (offset+size)))) :
    CallEnds X I offset g old := by
  intro flags v m
  exact (m slot).compute code fun _ _ _ plain restarts =>
    .callRelative plain restarts (I.slot slot).slotAligned (by have := (I.slot slot).slotLow; omega)
      rsp (by change (I.ip (offset+size) + rel).toNat < _; rw [destination]; exact I.ipLow inside)
      (m slot).write (m slot).size
      (by change ExitHalts X ⟨_, I.ip (offset+size) + rel, _⟩ _
          rw [destination]
          exact k flags _ (m.store slot _))

theorem ret (slot : Fin n)
    (code : portableAt I.file offset [(size, .branch (.ret .b64 0#16))])
    (rsp : g.get .rsp = I.addr slot.val)
    (inside : target ≤ I.file.size)
    (value : old slot = (I.ip target).toBytes)
    (k : CallEnds X I target (g.set .rsp (I.addr slot.val + 8#64)) old) :
    CallEnds X I offset g old := by
  intro flags v m
  exact (m slot).compute code fun _ _ _ plain restarts =>
    .retNear plain restarts (I.slot slot).slotAligned (by have := (I.slot slot).slotLow; omega)
      rsp (I.ipLow inside) (value ▸ (m slot).read) (k flags v m)

theorem push (slot : Fin n) {reg : Gpr}
    (code : portableAt I.file offset [(size, .stack (.push .b64 (.reg (.low reg))))])
    (rsp : g.get .rsp = I.addr slot.val + 8#64)
    (k : CallEnds X I (offset+size) (g.set .rsp (I.addr slot.val))
      (replaceWord old slot (g.get reg))) :
    CallEnds X I offset g old := by
  intro flags v m
  exact (m slot).compute code fun _ _ _ plain restarts =>
    .push plain restarts (I.slot slot).slotAligned (by have := (I.slot slot).slotLow; omega)
      rsp (m slot).write (m slot).size (k flags _ (m.store slot _))

theorem pop (slot : Fin n) {reg : Gpr} {word : U64}
    (code : portableAt I.file offset [(size, popReg reg)])
    (rsp : g.get .rsp = I.addr slot.val)
    (value : old slot = word.toBytes)
    (k : CallEnds X I (offset+size) ((g.set .rsp (I.addr slot.val + 8#64)).set reg word) old) :
    CallEnds X I offset g old := by
  intro flags v m
  exact (m slot).compute code fun _ _ _ plain restarts =>
    .pop plain restarts (I.slot slot).slotAligned (by have := (I.slot slot).slotLow; omega)
      rsp (value ▸ (m slot).read) (k flags v m)

theorem exitTail (slot : Fin n)
    (code : portableAt I.file offset [(2, pushImm 60#64), (1, popReg .rax), (2, .far .syscall)])
    (rsp : g.get .rsp = I.addr slot.val + 8#64)
    (status : (g.get .rdi).slice 0 8 = X.status) :
    CallEnds X I offset g old := by
  intro flags v m
  exact LiteralEnds.tail (I := I.slot slot) rsp status code flags v (m slot)

end CallEnds
end Quicksand.FinalImage
