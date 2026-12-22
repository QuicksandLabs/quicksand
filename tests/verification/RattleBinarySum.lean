-- SPDX-License-Identifier: Apache-2.0
import RattleIncrement

namespace X86.User.WpEnv
open X86.Insn
theorem Sets.addReg32 {g src : Gpr} :
    Sets (.arithmetic (.alu .add .b32 (.inPlace (.reg (.low g) (.reg (.low src)))) .set)) g
      (fun t => Bits.zext 64 (Bits.zext 32 (t.get g) + Bits.zext 32 (t.get src))) := by
  rintro _ _ _ _ k r _ rfl
  exact ⟨rfl, _, rfl, k _⟩
end X86.User.WpEnv

namespace Quicksand.FinalImage
open X86 X86.User X86.User.Linux X86.User.WpEnv

def sumSourceBytes (a b : Int) : List Byte :=
  ("noinline sum_two(int x, int y) { return x+y }\nmain() { return sum_two(" ++
    toString a ++ "," ++ toString b ++ ") }").toUTF8.data.toList.map
    (fun x => Bits.ofNat 8 x.toNat)

def addReg32 (dst src : Gpr) : Instr :=
  .arithmetic (.alu .add .b32 (.inPlace (.reg (.low dst) (.reg (.low src)))) .set)

def sumMain (a b : Int) : List (Nat × Instr) :=
  [(1, pushReg .rbx), (5, movImm32 .rdi (Bits.ofInt 32 a)),
    (5, movImm32 .rsi (Bits.ofInt 32 b)), (5, callRel 16#64),
    (1, popReg .rbx), (1, nearRet)]

def sumBody : List (Nat × Instr) :=
  [(3, movReg .r8 .rdi), (3, movReg .r9 .rsi), (3, mov32 .rdi .r8),
    (3, addReg32 .rdi .r9), (3, moveSigned32 .rax .rdi), (1, nearRet)]

def sumEntry : List (Nat × Instr) := (5, callRel (-53#64)) :: unaryExitCode

def sumCode (f : File) (a b : Int) : Prop :=
  portableAt f 176 (sumMain a b) ∧ portableAt f 208 sumBody ∧ portableAt f 224 sumEntry

instance (f : File) (a b : Int) : Decidable (sumCode f a b) := by
  unfold sumCode
  infer_instance

def sumShape (f : File) (e : Elf) : Prop :=
  e.kind = .dyn ∧ e.entry = 224 ∧ e.phdr = 64 ∧ e.phnum = 2 ∧
  e.interpreter = none ∧ e.executableStack = false ∧ e.emptySegments = [] ∧
  e.segments = [⟨0, f.size, 0, f.size, true, false, true⟩]

instance (f : File) (e : Elf) : Decidable (sumShape f e) := by
  unfold sumShape
  infer_instance

def ValidBinarySum (source image : List Byte) (a b : Int) : Prop :=
  (0 < a ∧ 0 < b ∧ a+b ≤ 2147483647) ∧
  (source = sumSourceBytes a b ∨ source = sumSourceBytes a b ++ [10#8]) ∧
  let f := File.ofList image
  match Elf.parse f with
  | none => False
  | some e => sumShape f e ∧ sumCode f a b

instance (source image : List Byte) (a b : Int) : Decidable (ValidBinarySum source image a b) := by
  unfold ValidBinarySum
  dsimp only
  split <;> infer_instance

def checkBinarySum (source image : List Byte) (a b : Int) : Bool :=
  decide (ValidBinarySum source image a b)

theorem binarySumStatus (a b : Int) (nonnegative : 0 ≤ a+b) :
    (Bits.zext 64 (Bits.zext 32 (Bits.sext 64 (Bits.ofInt 32 (a+b))))).slice 0 8 =
      Bits.ofInt 8 (a+b) := by
  rw [sextRoundtrip32]
  simpa only [zextRoundtrip32] using identityStatus (a+b) nonnegative

variable {ω : Type} {X : ExitSetting ω} {I : CallImage 3}
variable {a b : Int} {g : Table Gpr U64} {old : Fin 3 → List Byte}

theorem binaryMainReturn
    (mainReturn : portableAt I.file 192 [(1, popReg .rbx), (1, nearRet)])
    (exitCode : portableAt I.file 229 unaryExitCode)
    (exitInside : 229 ≤ I.file.size)
    (rsp : g.get .rsp = I.addr 1)
    {saved : U64} (savedWord : old unarySlot1 = saved.toBytes)
    (outerReturn : old unarySlot2 = (I.ip 229).toBytes)
    (status : (Bits.zext 64 (Bits.zext 32 (g.get .rax))).slice 0 8 = X.status) :
    CallEnds X I 192 g old := by
  refine CallEnds.pop (I := I) (offset := 192) (size := 1) (reg := .rbx)
    (slot := unarySlot1) (portableHead mainReturn) rsp savedWord ?_
  refine CallEnds.ret (I := I) (offset := 193) (size := 1) (target := 229)
    (slot := unarySlot2) (portableHead mainReturn.2.2) ?_ exitInside outerReturn ?_
  · simp [Table.get_set, unarySlot1, unarySlot2, I.addrNext]
  refine unaryExitEnds exitCode ?_ ?_
  · simp [Table.get_set, unarySlot2, I.addrNext]
  · simpa only [Table.get_set', reduceCtorEq, if_true, if_false] using status

theorem sumBodyEnds (code : sumCode I.file a b)
    (rsp : g.get .rsp = I.addr 0)
    (first : g.get .rdi = Bits.zext 64 (Bits.ofInt 32 a))
    (second : g.get .rsi = Bits.zext 64 (Bits.ofInt 32 b))
    (innerReturn : old unarySlot0 = (I.ip 192).toBytes)
    {saved : U64} (savedWord : old unarySlot1 = saved.toBytes)
    (outerReturn : old unarySlot2 = (I.ip 229).toBytes)
    (status : X.status = Bits.ofInt 8 (a+b)) (hn : 0 ≤ a+b) :
    CallEnds X I 208 g old := by
  have body := code.2.1
  have entry := code.2.2
  have main := code.1
  have hi : 236 ≤ I.file.size := entry.2.2.2.2.2.2.2.2.1
  refine CallEnds.set (I := I) (offset := 208) (size := 3) (reg := .r8)
    (slot := unarySlot0) (portableHead body) Sets.mov ?_
  refine CallEnds.set (I := I) (offset := 211) (size := 3) (reg := .r9)
    (slot := unarySlot0) (portableHead body.2.2) Sets.mov ?_
  simp only [Table.get_set', reduceCtorEq, if_false, first, second]
  refine CallEnds.set (I := I) (offset := 214) (size := 3) (reg := .rdi)
    (slot := unarySlot0) (portableHead body.2.2.2.2) Sets.mov32 ?_
  simp only [Table.get_set', reduceCtorEq, if_true, if_false]
  refine CallEnds.set (I := I) (offset := 217) (size := 3) (reg := .rdi)
    (slot := unarySlot0) (portableHead body.2.2.2.2.2.2) Sets.addReg32 ?_
  simp only [Table.get_set', reduceCtorEq, if_true, if_false]
  refine CallEnds.set (I := I) (offset := 220) (size := 3) (reg := .rax)
    (slot := unarySlot0) (portableHead body.2.2.2.2.2.2.2.2) Sets.movSign32 ?_
  simp only [Table.get_set', reduceCtorEq, if_true, if_false]
  refine CallEnds.ret (I := I) (offset := 223) (size := 1) (target := 192)
    (slot := unarySlot0) (portableHead body.2.2.2.2.2.2.2.2.2.2) ?_ (by omega) innerReturn ?_
  · simpa [Table.get_set, unarySlot0] using rsp
  refine binaryMainReturn main.2.2.2.2.2.2.2.2 entry.2.2 (by omega) ?_ savedWord outerReturn ?_
  · simp [Table.get_set, unarySlot0, I.addrNext]
  · rw [status]
    have add : Bits.ofInt 32 a + Bits.ofInt 32 b = Bits.ofInt 32 (a+b) := (BitVec.ofInt_add a b).symm
    simp only [Table.get_set', reduceCtorEq, if_true, if_false, zextRoundtrip32, add]
    exact binarySumStatus a b hn

theorem sumEnds (code : sumCode I.file a b) (rsp : g.get .rsp = I.addr 3)
    (status : X.status = Bits.ofInt 8 (a+b)) (hn : 0 ≤ a+b) :
    CallEnds X I 224 g old := by
  have entry := code.2.2
  have main := code.1
  have hi : 236 ≤ I.file.size := entry.2.2.2.2.2.2.2.2.1
  refine CallEnds.call (I := I) (offset := 224) (size := 5) (target := 176)
    (rel := -53#64) (slot := unarySlot2) (portableHead entry) ?_ ?_ (by omega) ?_
  · simpa [unarySlot2, I.addrNext] using rsp
  · simp only [CallImage.ip, BitVec.ofNat_add, BitVec.add_assoc]
    rfl
  refine CallEnds.push (I := I) (offset := 176) (size := 1) (reg := .rbx)
    (slot := unarySlot1) (portableHead main) ?_ ?_
  · simp [Table.get_set, unarySlot2, unarySlot1, I.addrNext]
  refine CallEnds.set (I := I) (offset := 177) (size := 5) (reg := .rdi)
    (slot := unarySlot1) (portableHead main.2.2) Sets.movImm32 ?_
  refine CallEnds.set (I := I) (offset := 182) (size := 5) (reg := .rsi)
    (slot := unarySlot1) (portableHead main.2.2.2.2) Sets.movImm32 ?_
  refine CallEnds.call (I := I) (offset := 187) (size := 5) (target := 208)
    (rel := 16#64) (slot := unarySlot0) (portableHead main.2.2.2.2.2.2) ?_ ?_ (by omega) ?_
  · simp [Table.get_set, unarySlot0, unarySlot1, I.addrNext]
  · simp only [CallImage.ip, BitVec.ofNat_add, BitVec.add_assoc]
    rfl
  refine sumBodyEnds (saved := g.get .rbx) code ?_ ?_ ?_ ?_ ?_ ?_ status hn
  · simp [Table.get_set, unarySlot0]
  · simp [Table.get_set]
  · simp [Table.get_set]
  · rfl
  · rfl
  · rfl

def BinarySumProgramTheorem (source image : List Byte) (a b : Int) : Prop :=
  ((0 < a ∧ 0 < b ∧ a+b ≤ 2147483647) ∧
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

theorem checkedBinarySumProgram {source image : List Byte} {a b : Int}
    (checked : checkBinarySum source image a b = true) : BinarySumProgramTheorem source image a b := by
  have valid : ValidBinarySum source image a b := of_decide_eq_true checked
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
  exact sumEnds code rsp rfl (by have ha := valid.1.1; have hb := valid.1.2.1; omega)

end Quicksand.FinalImage
