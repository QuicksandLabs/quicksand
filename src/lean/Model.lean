import Std

namespace Quicksand

abbrev Bytes := Array UInt8

def utf8 (s : String) : Bytes := s.toUTF8.data

structure Value where
  bits : BitVec 64 := 0
  bytes : Bytes := #[]
  deriving Inhabited, BEq

def number (x : Int) : Value := { bits := BitVec.ofInt 64 x }

def truth (x : Bool) : Value := number (if x then 1 else 0)

def Value.test (v : Value) : Bool := v.bits != 0

inductive Shape where
  | int (width : Nat) (signed wrapping : Bool)
  | bool
  | bytes
  | unit
  deriving Inhabited, BEq

def Shape.read (t : Shape) (v : Value) : Int :=
  match t with
  | .int n true _ => (BitVec.ofNat n v.bits.toNat).toInt
  | .int n false _ => Int.ofNat (BitVec.ofNat n v.bits.toNat).toNat
  | .bool => if v.test then 1 else 0
  | _ => 0

def Shape.write (t : Shape) (x : Int) : Value :=
  match t with
  | .int n true _ => number (BitVec.ofInt n x).toInt
  | .int n false _ => number (Int.ofNat (BitVec.ofInt n x).toNat)
  | .bool => truth (x != 0)
  | _ => {}

def Shape.accepts (t : Shape) (v : Value) : Bool :=
  match t with
  | .bytes => v.bits == 0
  | _ => t.write (t.read v) == v

def Shape.width : Shape → Nat
  | .int n _ _ => n
  | .bool => 1
  | _ => 0

def Shape.wraps : Shape → Bool
  | .int _ _ w => w
  | _ => false

def Shape.render (t : Shape) (v : Value) : Bytes :=
  match t with
  | .int .. => utf8 (toString (t.read v))
  | .bool => utf8 (if v.test then "true" else "false")
  | .bytes => v.bytes
  | .unit => #[]

structure Reason where
  name : String
  message : Bytes
  deriving Inhabited, BEq

def reason (name : String) : Reason := ⟨name, utf8 name⟩

inductive Tag where
  | ok | none | err | panic
  deriving Inhabited, BEq

inductive Outcome where
  | ok (value : Value)
  | none
  | err (why : Reason)
  | panic (why : Reason)
  deriving Inhabited, BEq

def Outcome.tag : Outcome → Tag
  | .ok _ => .ok
  | .none => .none
  | .err _ => .err
  | .panic _ => .panic

def Outcome.why : Outcome → Reason
  | .err r | .panic r => r
  | _ => reason ""

def Shape.lower : Shape → Int
  | .int n true _ => -(2 ^ (n - 1) : Int)
  | _ => 0

def Shape.upper : Shape → Int
  | .int n true _ => (2 : Int) ^ (n - 1) - 1
  | .int n false _ => (2 : Int) ^ n - 1
  | .bool => 1
  | _ => 0

def Shape.fits (t : Shape) (x : Int) : Prop := t.lower ≤ x ∧ x ≤ t.upper

def checked (t : Shape) (x : Int) (fault : String := "IntegerOverflow") : Outcome :=
  if t.wraps || (t.lower ≤ x && x ≤ t.upper) then .ok (t.write x) else .panic (reason fault)

inductive MathOp where
  | add | sub | mul | floorDiv | mod | left | right
  | and | or | xor | neg | invert | not | pos
  deriving BEq, Inhabited

def floorDiv (a b : Int) : Int := if b < 0 then (-a) / (-b) else a / b

def arithmetic (op : MathOp) (t : Shape) (x y : Value) : Outcome :=
  let a := t.read x
  let b := t.read y
  match op with
  | .add => checked t (a + b)
  | .sub => checked t (a - b)
  | .mul => checked t (a * b)
  | .neg => checked t (-a)
  | .pos => .ok x
  | .not => .ok (truth (!x.test))
  | .floorDiv | .mod =>
    if b == 0 then .panic (reason "DivisionByZero")
    else
      let q := floorDiv a b
      checked t (if op == .mod then a - q * b else q)
  | .left | .right =>
    if !t.wraps && y.bits.toNat >= t.width then .panic (reason "InvalidShift")
    else
      let factor := (2 : Int) ^ (y.bits.toNat % t.width)
      checked t (if op == .left then a * factor else a / factor)
  | .and => .ok (t.write (x.bits &&& y.bits).toInt)
  | .or => .ok (t.write (x.bits ||| y.bits).toInt)
  | .xor => .ok (t.write (x.bits ^^^ y.bits).toInt)
  | .invert => .ok (t.write (~~~x.bits).toInt)

inductive Comparison where
  | eq | ne | lt | le | gt | ge
  deriving Inhabited

def compareValues (t : Shape) (x y : Value) : Ordering :=
  if t == .bytes then compare x.bytes.toList y.bytes.toList
  else compare (t.read x) (t.read y)

def relation (test : Comparison) (order : Ordering) : Bool :=
  match test with
  | .eq => order == .eq
  | .ne => order != .eq
  | .lt => order == .lt
  | .le => order != .gt
  | .gt => order == .gt
  | .ge => order != .lt

inductive Op where
  | skip
  | passed
  | literal (dst : Nat) (v : Value)
  | copy (dst src : Nat)
  | old (dst arg : Nat)
  | length (dst src : Nat)
  | convert (dst src : Nat) (fromType toType : Shape)
  | math (dst x y : Nat) (op : MathOp) (t : Shape)
  | compare (dst x y : Nat) (op : Comparison) (t : Shape)
  | ifCompare (x y : Nat) (op : Comparison) (t : Shape) (target : Nat)
  | branch (slot : Nat) (whenTrue : Bool) (target : Nat)
  | premise (slot target : Nat)
  | ifTag (tag : Tag) (target : Nat)
  | ifReason (name : String) (target : Nat)
  | jump (target : Nat)
  | fail (result : Outcome) (custom : Nat)
  | handle (dst : Nat)
  | propagate
  | invoke (dst args count routine : Nat)
  | emit (slot : Nat) (t : Shape)
  | claim (body : Nat)
  | finish (slot : Nat)
  deriving Inhabited

structure Instruction where
  op : Op
  handler : Nat := 0
  site : Nat := 0
  line : Nat := 0
  deriving Inhabited

structure Routine where
  inputs : Array Shape
  result : Shape
  slots : Nat
  body : Array Instruction
  deriving Inhabited

abbrev Program := Array Routine

inductive Cause where
  | math (op : MathOp) (t : Shape) (x y : Value)
  | convert (src dest : Shape) (x : Value)
  | effect (value : Outcome)
  deriving Inhabited

def Cause.outcome : Cause → Outcome
  | .math op t x y => arithmetic op t x y
  | .convert src dest x => checked dest (src.read x) "CastOutOfRange"
  | .effect result => result

inductive Observation where
  | check (site : Nat) (cause : Cause)
  | clause (site ghost : Nat) (vars original : Array Value)
  deriving Inhabited

structure World where
  stdout : Bytes := #[]
  writes : Nat := 0
  faultLine : Nat := 0
  unmet : Bool := false
  observations : List Observation := []
  deriving Inhabited

structure Execution where
  result : Option Outcome
  world : World

structure Frame where
  pc : Nat := 1
  vars : Array Value
  original : Array Value
  pending : Outcome := .ok {}
  world : World

abbrev IOModel := Nat → Bytes → Bool

def successfulWrites : IOModel := fun _ _ => true

abbrev Call := Nat → Array Value → Array Value → World → Execution

def Frame.get (s : Frame) (slot : Nat) : Value := s.vars[slot]?.getD {}

def Frame.set (s : Frame) (slot : Nat) (value : Value) : Frame :=
  if slot == 0 then s else { s with vars := s.vars.setIfInBounds slot value }

def Frame.note (s : Frame) (event : Observation) : Frame :=
  { s with world := { s.world with observations := event :: s.world.observations } }

abbrev Progress := Except Execution Frame

def Frame.perform (s : Frame) (i : Instruction) (dst : Nat) (cause : Cause) : Progress :=
  let s := if i.site == 0 then s else s.note (.check i.site cause)
  let out := cause.outcome
  match out with
  | .ok value => .ok (s.set dst value)
  | _ =>
    let world := match i.op with
      | .invoke .. | .propagate => s.world
      | _ => { s.world with faultLine := i.line }
    if i.handler == 0 then .error ⟨some out, world⟩
    else .ok { s with pc := i.handler, pending := out, world }

def Frame.resume (s : Frame) (i : Instruction) (dst : Nat) (out : Outcome) : Progress :=
  s.perform i dst (.effect out)

def customReason (out : Outcome) (v : Value) : Outcome :=
  match out with
  | .panic r => .panic { r with message := v.bytes }
  | .err r => .err { r with message := v.bytes }
  | _ => out

def step (io : IOModel) (call : Call) (i : Instruction) (before : Frame) : Progress :=
  let s := { before with pc := before.pc + 1 }
  match i.op with
  | .skip => .ok s
  | .passed => s.resume i 0 (.ok {})
  | .literal dst value => .ok (s.set dst value)
  | .copy dst x => .ok (s.set dst (s.get x))
  | .old dst x => .ok (s.set dst (s.original[x]?.getD {}))
  | .length dst x => .ok (s.set dst (number (s.get x).bytes.size))
  | .convert dst x src dest =>
    s.perform i dst (.convert src dest (s.get x))
  | .math dst x y op t =>
    s.perform i dst (.math op t (s.get x) (s.get y))
  | .compare dst x y op t =>
    .ok (s.set dst (truth (relation op (compareValues t (s.get x) (s.get y)))))
  | .ifCompare x y op t target =>
    let take := relation op (compareValues t (s.get x) (s.get y))
    .ok (if take then { s with pc := target } else s)
  | .branch x whenTrue target =>
    .ok (if (s.get x).test == whenTrue then { s with pc := target } else s)
  | .premise x target =>
    .ok (if (s.get x).test then s else { s with pc := target, world := { s.world with unmet := true } })
  | .ifTag tag target =>
    .ok (if s.pending.tag == tag then { s with pc := target } else s)
  | .ifReason name target =>
    .ok (if s.pending.why.name == name then { s with pc := target } else s)
  | .jump target => .ok { s with pc := target }
  | .fail out custom =>
    s.resume i 0 (if custom == 0 then out else customReason out (s.get custom))
  | .handle dst =>
    .ok { s.set dst { bytes := s.pending.why.message } with pending := .ok {} }
  | .propagate => s.resume i 0 s.pending
  | .invoke dst first count id =>
    let args := #[{}] ++ s.vars.extract first (first + count)
    let child := call id args args s.world
    match child.result with
    | none => .error child
    | some out => Frame.resume { s with world := child.world } i dst out
  | .emit x t =>
    let bytes := t.render (s.get x)
    let ok := io s.world.writes bytes
    let stdout := if ok then s.world.stdout ++ bytes else s.world.stdout
    let w := { s.world with stdout, writes := s.world.writes + 1 }
    let out := if ok then Outcome.ok {} else .err (reason "WriteFailed")
    Frame.resume { s with world := w } i 0 out
  | .claim ghost => .ok (s.note (.clause i.site ghost s.vars s.original))
  | .finish x => .error ⟨some (.ok (s.get x)), s.world⟩

def execute (io : IOModel) (call : Call) (body : Array Instruction) : Nat → Frame → Execution
  | 0, s => ⟨none, s.world⟩
  | fuel + 1, s =>
    match body[s.pc - 1]? with
    | none => ⟨none, s.world⟩
    | some i =>
      match step io call i s with
      | .ok next => execute io call body fuel next
      | .error done => done

def invoke (p : Program) (io : IOModel) : Nat → Call
  | 0 => fun _ _ _ world => ⟨none, world⟩
  | depth + 1 => fun id args original world =>
    match p[id]? with
    | none => ⟨none, world⟩
    | some f =>
      let vars := args ++ Array.replicate (f.slots - args.size) ({} : Value)
      execute io (invoke p io depth) f.body (depth + 1) { vars, original, world }

def run (p : Program) (id : Nat) (args : Array Value) (io : IOModel) (fuel : Nat) : Execution :=
  let frame := #[({} : Value)] ++ args
  invoke p io fuel id frame frame {}

def accepts (p : Program) (id : Nat) (args : Array Value) : Bool :=
  match p[id]? with
  | none => false
  | some f => f.inputs.size == args.size &&
    (f.inputs.zip args).all fun pair => pair.1.accepts pair.2

inductive Requirement where
  | excludes (tag : Tag) (why : String)
  | predicate

structure Goal where
  routine : Nat
  site : Nat
  line : Nat
  column : Nat
  kind : String
  required : Requirement

def Observation.site : Observation → Nat
  | .check id _ | .clause id .. => id

def Permits (req : Requirement) (out : Outcome) : Prop :=
  match req with
  | .excludes tag name => out.tag ≠ tag ∨ out.why.name ≠ name
  | .predicate => False

def Goal.atObservation (g : Goal) (p : Program) (io : IOModel) : Observation → Prop
  | .check _ cause => Permits g.required cause.outcome
  | .clause _ ghost vars original =>
    match g.required with
    | .predicate =>
      ∃ fuel, (invoke p io fuel ghost vars original {}).result = some (.ok (truth true))
    | .excludes _ _ => False

def AtSite (p : Program) (g : Goal) (property : IOModel → Observation → Prop) : Prop :=
  ∀ (args : Array Value) (io : IOModel) (fuel : Nat), accepts p g.routine args = true →
    ∀ event ∈ (run p g.routine args io fuel).world.observations,
      event.site = g.site → property io event

def Holds (p : Program) (g : Goal) : Prop := AtSite p g (g.atObservation p)

def Within (p : Program) (g : Goal) (cause : Value → Value → Cause)
    (premise : Value → Value → Prop) : Prop :=
  AtSite p g fun _ event =>
    ∃ x y, event = .check g.site (cause x y) ∧ premise x y

theorem byBounds {p : Program} {g : Goal} {cause : Value → Value → Cause}
    {premise : Value → Value → Prop} (bounds : Within p g cause premise)
    (safe : ∀ x y, premise x y → Permits g.required (cause x y).outcome) :
    Holds p g := by
  intro args io fuel ok event mem hit
  obtain ⟨x, y, rfl, valid⟩ := bounds args io fuel ok event mem hit
  exact safe x y valid

theorem checkedSafe {t : Shape} {n : Int} {msg name : String} (fits : t.fits n) :
    Permits (.excludes .panic name) (checked t n msg) := by
  have ⟨low, high⟩ := fits
  simp [checked, low, high, Permits, Outcome.tag]

theorem nonzeroSafe {t : Shape} {x y : Value} {op : MathOp}
    (division : op = .floorDiv ∨ op = .mod) (h : t.read y ≠ 0) :
    Permits (.excludes .panic "DivisionByZero") (arithmetic op t x y) := by
  have safe (n : Int) : Permits (.excludes .panic "DivisionByZero") (checked t n) := by
    unfold checked
    split <;> simp [Permits, Outcome.tag, Outcome.why, reason]
  rcases division with rfl | rfl <;> simp [arithmetic, h] <;> exact safe _

def runText (p : Program) (id : Nat) (args : Array Value) (fuel : Nat) : Option (Outcome × Bytes) :=
  let r := run p id args successfulWrites fuel
  r.result.map fun v => (v, r.world.stdout)

def diagnostic (out : Outcome) (line : Nat) : Bytes :=
  let tag := match out with
    | .none => "none"
    | .panic .. => "panic"
    | .err .. => "err"
    | .ok .. => ""
  let data := out.why.message
  let reasonText := if data.isEmpty then #[] else utf8 ": " ++ data
  utf8 (tag ++ " at line " ++ toString line) ++ reasonText ++ #[10]

def reported (out : Outcome) (t : Shape) : Bytes :=
  let data := match out with
    | .ok v => utf8 "ok " ++ t.render v
    | .none => utf8 "none"
    | .err r => utf8 "err " ++ r.message
    | .panic r => utf8 "panic " ++ r.message
  data ++ #[10]

def reproduce (p : Program) (id : Nat) (cases : Array (Array Value))
    (entry returnsStatus : Bool) : IO UInt32 := do
  let stdout ← IO.getStdout
  let stderr ← IO.getStderr
  let some body := p[id]? | return 2
  stdout.write ⟨utf8 "Quicksand 1\n"⟩
  if !entry then stdout.write ⟨#[0]⟩
  for args in cases do
    if !accepts p id args then return 2
    let execution := run p id args successfulWrites 65536
    let some out := execution.result | return 3
    if entry then
      let status := match out with
        | .ok x => if returnsStatus then UInt8.ofNat x.bits.toNat else 0
        | _ => 1
      stdout.write ⟨#[status]⟩
    stdout.write ⟨execution.world.stdout⟩
    if !entry then
      stdout.write ⟨reported out body.result⟩
    else if out.tag != .ok then
      stderr.write ⟨diagnostic out execution.world.faultLine⟩
  return 0

theorem fitSegment {t : Shape} {a b x y : Int} (h : a ≤ x ∧ x ≤ b)
    (ha : t.fits (a * y)) (hb : t.fits (b * y)) : t.fits (x * y) := by
  by_cases hy : 0 ≤ y
  · exact ⟨Int.le_trans ha.1 (Int.mul_le_mul_of_nonneg_right h.1 hy),
           Int.le_trans (Int.mul_le_mul_of_nonneg_right h.2 hy) hb.2⟩
  · have nonpos : y ≤ 0 := by omega
    exact ⟨Int.le_trans hb.1 (Int.mul_le_mul_of_nonpos_right h.2 nonpos),
           Int.le_trans (Int.mul_le_mul_of_nonpos_right h.1 nonpos) ha.2⟩

theorem fitProduct {t : Shape} {a b c d x y : Int} (h : (a ≤ x ∧ x ≤ b) ∧ c ≤ y ∧ y ≤ d)
    (ac : t.fits (a * c)) (ad : t.fits (a * d)) (bc : t.fits (b * c)) (bd : t.fits (b * d)) :
    t.fits (x * y) := by
  apply fitSegment h.1
  · rw [Int.mul_comm]
    exact fitSegment h.2 (by rwa [Int.mul_comm]) (by rwa [Int.mul_comm])
  · rw [Int.mul_comm]
    exact fitSegment h.2 (by rwa [Int.mul_comm]) (by rwa [Int.mul_comm])

theorem fitFloorDiv {t : Shape} {a b : Int} (hb : 0 < b)
    (h : t.lower * b ≤ a ∧ a < (t.upper + 1) * b) : t.fits (a / b) := by
  have lo := (Int.le_ediv_iff_mul_le hb).mpr h.1
  have hi := (Int.ediv_lt_iff_lt_mul hb).mpr h.2
  exact ⟨lo, by omega⟩

theorem divisionSafe {t : Shape} {x y : Value}
    (pos : 0 < t.read y → t.lower * t.read y ≤ t.read x ∧ t.read x < (t.upper + 1) * t.read y)
    (neg : t.read y < 0 → t.lower * (-t.read y) ≤ -t.read x ∧ -t.read x < (t.upper + 1) * (-t.read y)) :
    Permits (.excludes .panic "IntegerOverflow") (arithmetic .floorDiv t x y) := by
  by_cases h : t.read y = 0
  · simp [arithmetic, h, Permits, Outcome.why, reason]
  · simp [arithmetic, h]
    apply checkedSafe
    change t.fits (floorDiv (t.read x) (t.read y))
    unfold floorDiv
    split
    · exact fitFloorDiv (by omega) (neg (by omega))
    · exact fitFloorDiv (by omega) (pos (by omega))

theorem shiftSafe {t : Shape} {x y : Value} {op : MathOp}
    (shift : op = .left ∨ op = .right) (h : y.bits.toNat < t.width) :
    Permits (.excludes .panic "InvalidShift") (arithmetic op t x y) := by
  have safe (n : Int) : Permits (.excludes .panic "InvalidShift") (checked t n) := by
    unfold checked
    split <;> simp [Permits, Outcome.tag, Outcome.why, reason]
  have hh : ¬ y.bits.toNat ≥ t.width := by omega
  rcases shift with rfl | rfl <;> simp [arithmetic, hh] <;> exact safe _

private theorem monotoneTwo {a b : Nat} (h : a ≤ b) : (2 : Int) ^ a ≤ 2 ^ b := by
  have h' : ((2 ^ a : Nat) : Int) ≤ (2 ^ b : Nat) := Int.ofNat_le.mpr (Nat.pow_le_pow_right (by decide) h)
  rw [Int.natCast_pow, Int.natCast_pow] at h'
  exact h'

theorem leftSafe {t : Shape} {x y : Value} {a b : Int} {c d : Nat}
    (bounds : (a ≤ t.read x ∧ t.read x ≤ b) ∧ c ≤ y.bits.toNat ∧ y.bits.toNat ≤ d)
    (width : d < t.width)
    (ac : t.fits (a * 2 ^ c)) (ad : t.fits (a * 2 ^ d)) (bc : t.fits (b * 2 ^ c)) (bd : t.fits (b * 2 ^ d)) :
    Permits (.excludes .panic "IntegerOverflow") (arithmetic .left t x y) := by
  have h : y.bits.toNat < t.width := by omega
  have hh : ¬ y.bits.toNat ≥ t.width := by omega
  simp [arithmetic, hh, Nat.mod_eq_of_lt h]
  apply checkedSafe
  change t.fits (t.read x * 2 ^ y.bits.toNat)
  exact fitProduct ⟨bounds.1, monotoneTwo bounds.2.1, monotoneTwo bounds.2.2⟩ ac ad bc bd

def observeConditions (p : Program) (sites : Nat)
    (cases : Array (Nat × Array Value)) : IO UInt32 := do
  let mut seen := Array.replicate (sites + 1) (0 : UInt8)
  for (id, args) in cases do
    if !accepts p id args then return 2
    let execution := run p id args successfulWrites 65536
    if execution.result.isNone then return 3
    for event in execution.world.observations do
      let result : Option UInt8 := match event with
        | .check _ cause => some (if cause.outcome.tag == Tag.ok then 1 else 2)
        | .clause _ ghost vars original =>
          let trial := invoke p successfulWrites 65536 ghost vars original {}
          trial.result.map fun out =>
            if trial.world.unmet then 4 else if out == Outcome.ok (truth true) then 1 else 2
      let some outcome := result | return 3
      let some previous := seen[event.site]? | return 2
      seen := seen.setIfInBounds event.site (previous ||| outcome)
  let stdout ← IO.getStdout
  stdout.write ⟨utf8 "Quicksand observations 2\n" ++ seen⟩
  return 0

theorem linearCut {a b r s x y : Int} (left : a ≤ r) (right : b ≤ s) (p q k : Int)
    (hp : 0 ≤ p) (hq : 0 ≤ q) (hk : 0 < k)
    (factor : p * a + q * b = k * x) (cut : p * r + q * s < k * (y + 1)) : x ≤ y := by
  have lo := Int.mul_le_mul_of_nonneg_left left hp
  have hi := Int.mul_le_mul_of_nonneg_left right hq
  by_cases h : x ≤ y
  · exact h
  have larger := Int.mul_le_mul_of_nonneg_left (show y + 1 ≤ x by omega) (show 0 ≤ k by omega)
  omega

end Quicksand
