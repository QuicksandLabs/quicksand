-- Independent source semantics for a closed, checked int expression fragment.
-- This extends the exact final-byte certificates, not the whole compiler proof.
import RattleExitPlan

namespace Quicksand.FinalImage
open X86 X86.User

inductive ClosedIntExpr where
  | literal (value : Int)
  | add (left right : ClosedIntExpr)
  | sub (left right : ClosedIntExpr)
  | mul (left right : ClosedIntExpr)
  deriving Repr

def checkedInt (n : Int) : Option Int :=
  if -2147483648 ≤ n ∧ n ≤ 2147483647 then some n else none

/-- Every intermediate operation must fit default int; arbitrary host
arithmetic or final truncation is not a model for checked source arithmetic. -/
def ClosedIntExpr.eval : ClosedIntExpr → Option Int
  | .literal n => checkedInt n
  | .add a b => do checkedInt ((← a.eval) + (← b.eval))
  | .sub a b => do checkedInt ((← a.eval) - (← b.eval))
  | .mul a b => do checkedInt ((← a.eval) * (← b.eval))

/-- Fully parenthesized, canonical source. Exact byte recognition eliminates
trust in the Python witness parser and excludes additional statements. -/
def ClosedIntExpr.source : ClosedIntExpr → String
  | .literal n => toString n
  | .add a b => "(" ++ a.source ++ " + " ++ b.source ++ ")"
  | .sub a b => "(" ++ a.source ++ " - " ++ b.source ++ ")"
  | .mul a b => "(" ++ a.source ++ " * " ++ b.source ++ ")"

def arithmeticSourceBytes (e : ClosedIntExpr) : List Byte :=
  ("main() { return " ++ e.source ++ " }").toUTF8.data.toList.map
    (fun b => Bits.ofNat 8 b.toNat)

def ValidArithmetic (source image : List Byte) (expr : ClosedIntExpr) (n : Int) : Prop :=
  (-2147483648 ≤ n ∧ n ≤ 2147483647) ∧
  (source = arithmeticSourceBytes expr ∨ source = arithmeticSourceBytes expr ++ [10#8]) ∧
  expr.eval = some n ∧ Valid image (Bits.ofInt 8 n)

instance (source image : List Byte) (expr : ClosedIntExpr) (n : Int) :
    Decidable (ValidArithmetic source image expr n) := by
  unfold ValidArithmetic
  infer_instance

def checkArithmetic (source image : List Byte) (expr : ClosedIntExpr) (n : Int) : Bool :=
  decide (ValidArithmetic source image expr n)

theorem checkedArithmetic {source image : List Byte} {expr : ClosedIntExpr} {n : Int}
    (h : checkArithmetic source image expr n = true) :
    ValidArithmetic source image expr n := of_decide_eq_true h

/-- The actual source is the specified checked expression and its exact
value is n. The same conditional machine theorem as the literal fragment
then establishes the observed exit byte and lack of output. -/
def ArithmeticProgramTheorem (source image : List Byte) (expr : ClosedIntExpr) (n : Int) : Prop :=
  (source = arithmeticSourceBytes expr ∨ source = arithmeticSourceBytes expr ++ [10#8]) ∧
  expr.eval = some n ∧ LiteralProgramTheorem (sourceBytes n) image n

theorem checkedArithmeticProgram {source image : List Byte} {expr : ClosedIntExpr} {n : Int}
    (h : checkArithmetic source image expr n = true) :
    ArithmeticProgramTheorem source image expr n := by
  have valid := checkedArithmetic h
  refine ⟨valid.2.1, valid.2.2.1, checkedLiteralProgram ?_⟩
  show decide (ValidSource (sourceBytes n) image n) = true
  exact decide_eq_true ⟨valid.1, Or.inl rfl, valid.2.2.2⟩

end Quicksand.FinalImage
