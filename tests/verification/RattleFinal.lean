-- Independent, deliberately narrow final-image validation using Rattle.
import X86User.Abi.Elf
import X86.Decode.Encodable
import X86.Encode.Portable
import X86.Proofs.Instances
import X86.Proofs.Encode.RoundTrip

namespace Quicksand.FinalImage
open X86 X86.User

set_option maxRecDepth 4096
set_option maxHeartbeats 4000000

/-- Exactly the main executable shape handled by this first validator.
The model parses the actual file, not compiler assembly output. -/
def shape (f : File) (e : Elf) : Prop :=
  e.kind = .dyn ∧ e.entry = 176 ∧ e.phdr = 64 ∧ e.phnum = 2 ∧
  e.interpreter = none ∧ e.executableStack = false ∧ e.emptySegments = [] ∧
  e.segments = [⟨0, f.size, 0, f.size, true, false, true⟩]

instance (f : File) (e : Elf) : Decidable (shape f e) := by
  unfold shape
  infer_instance

def pushImm (v : U64) : Instr := .stack (.push .b64 (.imm v))
def popReg (g : Gpr) : Instr := .stack (.pop .b64 (.reg (.low g)))
def clearRdi : Instr :=
  .arithmetic (.alu .xor .b32 (.inPlace (.reg (.low .rdi) (.reg (.low .rdi)))) .set)

/-- The instructions and lengths must be established by the independent decoder.
The only admitted body is an immediate process exit, with no control flow or I/O.
The final syscall is Linux x86-64 exit, not exit_group. -/
def exitInstructions (status : Byte) : List (Nat × Instr) :=
  (if status = 0 then [(2, clearRdi)]
    else [(2, pushImm (status.sext 64)), (1, popReg .rdi)]) ++
  [(2, pushImm 60#64), (1, popReg .rax), (2, .far .syscall)]

def decodeAt (d : Decode.Dialect) (f : File) (offset : Nat) :
    List (Nat × Instr) → Prop
  | [] => True
  | (size, insn) :: rest =>
      offset + size ≤ f.size ∧
      decodeBytes d (f.bytes offset size) = some insn ∧
      decodeAt d f (offset + size) rest

instance decodeAtDecidable (d : Decode.Dialect) (f : File) (offset : Nat)
    (code : List (Nat × Instr)) : Decidable (decodeAt d f offset code) :=
  match code with
  | [] => isTrue trivial
  | (size, insn) :: rest =>
    letI := decodeAtDecidable d f (offset + size) rest
    inferInstanceAs (Decidable (offset + size ≤ f.size ∧
      decodeBytes d (f.bytes offset size) = some insn ∧
      decodeAt d f (offset + size) rest))

def dialectBaseline : Decode.Dialect := Encode.baseline .long64 []

/-- Rattle proves that membership in this set entails decoding on every
64-bit dialect extending the baseline, rather than just two sampled CPUs. -/
def portableAt (f : File) (offset : Nat) : List (Nat × Instr) → Prop
  | [] => True
  | (size, insn) :: rest =>
      offset + size ≤ f.size ∧
      f.bytes offset size ∈ portableEncodings dialectBaseline insn ∧
      portableAt f (offset + size) rest

instance portableAtDecidable (f : File) (offset : Nat) (code : List (Nat × Instr)) :
    Decidable (portableAt f offset code) :=
  match code with
  | [] => isTrue trivial
  | (size, insn) :: rest =>
    letI := portableAtDecidable f (offset + size) rest
    inferInstanceAs (Decidable (offset + size ≤ f.size ∧
      f.bytes offset size ∈ portableEncodings dialectBaseline insn ∧
      portableAt f (offset + size) rest))

theorem portableAt_decodes {d : Decode.Dialect} {f : File} {offset : Nat}
    {code : List (Nat × Instr)} (extension : d.Extends dialectBaseline)
    (p : portableAt f offset code) : decodeAt d f offset code := by
  induction code generalizing offset with
  | nil => exact trivial
  | cons item rest ih =>
    rcases item with ⟨size, insn⟩
    exact ⟨p.1, portableEncodingsDecode _ _ _ _ extension p.2.1, ih p.2.2⟩

theorem portableAt_anyCpu {f : File} {offset : Nat} {code : List (Nat × Instr)}
    (p : portableAt f offset code) (cpu : CpuModel) (apx : Bool) :
    decodeAt ⟨cpu, .long64, apx, false⟩ f offset code :=
  portableAt_decodes (Encode.extends_baseline rfl) p

/-- A successful check establishes exact model parsing, mapping and decoding
on all dialects extending the x86-64 baseline. No execution/termination theorem is
asserted in this predicate: RattleExitPlan gives the separate conditional
program theorem for the literal fragment. -/
def Valid (bytes : List Byte) (status : Byte) : Prop :=
  let f := File.ofList bytes
  match Elf.parse f with
  | none => False
  | some e => shape f e ∧ portableAt f e.entry (exitInstructions status)

instance (bytes : List Byte) (status : Byte) : Decidable (Valid bytes status) := by
  unfold Valid
  dsimp only
  split <;> infer_instance

def check (bytes : List Byte) (status : Byte) : Bool := decide (Valid bytes status)

theorem checked {bytes : List Byte} {status : Byte} (h : check bytes status = true) :
    Valid bytes status := of_decide_eq_true h

/-- Linux observes the low byte of the signed immediate used by PUSH. -/
theorem immediateStatus (status : Byte) :
    (status.sext 64).slice 0 8 = status := by
  apply BitVec.eq_of_getLsbD_eq
  intro i hi
  simp [Bits.slice, Bits.zext, Bits.sext, BitVec.getElem_signExtend, hi, show i < 64 by omega]

/-- Recognize a tiny canonical source fragment directly in the kernel-checked
predicate. The caller supplies a candidate integer; no trust in its parser is
needed to establish that the source bytes are this literal return. -/
def sourceBytes (n : Int) : List Byte :=
  ("main() { return " ++ toString n ++ " }").toUTF8.data.toList.map
    (fun b => Bits.ofNat 8 b.toNat)

def ValidSource (source image : List Byte) (n : Int) : Prop :=
  (-2147483648 ≤ n ∧ n ≤ 2147483647) ∧
  (source = sourceBytes n ∨ source = sourceBytes n ++ [10#8]) ∧
  Valid image (Bits.ofInt 8 n)

instance (source image : List Byte) (n : Int) : Decidable (ValidSource source image n) := by
  unfold ValidSource
  infer_instance

def checkSource (source image : List Byte) (n : Int) : Bool :=
  decide (ValidSource source image n)

theorem checkedSource {source image : List Byte} {n : Int}
    (h : checkSource source image n = true) : ValidSource source image n :=
  of_decide_eq_true h

end Quicksand.FinalImage
