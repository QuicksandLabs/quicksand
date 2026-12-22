-- SPDX-License-Identifier: Apache-2.0
-- A checked source addition is performed by actual decoded x86 instructions,
-- not a constant-folded exit. The admitted source range rules out overflow.
import RattleUnaryPlan
import RattleIncrementRules

namespace Quicksand.FinalImage
open X86 X86.User X86.User.Linux X86.User.WpEnv

def incrementSourceBytes (n : Int) : List Byte :=
  ("noinline inc(int x) { return x+1 }\nmain() { return inc(" ++ toString n ++ ") }").toUTF8.data.toList.map
    (fun b => Bits.ofNat 8 b.toNat)

def addImm32 (g : Gpr) (v : Bits 32) : Instr :=
  .arithmetic (.alu .add .b32 (.inPlace (.reg (.low g) (.imm v))) .set)

def moveSigned32 (dst src : Gpr) : Instr :=
  .move (.extend .signed .b64 dst .b32 (.reg (.low src)))

def incrementBody : List (Nat × Instr) :=
  [(3, movReg .r8 .rdi), (3, mov32 .rdi .r8), (3, addImm32 .rdi 1#32),
    (3, moveSigned32 .rax .rdi), (1, nearRet)]

def incrementEntry : List (Nat × Instr) := (5, callRel (-34#64)) :: unaryExitCode

def incrementCode (f : File) (n : Int) : Prop :=
  portableAt f 176 (identityMain n) ∧ portableAt f 192 incrementBody ∧
  portableAt f 205 incrementEntry

instance (f : File) (n : Int) : Decidable (incrementCode f n) := by
  unfold incrementCode
  infer_instance

def incrementShape (f : File) (e : Elf) : Prop :=
  e.kind = .dyn ∧ e.entry = 205 ∧ e.phdr = 64 ∧ e.phnum = 2 ∧
  e.interpreter = none ∧ e.executableStack = false ∧ e.emptySegments = [] ∧
  e.segments = [⟨0, f.size, 0, f.size, true, false, true⟩]

instance (f : File) (e : Elf) : Decidable (incrementShape f e) := by
  unfold incrementShape
  infer_instance

def ValidIncrement (source image : List Byte) (n : Int) : Prop :=
  (0 < n ∧ n + 1 ≤ 2147483647) ∧
  (source = incrementSourceBytes n ∨ source = incrementSourceBytes n ++ [10#8]) ∧
  let f := File.ofList image
  match Elf.parse f with
  | none => False
  | some e => incrementShape f e ∧ incrementCode f n

instance (source image : List Byte) (n : Int) : Decidable (ValidIncrement source image n) := by
  unfold ValidIncrement
  dsimp only
  split <;> infer_instance

def checkIncrement (source image : List Byte) (n : Int) : Bool :=
  decide (ValidIncrement source image n)

theorem incrementStatus (n : Int) (hn : 0 ≤ n) :
    (Bits.zext 64 (Bits.zext 32 (Bits.sext 64 (Bits.ofInt 32 (n+1))))).slice 0 8 =
      Bits.ofInt 8 (n+1) := by
  rw [sextRoundtrip32]
  have h : 0 ≤ n + 1 := by omega
  simpa only [zextRoundtrip32] using identityStatus (n+1) h

variable {ω : Type} {X : ExitSetting ω} {I : CallImage 3}
variable {n : Int} {g : Table Gpr U64} {old : Fin 3 → List Byte}

theorem incrementBodyEnds (code : incrementCode I.file n)
    (rsp : g.get .rsp = I.addr 0)
    (value : g.get .rdi = Bits.zext 64 (Bits.ofInt 32 n))
    (innerReturn : old unarySlot0 = (I.ip 187).toBytes)
    {saved : U64} (savedWord : old unarySlot1 = saved.toBytes)
    (outerReturn : old unarySlot2 = (I.ip 210).toBytes)
    (status : X.status = Bits.ofInt 8 (n+1)) (hn : 0 ≤ n) :
    CallEnds X I 192 g old := by
  have body := code.2.1
  have entry := code.2.2
  have main := code.1
  have hi : 217 ≤ I.file.size := entry.2.2.2.2.2.2.2.2.1
  refine CallEnds.set (I := I) (offset := 192) (size := 3) (reg := .r8)
    (slot := unarySlot0) (portableHead body) Sets.mov ?_
  refine CallEnds.set (I := I) (offset := 195) (size := 3) (reg := .rdi)
    (slot := unarySlot0) (portableHead body.2.2) Sets.mov32 ?_
  simp only [Table.get_set', if_true, value]
  refine CallEnds.set (I := I) (offset := 198) (size := 3) (reg := .rdi)
    (slot := unarySlot0) (portableHead body.2.2.2.2) Sets.addImm32 ?_
  simp only [Table.get_set', reduceCtorEq, if_true, if_false]
  refine CallEnds.set (I := I) (offset := 201) (size := 3) (reg := .rax)
    (slot := unarySlot0) (portableHead body.2.2.2.2.2.2) Sets.movSign32 ?_
  simp only [Table.get_set', reduceCtorEq, if_true, if_false]
  refine CallEnds.ret (I := I) (offset := 204) (size := 1) (target := 187)
    (slot := unarySlot0) (portableHead body.2.2.2.2.2.2.2.2) ?_ (by omega) innerReturn ?_
  · simpa [Table.get_set, unarySlot0] using rsp
  refine unaryMainReturn main.2.2.2.2.2.2 entry.2.2 (by omega)
    ?_ savedWord outerReturn ?_
  · simp [Table.get_set, unarySlot0, I.addrNext]
  · rw [status]
    have add : Bits.ofInt 32 n + 1#32 = Bits.ofInt 32 (n+1) := (BitVec.ofInt_add n 1).symm
    simp only [Table.get_set', reduceCtorEq, if_true, if_false, zextRoundtrip32, add]
    exact incrementStatus n hn

theorem incrementEnds (code : incrementCode I.file n) (rsp : g.get .rsp = I.addr 3)
    (status : X.status = Bits.ofInt 8 (n+1)) (hn : 0 ≤ n) :
    CallEnds X I 205 g old := by
  have entry := code.2.2
  have hi : 217 ≤ I.file.size := entry.2.2.2.2.2.2.2.2.1
  refine CallEnds.call (I := I) (offset := 205) (size := 5) (target := 176)
    (rel := -34#64) (slot := unarySlot2) (portableHead entry) ?_ ?_ (by omega) ?_
  · simpa [unarySlot2, I.addrNext] using rsp
  · simp only [CallImage.ip, BitVec.ofNat_add, BitVec.add_assoc]
    rfl
  refine unaryMainEnds code.1 (by omega) ?_ (exitAt := 210) ?_ ?_
  · simp [Table.get_set, unarySlot2]
  · rfl
  intro regs words saved rs val inner savedWord outer
  exact incrementBodyEnds code rs val inner savedWord outer status hn

def IncrementProgramTheorem (source image : List Byte) (n : Int) : Prop :=
  ((0 < n ∧ n + 1 ≤ 2147483647) ∧
    (source = incrementSourceBytes n ∨ source = incrementSourceBytes n ++ [10#8])) ∧
  ∀ {ω : Type} {boot : Boot} {launch : Launch} {x : ProcessImage} {config : UserConfig}
    {W : World interface ω} {world : ω} {bottom : Nat},
    x.Valid boot (.ofList image) launch →
    x.pages.space.Apart →
    bottom % 8 = 0 → bottom + 24 < 2 ^ 47 →
    x.program.base + image.length ≤ bottom →
    x.regs.gpr.get .rsp = Bits.ofNat 64 (bottom + 24) →
    x.stackLow * pageBytes ≤ bottom → bottom + 24 ≤ x.stackTop →
    launch.seccomp.Passes .exit → launch.seccomp.Passes .write →
    launch.seccomp.Passes .exit_group → 1 ∈ launch.descriptors →
    W.Passive → W.Initial 0 world →
    Total x86Isa config Scope.alone.linux W ⟨x.machine boot launch, world, []⟩
      fun _ trace status => trace = [] ∧ status = .exited (Bits.ofInt 8 (n+1))

theorem checkedIncrementProgram {source image : List Byte} {n : Int}
    (checked : checkIncrement source image n = true) : IncrementProgramTheorem source image n := by
  have valid : ValidIncrement source image n := of_decide_eq_true checked
  refine ⟨⟨valid.1, valid.2.1⟩, ?_⟩
  intro ω boot launch x config W world bottom loaded apart aligned low before rsp lo hi passes writes exits output quiet initial
  have imageValid := valid.2.2
  dsimp only at imageValid
  rw [loaded.parsed.2] at imageValid
  obtain ⟨shape, code⟩ := imageValid
  have static : x.interpreter = none := loaded.interpreter.static shape.2.2.2.2.1
  refine loadedCallTotal loaded shape.2.2.2.2.2.2.2 shape.2.1 static apart aligned low before lo hi
    passes writes exits output quiet initial ?_
  intro old
  exact incrementEnds code rsp rfl (Int.le_of_lt valid.1.1)

end Quicksand.FinalImage
