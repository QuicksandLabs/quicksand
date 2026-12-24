-- SPDX-License-Identifier: Apache-2.0
import RattleBranchRules

namespace Quicksand.FinalImage
open X86 X86.Insn X86.User X86.User.Linux X86.User.WpEnv

def chooseSourceBytes (a b : Int) (maximum : Bool := false) : List Byte :=
  ("noinline choose(int x, int y) { return x if x" ++ (if maximum then ">" else "<") ++
    "y else y }\nmain() { return choose(" ++
    toString a ++ "," ++ toString b ++ ") }").toUTF8.data.toList.map
    (fun x => Bits.ofNat 8 x.toNat)

def chooseCond (maximum : Bool) : Cond := if maximum then .lessOrEqual else .greaterOrEqual

def chooseTaken (maximum : Bool) (a b : Int) : Prop := if maximum then a ≤ b else b ≤ a

instance (maximum : Bool) (a b : Int) : Decidable (chooseTaken maximum a b) := by
  unfold chooseTaken
  split <;> infer_instance

def chooseValue (maximum : Bool) (a b : Int) : Int := if maximum then max a b else min a b

theorem chooseTakenFlags (maximum : Bool) (a b : Int)
    (ha : -2147483648 ≤ a) (hb : -2147483648 ≤ b) (ba : a ≤ 2147483647) (bb : b ≤ 2147483647)
    (f : Flags) : (chooseCond maximum).holds (compareFlags (Bits.ofInt 32 a) (Bits.ofInt 32 b) f) =
      decide (chooseTaken maximum a b) := by
  cases maximum
  · simpa [chooseCond,chooseTaken] using signedGE32 a b ha hb ba bb f
  · simpa [chooseCond,chooseTaken] using signedLE32 a b ha hb ba bb f

theorem chooseTakenValue (maximum : Bool) (a b : Int) (h : chooseTaken maximum a b) : chooseValue maximum a b = b := by
  cases maximum <;> simp [chooseTaken,chooseValue] at * <;> omega

theorem chooseSkippedValue (maximum : Bool) (a b : Int) (h : ¬chooseTaken maximum a b) : chooseValue maximum a b = a := by
  cases maximum <;> simp [chooseTaken,chooseValue] at * <;> omega

def chooseBody (maximum : Bool) : List (Nat × Instr) :=
  [(3, movReg .r8 .rdi), (3, movReg .r9 .rsi), (3, cmpReg32 .r8 .r9),
    (2, .branch (.jcc (chooseCond maximum) .b64 5#64)), (3, mov32 .r10 .r8), (2, jmpRel 3#64),
    (3, mov32 .r10 .r9), (3, moveSigned32 .rax .r10), (1, nearRet)]

def chooseArgLen (n : Int) : Nat := if n < 0 then 7 else if n = 0 then 2 else 5

def chooseArgInstr (r : Gpr) (n : Int) : Instr :=
  if n < 0 then .move (.mov .b64 (.reg (.low r) (.imm (Bits.ofInt 64 n))))
  else if n = 0 then X86.User.alu .xor .b32 r r
  else movImm32 r (Bits.ofInt 32 n)

def chooseArgValue (n : Int) : U64 := if n < 0 then Bits.ofInt 64 n else Bits.zext 64 (Bits.ofInt 32 n)

def chooseMainCallOffset (a b : Int) : Nat := 177 + chooseArgLen a + chooseArgLen b
def chooseMainRetOffset (a b : Int) : Nat := chooseMainCallOffset a b + 5
def chooseBodyOffset (a b : Int) : Nat := ((chooseMainRetOffset a b + 2 + 15) / 16) * 16
def chooseEntryOffset (a b : Int) : Nat := chooseBodyOffset a b + 23
def chooseExitOffset (a b : Int) : Nat := chooseEntryOffset a b + 5

def relativeOffset (start target : Nat) : U64 := Bits.ofNat 64 target - Bits.ofNat 64 start

def chooseMain (a b : Int) : List (Nat × Instr) :=
  [(1, pushReg .rbx), (chooseArgLen a, chooseArgInstr .rdi a),
    (chooseArgLen b, chooseArgInstr .rsi b),
    (5, callRel (relativeOffset (chooseMainRetOffset a b) (chooseBodyOffset a b))),
    (1, popReg .rbx), (1, nearRet)]

def chooseEntry (a b : Int) : List (Nat × Instr) :=
  (5, callRel (relativeOffset (chooseExitOffset a b) 176)) :: unaryExitCode

def chooseCode (f : File) (a b : Int) (maximum : Bool := false) : Prop :=
  portableAt f 176 (chooseMain a b) ∧ portableAt f (chooseBodyOffset a b) (chooseBody maximum) ∧
  portableAt f (chooseEntryOffset a b) (chooseEntry a b)

instance (f : File) (a b : Int) (maximum : Bool) : Decidable (chooseCode f a b maximum) := by
  unfold chooseCode
  infer_instance

def chooseShape (f : File) (e : Elf) (a b : Int) : Prop :=
  e.kind = .dyn ∧ e.entry = chooseEntryOffset a b ∧ e.phdr = 64 ∧ e.phnum = 2 ∧
  e.interpreter = none ∧ e.executableStack = false ∧ e.emptySegments = [] ∧
  e.segments = [⟨0, f.size, 0, f.size, true, false, true⟩]

instance (f : File) (e : Elf) (a b : Int) : Decidable (chooseShape f e a b) := by
  unfold chooseShape
  infer_instance

def ValidChoose (source image : List Byte) (a b : Int) (maximum : Bool := false) : Prop :=
  (-2147483648 ≤ a ∧ -2147483648 ≤ b ∧ a ≤ 2147483647 ∧ b ≤ 2147483647) ∧
  (source = chooseSourceBytes a b maximum ∨ source = chooseSourceBytes a b maximum ++ [10#8]) ∧
  let f := File.ofList image
  match Elf.parse f with
  | none => False
  | some e => chooseShape f e a b ∧ chooseCode f a b maximum

instance (source image : List Byte) (a b : Int) (maximum : Bool) : Decidable (ValidChoose source image a b maximum) := by
  unfold ValidChoose
  dsimp only
  split <;> infer_instance

def checkChoose (source image : List Byte) (a b : Int) (maximum : Bool := false) : Bool :=
  decide (ValidChoose source image a b maximum)

theorem low32OfInt (n : Int) : Bits.zext 32 (Bits.ofInt 64 n) = Bits.ofInt 32 n := by
  apply BitVec.eq_of_toNat_eq
  simp [Bits.zext, Bits.ofInt]
  omega

theorem low8OfInt (n : Int) : Bits.zext 8 (Bits.ofInt 32 n) = Bits.ofInt 8 n := by
  apply BitVec.eq_of_toNat_eq
  simp [Bits.zext, Bits.ofInt]
  omega

theorem chooseSignedStatus (n : Int) :
    (Bits.zext 64 (Bits.zext 32 (Bits.sext 64 (Bits.ofInt 32 n)))).slice 0 8 =
      Bits.ofInt 8 n := by
  rw [sextRoundtrip32]
  simp only [Bits.slice, Bits.zext, BitVec.ushiftRight_zero]
  rw [BitVec.setWidth_setWidth_of_le _ (by decide : 8 ≤ 64)]
  exact low8OfInt n

theorem ipRelative {slots : Nat} (I : CallImage slots) (start target : Nat) :
    I.ip start + (Bits.ofNat 64 target - Bits.ofNat 64 start) = I.ip target := by
  simp only [CallImage.ip, Bits.ofNat, BitVec.ofNat_add, BitVec.sub_eq_add_neg]
  calc
    _ = (BitVec.ofNat 64 I.base + BitVec.ofNat 64 target) +
        (BitVec.ofNat 64 start + -BitVec.ofNat 64 start) := by ac_rfl
    _ = _ := by simp [BitVec.add_right_neg]

theorem chooseArgLow (n : Int) : Bits.zext 32 (chooseArgValue n) = Bits.ofInt 32 n := by
  unfold chooseArgValue
  split
  · exact low32OfInt n
  · exact zextRoundtrip32 _

theorem chooseArgSets (reg : Gpr) (n : Int) :
    Sets (chooseArgInstr reg n) reg (fun _ => chooseArgValue n) := by
  by_cases neg : n < 0
  · simp only [chooseArgInstr, chooseArgValue, neg, if_true]
    exact Sets.movImm
  · by_cases zero : n = 0
    · subst n
      simpa [chooseArgInstr, chooseArgValue, Bits.ofInt, Bits.zext] using
        (Sets.xor32Self (g := reg))
    · simp [chooseArgInstr, chooseArgValue, neg, zero]
      exact Sets.movImm32

theorem chooseMainBeforeBody (a b : Int) :
    chooseMainRetOffset a b + 2 ≤ chooseBodyOffset a b := by
  unfold chooseBodyOffset
  omega

variable {ω : Type} {X : ExitSetting ω} {I : CallImage 3}
variable {a b : Int} {g : Table Gpr U64} {old : Fin 3 → List Byte}

theorem chooseMainReturn
    (mainReturn : portableAt I.file (chooseMainRetOffset a b) [(1, popReg .rbx), (1, nearRet)])
    (exitCode : portableAt I.file (chooseExitOffset a b) unaryExitCode)
    (exitInside : chooseExitOffset a b ≤ I.file.size)
    (rsp : g.get .rsp = I.addr 1)
    {saved : U64} (savedWord : old unarySlot1 = saved.toBytes)
    (outerReturn : old unarySlot2 = (I.ip (chooseExitOffset a b)).toBytes)
    (status : (Bits.zext 64 (Bits.zext 32 (g.get .rax))).slice 0 8 = X.status) :
    CallEnds X I (chooseMainRetOffset a b) g old := by
  refine CallEnds.pop (I := I) (offset := chooseMainRetOffset a b) (size := 1) (reg := .rbx)
    (slot := unarySlot1) (portableHead mainReturn) rsp savedWord ?_
  refine CallEnds.ret (I := I) (offset := chooseMainRetOffset a b + 1) (size := 1) (target := chooseExitOffset a b)
    (slot := unarySlot2) (portableHead mainReturn.2.2) ?_ exitInside outerReturn ?_
  · simp [Table.get_set, unarySlot1, unarySlot2, I.addrNext]
  refine unaryExitEnds exitCode ?_ ?_
  · simp [Table.get_set, unarySlot2, I.addrNext]
  · simpa only [Table.get_set', reduceCtorEq, if_true, if_false] using status

theorem chooseReturn {maximum : Bool} (code : chooseCode I.file a b maximum)
    (rsp : g.get .rsp = I.addr 0)
    (selected : g.get .r10 = Bits.zext 64 (Bits.ofInt 32 (chooseValue maximum a b)))
    (innerReturn : old unarySlot0 = (I.ip (chooseMainRetOffset a b)).toBytes)
    {saved : U64} (savedWord : old unarySlot1 = saved.toBytes)
    (outerReturn : old unarySlot2 = (I.ip (chooseExitOffset a b)).toBytes)
    (status : X.status = Bits.ofInt 8 (chooseValue maximum a b)) :
    CallEnds X I (chooseBodyOffset a b + 19) g old := by
  have body := code.2.1.2.2.2.2.2.2.2.2.2.2.2.2.2.2
  have entry := code.2.2
  have main := code.1
  have hi : chooseExitOffset a b + 7 ≤ I.file.size := entry.2.2.2.2.2.2.2.2.1
  have bodyBound : chooseBodyOffset a b + 35 ≤ I.file.size := by simpa [chooseExitOffset, chooseEntryOffset] using hi
  have before := chooseMainBeforeBody a b
  refine CallEnds.set (I := I) (offset := chooseBodyOffset a b + 19) (size := 3) (reg := .rax)
    (slot := unarySlot0) (portableHead body) Sets.movSign32 ?_
  refine CallEnds.ret (I := I) (offset := chooseBodyOffset a b + 22) (size := 1) (target := chooseMainRetOffset a b)
    (slot := unarySlot0) (portableHead body.2.2) ?_ (by omega) innerReturn ?_
  · simpa [Table.get_set, unarySlot0] using rsp
  refine chooseMainReturn main.2.2.2.2.2.2.2.2 entry.2.2 (by omega) ?_ savedWord outerReturn ?_
  · simp [Table.get_set, unarySlot0, I.addrNext]
  · rw [status]
    simp only [Table.get_set', reduceCtorEq, if_true, if_false, selected, zextRoundtrip32]
    exact chooseSignedStatus (chooseValue maximum a b)

theorem chooseBodyEnds {maximum : Bool} (code : chooseCode I.file a b maximum)
    (rsp : g.get .rsp = I.addr 0)
    (first : Bits.zext 32 (g.get .rdi) = Bits.ofInt 32 a)
    (second : Bits.zext 32 (g.get .rsi) = Bits.ofInt 32 b)
    (innerReturn : old unarySlot0 = (I.ip (chooseMainRetOffset a b)).toBytes)
    {saved : U64} (savedWord : old unarySlot1 = saved.toBytes)
    (outerReturn : old unarySlot2 = (I.ip (chooseExitOffset a b)).toBytes)
    (status : X.status = Bits.ofInt 8 (chooseValue maximum a b))
    (ha : -2147483648 ≤ a) (hb : -2147483648 ≤ b) (ba : a ≤ 2147483647) (bb : b ≤ 2147483647) :
    CallEnds X I (chooseBodyOffset a b) g old := by
  have body := code.2.1
  have hi : chooseExitOffset a b + 7 ≤ I.file.size := code.2.2.2.2.2.2.2.2.2.2.1
  have bodyBound : chooseBodyOffset a b + 35 ≤ I.file.size := by simpa [chooseExitOffset, chooseEntryOffset] using hi
  refine CallEnds.set (I := I) (offset := chooseBodyOffset a b) (size := 3) (reg := .r8)
    (slot := unarySlot0) (portableHead body) Sets.mov ?_
  refine CallEnds.set (I := I) (offset := chooseBodyOffset a b + 3) (size := 3) (reg := .r9)
    (slot := unarySlot0) (portableHead body.2.2) Sets.mov ?_
  have cmp : portableAt I.file (chooseBodyOffset a b + 6) [(3, cmpReg32 .r8 .r9), (2, .branch (.jcc (chooseCond maximum) .b64 5#64))] :=
    ⟨body.2.2.2.2.1, body.2.2.2.2.2.1, body.2.2.2.2.2.2.1,
      body.2.2.2.2.2.2.2.1, trivial⟩
  refine CallEnds.cmpJcond (I := I) (offset := chooseBodyOffset a b + 6) (target := chooseBodyOffset a b + 16) (slot := unarySlot0)
    (rel := 5#64) (chooseCond maximum) (chooseTaken maximum a b) cmp ?_ (by omega) ?_ ?_
    (chooseTakenFlags maximum a b ha hb ba bb) ?_ ?_
  · simp only [CallImage.ip, BitVec.ofNat_add, BitVec.add_assoc]; rfl
  · simp only [Table.get_set', reduceCtorEq, if_true, if_false, first]
  · simp only [Table.get_set', reduceCtorEq, if_true, if_false, second]
  · intro ge
    refine CallEnds.set (I := I) (offset := chooseBodyOffset a b + 16) (size := 3) (reg := .r10)
      (slot := unarySlot0) (portableHead body.2.2.2.2.2.2.2.2.2.2.2.2) Sets.mov32 ?_
    refine chooseReturn code ?_ ?_ innerReturn savedWord outerReturn status
    · simpa [Table.get_set] using rsp
    · simp only [Table.get_set', reduceCtorEq, if_true, if_false, second, chooseTakenValue maximum a b ge]
  · intro lt
    refine CallEnds.set (I := I) (offset := chooseBodyOffset a b + 11) (size := 3) (reg := .r10)
      (slot := unarySlot0) (portableHead body.2.2.2.2.2.2.2.2) Sets.mov32 ?_
    refine CallEnds.jump (I := I) (offset := chooseBodyOffset a b + 14) (size := 2) (target := chooseBodyOffset a b + 19)
      (rel := 3#64) (slot := unarySlot0) (portableHead body.2.2.2.2.2.2.2.2.2.2) ?_ (by omega) ?_
    · simp only [CallImage.ip, BitVec.ofNat_add, BitVec.add_assoc]; rfl
    refine chooseReturn code ?_ ?_ innerReturn savedWord outerReturn status
    · simpa [Table.get_set] using rsp
    · simp only [Table.get_set', reduceCtorEq, if_true, if_false, first, chooseSkippedValue maximum a b lt]

theorem chooseEnds {maximum : Bool} (code : chooseCode I.file a b maximum) (rsp : g.get .rsp = I.addr 3)
    (status : X.status = Bits.ofInt 8 (chooseValue maximum a b))
    (ha : -2147483648 ≤ a) (hb : -2147483648 ≤ b) (ba : a ≤ 2147483647) (bb : b ≤ 2147483647) :
    CallEnds X I (chooseEntryOffset a b) g old := by
  have entry := code.2.2
  have main := code.1
  have hi : chooseExitOffset a b + 7 ≤ I.file.size := entry.2.2.2.2.2.2.2.2.1
  have bodyBound : chooseBodyOffset a b + 35 ≤ I.file.size := by simpa [chooseExitOffset, chooseEntryOffset] using hi
  have before := chooseMainBeforeBody a b
  have mainStart : 176 ≤ chooseMainRetOffset a b := by unfold chooseMainRetOffset chooseMainCallOffset; omega
  refine CallEnds.call (I := I) (offset := chooseEntryOffset a b) (size := 5) (target := 176)
    (rel := relativeOffset (chooseExitOffset a b) 176) (slot := unarySlot2) (portableHead entry) ?_ ?_ (by omega) ?_
  · simpa [unarySlot2, I.addrNext] using rsp
  · exact ipRelative I (chooseExitOffset a b) 176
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
  refine chooseBodyEnds (saved := g.get .rbx) code ?_ ?_ ?_ ?_ ?_ ?_ status ha hb ba bb
  · simp [Table.get_set, unarySlot0]
  · simpa [Table.get_set] using chooseArgLow a
  · simpa [Table.get_set] using chooseArgLow b
  · rfl
  · rfl
  · rfl

def ChooseProgramTheorem (source image : List Byte) (a b : Int) (maximum : Bool := false) : Prop :=
  ((-2147483648 ≤ a ∧ -2147483648 ≤ b ∧ a ≤ 2147483647 ∧ b ≤ 2147483647) ∧
    (source = chooseSourceBytes a b maximum ∨ source = chooseSourceBytes a b maximum ++ [10#8])) ∧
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
      fun _ trace status => trace = [] ∧ status = .exited (Bits.ofInt 8 (chooseValue maximum a b))

theorem checkedChooseProgram {source image : List Byte} {a b : Int} {maximum : Bool}
    (checked : checkChoose source image a b maximum = true) : ChooseProgramTheorem source image a b maximum := by
  have valid : ValidChoose source image a b maximum := of_decide_eq_true checked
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
  exact chooseEnds code rsp rfl valid.1.1 valid.1.2.1
    valid.1.2.2.1 valid.1.2.2.2

end Quicksand.FinalImage
