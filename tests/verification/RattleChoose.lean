-- SPDX-License-Identifier: Apache-2.0
import RattleBranchRules

namespace Quicksand.FinalImage
open X86 X86.User X86.User.Linux X86.User.WpEnv

def chooseSourceBytes (a b : Int) : List Byte :=
  ("noinline choose(int x, int y) { return x if x<y else y }\nmain() { return choose(" ++
    toString a ++ "," ++ toString b ++ ") }").toUTF8.data.toList.map
    (fun x => Bits.ofNat 8 x.toNat)

def chooseBody : List (Nat × Instr) :=
  [(3, movReg .r8 .rdi), (3, movReg .r9 .rsi), (3, cmpReg32 .r8 .r9),
    (2, jgeRel 5#64), (3, mov32 .r10 .r8), (2, jmpRel 3#64),
    (3, mov32 .r10 .r9), (3, moveSigned32 .rax .r10), (1, nearRet)]

def chooseEntry : List (Nat × Instr) := (5, callRel (-60#64)) :: unaryExitCode

def chooseCode (f : File) (a b : Int) : Prop :=
  portableAt f 176 (sumMain a b) ∧ portableAt f 208 chooseBody ∧ portableAt f 231 chooseEntry

instance (f : File) (a b : Int) : Decidable (chooseCode f a b) := by
  unfold chooseCode
  infer_instance

def chooseShape (f : File) (e : Elf) : Prop :=
  e.kind = .dyn ∧ e.entry = 231 ∧ e.phdr = 64 ∧ e.phnum = 2 ∧
  e.interpreter = none ∧ e.executableStack = false ∧ e.emptySegments = [] ∧
  e.segments = [⟨0, f.size, 0, f.size, true, false, true⟩]

instance (f : File) (e : Elf) : Decidable (chooseShape f e) := by
  unfold chooseShape
  infer_instance

def ValidChoose (source image : List Byte) (a b : Int) : Prop :=
  (0 < a ∧ 0 < b ∧ a ≤ 2147483647 ∧ b ≤ 2147483647) ∧
  (source = chooseSourceBytes a b ∨ source = chooseSourceBytes a b ++ [10#8]) ∧
  let f := File.ofList image
  match Elf.parse f with
  | none => False
  | some e => chooseShape f e ∧ chooseCode f a b

instance (source image : List Byte) (a b : Int) : Decidable (ValidChoose source image a b) := by
  unfold ValidChoose
  dsimp only
  split <;> infer_instance

def checkChoose (source image : List Byte) (a b : Int) : Bool :=
  decide (ValidChoose source image a b)

variable {ω : Type} {X : ExitSetting ω} {I : CallImage 3}
variable {a b : Int} {g : Table Gpr U64} {old : Fin 3 → List Byte}

theorem chooseMainReturn
    (mainReturn : portableAt I.file 192 [(1, popReg .rbx), (1, nearRet)])
    (exitCode : portableAt I.file 236 unaryExitCode)
    (exitInside : 236 ≤ I.file.size)
    (rsp : g.get .rsp = I.addr 1)
    {saved : U64} (savedWord : old unarySlot1 = saved.toBytes)
    (outerReturn : old unarySlot2 = (I.ip 236).toBytes)
    (status : (Bits.zext 64 (Bits.zext 32 (g.get .rax))).slice 0 8 = X.status) :
    CallEnds X I 192 g old := by
  refine CallEnds.pop (I := I) (offset := 192) (size := 1) (reg := .rbx)
    (slot := unarySlot1) (portableHead mainReturn) rsp savedWord ?_
  refine CallEnds.ret (I := I) (offset := 193) (size := 1) (target := 236)
    (slot := unarySlot2) (portableHead mainReturn.2.2) ?_ exitInside outerReturn ?_
  · simp [Table.get_set, unarySlot1, unarySlot2, I.addrNext]
  refine unaryExitEnds exitCode ?_ ?_
  · simp [Table.get_set, unarySlot2, I.addrNext]
  · simpa only [Table.get_set', reduceCtorEq, if_true, if_false] using status

theorem chooseReturn (code : chooseCode I.file a b)
    (rsp : g.get .rsp = I.addr 0)
    (selected : g.get .r10 = Bits.zext 64 (Bits.ofInt 32 (min a b)))
    (innerReturn : old unarySlot0 = (I.ip 192).toBytes)
    {saved : U64} (savedWord : old unarySlot1 = saved.toBytes)
    (outerReturn : old unarySlot2 = (I.ip 236).toBytes)
    (status : X.status = Bits.ofInt 8 (min a b)) (hn : 0 ≤ min a b) :
    CallEnds X I 227 g old := by
  have body := code.2.1.2.2.2.2.2.2.2.2.2.2.2.2.2.2
  have entry := code.2.2
  have main := code.1
  have hi : 243 ≤ I.file.size := entry.2.2.2.2.2.2.2.2.1
  refine CallEnds.set (I := I) (offset := 227) (size := 3) (reg := .rax)
    (slot := unarySlot0) (portableHead body) Sets.movSign32 ?_
  refine CallEnds.ret (I := I) (offset := 230) (size := 1) (target := 192)
    (slot := unarySlot0) (portableHead body.2.2) ?_ (by omega) innerReturn ?_
  · simpa [Table.get_set, unarySlot0] using rsp
  refine chooseMainReturn main.2.2.2.2.2.2.2.2 entry.2.2 (by omega) ?_ savedWord outerReturn ?_
  · simp [Table.get_set, unarySlot0, I.addrNext]
  · rw [status]
    simp only [Table.get_set', reduceCtorEq, if_true, if_false, selected, zextRoundtrip32]
    simpa using binarySumStatus (min a b) 0 (by omega)

theorem chooseBodyEnds (code : chooseCode I.file a b)
    (rsp : g.get .rsp = I.addr 0)
    (first : g.get .rdi = Bits.zext 64 (Bits.ofInt 32 a))
    (second : g.get .rsi = Bits.zext 64 (Bits.ofInt 32 b))
    (innerReturn : old unarySlot0 = (I.ip 192).toBytes)
    {saved : U64} (savedWord : old unarySlot1 = saved.toBytes)
    (outerReturn : old unarySlot2 = (I.ip 236).toBytes)
    (status : X.status = Bits.ofInt 8 (min a b))
    (ha : 0 ≤ a) (hb : 0 ≤ b) (ba : a ≤ 2147483647) (bb : b ≤ 2147483647) :
    CallEnds X I 208 g old := by
  have body := code.2.1
  have hi : 243 ≤ I.file.size := code.2.2.2.2.2.2.2.2.2.2.1
  refine CallEnds.set (I := I) (offset := 208) (size := 3) (reg := .r8)
    (slot := unarySlot0) (portableHead body) Sets.mov ?_
  refine CallEnds.set (I := I) (offset := 211) (size := 3) (reg := .r9)
    (slot := unarySlot0) (portableHead body.2.2) Sets.mov ?_
  have cmp : portableAt I.file 214 [(3, cmpReg32 .r8 .r9), (2, jgeRel 5#64)] :=
    ⟨body.2.2.2.2.1, body.2.2.2.2.2.1, body.2.2.2.2.2.2.1,
      body.2.2.2.2.2.2.2.1, trivial⟩
  refine CallEnds.cmpJge (I := I) (offset := 214) (target := 224) (slot := unarySlot0)
    (rel := 5#64) cmp ?_ (by omega) ?_ ?_ ha hb ba bb ?_ ?_
  · simp only [CallImage.ip, BitVec.ofNat_add, BitVec.add_assoc]; rfl
  · simp only [Table.get_set', reduceCtorEq, if_true, if_false, first, zextRoundtrip32]
  · simp only [Table.get_set', reduceCtorEq, if_true, if_false, second, zextRoundtrip32]
  · intro ge
    refine CallEnds.set (I := I) (offset := 224) (size := 3) (reg := .r10)
      (slot := unarySlot0) (portableHead body.2.2.2.2.2.2.2.2.2.2.2.2) Sets.mov32 ?_
    refine chooseReturn code ?_ ?_ innerReturn savedWord outerReturn status (by omega)
    · simpa [Table.get_set] using rsp
    · simp only [Table.get_set', reduceCtorEq, if_true, if_false, second, zextRoundtrip32, show min a b = b by omega]
  · intro lt
    refine CallEnds.set (I := I) (offset := 219) (size := 3) (reg := .r10)
      (slot := unarySlot0) (portableHead body.2.2.2.2.2.2.2.2) Sets.mov32 ?_
    refine CallEnds.jump (I := I) (offset := 222) (size := 2) (target := 227)
      (rel := 3#64) (slot := unarySlot0) (portableHead body.2.2.2.2.2.2.2.2.2.2) ?_ (by omega) ?_
    · simp only [CallImage.ip, BitVec.ofNat_add, BitVec.add_assoc]; rfl
    refine chooseReturn code ?_ ?_ innerReturn savedWord outerReturn status (by omega)
    · simpa [Table.get_set] using rsp
    · simp only [Table.get_set', reduceCtorEq, if_true, if_false, first, zextRoundtrip32, show min a b = a by omega]

theorem chooseEnds (code : chooseCode I.file a b) (rsp : g.get .rsp = I.addr 3)
    (status : X.status = Bits.ofInt 8 (min a b))
    (ha : 0 ≤ a) (hb : 0 ≤ b) (ba : a ≤ 2147483647) (bb : b ≤ 2147483647) :
    CallEnds X I 231 g old := by
  have entry := code.2.2
  have main := code.1
  have hi : 243 ≤ I.file.size := entry.2.2.2.2.2.2.2.2.1
  refine CallEnds.call (I := I) (offset := 231) (size := 5) (target := 176)
    (rel := -60#64) (slot := unarySlot2) (portableHead entry) ?_ ?_ (by omega) ?_
  · simpa [unarySlot2, I.addrNext] using rsp
  · simp only [CallImage.ip, BitVec.ofNat_add, BitVec.add_assoc]; rfl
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
  · simp only [CallImage.ip, BitVec.ofNat_add, BitVec.add_assoc]; rfl
  refine chooseBodyEnds (saved := g.get .rbx) code ?_ ?_ ?_ ?_ ?_ ?_ status ha hb ba bb
  · simp [Table.get_set, unarySlot0]
  · simp [Table.get_set]
  · simp [Table.get_set]
  · rfl
  · rfl
  · rfl

def ChooseProgramTheorem (source image : List Byte) (a b : Int) : Prop :=
  ((0 < a ∧ 0 < b ∧ a ≤ 2147483647 ∧ b ≤ 2147483647) ∧
    (source = chooseSourceBytes a b ∨ source = chooseSourceBytes a b ++ [10#8])) ∧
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
      fun _ trace status => trace = [] ∧ status = .exited (Bits.ofInt 8 (min a b))

theorem checkedChooseProgram {source image : List Byte} {a b : Int}
    (checked : checkChoose source image a b = true) : ChooseProgramTheorem source image a b := by
  have valid : ValidChoose source image a b := of_decide_eq_true checked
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
  exact chooseEnds code rsp rfl (by have := valid.1.1; omega) (by have := valid.1.2.1; omega)
    valid.1.2.2.1 valid.1.2.2.2

end Quicksand.FinalImage
