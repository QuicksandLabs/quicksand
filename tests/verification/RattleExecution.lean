-- SPDX-License-Identifier: Apache-2.0
-- Model rules adapted from Rattle (Copyright 2026 Anthropic PBC).
-- See Rattle-LICENSE. Project compiler code remains under its own license.
-- These rules prove individual model instruction and syscall effects under
-- explicit premises. RattleExitPlan composes them for the literal-exit fragment.
import X86Demo.Proofs.Instructions
import X86Demo.ProofInfra.Proofs.Calls
import X86Demo.ProofInfra.Proofs.Program
import X86Demo.ProofInfra.Proofs.Start
import RattleFinal

namespace X86.User.WpEnv
open X86.Insn
variable {s : WpEnv} {a : IntRegs} {x : InstrState} {g : Gpr}

theorem Sets.xor32 {src : Gpr} :
    Sets (X86.User.alu .xor .b32 g src) g
      (fun t => Bits.zext 64 (AluOp.xor.apply (Bits.zext 32 (t.get g)) (Bits.zext 32 (t.get src)))) := by
  rintro _ _ _ _ k r _ rfl
  refine ⟨trivial, fun free _ => ?_⟩
  cases free
  · exact ⟨rfl, _, rfl, k _⟩
  · exact ⟨trivial, fun _ _ => ⟨rfl, _, rfl, k _⟩⟩

/-- Self-XOR at width 32 clears the full register, including upper bits. -/
theorem Sets.xor32Self :
    Sets (X86.User.alu .xor .b32 g g) g (fun _ => 0#64) := by
  simpa [AluOp.apply, Bits.zext] using (Sets.xor32 (g := g) (src := g))

variable {sp v : U64} (plain : Plain x.saved.user) (restarts : s.Restarts x)
  (aligned : sp.toNat % 8 = 0) (low : sp.toNat < 2 ^ 47)
include plain restarts aligned low

/-- Immediate PUSH under the same explicit stack assumptions as Rattle's
register PUSH rule. Adapted from Rattle X86Demo/Proofs/Instructions.lean
(Copyright 2026 Anthropic PBC, Apache-2.0). -/
theorem Computes.pushImmediate {old Q} (rsp : a.gpr.get .rsp = sp + 8#64)
    (held : PointsTo s.space s.footprint x.mem .write sp.toNat old) (size : old.length = 8)
    (k : Q (a.set .rsp sp) (s.space.store x.mem sp.toNat v.toBytes)) :
    s.Computes (.stack (.push .b64 (.imm v))) a x Q := by
  rintro r o rfl
  refine .bind (.done rfl ?_)
  obtain rfl : r.gpr.get .rsp + -8#64 = sp := by
    rw [show r.gpr.get .rsp = _ from rsp, ← BitVec.sub_eq_add_neg, BitVec.add_sub_cancel]
  refine .bind (.done rfl (.bind (.bind (.done (stackOffset o) ?_))))
  refine .mono (.storeSlot plain restarts aligned low o held size ?_) fun _ _ _ => .bind
  exact .done (moveStack o) ⟨rfl, _, rfl, k⟩

end X86.User.WpEnv

namespace X86.User.Linux
open X86
variable {ω : Type} {f : Footprint} {W : World interface ω} {goal : TraceSpec interface}
  {i : Nat} {Q : UserRegs → View interface State → Prop} {v : View interface State}
  {S : Scope} {u : UserRegs} {status : ExitStatus}

theorem literalExitThread {k : U64 → M UserRegs} (plain : v.kernel.Plain i)
    (piEmpty : v.kernel.piLocks = [])
    (post : goal.post v.trace status) :
    KernelProgWp f S.linux W goal i Q ((toWord (exitThread i status)).bind k) [] v := by
  have bare : (v.kernel.writesFiles = false ∧ v.kernel.alone = true) ∧
    ((v.kernel.task i).clearChildTid = 0#64 ∧ (v.kernel.task i).robustList = 0#64) ∧
    (v.kernel.task i).exposed = false := by
    have unseen := plain.unseen
    rw [State.exitObservable, plain.own] at unseen
    simpa using unseen
  have ownThread : (v.kernel.task i).thread = i := by
    have own := plain.own
    unfold State.task
    cases found : v.kernel.tasks.find? (·.thread == i)
    · simp [KernelTask.new]
    · simpa using (List.find?_some found)
  have last : (removeTask i v.kernel).tasks.isEmpty = true := by
    simp [removeTask, plain.own, ownThread]
  simp only [toWord, exitThread, unpinAndDrain, getModifyState, request, drain,
    bind, KernelProg.bind, KernelProg.attempt]
  refine ⟨⟨rfl, fun _ => switchTo_alone bare.1.2⟩, ?_⟩
  simp only [releaseThreadMemory, exitRobustList, bare, ThreadGroup.dying, plain.alive,
    last]
  have piAfter : (removeTask i v.kernel).piLocks = [] := piEmpty
  simp only [bne_self_eq_false, Option.isSome_none, Bool.not_false, when,
    releasePiLocks, get, request, modifyState, getModifyState]
  simp only [if_false, if_true, Bool.false_eq_true, pure, bind, KernelProg.bind, KernelProgWp, KernelWp, KernelProg.attempt, piAfter, List.map_nil, List.length_nil, inAnyOrder, List.range_zero]
  refine ⟨⟨by simp [View.Intact, KernelReq.pinnedAfter], id⟩, ?_⟩
  refine ⟨⟨by simp [View.Intact, KernelReq.pinnedAfter], fun _ => switchTo_alone bare.1.2⟩, ?_⟩
  simp only [syncAndExit, syncFiles, get, getModifyState, request, bind, KernelProg.bind,
    KernelProgWp, KernelWp, KernelProg.attempt]
  refine ⟨⟨by simp [View.Intact, KernelReq.pinnedAfter], id⟩, ?_⟩
  have writesAfter : (removeTask i v.kernel).writesFiles = false := bare.1.1
  simp only [MmState.writesFiles] at writesAfter ⊢
  rw [writesAfter]
  let y := removeTask i v.kernel
  let after : View interface State :=
    { v with kernel := { y with
        piLocks := []
        ending := y.ending.filter (·.thread != (v.kernel.task i).thread) } }
  change KernelProgWp f S.linux W goal i Q (.exit (.thread (processEnd i status))) [] after
  have ends : (setGroupExit status after.kernel).groupExit = some status := by
    change (setGroupExit status v.kernel).groupExit = some status
    rw [setGroupExit, plain.alive]
    rfl
  exact processEnd_wp (v := after) plain.root bare.1.2 ends post

/-- Linux syscall 60, for an isolated plain process without PI locks. -/
theorem literalExitSyscall (plain : v.kernel.Plain i)
    (piEmpty : v.kernel.piLocks = [])
    (passes : (v.kernel.task i).seccomp.Passes .exit)
    (number : u.gpr.get .rax = 60#64)
    (post : goal.post v.trace (.exited ((u.gpr.get .rdi).slice 0 8))) :
    KernelProgWp f S.linux W goal i Q (syscall .any S i u) [] v := by
  refine systemCall_wp number passes rfl ?_
  have d : dispatch .any S i u =
      (toWord (exitThread i (.exited ((u.gpr.get .rdi).slice 0 8)))).bind (syscallReturn i u) := by
    rw [dispatch, callNumber, number]
    rfl
  rw [d]
  exact literalExitThread plain piEmpty post

/-- Connect an independently fetched syscall instruction to the modeled
Linux exit behavior. The caller still has to establish these premises at that
instruction from the loaded image and all predecessor steps. -/
theorem Program.Steps.literalExit {σ : Type} {h : UserConfig} {p : Program σ}
    {x : σ} {a : IntRegs} {subset : InstrSet} {code : List Byte} {next : U64}
    (fetches : Fetches subset h f a v code (.far .syscall) next)
    (piEmpty : v.kernel.piLocks = [])
    (passes : (v.kernel.task i).seccomp.Passes .exit)
    (number : a.gpr.get .rax = 60#64)
    (post : goal.post v.trace (.exited ((a.gpr.get .rdi).slice 0 8))) :
    p.Steps subset h f W goal i x a v := by
  refine .call fetches fun entered rcx r11 _ idle entry => ?_
  have regs : entered.gpr = (a.gpr.set .rcx rcx).set .r11 r11 :=
    congrArg IntRegs.gpr entry
  exact literalExitSyscall idle piEmpty passes (regs ▸ number) (regs ▸ post)

end X86.User.Linux

namespace Quicksand.FinalImage
open X86 X86.User X86.User.Linux

/-- Lift a checked instruction from the exact file bytes into Rattle's
instruction-fetch contract. Establishing the PointsTo mapping for the actual
loaded state is a separate loader/refinement obligation, not assumed proved
by the file-shape check. -/
theorem portableFetches {h : UserConfig} {f : Footprint} {v : View interface State}
    {a : IntRegs} {file : File} {offset size : Nat} {insn : Instr}
    {rest : List (Nat × Instr)}
    (p : portableAt file offset ((size, insn) :: rest))
    (held : PointsTo v.kernel.space f v.mem .execute a.rip.toNat
      (file.bytes offset size))
    (low : a.rip.toNat + size ≤ 2 ^ 47) :
    Fetches (fun _ _ _ => true) h f a v (file.bytes offset size) insn
      (a.rip + Bits.ofNat 64 size) := by
  have count : (file.bytes offset size).length = size := by
    simp [File.bytes]
  refine ⟨held, by simpa only [count] using low, ?_, ?_, fun _ _ _ => rfl⟩
  · intro j apx
    exact (portableAt_anyCpu p (h.cfg.cpu j) apx).2.1
  · rw [count]

/-- The Rattle loader's validity theorem supplies the exact executable bytes
at a movable image's chosen address. No fixed virtual address or compiler
listing is assumed. The loaded process and nonaliasing mapping are premises. -/
theorem loadedSegmentCode {boot : Boot} {launch : Launch} {file : File}
    {x : ProcessImage} {offset size : Nat} (loaded : x.Valid boot file launch)
    (apart : x.pages.space.Apart)
    (segments : x.program.elf.segments = [⟨0, file.size, 0, file.size, true, false, true⟩])
    (within : offset + size ≤ file.size) :
    PointsTo x.pages.space x.pages.space.footprint x.contents .execute
      (x.program.base + offset) (file.bytes offset size) := by
  let g : Elf.Segment := ⟨0, file.size, 0, file.size, true, false, true⟩
  have member : g ∈ x.program.elf.segments := by
    rw [segments]
    exact List.mem_singleton.mpr rfl
  refine ⟨fun k b atK => ?_⟩
  obtain ⟨hk, _⟩ := List.getElem?_eq_some_iff.mp atK
  have small : k < size := by simpa [File.bytes] using hk
  have byte : file.get (offset + k) = b := by
    simpa [File.bytes, List.getElem?_map, List.getElem?_range' small] using atK
  have inside : offset + k < g.memSize := by dsimp [g]; omega
  have covered : g.contains (offset + k) = true := by
    simpa [g] using (covers_offset (g := g) inside)
  have ⟨frame, mapped, stored, _⟩ := loaded.segments g (offset + k) member covered
  have ⟨addr, fetch, allowed⟩ := ProcessImage.MappedAs.address
    (x := x) (kind := .execute) ⟨frame, mapped⟩ apart rfl
  have actual : x.pages.space.get _ = _ := congrArg (Option.map _) mapped
  have read := AddressSpace.address_allowed (kind := .read) actual rfl
  cases AddressSpace.address_unique fetch read
  have storedByte : g.byte x.program.file (offset + k) = b := by
    rw [loaded.parsed.1]
    have nonempty : file.size ≠ 0 := by omega
    simpa [g, Elf.Segment.byte, nonempty] using byte
  exact ⟨_, by simpa [Nat.add_assoc, UserPage.promised] using fetch, stored.trans storedByte, allowed⟩

theorem loadedFileCode {boot : Boot} {launch : Launch} {file : File}
    {x : ProcessImage} {offset size : Nat} (loaded : x.Valid boot file launch)
    (apart : x.pages.space.Apart) (checked : shape file x.program.elf)
    (within : offset + size ≤ file.size) :
    PointsTo x.pages.space x.pages.space.footprint x.contents .execute
      (x.program.base + offset) (file.bytes offset size) :=
  loadedSegmentCode loaded apart checked.2.2.2.2.2.2.2 within

end Quicksand.FinalImage
