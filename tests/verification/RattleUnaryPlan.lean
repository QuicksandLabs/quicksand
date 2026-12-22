-- SPDX-License-Identifier: Apache-2.0
-- Shared end-to-end plan for independently checked one-argument call bodies.
import RattleIdentity

namespace Quicksand.FinalImage
open X86 X86.User X86.User.Linux X86.User.WpEnv

def unarySlot0 : Fin 3 := ⟨0, by decide⟩
def unarySlot1 : Fin 3 := ⟨1, by decide⟩
def unarySlot2 : Fin 3 := ⟨2, by decide⟩

def unaryExitCode : List (Nat × Instr) :=
  [(2, mov32 .rdi .rax), (2, pushImm 60#64), (1, popReg .rax), (2, .far .syscall)]

variable {ω : Type} {X : ExitSetting ω} {I : CallImage 3}
variable {g : Table Gpr U64} {old : Fin 3 → List Byte}

/-- This proof is independent of which body computed RAX. -/
theorem unaryExitEnds {offset : Nat} (code : portableAt I.file offset unaryExitCode)
    (rsp : g.get .rsp = I.addr 3)
    (status : (Bits.zext 64 (Bits.zext 32 (g.get .rax))).slice 0 8 = X.status) :
    CallEnds X I offset g old := by
  refine CallEnds.set (I := I) (offset := offset) (size := 2) (reg := .rdi)
    (slot := unarySlot2) (portableHead code) Sets.mov32 ?_
  refine CallEnds.exitTail (I := I) (offset := offset+2) (slot := unarySlot2) code.2.2 ?_ ?_
  · simpa [Table.get_set, unarySlot2, I.addrNext] using rsp
  · rw [Table.get_set_self]
    exact status

theorem unaryMainReturn {exitAt : Nat}
    (mainReturn : portableAt I.file 187 [(1, popReg .rbx), (1, nearRet)])
    (exitCode : portableAt I.file exitAt unaryExitCode)
    (exitInside : exitAt ≤ I.file.size)
    (rsp : g.get .rsp = I.addr 1)
    {saved : U64} (savedWord : old unarySlot1 = saved.toBytes)
    (outerReturn : old unarySlot2 = (I.ip exitAt).toBytes)
    (status : (Bits.zext 64 (Bits.zext 32 (g.get .rax))).slice 0 8 = X.status) :
    CallEnds X I 187 g old := by
  refine CallEnds.pop (I := I) (offset := 187) (size := 1) (reg := .rbx)
    (slot := unarySlot1) (portableHead mainReturn) rsp savedWord ?_
  refine CallEnds.ret (I := I) (offset := 188) (size := 1) (target := exitAt)
    (slot := unarySlot2) (portableHead mainReturn.2.2) ?_ exitInside outerReturn ?_
  · simp [Table.get_set, unarySlot1, unarySlot2, I.addrNext]
  refine unaryExitEnds exitCode ?_ ?_
  · simp [Table.get_set, unarySlot2, I.addrNext]
  · simpa only [Table.get_set', reduceCtorEq, if_true, if_false] using status

theorem unaryMainEnds {n : Int} {exitAt : Nat}
    (code : portableAt I.file 176 (identityMain n))
    (bodyInside : 192 ≤ I.file.size)
    (rsp : g.get .rsp = I.addr 2) (outerReturn : old unarySlot2 = (I.ip exitAt).toBytes)
    (body : ∀ (regs : Table Gpr U64) (words : Fin 3 → List Byte) {saved : U64},
      regs.get .rsp = I.addr 0 →
      regs.get .rdi = Bits.zext 64 (Bits.ofInt 32 n) →
      words unarySlot0 = (I.ip 187).toBytes →
      words unarySlot1 = saved.toBytes →
      words unarySlot2 = (I.ip exitAt).toBytes →
      CallEnds X I 192 regs words) :
    CallEnds X I 176 g old := by
  refine CallEnds.push (I := I) (offset := 176) (size := 1) (reg := .rbx)
    (slot := unarySlot1) (portableHead code) ?_ ?_
  · simpa [unarySlot1, I.addrNext] using rsp
  refine CallEnds.set (I := I) (offset := 177) (size := 5) (reg := .rdi)
    (slot := unarySlot1) (portableHead code.2.2) Sets.movImm32 ?_
  refine CallEnds.call (I := I) (offset := 182) (size := 5) (target := 192) (rel := 5#64)
    (slot := unarySlot0) (portableHead code.2.2.2.2) ?_ ?_ bodyInside ?_
  · simp [Table.get_set, unarySlot0, unarySlot1, I.addrNext]
  · simp only [CallImage.ip, BitVec.ofNat_add, BitVec.add_assoc]
    rfl
  refine body _ _ (saved := g.get .rbx) ?_ ?_ ?_ ?_ ?_
  · simp [Table.get_set, unarySlot0]
  · simp [Table.get_set]
  · rfl
  · rfl
  · exact outerReturn

/-- Valid loader state and actual mapped stack words discharge the code
and memory premises of any three-word call plan at the checked entry. -/
theorem loadedCallTotal {image : List Byte} {entry : Nat} {status : Byte}
    {boot : Boot} {launch : Launch} {x : ProcessImage} {config : UserConfig}
    {W : World interface ω} {world : ω} {bottom : Nat}
    (loaded : x.Valid boot (.ofList image) launch)
    (segments : x.program.elf.segments = [⟨0, image.length, 0, image.length, true, false, true⟩])
    (entryEq : x.program.elf.entry = entry)
    (static : x.interpreter = none)
    (apart : x.pages.space.Apart)
    (aligned : bottom % 8 = 0) (low : bottom + 24 < 2 ^ 47)
    (codeBefore : x.program.base + image.length ≤ bottom)
    (mappedLo : x.stackLow * pageBytes ≤ bottom)
    (mappedHi : bottom + 24 ≤ x.stackTop)
    (passes : launch.seccomp.Passes .exit)
    (writes : launch.seccomp.Passes .write)
    (exits : launch.seccomp.Passes .exit_group) (output : 1 ∈ launch.descriptors)
    (quiet : W.Passive) (initial : W.Initial 0 world)
    (plan : ∀ old : Fin 3 → List Byte,
      CallEnds ⟨config, .alone, x.pages.space.footprint, W, status⟩
        ⟨File.ofList image, x.program.base, bottom, aligned, low, codeBefore⟩ entry x.regs.gpr old) :
    Total x86Isa config Scope.alone.linux W ⟨x.machine boot launch, world, []⟩
      fun _ trace result => trace = [] ∧ result = .exited status := by
  let X : ExitSetting ω := ⟨config, .alone, x.pages.space.footprint, W, status⟩
  let I : CallImage 3 := ⟨File.ofList image, x.program.base, bottom, aligned, low, codeBefore⟩
  have rip : x.regs.rip = I.ip entry := by
    have h := loaded.regs.rip
    rwa [static, Option.getD_none, Image.entry, entryEq] at h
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
    exact ⟨apart, fun offset size inside => loadedSegmentCode loaded apart segments inside,
      size, read, write, rfl, passes, rfl⟩
  have halts : ExitHalts X (intRegs x.regs) state.view := by
    rw [intRegs, rip]
    exact plan old _ _ m
  exact ExitHalts.total halts x.pages.space.footprint_valid quiet initial
    (ProcessImage.alone _ world) ProcessImage.ready loaded.regs.plain
    (ProcessImage.plain ⟨writes, exits⟩ output)

end Quicksand.FinalImage
