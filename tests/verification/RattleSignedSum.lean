-- SPDX-License-Identifier: Apache-2.0
import RattleChoose

namespace Quicksand.FinalImage
open X86 X86.User X86.User.Linux X86.User.WpEnv

-- Signed two-argument calls share the real argument encoding and alignment
-- plan already proved by the conditional-minimum checker. The arithmetic
-- body is the same decoded ADD/MOVSXD/RET sequence as the positive witness.
def signedSumEntryOffset (a b : Int) : Nat := chooseBodyOffset a b + 16
def signedSumExitOffset (a b : Int) : Nat := signedSumEntryOffset a b + 5

def signedSumEntry (a b : Int) : List (Nat × Instr) :=
  (5, callRel (relativeOffset (signedSumExitOffset a b) 176)) :: unaryExitCode

def signedSumCode (f : File) (a b : Int) : Prop :=
  portableAt f 176 (chooseMain a b) ∧ portableAt f (chooseBodyOffset a b) sumBody ∧
    portableAt f (signedSumEntryOffset a b) (signedSumEntry a b)

instance (f : File) (a b : Int) : Decidable (signedSumCode f a b) := by
  unfold signedSumCode
  infer_instance

def signedSumShape (f : File) (e : Elf) (a b : Int) : Prop :=
  e.kind = .dyn ∧ e.entry = signedSumEntryOffset a b ∧ e.phdr = 64 ∧ e.phnum = 2 ∧
  e.interpreter = none ∧ e.executableStack = false ∧ e.emptySegments = [] ∧
  e.segments = [⟨0, f.size, 0, f.size, true, false, true⟩]

instance (f : File) (e : Elf) (a b : Int) : Decidable (signedSumShape f e a b) := by
  unfold signedSumShape
  infer_instance

def checkedSignedSumBounds (a b : Int) : Prop :=
  -2147483648 ≤ a ∧ a ≤ 2147483647 ∧ -2147483648 ≤ b ∧ b ≤ 2147483647 ∧
    -2147483648 ≤ a+b ∧ a+b ≤ 2147483647

instance (a b : Int) : Decidable (checkedSignedSumBounds a b) := by
  unfold checkedSignedSumBounds
  infer_instance

def ValidSignedBinarySum (source image : List Byte) (a b : Int) : Prop :=
  checkedSignedSumBounds a b ∧
  (source = sumSourceBytes a b ∨ source = sumSourceBytes a b ++ [10#8]) ∧
  let f := File.ofList image
  match Elf.parse f with
  | none => False
  | some e => signedSumShape f e a b ∧ signedSumCode f a b

instance (source image : List Byte) (a b : Int) : Decidable (ValidSignedBinarySum source image a b) := by
  unfold ValidSignedBinarySum
  dsimp only
  split <;> infer_instance

def checkSignedBinarySum (source image : List Byte) (a b : Int) : Bool :=
  decide (ValidSignedBinarySum source image a b)

variable {ω : Type} {X : ExitSetting ω} {I : CallImage 3}
variable {a b : Int} {g : Table Gpr U64} {old : Fin 3 → List Byte}

theorem signedSumMainReturn
    (mainReturn : portableAt I.file (chooseMainRetOffset a b) [(1, popReg .rbx), (1, nearRet)])
    (exitCode : portableAt I.file (signedSumExitOffset a b) unaryExitCode)
    (exitInside : signedSumExitOffset a b ≤ I.file.size)
    (rsp : g.get .rsp = I.addr 1)
    {saved : U64} (savedWord : old unarySlot1 = saved.toBytes)
    (outerReturn : old unarySlot2 = (I.ip (signedSumExitOffset a b)).toBytes)
    (status : (Bits.zext 64 (Bits.zext 32 (g.get .rax))).slice 0 8 = X.status) :
    CallEnds X I (chooseMainRetOffset a b) g old := by
  refine CallEnds.pop (I := I) (offset := chooseMainRetOffset a b) (size := 1) (reg := .rbx)
    (slot := unarySlot1) (portableHead mainReturn) rsp savedWord ?_
  refine CallEnds.ret (I := I) (offset := chooseMainRetOffset a b + 1) (size := 1) (target := signedSumExitOffset a b)
    (slot := unarySlot2) (portableHead mainReturn.2.2) ?_ exitInside outerReturn ?_
  · simp [Table.get_set, unarySlot1, unarySlot2, I.addrNext]
  refine unaryExitEnds exitCode ?_ ?_
  · simp [Table.get_set, unarySlot2, I.addrNext]
  · simpa only [Table.get_set', reduceCtorEq, if_true, if_false] using status

theorem signedSumBodyEnds (code : signedSumCode I.file a b)
    (rsp : g.get .rsp = I.addr 0)
    (first : Bits.zext 32 (g.get .rdi) = Bits.ofInt 32 a)
    (second : Bits.zext 32 (g.get .rsi) = Bits.ofInt 32 b)
    (innerReturn : old unarySlot0 = (I.ip (chooseMainRetOffset a b)).toBytes)
    {saved : U64} (savedWord : old unarySlot1 = saved.toBytes)
    (outerReturn : old unarySlot2 = (I.ip (signedSumExitOffset a b)).toBytes)
    (status : X.status = Bits.ofInt 8 (a+b)) :
    CallEnds X I (chooseBodyOffset a b) g old := by
  have body := code.2.1
  have entry := code.2.2
  have main := code.1
  have hi : signedSumExitOffset a b + 7 ≤ I.file.size := entry.2.2.2.2.2.2.2.2.1
  have bodyBound : chooseBodyOffset a b + 28 ≤ I.file.size := by simpa [signedSumExitOffset, signedSumEntryOffset] using hi
  have before := chooseMainBeforeBody a b
  refine CallEnds.set (I := I) (offset := chooseBodyOffset a b) (size := 3) (reg := .r8)
    (slot := unarySlot0) (portableHead body) Sets.mov ?_
  refine CallEnds.set (I := I) (offset := chooseBodyOffset a b + 3) (size := 3) (reg := .r9)
    (slot := unarySlot0) (portableHead body.2.2) Sets.mov ?_
  simp only [Table.get_set', reduceCtorEq, if_false]
  refine CallEnds.set (I := I) (offset := chooseBodyOffset a b + 6) (size := 3) (reg := .rdi)
    (slot := unarySlot0) (portableHead body.2.2.2.2) Sets.mov32 ?_
  simp only [Table.get_set', reduceCtorEq, if_true, if_false, first]
  refine CallEnds.set (I := I) (offset := chooseBodyOffset a b + 9) (size := 3) (reg := .rdi)
    (slot := unarySlot0) (portableHead body.2.2.2.2.2.2) Sets.addReg32 ?_
  simp only [Table.get_set', reduceCtorEq, if_true, if_false, zextRoundtrip32, second]
  refine CallEnds.set (I := I) (offset := chooseBodyOffset a b + 12) (size := 3) (reg := .rax)
    (slot := unarySlot0) (portableHead body.2.2.2.2.2.2.2.2) Sets.movSign32 ?_
  simp only [Table.get_set', reduceCtorEq, if_true, if_false]
  refine CallEnds.ret (I := I) (offset := chooseBodyOffset a b + 15) (size := 1) (target := chooseMainRetOffset a b)
    (slot := unarySlot0) (portableHead body.2.2.2.2.2.2.2.2.2.2) ?_ (by omega) innerReturn ?_
  · simpa [Table.get_set, unarySlot0] using rsp
  refine signedSumMainReturn main.2.2.2.2.2.2.2.2 entry.2.2 (by omega) ?_ savedWord outerReturn ?_
  · simp [Table.get_set, unarySlot0, I.addrNext]
  · rw [status]
    have add : Bits.ofInt 32 a + Bits.ofInt 32 b = Bits.ofInt 32 (a+b) := (BitVec.ofInt_add a b).symm
    simp only [Table.get_set', reduceCtorEq, if_true, if_false, zextRoundtrip32, add]
    exact chooseSignedStatus (a+b)

theorem signedSumEnds (code : signedSumCode I.file a b) (rsp : g.get .rsp = I.addr 3)
    (status : X.status = Bits.ofInt 8 (a+b))
    :
    CallEnds X I (signedSumEntryOffset a b) g old := by
  have entry := code.2.2
  have main := code.1
  have hi : signedSumExitOffset a b + 7 ≤ I.file.size := entry.2.2.2.2.2.2.2.2.1
  have bodyBound : chooseBodyOffset a b + 28 ≤ I.file.size := by simpa [signedSumExitOffset, signedSumEntryOffset] using hi
  have before := chooseMainBeforeBody a b
  have mainStart : 176 ≤ chooseMainRetOffset a b := by unfold chooseMainRetOffset chooseMainCallOffset; omega
  refine CallEnds.call (I := I) (offset := signedSumEntryOffset a b) (size := 5) (target := 176)
    (rel := relativeOffset (signedSumExitOffset a b) 176) (slot := unarySlot2) (portableHead entry) ?_ ?_ (by omega) ?_
  · simpa [unarySlot2, I.addrNext] using rsp
  · exact ipRelative I (signedSumExitOffset a b) 176
  refine CallEnds.push (I := I) (offset := 176) (size := 1) (reg := .rbx)
    (slot := unarySlot1) (portableHead main) ?_ ?_
  · simp [Table.get_set, unarySlot2, unarySlot1, I.addrNext]
  refine CallEnds.set (I := I) (offset := 177) (size := chooseArgLen a) (reg := .rdi)
    (slot := unarySlot1) (portableHead main.2.2) (chooseArgSets .rdi a) ?_
  refine CallEnds.set (I := I) (offset := 177 + chooseArgLen a) (size := chooseArgLen b) (reg := .rsi)
    (slot := unarySlot1) (portableHead main.2.2.2.2) (chooseArgSets .rsi b) ?_
  refine CallEnds.call (I := I) (offset := chooseMainCallOffset a b) (size := 5) (target := chooseBodyOffset a b)
    (rel := relativeOffset (chooseMainRetOffset a b) (chooseBodyOffset a b)) (slot := unarySlot0) (portableHead main.2.2.2.2.2.2) ?_ ?_ (by omega) ?_
  · simp [Table.get_set, unarySlot0, unarySlot1, I.addrNext]
  · exact ipRelative I (chooseMainRetOffset a b) (chooseBodyOffset a b)
  refine signedSumBodyEnds (saved := g.get .rbx) code ?_ ?_ ?_ ?_ ?_ ?_ status
  · simp [Table.get_set, unarySlot0]
  · simpa [Table.get_set] using chooseArgLow a
  · simpa [Table.get_set] using chooseArgLow b
  · rfl
  · rfl
  · rfl

def SignedBinarySumProgramTheorem (source image : List Byte) (a b : Int) : Prop :=
  (checkedSignedSumBounds a b ∧
    (source = sumSourceBytes a b ∨ source = sumSourceBytes a b ++ [10#8])) ∧
  ∀ {ω : Type} {boot : Boot} {launch : Launch} {x : ProcessImage} {config : UserConfig}
    {W : World interface ω} {world : ω} {bottom : Nat},
    x.Valid boot (.ofList image) launch →
    x.pages.space.Apart →
    bottom % 8 = 0 → bottom + 24 < 2 ^ 47 →
    x.program.base + image.length ≤ bottom →
    x.regs.gpr.get .rsp = Bits.ofNat 64 (bottom + 24) →
    x.stackLow * pageBytes ≤ bottom → bottom + 24 ≤ x.stackTop →
    launch.seccomp.Passes .exit → launch.seccomp.Passes .write → launch.seccomp.Passes .exit_group →
    1 ∈ launch.descriptors → W.Passive → W.Initial 0 world →
    Total x86Isa config Scope.alone.linux W ⟨x.machine boot launch, world, []⟩
      fun _ trace status => trace = [] ∧ status = .exited (Bits.ofInt 8 (a+b))

theorem checkedSignedBinarySumProgram {source image : List Byte} {a b : Int}
    (checked : checkSignedBinarySum source image a b = true) : SignedBinarySumProgramTheorem source image a b := by
  have valid : ValidSignedBinarySum source image a b := of_decide_eq_true checked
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
  exact signedSumEnds code rsp rfl

end Quicksand.FinalImage
