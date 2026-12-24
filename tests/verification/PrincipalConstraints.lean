import Std

namespace Quicksand.PrincipalConstraints

/-- An abstract representation constraint. This part of the model needs
only transitivity of subtyping, not the particular scalar/record language. -/
structure Edge where
  lower : Nat
  upper : Nat
  deriving DecidableEq

def Satisfies {α : Type} (sub : α → α → Prop) (value : Nat → α)
    (edges : List Edge) : Prop :=
  ∀ e, e ∈ edges → sub (value e.lower) (value e.upper)

/-- Flattening a private accumulator of return alternatives eliminates an
intermediate existential variable without changing its possible upper bounds.
This model uses only reflexivity and transitivity, not a concrete layout. -/
def UpperBound {α : Type} (sub : α → α → Prop) (alternatives : List α) (result : α) : Prop :=
  ∀ a, a ∈ alternatives → sub a result

theorem flatReturnJoin {α : Type} {sub : α → α → Prop}
    (refl : ∀ a, sub a a) (trans : ∀ a b c, sub a b → sub b c → sub a c)
    (left right : List α) (result : α) :
    (∃ intermediate, UpperBound sub left intermediate ∧ sub intermediate result ∧
       UpperBound sub right result) ↔ UpperBound sub (left ++ right) result := by
  constructor
  · rintro ⟨intermediate, before, through, after⟩ a ha
    rcases List.mem_append.mp ha with h | h
    · exact trans a intermediate result (before a h) through
    · exact after a h
  · intro flat
    refine ⟨result, ?_, refl result, ?_⟩
    · intro a ha
      exact flat a (List.mem_append.mpr (Or.inl ha))
    · intro a ha
      exact flat a (List.mem_append.mpr (Or.inr ha))

/-- The two worklist propagation directions in solve_type_edges compose
an incoming and outgoing edge only through a variable. -/
inductive Derived (isVariable : Nat → Prop) (original : List Edge) : Edge → Prop
  | input {edge} : edge ∈ original → Derived isVariable original edge
  | through {a m b} : isVariable m →
      Derived isVariable original ⟨a, m⟩ →
      Derived isVariable original ⟨m, b⟩ →
      Derived isVariable original ⟨a, b⟩

/-- Every constraint admitted by these propagation rules holds in every
solution of the original constraints. This is not a proof of solver
termination, shape decomposition, type completeness or C refinement. -/
theorem derivedSound {α : Type} {sub : α → α → Prop} {value : Nat → α}
    {original : List Edge} {isVariable : Nat → Prop} {edge : Edge}
    (transitive : ∀ a b c, sub a b → sub b c → sub a c)
    (initial : Satisfies sub value original)
    (derivation : Derived isVariable original edge) :
    sub (value edge.lower) (value edge.upper) := by
  induction derivation with
  | input found => exact initial _ found
  | through _ _ _ left right => exact transitive _ _ _ left right

/-- The worklist's intended fixed point: a graph closed under composition
through an intermediate variable contains every derivable edge. The
actual C worklist must still be proved to establish this predicate before
one can claim compiler-solver completeness. -/
def Closed (isVariable : Nat → Prop) (edges : List Edge) : Prop :=
  ∀ a m b, isVariable m → Edge.mk a m ∈ edges → Edge.mk m b ∈ edges →
    Edge.mk a b ∈ edges

theorem closedContainsDerived {isVariable : Nat → Prop} {original edges : List Edge}
    {edge : Edge} (includes : ∀ e, e ∈ original → e ∈ edges)
    (closed : Closed isVariable edges) (derivation : Derived isVariable original edge) :
    edge ∈ edges := by
  induction derivation with
  | input found => exact includes _ found
  | through middle _ _ left right => exact closed _ _ _ middle left right

def admit (edges : List Edge) (edge : Edge) : List Edge :=
  if edge ∈ edges then edges else edge :: edges

theorem admitMembership (edges : List Edge) (edge query : Edge) :
    query ∈ admit edges edge ↔ query = edge ∨ query ∈ edges := by
  unfold admit
  split
  · rename_i present
    constructor
    · exact Or.inr
    · intro h
      rcases h with rfl | old
      · exact present
      · exact old
  · simp

theorem duplicateIdempotence (edges : List Edge) (edge : Edge) :
    admit (admit edges edge) edge = admit edges edge := by
  unfold admit
  split <;> simp_all

theorem admitDerivedPreserves {α : Type} {sub : α → α → Prop} {value : Nat → α}
    {original edges : List Edge} {isVariable : Nat → Prop} {edge : Edge}
    (transitive : ∀ a b c, sub a b → sub b c → sub a c)
    (initial : Satisfies sub value original)
    (already : Satisfies sub value edges) (derivation : Derived isVariable original edge) :
    Satisfies sub value (admit edges edge) := by
  intro query found
  rcases (admitMembership edges edge query).mp found with rfl | old
  · exact derivedSound transitive initial derivation
  · exact already _ old

/-- Each legal term ID selects one of eight words and one bit. The C
harness separately checks the actual production mark/check operations. -/
theorem seenIndex (upper : Nat) (bound : upper < 512) :
    upper / 64 < 8 ∧ upper % 64 < 64 ∧ upper / 64 * 64 + upper % 64 = upper := by omega

theorem seenNoAlias (a b : Nat) (word : a / 64 = b / 64) (bit : a % 64 = b % 64) :
    a = b := by omega

/-- With a mandatory positional packet and one spread of unknown arity,
the count determined from the argument positions is unique. -/
theorem positionalSpreadArity (visible before after count : Nat)
    (fits : before + after ≤ visible) :
    before + count + after = visible ↔ count = visible - before - after := by omega

theorem positionalSpreadDisjoint (visible before after index : Nat)
    (fits : before + after ≤ visible) (inside : index < visible - before - after) :
    before ≤ before + index ∧ before + index < visible - after := by omega

/-- Exact dimension equality is conserved by the same variable-edge
propagation relation used for representation constraints. -/
theorem derivedDimensionAgreement {value : Nat → Nat} {isVariable : Nat → Prop}
    {original : List Edge} {edge : Edge}
    (initial : Satisfies Eq value original)
    (derivation : Derived isVariable original edge) :
    value edge.lower = value edge.upper :=
  derivedSound (fun _ _ _ h k => h.trans k) initial derivation

def dimensionEncoding (value : Nat) : Nat := 2147483648 + value

theorem dimensionEncodingInjective (a b : Nat)
    (same : dimensionEncoding a = dimensionEncoding b) : a = b := by
  unfold dimensionEncoding at same
  omega

theorem dimensionEncodingRange (n : Nat) (positive : 0 < n) (bounded : n ≤ 2147483647) :
    2147483648 < dimensionEncoding n ∧ dimensionEncoding n < 4294967296 := by
  unfold dimensionEncoding
  omega

/-- A fixed input is accepted either from an exact static size fact or
after an equality guard at the call boundary. A failed guard is not a
successful argument transfer. This is the logical contract, not yet a
refinement proof of the emitted guard. -/
inductive FixedInput (expected : Nat) : Nat → Prop
  | staticallyKnown : FixedInput expected expected
  | guarded {actual : Nat} : actual = expected → FixedInput expected actual

theorem fixedInputSound {actual expected : Nat}
    (accepted : FixedInput expected actual) : actual = expected := by
  cases accepted with
  | staticallyKnown => rfl
  | guarded equality => exact equality

/-- A fixed text capacity is an upper bound on length, not an exact
length. An implicit conversion from a smaller storage capacity needs
no runtime length guard, whereas a larger capacity does not suffice.
The guard is valid for every length consistent with the input storage. -/
theorem textCapacityGuardOmission (length source target : Nat)
    (validLength : length ≤ source) (fits : source ≤ target) :
    length ≤ target := Nat.le_trans validLength fits

theorem textCapacityGuardNecessary (source target : Nat) :
    (∀ length, length ≤ source → length ≤ target) ↔ source ≤ target := by
  constructor
  · intro h
    exact h source (Nat.le_refl source)
  · intro h length bound
    exact Nat.le_trans bound h

/-- A positive known source capacity is sufficient for a zero-padded
byte array with one extra unit. The checked dimension computation must
first establish that addition fits the source integer representation. -/
theorem paddedTextFits (length capacity : Nat) (valid : length ≤ capacity)
    (fits : capacity + 1 ≤ 2147483647) :
    length ≤ capacity + 1 ∧ 0 < capacity + 1 ∧ capacity + 1 ≤ 2147483647 := by
  omega

/-- Exact fixed lengths computed from a dimension agree with a
separately established literal cardinality only when both equalities
are satisfied. -/
theorem computedDimensionAgreement (n computed actual : Nat)
    (evaluation : computed = n * 2) (witness : actual = computed) :
    actual = n * 2 := by omega

/-- A callable instantiation shares the lexical capture suffix, while
its formal type variables occupy separately allocated ranges. This is
the abstract environment obligation for the concrete instantiator. -/
def callableEnvironment (formals captures : List Nat) : List Nat :=
  formals ++ captures

theorem callableCaptureSuffix (formals captures : List Nat) :
    (callableEnvironment formals captures).drop formals.length = captures := by
  simp [callableEnvironment]

theorem callableFormalDisjoint (base count next i j : Nat)
    (inside : i < count) (fresh : base + count ≤ next) :
    base + i < next + j := by omega

/-- An effect row is only eligible to close when every variable lower
alternative has at least one arrow bound. With a saturated graph this also
rules out a missing origin hidden behind a chain of parameter forwarding.
The theorem is conditional on the actual worklist establishing closure. -/
def ArrowGrounded (isArrow : Nat → Prop) (edges : List Edge) (value : Nat) : Prop :=
  ∃ arrow, isArrow arrow ∧ Edge.mk arrow value ∈ edges

def ClosedCall (isVariable isArrow : Nat → Prop) (edges : List Edge) (callee : Nat) : Prop :=
  ArrowGrounded isArrow edges callee ∧
    ∀ lower, isVariable lower → Edge.mk lower callee ∈ edges → ArrowGrounded isArrow edges lower

theorem closedCallGroundsDerived {isVariable isArrow : Nat → Prop}
    {original edges : List Edge} {callee lower : Nat}
    (includes : ∀ e, e ∈ original → e ∈ edges)
    (closed : Closed isVariable edges)
    (call : ClosedCall isVariable isArrow edges callee)
    (alternative : isVariable lower)
    (forwarded : Derived isVariable original ⟨lower, callee⟩) :
    ArrowGrounded isArrow edges lower :=
  call.2 lower alternative (closedContainsDerived includes closed forwarded)

theorem ungroundedForwardKeepsOpen {isVariable isArrow : Nat → Prop}
    {original edges : List Edge} {callee lower : Nat}
    (includes : ∀ e, e ∈ original → e ∈ edges)
    (closed : Closed isVariable edges)
    (alternative : isVariable lower)
    (forwarded : Derived isVariable original ⟨lower, callee⟩)
    (ungrounded : ¬ ArrowGrounded isArrow edges lower) :
    ¬ ClosedCall isVariable isArrow edges callee := by
  intro call
  exact ungrounded (closedCallGroundsDerived includes closed call alternative forwarded)

/-- Abstract binding state for a labelled application. An explicit argument
can replace an earlier named spread but cannot replace another explicit
argument. Constraints are published from the final binding, after each
lexical origin resolves its own parameter positions. -/
structure LabelBinding where
  value : Nat
  fromSpread : Bool
  deriving DecidableEq

def bindLabel (old : Option LabelBinding) (value : Nat) (spread : Bool) :
    Option LabelBinding :=
  match old with
  | none => some ⟨value, spread⟩
  | some previous => if previous.fromSpread then some ⟨value, spread⟩ else none

theorem explicitOverridesSpread (first last : Nat) :
    bindLabel (bindLabel none first true) last false = some ⟨last, false⟩ := rfl

theorem duplicateExplicitRejected (first last : Nat) :
    bindLabel (bindLabel none first false) last false = none := rfl

def writeLabel (slots : Nat → Option LabelBinding) (index : Nat)
    (value : Option LabelBinding) : Nat → Option LabelBinding :=
  fun j => if j = index then value else slots j

theorem distinctLabelWritesCommute (slots : Nat → Option LabelBinding)
    (i j : Nat) (a b : Option LabelBinding) (different : i ≠ j) :
    writeLabel (writeLabel slots i a) j b = writeLabel (writeLabel slots j b) i a := by
  funext k
  by_cases ki : k = i <;> by_cases kj : k = j
  · exact absurd (ki.symm.trans kj) different
  all_goals simp [writeLabel, ki, kj, different, Ne.symm different]

def tupleLabelsAdmit : List (Option Nat) → List (Option Nat) → Bool
  | [], [] => true
  | source :: sources, target :: targets =>
      (target.isNone || source == target) && tupleLabelsAdmit sources targets
  | _, _ => false

theorem namedTupleLabelOrder (source target : List Nat) :
    tupleLabelsAdmit (source.map some) (target.map some) = true ↔ source = target := by
  induction source generalizing target with
  | nil => cases target <;> simp [tupleLabelsAdmit]
  | cons source sources ih =>
      cases target with
      | nil => simp [tupleLabelsAdmit]
      | cons target targets => simp [tupleLabelsAdmit, ih]

theorem namedTupleErasesLabels (names : List Nat) :
    tupleLabelsAdmit (names.map some) (names.map (fun _ => none)) = true := by
  induction names with
  | nil => rfl
  | cons name names ih => simp [tupleLabelsAdmit, ih]

theorem positionalTupleCannotInventLabel (name : Nat) (source target : List (Option Nat)) :
    tupleLabelsAdmit (none :: source) (some name :: target) = false := by
  simp [tupleLabelsAdmit]

def assignedOutputJoin (yes no : Nat → Prop) (yesComplete noComplete : Bool) (output : Nat) : Prop :=
  if yesComplete then no output else if noComplete then yes output else yes output ∧ no output

theorem assignedOutputEveryContinuingBranch (yes no : Nat → Prop)
    (yesComplete noComplete : Bool) (output : Nat)
    (joined : assignedOutputJoin yes no yesComplete noComplete output) :
    (yesComplete = false → yes output) ∧ (noComplete = false → no output) := by
  cases yesComplete <;> cases noComplete <;> simp_all [assignedOutputJoin]

def assignedOutputsAfter (before : Nat → Prop) : List Nat → Nat → Prop
  | [], output => before output
  | destination :: rest, output => destination = output ∨ assignedOutputsAfter before rest output

theorem assignedOutputParallelStore (before : Nat → Prop) (destinations : List Nat) (output : Nat) :
    assignedOutputsAfter before destinations output ↔ before output ∨ output ∈ destinations := by
  induction destinations with
  | nil => simp [assignedOutputsAfter]
  | cons destination rest ih =>
      simp [assignedOutputsAfter, ih, or_assoc, or_left_comm, or_comm, eq_comm]

def assignedOutputOutcome (before target : Nat → Prop) (ok panic : Bool) (output : Nat) : Prop :=
  if panic then before output ∧ ¬ target output else if ok then before output ∨ target output else before output

theorem assignedOutputSuccessfulWrite (before target : Nat → Prop) (output : Nat) :
    assignedOutputOutcome before target true false output ↔ before output ∨ target output := by
  simp [assignedOutputOutcome]

theorem assignedOutputPanicConsumes (before target : Nat → Prop) (output : Nat) :
    assignedOutputOutcome before target false true output ↔ before output ∧ ¬ target output := by
  simp [assignedOutputOutcome]

theorem assignedOutputRecoverableFailure (before target : Nat → Prop) (output : Nat) :
    assignedOutputOutcome before target false false output ↔ before output := by
  simp [assignedOutputOutcome]

def taskSpawnReasons (argument _worker : Nat → Prop) (reason : Nat) : Prop := argument reason

def taskAwaitReasons (before worker handled : Nat → Prop) (reason : Nat) : Prop :=
  before reason ∨ (worker reason ∧ ¬ handled reason)

theorem taskSpawnDoesNotPublishWorkerOutcome (argument worker : Nat → Prop) (reason : Nat) :
    taskSpawnReasons argument worker reason ↔ argument reason := by
  simp [taskSpawnReasons]

theorem taskAwaitPreservesArgumentOutcome (argument worker handled : Nat → Prop) (reason : Nat) :
    argument reason → taskAwaitReasons (taskSpawnReasons argument worker) worker handled reason := by
  intro present
  exact Or.inl present

theorem taskAwaitPublishesOnlyUnhandledWorkerOutcome (argument worker handled : Nat → Prop) (reason : Nat)
    (absent : ¬ argument reason) :
    taskAwaitReasons (taskSpawnReasons argument worker) worker handled reason ↔ worker reason ∧ ¬ handled reason := by
  simp [taskAwaitReasons, taskSpawnReasons, absent]

inductive AdditiveUnitOperation where
  | add | sub | remainder | compare
  deriving DecidableEq

def acceptsPointOperation (operation : AdditiveUnitOperation) (left right same : Bool) : Prop :=
  (left = true ∧ right = true → same = true) ∧
  (operation = .add → ¬ (left = true ∧ right = true)) ∧
  (operation = .sub → ¬ (left = false ∧ right = true)) ∧
  (operation = .remainder → left = false ∧ right = false)

theorem pointDifferenceOfSameOrigin (same : Bool) :
    acceptsPointOperation .sub true true same ↔ same = true := by
  simp [acceptsPointOperation]

theorem additiveDisplacementsAllowed (operation : AdditiveUnitOperation) :
    acceptsPointOperation operation false false false := by
  simp [acceptsPointOperation]

theorem pointAdditionRejectsTwoPoints (same : Bool) :
    ¬ acceptsPointOperation .add true true same := by
  simp [acceptsPointOperation]

theorem pointRemainderRequiresDisplacements (left right same : Bool) :
    acceptsPointOperation .remainder left right same ↔ left = false ∧ right = false := by
  cases left <;> cases right <;> simp [acceptsPointOperation]

def projectBorrow (sourceConst sourceIndex localConst element : Bool) : Bool × Bool :=
  (sourceConst || localConst, sourceIndex || element)

theorem projectedConstCannotBeWeakened (sourceIndex localConst element : Bool) :
    (projectBorrow true sourceIndex localConst element).1 = true := by rfl

theorem projectedIndexCannotBeLost (sourceConst localConst element : Bool) :
    (projectBorrow sourceConst true localConst element).2 = true := by rfl

theorem stableBorrowHasNoExtraQualifiers (sourceConst sourceIndex : Bool) :
    projectBorrow sourceConst sourceIndex false false = (sourceConst, sourceIndex) := by
  cases sourceConst <;> cases sourceIndex <;> rfl

theorem copyFrontierNoLaterDefault (parameter lastDefault omitted : Nat)
    (frontier : lastDefault ≤ parameter) (covered : omitted ≤ lastDefault) :
    omitted ≤ parameter := by omega

theorem copyFrontierNeedsSnapshot (parameter omitted lastDefault : Nat)
    (later : parameter < omitted) (covered : omitted ≤ lastDefault) :
    parameter < lastDefault := by omega

/-- An arrow contract's input is contravariant and its successful result is
covariant. A generic result representation shared with another formal is
exact, so its reverse bound gives equality in the representation order. -/
def ArrowSub {α : Type} (sub : α → α → Prop) (actual expected : α × α) : Prop :=
  sub expected.1 actual.1 ∧ sub actual.2 expected.2

theorem callableApplicationSound {α : Type} {sub : α → α → Prop}
    {actual expected : α × α} {argument : α}
    (transitive : ∀ a b c, sub a b → sub b c → sub a c)
    (view : ArrowSub sub actual expected) (supplied : sub argument expected.1) :
    sub argument actual.1 ∧ sub actual.2 expected.2 :=
  ⟨transitive _ _ _ supplied view.1, view.2⟩

def CallableFieldBound {α κ : Type} (sub : α → α → Prop)
    (label : κ) (signature : α × α) (fields : List (κ × (α × α))) : Prop :=
  ∀ actual, (label, actual) ∈ fields → ArrowSub sub actual signature

theorem callableFieldApplicationFromRow {α κ : Type} {sub : α → α → Prop}
    {label : κ} {signature actual : α × α} {argument : α}
    {rows : List (List (κ × (α × α)))} {fields : List (κ × (α × α))}
    (transitive : ∀ a b c, sub a b → sub b c → sub a c)
    (homogeneous : ∀ row, row ∈ rows → CallableFieldBound sub label signature row)
    (row : fields ∈ rows) (field : (label, actual) ∈ fields)
    (supplied : sub argument signature.1) :
    sub argument actual.1 ∧ sub actual.2 signature.2 :=
  callableApplicationSound transitive (homogeneous fields row actual field) supplied

theorem exactGenericCallableResult {α : Type} {sub : α → α → Prop}
    (antisymmetric : ∀ a b, sub a b → sub b a → a = b)
    (actual expected : α) (covariant : sub actual expected) (exact : sub expected actual) :
    actual = expected := antisymmetric _ _ covariant exact

def CallableListBound {α : Type} (sub : α → α → Prop) (element : α × α) (items : List (α × α)) : Prop :=
  ∀ item, item ∈ items → ArrowSub sub item element

theorem appendCallablePreservesFixedStorage {α : Type} {sub : α → α → Prop} {element next : α × α}
    {items : List (α × α)} (prior : CallableListBound sub element items)
    (compatible : ArrowSub sub next element) : CallableListBound sub element (items ++ [next]) := by
  intro item member
  simp only [List.mem_append, List.mem_singleton] at member
  rcases member with old | rfl
  · exact prior _ old
  · exact compatible

/-- Non-fresh mutable table constraints are invariant in both the key and
item representation. Each open generic position uses the same formal term. -/
theorem mutableGenericTableLayoutExact {α : Type} {sub : α → α → Prop}
    (antisymmetric : ∀ a b, sub a b → sub b a → a = b)
    (keyActual keyFormal itemActual itemFormal : α)
    (keyForward : sub keyActual keyFormal) (keyReverse : sub keyFormal keyActual)
    (itemForward : sub itemActual itemFormal) (itemReverse : sub itemFormal itemActual) :
    keyActual = keyFormal ∧ itemActual = itemFormal :=
  ⟨antisymmetric _ _ keyForward keyReverse, antisymmetric _ _ itemForward itemReverse⟩

/-- Abstract view of the established-layout guard: variable and bottom
bounds have already been removed by transitive closure. None denotes an
incompatible non-table or fresh bound. A selected layout must agree with
every remaining lower alternative. -/
def EstablishedTableLayout (layout : Nat) (bounds : List (Option Nat)) : Prop :=
  layout ≠ 0 ∧ some layout ∈ bounds ∧ ∀ lower ∈ bounds, lower = some layout

theorem establishedTableLayoutUnique (bounds : List (Option Nat)) (left right : Nat)
    (a : EstablishedTableLayout left bounds) (b : EstablishedTableLayout right bounds) :
    left = right := by
  have same := a.2.2 (some right) b.2.1
  exact (Option.some.inj same).symm

theorem establishedTableLayoutRejectsDifferentBound (bounds : List (Option Nat)) (layout other : Nat)
    (distinct : other ≠ layout) :
    ¬ EstablishedTableLayout layout (bounds ++ [some other]) := by
  intro stable
  have same := stable.2.2 (some other) (by simp)
  exact distinct (Option.some.inj same)

theorem establishedTableLayoutRejectsUnknownBound (bounds : List (Option Nat)) (layout : Nat) :
    ¬ EstablishedTableLayout layout (bounds ++ [none]) := by
  intro stable
  have impossible := stable.2.2 none (by simp)
  contradiction

/-- The two-point integrity qualifier lattice. A clean value may enter a
tainted context, but a tainted value may not enter a clean context. -/
def IntegritySub (source target : Bool) : Prop :=
  source = true → target = true

/-- Selection is a computed value: its qualifier is the least upper bound
of both alternative values and the predicate. This is a lattice lemma,
not a refinement proof of the C solver or a rule for statement control flow. -/
theorem conditionalIntegrityJoin (predicate yes no result : Bool) :
    IntegritySub (predicate || yes || no) result ↔
      IntegritySub predicate result ∧ IntegritySub yes result ∧ IntegritySub no result := by
  cases predicate <;> cases yes <;> cases no <;> cases result <;> simp [IntegritySub]

theorem conditionalIntegrityDoesNotEraseTaint (predicate yes no : Bool) :
    IntegritySub predicate (predicate || yes || no) ∧
      IntegritySub yes (predicate || yes || no) ∧
      IntegritySub no (predicate || yes || no) := by
  exact (conditionalIntegrityJoin predicate yes no (predicate || yes || no)).mp (fun h => h)

/-- A partial variant constructor specifies only some invariant arguments
of its nominal union family. A compatible contextual completion must agree
with every supplied argument, regardless of which variant was constructed. -/
def CompletesArguments {α : Type} {n : Nat}
    (supplied : Fin n → Option α) (complete : Fin n → α) : Prop :=
  ∀ i value, supplied i = some value → complete i = value

def CompatibleArguments {α : Type} {n : Nat}
    (left right : Fin n → Option α) : Prop :=
  ∀ i a b, left i = some a → right i = some b → a = b

def JoinArguments {α : Type} {n : Nat}
    (left right : Fin n → Option α) (i : Fin n) : Option α :=
  match left i with
  | some value => some value
  | none => right i

/-- Requiring one nominal representation for the joined value is
exactly compatibility of the supplied positions plus completion of their
merged partial assignment. This finite model does not claim a refinement
proof of the C solver or of default selection. -/
theorem partialVariantJoinCompletion {α : Type} {n : Nat}
    (left right : Fin n → Option α) (complete : Fin n → α) :
    CompletesArguments left complete ∧ CompletesArguments right complete ↔
      CompatibleArguments left right ∧ CompletesArguments (JoinArguments left right) complete := by
  constructor
  · rintro ⟨l, r⟩
    refine ⟨?_, ?_⟩
    · intro i a b ha hb
      exact (l i a ha).symm.trans (r i b hb)
    · intro i value h
      cases hl : left i with
      | none => exact r i value (by simpa [JoinArguments, hl] using h)
      | some a => exact l i value (by simpa [JoinArguments, hl] using h)
  · rintro ⟨compatible, joined⟩
    constructor
    · intro i a ha
      exact joined i a (by simp [JoinArguments, ha])
    · intro i b hb
      cases hl : left i with
      | none => exact joined i b (by simp [JoinArguments, hl, hb])
      | some a =>
        have eq := compatible i a b hl hb
        exact (joined i a (by simp [JoinArguments, hl])).trans eq

/-- A worker handle's nominal identity includes the specialized function,
argument layout, profile and scope. Its successful result type alone
cannot name that handle. The C compiler checks the solved signature against
the actual interned worker before publishing a principal thread result. -/
structure WorkerSignature (α : Type) where
  function : Nat
  arguments : List α
  result : α
  profile : Nat
  context : Nat
  stackScope : Bool

/-- Exact signature checks select the same worker when the specialization
registry interns each admitted key exactly once. This is a model of the
nominal witness check, not a proof of registry interning or C refinement. -/
theorem checkedThreadWitnessUnique {α : Type} (registry : Nat → WorkerSignature α)
    (interned : ∀ a b, registry a = registry b → a = b)
    (plan : WorkerSignature α) (a b : Nat)
    (first : registry a = plan) (second : registry b = plan) : a = b :=
  interned a b (first.trans second.symm)

theorem differentWorkersNotSameHandle {α : Type} (a b : WorkerSignature α)
    (distinct : a.function ≠ b.function) : a ≠ b := by
  intro same
  exact distinct (congrArg WorkerSignature.function same)

theorem differentWorkerArgumentsNotSameHandle {α : Type} (a b : WorkerSignature α)
    (distinct : a.arguments ≠ b.arguments) : a ≠ b := by
  intro same
  exact distinct (congrArg WorkerSignature.arguments same)

theorem differentWorkerContextsNotSameHandle {α : Type} (a b : WorkerSignature α)
    (distinct : a.context ≠ b.context) : a ≠ b := by
  intro same
  exact distinct (congrArg WorkerSignature.context same)

def WorkerContextMatches (used : List Nat) (actual incoming : Nat → Nat) : Prop :=
  ∀ slot ∈ used, actual slot = incoming slot

theorem checkedWorkerContextsAgree (used : List Nat) (actual left right : Nat → Nat)
    (first : WorkerContextMatches used actual left)
    (second : WorkerContextMatches used actual right) :
    WorkerContextMatches used left right := by
  intro slot member
  exact (first slot member).symm.trans (second slot member)

theorem unusedWorkerBindingDoesNotDistinguish (used : List Nat) (actual incoming : Nat → Nat)
    (slot : Nat) (value : Nat) (unused : slot ∉ used)
    (matched : WorkerContextMatches used actual incoming) :
    WorkerContextMatches used actual (fun j => if j = slot then value else incoming j) := by
  intro j member
  have different : j ≠ slot := by
    intro equal
    exact unused (equal ▸ member)
  simp [different, matched j member]

/-- For one text encoding family the concrete join chooses the larger
encoding rank, preserves taint, and selects the immutable span representation
when either alternative requires one. This describes the closed text
representation choice, not subtyping between arbitrary nominal records. -/
theorem textReceiverJoinLeast
    (leftRank rightRank targetRank : Nat)
    (leftTaint rightTaint targetTaint leftView rightView targetView : Bool) :
    (max leftRank rightRank ≤ targetRank ∧
     IntegritySub (leftTaint || rightTaint) targetTaint ∧
     IntegritySub (leftView || rightView) targetView) ↔
    (leftRank ≤ targetRank ∧ rightRank ≤ targetRank ∧
     IntegritySub leftTaint targetTaint ∧ IntegritySub rightTaint targetTaint ∧
     IntegritySub leftView targetView ∧ IntegritySub rightView targetView) := by
  cases leftTaint <;> cases rightTaint <;> cases targetTaint <;>
    cases leftView <;> cases rightView <;> cases targetView <;>
    simp [IntegritySub, Nat.max_le]

/-- The dependent method signature is instantiated only from the nominal
receiver application's complete argument vector. A second receiver with
different size or type arguments cannot reuse its specialization witness. -/
structure MethodReceiver (α : Type) where
  family : Nat
  arguments : List α

theorem differentMethodReceiversDoNotShareWitness {α : Type}
    (a b : MethodReceiver α) (different : a.arguments ≠ b.arguments) :
    a ≠ b := by
  intro same
  exact different (congrArg MethodReceiver.arguments same)

theorem appliedMethodUsesExactReceiver {α β : Type}
    (receiver : MethodReceiver α) (instantiate : List α → β)
    (bound : List α) (same : bound = receiver.arguments) :
    instantiate bound = instantiate receiver.arguments := by
  rw [same]

end Quicksand.PrincipalConstraints
