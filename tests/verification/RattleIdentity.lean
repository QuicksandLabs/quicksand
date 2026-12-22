-- SPDX-License-Identifier: Apache-2.0
-- Exact machine-code proof for a canonical noinline scalar identity call.
import RattleCallPlan

namespace Quicksand.FinalImage
open X86 X86.User X86.User.Linux X86.User.WpEnv

def identitySourceBytes (n : Int) : List Byte :=
  ("noinline id(int x) { return x }\nmain() { return id(" ++ toString n ++ ") }").toUTF8.data.toList.map
    (fun b => Bits.ofNat 8 b.toNat)

def callRel (d : U64) : Instr := .branch (.call .b64 d)
def nearRet : Instr := .branch (.ret .b64 0#16)
def pushReg (g : Gpr) : Instr := .stack (.push .b64 (.reg (.low g)))
def movImm32 (g : Gpr) (v : Bits 32) : Instr := .move (.mov .b32 (.reg (.low g) (.imm v)))
def mov32 (dst src : Gpr) : Instr := .move (.mov .b32 (.reg (.low dst) (.reg (.low src))))

def identityMain (n : Int) : List (Nat × Instr) :=
  [(1, pushReg .rbx), (5, movImm32 .rdi (Bits.ofInt 32 n)), (5, callRel 5#64),
    (1, popReg .rbx), (1, nearRet)]

def identityBody : List (Nat × Instr) :=
  [(3, movReg .r8 .rdi), (3, movReg .rax .r8), (1, nearRet)]

def identityEntry : List (Nat × Instr) :=
  [(5, callRel (-28#64)), (2, mov32 .rdi .rax),
    (2, pushImm 60#64), (1, popReg .rax), (2, .far .syscall)]

def identityCode (file : File) (n : Int) : Prop :=
  portableAt file 176 (identityMain n) ∧
  portableAt file 192 identityBody ∧
  portableAt file 199 identityEntry

instance (file : File) (n : Int) : Decidable (identityCode file n) := by
  unfold identityCode
  infer_instance

def identityShape (f : File) (e : Elf) : Prop :=
  e.kind = .dyn ∧ e.entry = 199 ∧ e.phdr = 64 ∧ e.phnum = 2 ∧
  e.interpreter = none ∧ e.executableStack = false ∧ e.emptySegments = [] ∧
  e.segments = [⟨0, f.size, 0, f.size, true, false, true⟩]

instance (f : File) (e : Elf) : Decidable (identityShape f e) := by
  unfold identityShape
  infer_instance

def ValidIdentity (source image : List Byte) (n : Int) : Prop :=
  (0 < n ∧ n ≤ 2147483647) ∧
  (source = identitySourceBytes n ∨ source = identitySourceBytes n ++ [10#8]) ∧
  let f := File.ofList image
  match Elf.parse f with
  | none => False
  | some e => identityShape f e ∧ identityCode f n

instance (source image : List Byte) (n : Int) : Decidable (ValidIdentity source image n) := by
  unfold ValidIdentity
  dsimp only
  split <;> infer_instance

def checkIdentity (source image : List Byte) (n : Int) : Bool :=
  decide (ValidIdentity source image n)

theorem portableHead {f : File} {offset size : Nat} {i : Instr} {rest : List (Nat × Instr)}
    (h : portableAt f offset ((size, i) :: rest)) : portableAt f offset [(size, i)] :=
  ⟨h.1, h.2.1, trivial⟩

theorem identityStatus (n : Int) (hn : 0 ≤ n) :
    (Bits.zext 64 (Bits.zext 32 (Bits.zext 64 (Bits.ofInt 32 n)))).slice 0 8 = Bits.ofInt 8 n := by
  rw [← Int.toNat_of_nonneg hn]
  simp only [Bits.slice, Bits.zext, Bits.ofInt, BitVec.ofInt_natCast, BitVec.ushiftRight_zero]
  rw [BitVec.setWidth_setWidth_of_le _ (by decide : 32 ≤ 64), BitVec.setWidth_eq,
    BitVec.setWidth_setWidth_of_le _ (by decide : 8 ≤ 64),
    BitVec.setWidth_ofNat_of_le (by decide : 8 ≤ 32)]

variable {ω : Type} {X : ExitSetting ω} {I : CallImage 3}
variable {n : Int} {g : Table Gpr U64} {old : Fin 3 → List Byte}
private def word0 : Fin 3 := ⟨0, by decide⟩
private def word1 : Fin 3 := ⟨1, by decide⟩
private def word2 : Fin 3 := ⟨2, by decide⟩

theorem identityExitEnds (code : identityCode I.file n)
    (rsp : g.get .rsp = I.addr 3)
    (value : g.get .rax = Bits.zext 64 (Bits.ofInt 32 n))
    (status : X.status = Bits.ofInt 8 n) (hn : 0 ≤ n) :
    CallEnds X I 204 g old := by
  have entry := code.2.2
  refine CallEnds.set (I := I) (offset := 204) (size := 2) (reg := .rdi)
    (slot := word2) (portableHead entry.2.2) Sets.mov32 ?_
  refine CallEnds.exitTail (I := I) (offset := 206) (slot := word2) entry.2.2.2.2 ?_ ?_
  · simpa [Table.get_set, word2, I.addrNext] using rsp
  · rw [Table.get_set_self, value]
    exact (identityStatus n hn).trans status.symm

theorem identityMainReturn (code : identityCode I.file n)
    (rsp : g.get .rsp = I.addr 1)
    (value : g.get .rax = Bits.zext 64 (Bits.ofInt 32 n))
    {saved : U64} (savedWord : old word1 = saved.toBytes)
    (outerReturn : old word2 = (I.ip 204).toBytes)
    (status : X.status = Bits.ofInt 8 n) (hn : 0 ≤ n) :
    CallEnds X I 187 g old := by
  have main := code.1
  have entry := code.2.2
  have hi : 211 ≤ I.file.size := entry.2.2.2.2.2.2.2.2.1
  refine CallEnds.pop (I := I) (offset := 187) (size := 1) (reg := .rbx)
    (slot := word1) (portableHead main.2.2.2.2.2.2) rsp savedWord ?_
  refine CallEnds.ret (I := I) (offset := 188) (size := 1) (target := 204)
    (slot := word2) (portableHead main.2.2.2.2.2.2.2.2) ?_ (by omega) outerReturn ?_
  · simp [Table.get_set, word1, word2, I.addrNext]
  apply identityExitEnds code
  · simp [Table.get_set, word2, I.addrNext]
  · simpa [Table.get_set] using value
  · exact status
  · exact hn

theorem identityBodyEnds (code : identityCode I.file n)
    (rsp : g.get .rsp = I.addr 0)
    (value : g.get .rdi = Bits.zext 64 (Bits.ofInt 32 n))
    (innerReturn : old word0 = (I.ip 187).toBytes)
    {saved : U64} (savedWord : old word1 = saved.toBytes)
    (outerReturn : old word2 = (I.ip 204).toBytes)
    (status : X.status = Bits.ofInt 8 n) (hn : 0 ≤ n) :
    CallEnds X I 192 g old := by
  have body := code.2.1
  have entry := code.2.2
  have hi : 211 ≤ I.file.size := entry.2.2.2.2.2.2.2.2.1
  refine CallEnds.set (I := I) (offset := 192) (size := 3) (reg := .r8)
    (slot := word0) (portableHead body) Sets.mov ?_
  refine CallEnds.set (I := I) (offset := 195) (size := 3) (reg := .rax)
    (slot := word0) (portableHead body.2.2) Sets.mov ?_
  refine CallEnds.ret (I := I) (offset := 198) (size := 1) (target := 187)
    (slot := word0) (portableHead body.2.2.2.2) ?_ (by omega) innerReturn ?_
  · simpa [Table.get_set, word0] using rsp
  refine identityMainReturn code ?_ ?_ savedWord outerReturn status hn
  · simp [Table.get_set, word0, I.addrNext]
  · simpa [Table.get_set] using value

theorem identityMainEnds (code : identityCode I.file n)
    (rsp : g.get .rsp = I.addr 2) (outerReturn : old word2 = (I.ip 204).toBytes)
    (status : X.status = Bits.ofInt 8 n) (hn : 0 ≤ n) :
    CallEnds X I 176 g old := by
  have main := code.1
  have entry := code.2.2
  have hi : 211 ≤ I.file.size := entry.2.2.2.2.2.2.2.2.1
  refine CallEnds.push (I := I) (offset := 176) (size := 1) (reg := .rbx)
    (slot := word1) (portableHead main) ?_ ?_
  · simpa [word1, I.addrNext] using rsp
  refine CallEnds.set (I := I) (offset := 177) (size := 5) (reg := .rdi)
    (slot := word1) (portableHead main.2.2) Sets.movImm32 ?_
  refine CallEnds.call (I := I) (offset := 182) (size := 5) (target := 192) (rel := 5#64)
    (slot := word0) (portableHead main.2.2.2.2) ?_ ?_ (by omega) ?_
  · simp [Table.get_set, word0, word1, I.addrNext]
  · simp only [CallImage.ip, BitVec.ofNat_add, BitVec.add_assoc]
    rfl
  refine identityBodyEnds code ?_ ?_ ?_ (saved := g.get .rbx) ?_ ?_ status hn
  · simp [Table.get_set, word0]
  · simp [Table.get_set]
  · rfl
  · rfl
  · exact outerReturn

theorem identityEnds (code : identityCode I.file n) (rsp : g.get .rsp = I.addr 3)
    (status : X.status = Bits.ofInt 8 n) (hn : 0 ≤ n) :
    CallEnds X I 199 g old := by
  have entry := code.2.2
  have hi : 211 ≤ I.file.size := entry.2.2.2.2.2.2.2.2.1
  refine CallEnds.call (I := I) (offset := 199) (size := 5) (target := 176)
    (rel := -28#64) (slot := word2) (portableHead entry) ?_ ?_ (by omega) ?_
  · simpa [word2, I.addrNext] using rsp
  · simp only [CallImage.ip, BitVec.ofNat_add, BitVec.add_assoc]
    rfl
  refine identityMainEnds code ?_ ?_ status hn
  · simp [Table.get_set, word2]
  · rfl

/-- Every actual instruction is fetched from the independent model loader.
The three stack words are mapped, distinct from code and each other, and
initial contents are arbitrary. The conditional theorem covers nested
near CALL/RET, PUSH/POP, scalar register transfers and the modeled exit. -/
theorem checkedIdentityTotal {source image : List Byte} {n : Int}
    {ω : Type} {boot : Boot} {launch : Launch} {x : ProcessImage} {config : UserConfig}
    {W : World interface ω} {world : ω} {bottom : Nat}
    (checked : checkIdentity source image n = true)
    (loaded : x.Valid boot (.ofList image) launch)
    (apart : x.pages.space.Apart)
    (aligned : bottom % 8 = 0) (low : bottom + 24 < 2 ^ 47)
    (codeBefore : x.program.base + image.length ≤ bottom)
    (rsp : x.regs.gpr.get .rsp = Bits.ofNat 64 (bottom + 24))
    (mappedLo : x.stackLow * pageBytes ≤ bottom)
    (mappedHi : bottom + 24 ≤ x.stackTop)
    (passes : launch.seccomp.Passes .exit)
    (writes : launch.seccomp.Passes .write)
    (exits : launch.seccomp.Passes .exit_group) (output : 1 ∈ launch.descriptors)
    (quiet : W.Passive) (initial : W.Initial 0 world) :
    Total x86Isa config Scope.alone.linux W ⟨x.machine boot launch, world, []⟩
      fun _ trace status => trace = [] ∧ status = .exited (Bits.ofInt 8 n) := by
  let X : ExitSetting ω := ⟨config, .alone, x.pages.space.footprint, W, Bits.ofInt 8 n⟩
  let I : CallImage 3 := ⟨File.ofList image, x.program.base, bottom, aligned, low, codeBefore⟩
  have valid : ValidIdentity source image n := of_decide_eq_true checked
  have hn : 0 ≤ n := Int.le_of_lt valid.1.1
  have imageValid := valid.2.2
  dsimp only at imageValid
  rw [loaded.parsed.2] at imageValid
  obtain ⟨shape, code⟩ := imageValid
  have entry : x.program.elf.entry = 199 := shape.2.1
  have static : x.interpreter = none := loaded.interpreter.static shape.2.2.2.2.1
  have rip : x.regs.rip = I.ip 199 := by
    have h := loaded.regs.rip
    rwa [static, Option.getD_none, Image.entry, entry] at h
  have words (j : Fin 3) : ∃ old : List Byte, old.length = 8 ∧
      PointsTo x.pages.space x.pages.space.footprint x.contents .read (I.addr j.val).toNat old ∧
      PointsTo x.pages.space x.pages.space.footprint x.contents .write (I.addr j.val).toNat old := by
    rw [I.addrNat (Nat.le_of_lt j.isLt)]
    exact loadedStackSlot loaded apart (by dsimp [I]; omega) (by dsimp [I]; have := j.isLt; omega)
  let old := fun j => Classical.choose (words j)
  let state := x.machine boot launch
  have m : CallHolds X I old state.view := by
    intro j
    have ⟨size, read, write⟩ := Classical.choose_spec (words j)
    exact ⟨apart, fun offset size inside => loadedSegmentCode loaded apart shape.2.2.2.2.2.2.2 inside,
      size, read, write, rfl, passes, rfl⟩
  have halts : ExitHalts X (intRegs x.regs) state.view := by
    rw [intRegs, rip]
    exact identityEnds (X := X) (I := I) (old := old) code rsp rfl hn _ _ m
  exact ExitHalts.total halts x.pages.space.footprint_valid quiet initial
    (ProcessImage.alone _ world) ProcessImage.ready loaded.regs.plain
    (ProcessImage.plain ⟨writes, exits⟩ output)

def IdentityProgramTheorem (source image : List Byte) (n : Int) : Prop :=
  ((0 < n ∧ n ≤ 2147483647) ∧
    (source = identitySourceBytes n ∨ source = identitySourceBytes n ++ [10#8])) ∧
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
      fun _ trace status => trace = [] ∧ status = .exited (Bits.ofInt 8 n)

theorem checkedIdentityProgram {source image : List Byte} {n : Int}
    (checked : checkIdentity source image n = true) : IdentityProgramTheorem source image n := by
  have valid : ValidIdentity source image n := of_decide_eq_true checked
  refine ⟨⟨valid.1, valid.2.1⟩, ?_⟩
  intro ω boot launch x config W world bottom loaded apart aligned low before rsp lo hi passes writes exits output quiet initial
  exact checkedIdentityTotal checked loaded apart aligned low before rsp lo hi passes writes exits output quiet initial

end Quicksand.FinalImage
