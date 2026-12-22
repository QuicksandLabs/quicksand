-- SPDX-License-Identifier: Apache-2.0
-- Uses the program-logic construction in Rattle's X86Demo/Proofs/Logic.lean
-- (Copyright 2026 Anthropic PBC). See Rattle-LICENSE.
import RattleExecution
import X86Demo.ProofInfra.Proofs.Adequate

namespace Quicksand.FinalImage
open X86 X86.User X86.User.Linux

structure ExitSetting (ω : Type) where
  config : UserConfig
  scope : Scope
  footprint : Footprint
  world : World interface ω
  status : Byte

def ExitSetting.goal {ω} (X : ExitSetting ω) : TraceSpec interface :=
  ⟨fun _ => True, fun trace status => trace = [] ∧ status = .exited X.status, False⟩

variable {ω : Type} (X : ExitSetting ω)

def ExitStep (a : IntRegs) (v : View interface State)
    (Q : IntRegs → View interface State → Prop) : Prop :=
  ∀ σ (p : Program σ) x, p.scope = X.scope →
    (∀ b w, Q b w → p.After x b w) →
    p.Steps (fun _ _ _ => true) X.config X.footprint X.world X.goal 0 x a v

inductive ExitPlan : IntRegs → View interface State → Type
  | step {a v} (Q) (now : ExitStep X a v Q) (next : ∀ b w, Q b w → ExitPlan b w) :
      ExitPlan a v

def ExitHalts (a : IntRegs) (v : View interface State) : Prop :=
  Nonempty (ExitPlan X a v)

def exitPlans : Program (Σ a v, ExitPlan X a v) where
  scope := X.scope
  At x a v := x.1 = a ∧ x.2.1 = v
  Next | ⟨_, _, .step _ _ next⟩, y => ∃ b w q, y = ⟨b, w, next b w q⟩

variable {X} {a : IntRegs} {v : View interface State}

theorem ExitStep.halts (now : ExitStep X a v (ExitHalts X)) : ExitHalts X a v :=
  ⟨.step _ now fun _ _ => Classical.choice⟩

theorem ExitPlan.ends (p : ExitPlan X a v) : ((exitPlans X).plan 0).Ends ⟨a, v, p⟩ := by
  induction p with
  | step _ _ _ ih => exact .step fun _ ⟨_, _, _, e⟩ => e ▸ ih ..

/-- A finite checked plan entails total model execution, given its explicit
isolation, ordinary-user-state, fair execution and passive-world premises. -/
theorem ExitHalts.total {u} {s : UserMachine interface State} {world : ω}
    (halts : ExitHalts X (intRegs u) v) (valid : X.footprint.Valid)
    (quiet : X.world.Passive) (initial : X.world.Initial 0 world) (alone : Alone X.footprint ⟨s, world, []⟩ 0 v)
    (ready : s.threads.get 0 = .ready u) (plain : Plain u) (idle : v.kernel.Plain 0) :
    Total x86Isa X.config X.scope.linux X.world ⟨s, world, []⟩ fun _ => X.goal.post := by
  have ⟨p⟩ := halts
  refine (adequate _ _ _ _ (isaWithin fun _ _ _ => true) X.config _ (exitPlans X).scope.linux
    X.world X.goal ((exitPlans X).plan 0) _ 0 ⟨_, _, p⟩ u v
    (Program.follows valid quiet ?_) alone ready
    ⟨plain, idle, rfl, rfl⟩ trivial ⟨0, _, initial, .start⟩).2.2 id p.ends
  rintro ⟨_, _, _, now, next⟩ _ _ ⟨rfl, rfl⟩
  exact now _ _ _ rfl fun b w q => ⟨⟨b, w, next b w q⟩, ⟨_, _, _, rfl⟩, rfl, rfl⟩


/-- One private eight-byte stack slot suffices for these straight-line
programs. The mapped slot premise excludes initial stack growth; that
case must be proved separately before claiming all Linux executions. -/
structure LiteralImage where
  file : File
  base : Nat
  sp : U64
  slotAligned : sp.toNat % 8 = 0
  slotLow : sp.toNat + 8 < 2 ^ 47
  codeBeforeSlot : base + file.size ≤ sp.toNat

def LiteralImage.ip (I : LiteralImage) (offset : Nat) : U64 :=
  Bits.ofNat 64 (I.base + offset)

theorem LiteralImage.ipNat (I : LiteralImage) {offset : Nat} (inside : offset ≤ I.file.size) :
    (I.ip offset).toNat = I.base + offset :=
  Nat.mod_eq_of_lt (by have := I.slotLow; have := I.codeBeforeSlot; omega)

theorem LiteralImage.ipNext (I : LiteralImage) (offset size : Nat) :
    I.ip offset + Bits.ofNat 64 size = I.ip (offset + size) := by
  simp [LiteralImage.ip, BitVec.ofNat_add, BitVec.add_assoc]

structure ExitHolds {ω : Type} (X : ExitSetting ω) (I : LiteralImage) (old : List Byte) (v : View interface State) : Prop where
  apart : v.kernel.space.Apart
  code : ∀ offset size, offset + size ≤ I.file.size →
    PointsTo v.kernel.space X.footprint v.mem .execute (I.base + offset)
      (I.file.bytes offset size)
  size : old.length = 8
  read : PointsTo v.kernel.space X.footprint v.mem .read I.sp.toNat old
  write : PointsTo v.kernel.space X.footprint v.mem .write I.sp.toNat old
  piEmpty : v.kernel.piLocks = []
  passes : (v.kernel.task 0).seccomp.Passes .exit
  trace : v.trace = []

variable {I : LiteralImage} {old : List Byte}

theorem ExitHolds.store (m : ExitHolds X I old v) (w : U64) :
    ExitHolds X I w.toBytes { v with mem := v.kernel.space.store v.mem I.sp.toNat w.toBytes } := by
  have len : w.toBytes.length = old.length := by rw [WpEnv.length_toBytes, m.size]
  have empty : old.drop w.toBytes.length = [] := List.drop_eq_nil_of_le (by omega)
  refine { m with
    code := fun offset size inside => ?_
    size := WpEnv.length_toBytes w
    read := ?_
    write := ?_ }
  · apply (m.code offset size inside).store_outside m.apart
    left
    simp only [File.bytes, List.length_map, List.length_range']
    have := I.codeBeforeSlot
    omega
  · simpa only [empty, List.append_nil] using m.read.store m.write m.apart (Nat.le_of_eq len)
  · simpa only [empty, List.append_nil] using m.write.store m.write m.apart (Nat.le_of_eq len)

theorem ExitHolds.fetch {g : Table Gpr U64} {flags : Flags} {offset size : Nat}
    {insn : Instr} {rest : List (Nat × Instr)}
    (m : ExitHolds X I old v) (proof : portableAt I.file offset ((size, insn) :: rest)) :
    Fetches (fun _ _ _ => true) X.config X.footprint ⟨g, I.ip offset, flags⟩ v
      (I.file.bytes offset size) insn (I.ip (offset + size)) := by
  have inside := proof.1
  have ripNat := I.ipNat (offset := offset) (by omega)
  have held := m.code offset size inside
  show Fetches (fun _ _ _ => true) X.config X.footprint ⟨g, I.ip offset, flags⟩ v
    (I.file.bytes offset size) insn (I.ip (offset + size))
  rw [← I.ipNext offset size]
  apply portableFetches proof
  · change PointsTo _ _ _ _ (I.ip offset).toNat _
    rw [ripNat]
    exact held
  · change (I.ip offset).toNat + size ≤ 2 ^ 47
    rw [ripNat]
    have := I.codeBeforeSlot
    have := I.slotLow
    omega

theorem ExitHolds.compute {g : Table Gpr U64} {flags : Flags} {offset size : Nat}
    {insn : Instr} {rest : List (Nat × Instr)}
    (m : ExitHolds X I old v) (proof : portableAt I.file offset ((size, insn) :: rest))
    (computes : ∀ onFault env saved,
      let s : WpEnv := ⟨X.config, v.kernel.space, X.footprint, onFault, env⟩
      Plain saved.user → s.Restarts ⟨saved, v.mem, false⟩ →
      s.Computes insn ⟨g, I.ip (offset + size), flags⟩ ⟨saved, v.mem, false⟩ fun b mem =>
        ExitHalts X b { v with mem := mem }) :
    ExitHalts X ⟨g, I.ip offset, flags⟩ v := by
  have fetch := m.fetch (g := g) (flags := flags) proof
  exact ExitStep.halts fun _ _ _ _ after => .compute fetch fun _ _ _ saved _ restarts r ordinary now =>
    (computes _ _ _ saved.user restarts r ordinary now).mono fun _ _ _ ⟨same, b, there, halts⟩ =>
      ⟨same, b, there, after _ _ halts⟩


/-- A sequence ends with the required trace/status from any model view
satisfying the explicit code and one-slot stack invariant. -/
def LiteralEnds (X : ExitSetting ω) (I : LiteralImage) (offset : Nat)
    (code : List (Nat × Instr)) (g : Table Gpr U64) (old : List Byte) : Prop :=
  portableAt I.file offset code →
  ∀ flags v, ExitHolds X I old v → ExitHalts X ⟨g, I.ip offset, flags⟩ v

namespace LiteralEnds
open X86.User.WpEnv
variable {g : Table Gpr U64} {offset : Nat} {rest : List (Nat × Instr)} {word : U64}

theorem push (rsp : g.get .rsp = I.sp + 8#64)
    (k : LiteralEnds X I (offset + 2) rest (g.set .rsp I.sp) word.toBytes) :
    LiteralEnds X I offset ((2, pushImm word) :: rest) g old := by
  intro proof flags v m
  exact m.compute proof fun _ _ _ plain restarts =>
    .pushImmediate plain restarts I.slotAligned (by have := I.slotLow; omega)
      rsp m.write m.size (k proof.2.2 flags _ (m.store word))

theorem pop {reg : Gpr} (rsp : g.get .rsp = I.sp)
    (k : LiteralEnds X I (offset + 1) rest ((g.set .rsp (I.sp + 8#64)).set reg word) word.toBytes) :
    LiteralEnds X I offset ((1, popReg reg) :: rest) g word.toBytes := by
  intro proof flags v m
  exact m.compute proof fun _ _ _ plain restarts =>
    .pop plain restarts I.slotAligned (by have := I.slotLow; omega) rsp m.read
      (k proof.2.2 flags v m)

theorem clear (k : LiteralEnds X I (offset + 2) rest (g.set .rdi 0#64) old) :
    LiteralEnds X I offset ((2, clearRdi) :: rest) g old := by
  intro proof _ v m
  exact m.compute proof fun _ _ _ _ _ =>
    Sets.xor32Self _ _ _ _ fun flags => k proof.2.2 flags v m

theorem exit (number : g.get .rax = 60#64) (status : (g.get .rdi).slice 0 8 = X.status) :
    LiteralEnds X I offset [(2, .far .syscall)] g old := by
  intro proof flags v m
  have fetch := m.fetch (g := g) (flags := flags) proof
  exact ExitStep.halts fun _ _ _ _ _ =>
    .literalExit fetch m.piEmpty m.passes number ⟨m.trace, congrArg ExitStatus.exited status⟩

theorem tail (rsp : g.get .rsp = I.sp + 8#64) (status : (g.get .rdi).slice 0 8 = X.status) :
    LiteralEnds X I offset
      [(2, pushImm 60#64), (1, popReg .rax), (2, .far .syscall)] g old := by
  apply push rsp
  apply pop (by simp [Table.get_set])
  exact exit (by simp [Table.get_set]) (by simpa [Table.get_set] using status)

theorem literal (rsp : g.get .rsp = I.sp + 8#64) :
    LiteralEnds X I offset (exitInstructions X.status) g old := by
  unfold exitInstructions
  split
  · rename_i zero
    apply clear
    exact tail (by simpa [Table.get_set] using rsp) (by simp [Table.get_set, zero, Bits.slice, Bits.zext])
  · apply push rsp
    apply pop (by simp [Table.get_set])
    apply tail
    · simp [Table.get_set]
    · simpa [Table.get_set] using immediateStatus X.status

end LiteralEnds

/-- An already-mapped stack word has actual model memory bytes, not an
assumed all-zero representation. Its read and write views agree. -/
theorem loadedStackSlot {boot : Boot} {launch : Launch} {file : File}
    {x : ProcessImage} {sp : Nat} (loaded : x.Valid boot file launch)
    (apart : x.pages.space.Apart) (lo : x.stackLow * pageBytes ≤ sp)
    (hi : sp + 8 ≤ x.stackTop) :
    ∃ old : List Byte, old.length = 8 ∧
      PointsTo x.pages.space x.pages.space.footprint x.contents .read sp old ∧
      PointsTo x.pages.space x.pages.space.footprint x.contents .write sp old := by
  let old := (List.range' sp 8).map fun la => (x.byteAt la).getD 0#8
  refine ⟨old, by simp [old], ?_⟩
  have slot {kind : AccessKind} (use : usable true x.program.elf.executableStack kind = true) :
      PointsTo x.pages.space x.pages.space.footprint x.contents kind sp old := by
    refine ⟨fun k b atK => ?_⟩
    obtain ⟨hk, _⟩ := List.getElem?_eq_some_iff.mp atK
    have small : k < 8 := by simpa [old] using hk
    have byte : (x.byteAt (sp + k)).getD 0#8 = b := by
      simpa [old, List.getElem?_map, List.getElem?_range' small] using atK
    have mapped := loaded.stack (sp + k) (by omega) (by omega)
    have ⟨a, read, _⟩ := ProcessImage.MappedAs.address (kind := .read) mapped apart rfl
    have ⟨other, found, allowed⟩ := ProcessImage.MappedAs.address mapped apart use
    cases AddressSpace.address_unique read found
    exact ⟨a, found, by simpa [ProcessImage.byteAt, read] using byte, allowed⟩
  exact ⟨slot rfl, slot rfl⟩

/-- End-to-end model theorem for the checked canonical literal-return
fragment, not a theorem about the Quicksand compiler as a whole. The model
loader is already valid; the frame below RSP is mapped, aligned, and separate
from code; the world starts and stays passive. In particular initial stack
growth, arbitrary external signals and other source constructs are outside
this first theorem's scope. -/
theorem checkedLiteralTotal {source image : List Byte} {n : Int}
    {boot : Boot} {launch : Launch} {x : ProcessImage} {config : UserConfig}
    {W : World interface ω} {world : ω} {sp : U64}
    (checked : checkSource source image n = true)
    (loaded : x.Valid boot (.ofList image) launch)
    (apart : x.pages.space.Apart)
    (slotAligned : sp.toNat % 8 = 0) (slotLow : sp.toNat + 8 < 2 ^ 47)
    (codeBeforeSlot : x.program.base + image.length ≤ sp.toNat)
    (rsp : x.regs.gpr.get .rsp = sp + 8#64)
    (slotMappedLo : x.stackLow * pageBytes ≤ sp.toNat)
    (slotMappedHi : sp.toNat + 8 ≤ x.stackTop)
    (passes : launch.seccomp.Passes .exit)
    (writes : launch.seccomp.Passes .write)
    (exits : launch.seccomp.Passes .exit_group) (output : 1 ∈ launch.descriptors)
    (quiet : W.Passive) (initial : W.Initial 0 world) :
    Total x86Isa config Scope.alone.linux W ⟨x.machine boot launch, world, []⟩
      fun _ trace status => trace = [] ∧ status = .exited (Bits.ofInt 8 n) := by
  let X : ExitSetting ω := ⟨config, .alone, x.pages.space.footprint, W, Bits.ofInt 8 n⟩
  let I : LiteralImage := ⟨File.ofList image, x.program.base, sp, slotAligned, slotLow, codeBeforeSlot⟩
  have validImage := (checkedSource checked).2.2
  unfold Valid at validImage
  dsimp only at validImage
  rw [loaded.parsed.2] at validImage
  have ⟨shape, portable⟩ := validImage
  have entry : x.program.elf.entry = 176 := shape.2.1
  have static : x.interpreter = none := loaded.interpreter.static shape.2.2.2.2.1
  have rip : x.regs.rip = I.ip 176 := by
    have h := loaded.regs.rip
    rwa [static, Option.getD_none, Image.entry, entry] at h
  obtain ⟨old, count, read, write⟩ := loadedStackSlot loaded apart slotMappedLo slotMappedHi
  let state := x.machine boot launch
  have m : ExitHolds X I old state.view :=
    ⟨apart, fun offset size inside => loadedFileCode loaded apart shape inside,
      count, read, write, rfl, passes, rfl⟩
  have halts : ExitHalts X (intRegs x.regs) state.view := by
    rw [intRegs, rip]
    exact LiteralEnds.literal (X := X) (I := I) (offset := 176) (old := old) rsp
      (entry ▸ portable) _ _ m
  exact ExitHalts.total halts x.pages.space.footprint_valid quiet initial
    (ProcessImage.alone _ world) ProcessImage.ready loaded.regs.plain
    (ProcessImage.plain ⟨writes, exits⟩ output)


/-- A concrete certificate specializes this proposition to its exact source
and image bytes. The restricted model/environment hypotheses remain visible
in every certificate; it cannot be mistaken for unrestricted C16 evidence. -/
def LiteralProgramTheorem (source image : List Byte) (n : Int) : Prop :=
  ((-2147483648 ≤ n ∧ n ≤ 2147483647) ∧
    (source = sourceBytes n ∨ source = sourceBytes n ++ [10#8])) ∧
  ∀ {ω : Type} {boot : Boot} {launch : Launch} {x : ProcessImage} {config : UserConfig}
    {W : World interface ω} {world : ω} {sp : U64},
    x.Valid boot (.ofList image) launch →
    x.pages.space.Apart →
    sp.toNat % 8 = 0 → sp.toNat + 8 < 2 ^ 47 →
    x.program.base + image.length ≤ sp.toNat →
    x.regs.gpr.get .rsp = sp + 8#64 →
    x.stackLow * pageBytes ≤ sp.toNat → sp.toNat + 8 ≤ x.stackTop →
    launch.seccomp.Passes .exit → launch.seccomp.Passes .write →
    launch.seccomp.Passes .exit_group → 1 ∈ launch.descriptors →
    W.Passive → W.Initial 0 world →
    Total x86Isa config Scope.alone.linux W ⟨x.machine boot launch, world, []⟩
      fun _ trace status => trace = [] ∧ status = .exited (Bits.ofInt 8 n)

theorem checkedLiteralProgram {source image : List Byte} {n : Int}
    (checked : checkSource source image n = true) : LiteralProgramTheorem source image n := by
  have recognized := checkedSource checked
  refine ⟨⟨recognized.1, recognized.2.1⟩, ?_⟩
  intro ω boot launch x config W world sp loaded apart align low before rsp lo hi passes writes exits output quiet initial
  exact checkedLiteralTotal checked loaded apart align low before rsp lo hi passes writes exits output quiet initial

end Quicksand.FinalImage
