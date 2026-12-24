-- SPDX-License-Identifier: Apache-2.0
import RattleChoose

namespace X86.User.WpEnv
open X86.Insn

theorem Sets.subReg32 {g src : Gpr} :
    Sets (.arithmetic (.alu .sub .b32 (.inPlace (.reg (.low g) (.reg (.low src)))) .set)) g
      (fun t => Bits.zext 64 (Bits.zext 32 (t.get g) - Bits.zext 32 (t.get src))) := by
  rintro _ _ _ _ k r _ rfl
  exact ⟨rfl, _, rfl, k _⟩

theorem low_product32 (a b : Bits 32) : Bits.slice (Sign.product .signed a b) 0 32 = a * b := by
  simp only [Bits.slice, Sign.product, Sign.extend, Bits.sext, Bits.zext, BitVec.ushiftRight_zero]
  rw [BitVec.setWidth_mul _ _ (by omega)]
  congr 1 <;> (ext i hi; simp [BitVec.getLsbD_signExtend, hi]; omega)

theorem Sets.imul32 {g src : Gpr} :
    Sets (.arithmetic (.imul .b32 (.inPlace g) (.reg (.low src)) .set)) g
      (fun t => Bits.zext 64 (Bits.zext 32 (t.get g) * Bits.zext 32 (t.get src))) := by
  rintro _ _ _ _ k r _ rfl
  refine .bind (.done rfl ?_)
  refine .bind (.done rfl (.bind (.done rfl (.bind (.bind (.bind (.done rfl
    (.undefine fun _ => ?_))))))))
  simp only [← low_product32] at k
  exact ⟨rfl, _, rfl, k _⟩

end X86.User.WpEnv

namespace Quicksand.FinalImage
open X86 X86.User X86.User.Linux X86.User.WpEnv

inductive SignedArithmetic where
  | add | sub | mul
  deriving DecidableEq

def SignedArithmetic.value (op : SignedArithmetic) (a b : Int) : Int :=
  match op with
  | .add => a+b
  | .sub => a-b
  | .mul => a*b

def SignedArithmetic.bits (op : SignedArithmetic) (a b : Bits 32) : Bits 32 :=
  match op with
  | .add => a+b
  | .sub => a-b
  | .mul => a*b

def SignedArithmetic.size (op : SignedArithmetic) : Nat := if op = .mul then 4 else 3

def SignedArithmetic.instruction (op : SignedArithmetic) : Instr :=
  match op with
  | .add => addReg32 .rdi .r9
  | .sub => .arithmetic (.alu .sub .b32 (.inPlace (.reg (.low .rdi) (.reg (.low .r9)))) .set)
  | .mul => .arithmetic (.imul .b32 (.inPlace .rdi) (.reg (.low .r9)) .set)

def SignedArithmetic.body (op : SignedArithmetic) : List (Nat × Instr) :=
  [(3, movReg .r8 .rdi), (3, movReg .r9 .rsi), (3, mov32 .rdi .r8),
    (op.size, op.instruction), (3, moveSigned32 .rax .rdi), (1, nearRet)]

def SignedArithmetic.source (op : SignedArithmetic) (a b : Int) : List Byte :=
  let (name, operator) := match op with
    | .add => ("sum_two", "+")
    | .sub => ("difference", "-")
    | .mul => ("product", "*")
  ("noinline " ++ name ++ "(int x, int y) { return x" ++ operator ++ "y }\nmain() { return " ++
    name ++ "(" ++ toString a ++ "," ++ toString b ++ ") }").toUTF8.data.toList.map
    (fun x => Bits.ofNat 8 x.toNat)

theorem SignedArithmetic.bitsValue (op : SignedArithmetic) (a b : Int) :
    op.bits (Bits.ofInt 32 a) (Bits.ofInt 32 b) = Bits.ofInt 32 (op.value a b) := by
  cases op
  case add => exact (BitVec.ofInt_add a b).symm
  case sub =>
    simp only [SignedArithmetic.bits, SignedArithmetic.value, Int.sub_eq_add_neg,
      BitVec.sub_eq_add_neg, Bits.ofInt, BitVec.ofInt_add, BitVec.ofInt_neg]
  case mul => exact (BitVec.ofInt_mul a b).symm

theorem SignedArithmetic.sets (op : SignedArithmetic) :
    Sets op.instruction .rdi
      (fun t => Bits.zext 64 (op.bits (Bits.zext 32 (t.get .rdi)) (Bits.zext 32 (t.get .r9)))) := by
  cases op
  case add => exact Sets.addReg32
  case sub => exact Sets.subReg32
  case mul => exact Sets.imul32

def signedArithmeticEntryOffset (op : SignedArithmetic) (a b : Int) : Nat := chooseBodyOffset a b + 13 + op.size
def signedArithmeticExitOffset (op : SignedArithmetic) (a b : Int) : Nat := signedArithmeticEntryOffset op a b + 5

def signedArithmeticEntry (op : SignedArithmetic) (a b : Int) : List (Nat × Instr) :=
  (5, callRel (relativeOffset (signedArithmeticExitOffset op a b) 176)) :: unaryExitCode

def signedArithmeticCode (op : SignedArithmetic) (f : File) (a b : Int) : Prop :=
  portableAt f 176 (chooseMain a b) ∧ portableAt f (chooseBodyOffset a b) op.body ∧
    portableAt f (signedArithmeticEntryOffset op a b) (signedArithmeticEntry op a b)

instance (op : SignedArithmetic) (f : File) (a b : Int) : Decidable (signedArithmeticCode op f a b) := by
  unfold signedArithmeticCode
  infer_instance

def signedArithmeticShape (op : SignedArithmetic) (f : File) (e : Elf) (a b : Int) : Prop :=
  e.kind = .dyn ∧ e.entry = signedArithmeticEntryOffset op a b ∧ e.phdr = 64 ∧ e.phnum = 2 ∧
  e.interpreter = none ∧ e.executableStack = false ∧ e.emptySegments = [] ∧
  e.segments = [⟨0, f.size, 0, f.size, true, false, true⟩]

instance (op : SignedArithmetic) (f : File) (e : Elf) (a b : Int) : Decidable (signedArithmeticShape op f e a b) := by
  unfold signedArithmeticShape
  infer_instance

def checkedSignedArithmeticBounds (op : SignedArithmetic) (a b : Int) : Prop :=
  -2147483648 ≤ a ∧ a ≤ 2147483647 ∧ -2147483648 ≤ b ∧ b ≤ 2147483647 ∧
    -2147483648 ≤ op.value a b ∧ op.value a b ≤ 2147483647

instance (op : SignedArithmetic) (a b : Int) : Decidable (checkedSignedArithmeticBounds op a b) := by
  unfold checkedSignedArithmeticBounds
  infer_instance

def ValidSignedArithmetic (op : SignedArithmetic) (source image : List Byte) (a b : Int) : Prop :=
  checkedSignedArithmeticBounds op a b ∧
  (source = op.source a b ∨ source = op.source a b ++ [10#8]) ∧
  let f := File.ofList image
  match Elf.parse f with
  | none => False
  | some e => signedArithmeticShape op f e a b ∧ signedArithmeticCode op f a b

instance (op : SignedArithmetic) (source image : List Byte) (a b : Int) : Decidable (ValidSignedArithmetic op source image a b) := by
  unfold ValidSignedArithmetic
  dsimp only
  split <;> infer_instance

def checkSignedArithmetic (op : SignedArithmetic) (source image : List Byte) (a b : Int) : Bool :=
  decide (ValidSignedArithmetic op source image a b)

variable {ω : Type} {X : ExitSetting ω} {I : CallImage 3}
variable {op : SignedArithmetic} {a b : Int} {g : Table Gpr U64} {old : Fin 3 → List Byte}

theorem signedArithmeticMainReturn
    (mainReturn : portableAt I.file (chooseMainRetOffset a b) [(1, popReg .rbx), (1, nearRet)])
    (exitCode : portableAt I.file (signedArithmeticExitOffset op a b) unaryExitCode)
    (exitInside : signedArithmeticExitOffset op a b ≤ I.file.size)
    (rsp : g.get .rsp = I.addr 1)
    {saved : U64} (savedWord : old unarySlot1 = saved.toBytes)
    (outerReturn : old unarySlot2 = (I.ip (signedArithmeticExitOffset op a b)).toBytes)
    (status : (Bits.zext 64 (Bits.zext 32 (g.get .rax))).slice 0 8 = X.status) :
    CallEnds X I (chooseMainRetOffset a b) g old := by
  refine CallEnds.pop (I := I) (offset := chooseMainRetOffset a b) (size := 1) (reg := .rbx)
    (slot := unarySlot1) (portableHead mainReturn) rsp savedWord ?_
  refine CallEnds.ret (I := I) (offset := chooseMainRetOffset a b + 1) (size := 1) (target := signedArithmeticExitOffset op a b)
    (slot := unarySlot2) (portableHead mainReturn.2.2) ?_ exitInside outerReturn ?_
  · simp [Table.get_set, unarySlot1, unarySlot2, I.addrNext]
  refine unaryExitEnds exitCode ?_ ?_
  · simp [Table.get_set, unarySlot2, I.addrNext]
  · simpa only [Table.get_set', reduceCtorEq, if_true, if_false] using status

theorem signedArithmeticBodyEnds (code : signedArithmeticCode op I.file a b)
    (rsp : g.get .rsp = I.addr 0)
    (first : Bits.zext 32 (g.get .rdi) = Bits.ofInt 32 a)
    (second : Bits.zext 32 (g.get .rsi) = Bits.ofInt 32 b)
    (innerReturn : old unarySlot0 = (I.ip (chooseMainRetOffset a b)).toBytes)
    {saved : U64} (savedWord : old unarySlot1 = saved.toBytes)
    (outerReturn : old unarySlot2 = (I.ip (signedArithmeticExitOffset op a b)).toBytes)
    (status : X.status = Bits.ofInt 8 (op.value a b)) :
    CallEnds X I (chooseBodyOffset a b) g old := by
  have body := code.2.1
  have entry := code.2.2
  have main := code.1
  have hi : signedArithmeticExitOffset op a b + 7 ≤ I.file.size := entry.2.2.2.2.2.2.2.2.1
  have bodyBound : chooseBodyOffset a b + 25 + op.size ≤ I.file.size := by
    unfold signedArithmeticExitOffset signedArithmeticEntryOffset at hi
    omega
  have before := chooseMainBeforeBody a b
  refine CallEnds.set (I := I) (offset := chooseBodyOffset a b) (size := 3) (reg := .r8)
    (slot := unarySlot0) (portableHead body) Sets.mov ?_
  refine CallEnds.set (I := I) (offset := chooseBodyOffset a b + 3) (size := 3) (reg := .r9)
    (slot := unarySlot0) (portableHead body.2.2) Sets.mov ?_
  simp only [Table.get_set', reduceCtorEq, if_false]
  refine CallEnds.set (I := I) (offset := chooseBodyOffset a b + 6) (size := 3) (reg := .rdi)
    (slot := unarySlot0) (portableHead body.2.2.2.2) Sets.mov32 ?_
  simp only [Table.get_set', reduceCtorEq, if_true, if_false, first]
  refine CallEnds.set (I := I) (offset := chooseBodyOffset a b + 9) (size := op.size) (reg := .rdi)
    (slot := unarySlot0) (portableHead body.2.2.2.2.2.2) op.sets ?_
  simp only [Table.get_set', reduceCtorEq, if_true, if_false, zextRoundtrip32, second]
  refine CallEnds.set (I := I) (offset := chooseBodyOffset a b + 9 + op.size) (size := 3) (reg := .rax)
    (slot := unarySlot0) (portableHead body.2.2.2.2.2.2.2.2) Sets.movSign32 ?_
  simp only [Table.get_set', reduceCtorEq, if_true, if_false]
  refine CallEnds.ret (I := I) (offset := chooseBodyOffset a b + 9 + op.size + 3) (size := 1) (target := chooseMainRetOffset a b)
    (slot := unarySlot0) (portableHead body.2.2.2.2.2.2.2.2.2.2) ?_ (by omega) innerReturn ?_
  · simpa [Table.get_set, unarySlot0] using rsp
  refine signedArithmeticMainReturn main.2.2.2.2.2.2.2.2 entry.2.2 (by omega) ?_ savedWord outerReturn ?_
  · simp [Table.get_set, unarySlot0, I.addrNext]
  · rw [status]
    have result := op.bitsValue a b
    simp only [Table.get_set', reduceCtorEq, if_true, if_false, zextRoundtrip32, result]
    exact chooseSignedStatus (op.value a b)

theorem signedArithmeticEnds (code : signedArithmeticCode op I.file a b) (rsp : g.get .rsp = I.addr 3)
    (status : X.status = Bits.ofInt 8 (op.value a b))
    :
    CallEnds X I (signedArithmeticEntryOffset op a b) g old := by
  have entry := code.2.2
  have main := code.1
  have hi : signedArithmeticExitOffset op a b + 7 ≤ I.file.size := entry.2.2.2.2.2.2.2.2.1
  have bodyBound : chooseBodyOffset a b + 25 + op.size ≤ I.file.size := by
    unfold signedArithmeticExitOffset signedArithmeticEntryOffset at hi
    omega
  have before := chooseMainBeforeBody a b
  have mainStart : 176 ≤ chooseMainRetOffset a b := by unfold chooseMainRetOffset chooseMainCallOffset; omega
  refine CallEnds.call (I := I) (offset := signedArithmeticEntryOffset op a b) (size := 5) (target := 176)
    (rel := relativeOffset (signedArithmeticExitOffset op a b) 176) (slot := unarySlot2) (portableHead entry) ?_ ?_ (by omega) ?_
  · simpa [unarySlot2, I.addrNext] using rsp
  · exact ipRelative I (signedArithmeticExitOffset op a b) 176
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
  refine signedArithmeticBodyEnds (saved := g.get .rbx) code ?_ ?_ ?_ ?_ ?_ ?_ status
  · simp [Table.get_set, unarySlot0]
  · simpa [Table.get_set] using chooseArgLow a
  · simpa [Table.get_set] using chooseArgLow b
  · rfl
  · rfl
  · rfl

def SignedArithmeticProgramTheorem (op : SignedArithmetic) (source image : List Byte) (a b : Int) : Prop :=
  (checkedSignedArithmeticBounds op a b ∧
    (source = op.source a b ∨ source = op.source a b ++ [10#8])) ∧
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
      fun _ trace status => trace = [] ∧ status = .exited (Bits.ofInt 8 (op.value a b))

theorem checkedSignedArithmeticProgram {op : SignedArithmetic} {source image : List Byte} {a b : Int}
    (checked : checkSignedArithmetic op source image a b = true) : SignedArithmeticProgramTheorem op source image a b := by
  have valid : ValidSignedArithmetic op source image a b := of_decide_eq_true checked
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
  exact signedArithmeticEnds code rsp rfl

abbrev checkSignedBinarySum := checkSignedArithmetic .add
abbrev SignedBinarySumProgramTheorem := SignedArithmeticProgramTheorem .add

theorem checkedSignedBinarySumProgram {source image : List Byte} {a b : Int}
    (checked : checkSignedBinarySum source image a b = true) : SignedBinarySumProgramTheorem source image a b :=
  checkedSignedArithmeticProgram checked

end Quicksand.FinalImage
