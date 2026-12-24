import Std

namespace Quicksand.DutyCancellation

structure Cell where
  next : Option Nat
  payload : Nat
  callback : Nat

structure State where
  head : Option Nat
  cells : Nat → Option Cell
  tag : Nat
  line : Nat
  heap : Nat
  stack : Nat

def track (s : State) (node payload callback : Nat) : State :=
  { s with
    head := some node
    cells := fun n => if n = node then some ⟨s.head, payload, callback⟩ else s.cells n }

def consumeHead (s : State) (node : Nat) : State :=
  { s with
    head := (s.cells node).bind Cell.next
    cells := fun n => if n = node then none else s.cells n }

def pair (s : State) (node payload callback : Nat) : State :=
  consumeHead (track s node payload callback) node

theorem restoresHead (s : State) (node payload callback : Nat) :
    (pair s node payload callback).head = s.head := by simp [pair, track, consumeHead]

theorem preservesOtherCell (s : State) (node payload callback n : Nat) (hn : n ≠ node) :
    (pair s node payload callback).cells n = s.cells n := by
  simp [pair, track, consumeHead, hn]

theorem preservesLiveCells (s : State) (node payload callback : Nat) (live : List Nat)
    (fresh : node ∉ live) :
    ∀ n ∈ live, (pair s node payload callback).cells n = s.cells n := by
  intro n hn
  apply preservesOtherCell
  intro equal
  exact fresh (equal ▸ hn)

theorem clearsDeadCell (s : State) (node payload callback : Nat) :
    (pair s node payload callback).cells node = none := by simp [pair, consumeHead]

theorem preservesState (s : State) (node payload callback : Nat) :
    (pair s node payload callback).tag = s.tag ∧
    (pair s node payload callback).line = s.line ∧
    (pair s node payload callback).heap = s.heap ∧
    (pair s node payload callback).stack = s.stack := by
  simp [pair, track, consumeHead]

end Quicksand.DutyCancellation
