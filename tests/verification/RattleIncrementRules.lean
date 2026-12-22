-- SPDX-License-Identifier: Apache-2.0
-- Concrete Rattle rules for ADD imm32 and MOVSXD.
-- Uses Rattle proof infrastructure (Copyright 2026 Anthropic PBC).
import RattleIdentity
namespace X86.User.WpEnv
open X86.Insn
variable {g src : Gpr}
theorem Sets.addImm32 {v : Bits 32} :
    Sets (.arithmetic (.alu .add .b32 (.inPlace (.reg (.low g) (.imm v))) .set)) g
      (fun t => Bits.zext 64 (Bits.zext 32 (t.get g) + v)) := by
  rintro _ _ _ _ k r _ rfl
  exact ⟨rfl, _, rfl, k _⟩

theorem Sets.movSign32 :
    Sets (.move (.extend .signed .b64 g .b32 (.reg (.low src)))) g
      (fun t => Bits.sext 64 (Bits.zext 32 (t.get src))) := by
  rintro _ _ _ _ k r _ rfl
  exact ⟨rfl, _, rfl, k _⟩

end X86.User.WpEnv
namespace Quicksand.FinalImage
open X86
theorem zextRoundtrip32 (v : Bits 32) : Bits.zext 32 (Bits.zext 64 v) = v := by
  simp [Bits.zext, BitVec.setWidth_setWidth_of_le]
theorem sextRoundtrip32 (v : Bits 32) : Bits.zext 32 (Bits.sext 64 v) = v := by
  apply BitVec.eq_of_getLsbD_eq
  intro j inside
  simp [Bits.zext, Bits.sext, BitVec.getElem_signExtend, inside, show j < 64 by omega]
theorem incrementValue (n : Int) :
    Bits.sext 64 (Bits.zext 32 (Bits.zext 64 (Bits.zext 32 (Bits.zext 64 (Bits.ofInt 32 n)) + 1#32))) =
      Bits.sext 64 (Bits.ofInt 32 (n+1)) := by
  rw [zextRoundtrip32, zextRoundtrip32]
  change Bits.sext 64 (BitVec.ofInt 32 n + BitVec.ofInt 32 1) = _
  rw [← BitVec.ofInt_add]
  rfl
end Quicksand.FinalImage
