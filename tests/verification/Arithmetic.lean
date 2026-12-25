import Std

namespace Quicksand

theorem writeWindow (offset size : Nat) :
    4 ≤ size ∧ offset ≤ size - 4 ↔ offset + 4 ≤ size := by
  omega

theorem bufferedOutput (capacity used incoming : Nat) :
    used ≤ capacity ∧ incoming ≤ capacity - used ↔ used + incoming ≤ capacity := by
  omega

theorem bufferedOutputByte (capacity used incoming byte : Nat)
    (fits : used + incoming ≤ capacity) (index : byte < incoming) :
    used + byte < capacity := by
  omega

theorem contiguousSliceBounds (length first stop : Nat)
    (firstBound : first ≤ length) (stopBound : stop ≤ length) :
    first + (stop - first) ≤ length := by
  omega

theorem typedSliceByteBounds (length first count offset width : Nat)
    (inside : first + count ≤ length) :
    offset + first * width + count * width ≤ offset + length * width := by
  rw [Nat.add_assoc, ← Nat.add_mul]
  exact Nat.add_le_add_left (Nat.mul_le_mul_right width inside) offset

-- Affine addresses remain useful for statically shaped aggregate and
-- vector layouts; this is not a variable-stride language slice model.
theorem forwardAffineAddress (offset stride : Int) (index last : Nat)
    (ordered : index ≤ last) (positive : 0 ≤ stride) :
    offset ≤ offset + (index : Int) * stride ∧
      offset + (index : Int) * stride ≤ offset + (last : Int) * stride := by
  have lower : 0 ≤ (index : Int) * stride := Int.mul_nonneg (by omega) positive
  have upper := Int.mul_le_mul_of_nonneg_right (show (index : Int) ≤ (last : Int) by omega) positive
  omega

theorem reverseAffineAddress (offset stride : Int) (index last : Nat)
    (ordered : index ≤ last) (negative : stride ≤ 0) :
    offset + (last : Int) * stride ≤ offset + (index : Int) * stride ∧
      offset + (index : Int) * stride ≤ offset := by
  have upper : (index : Int) * stride ≤ 0 := Int.mul_nonpos_of_nonneg_of_nonpos (by omega) negative
  have lower := Int.mul_le_mul_of_nonpos_right (show (index : Int) ≤ (last : Int) by omega) negative
  omega

theorem composedAffineAddress (offset first index step stride : Int) :
    offset + (first + index * step) * stride =
      offset + first * stride + index * (step * stride) := by
  simp [Int.add_mul, Int.mul_assoc, Int.add_assoc]

theorem displacementRange (origin target : Nat) :
    (if target ≥ origin then target - origin ≤ 2147483647 else origin - target ≤ 2147483648) ↔
      -2147483648 ≤ (target : Int) - origin ∧ (target : Int) - origin ≤ 2147483647 := by
  split <;> omega

def encode32 (delta : Int) : Int :=
  if delta < 0 then delta + 4294967296 else delta

def decode32 (bits : Int) : Int :=
  if bits > 2147483647 then bits - 4294967296 else bits

def littleEndian32 (bits : Int) : Int :=
  bits % 256 + 256 * (bits / 256 % 256) + 65536 * (bits / 65536 % 256) +
    16777216 * (bits / 16777216 % 256)

theorem bytesRoundTrip (bits : Int) (lo : 0 ≤ bits) (hi : bits < 4294967296) :
    littleEndian32 bits = bits := by
  unfold littleEndian32
  omega

theorem relativeRoundTrip (origin target : Int)
    (lo : -2147483648 ≤ target - origin) (hi : target - origin ≤ 2147483647) :
    origin + decode32 (littleEndian32 (encode32 (target - origin))) = target := by
  have range : 0 ≤ encode32 (target - origin) ∧ encode32 (target - origin) < 4294967296 := by
    unfold encode32
    split <;> omega
  rw [bytesRoundTrip _ range.1 range.2]
  unfold decode32 encode32
  split <;> split <;> omega

theorem pageRoundUp (n : Nat) :
    n ≤ (n + 4095) / 4096 * 4096 ∧ (n + 4095) / 4096 * 4096 < n + 4096 := by
  omega

theorem directAllocation (payload header : Nat) (hp : payload ≤ 268435456)
    (hh : header = 8 ∨ header = 24) :
    let bytes := payload + 8 + header
    let capacity := (bytes + 4095) / 4096 * 4096
    bytes ≤ capacity ∧ capacity < bytes + 4096 ∧ capacity ≤ 268439552 ∧ capacity % 4096 = 0 := by
  dsimp
  omega

abbrev correction (a b r : Int) : Prop :=
  r ≠ 0 ∧ ((a < 0 ∧ b > 0) ∨ (a ≥ 0 ∧ b < 0))

theorem floordiv (a b q r : Int) (quotient : a = b * q + r)
    (magnitude : (-b < r ∧ r < b) ∨ (b < r ∧ r < -b))
    (sign : (a < 0 ∧ r ≤ 0) ∨ (a ≥ 0 ∧ r ≥ 0)) :
    let result := if correction a b r then q - 1 else q
    let rest := if correction a b r then r + b else r
    a = b * result + rest ∧ ((0 ≤ rest ∧ rest < b) ∨ (b < rest ∧ rest ≤ 0)) := by
  dsimp
  unfold correction
  split
  · rw [Int.mul_sub, Int.mul_one]
    omega
  · omega

theorem inclusiveRangeSuccessor (minimum cursor endpoint maximum : Int)
    (lower : minimum ≤ cursor) (upper : endpoint ≤ maximum)
    (advancing : cursor < endpoint) :
    minimum ≤ cursor + 1 ∧ cursor + 1 ≤ endpoint ∧ cursor + 1 ≤ maximum ∧
    endpoint - (cursor + 1) < endpoint - cursor := by
  omega

theorem inclusiveRangeTerminal (cursor endpoint : Int)
    (active : cursor ≤ endpoint) (terminal : ¬ cursor < endpoint) :
    cursor = endpoint := by
  omega

def wholeSlotOffset (generic index : Nat) : Nat :=
  generic * 32 + index * 8

theorem wholeSlotsDisjoint (generic left right : Nat) (order : left < right) :
    wholeSlotOffset generic left + 8 ≤ wholeSlotOffset generic right := by
  unfold wholeSlotOffset
  omega

theorem genericSlotsBeforeWhole (generic index whole : Nat) (bound : index < generic) :
    index * 32 + 32 ≤ wholeSlotOffset generic whole := by
  unfold wholeSlotOffset
  omega

theorem wholeSlotWithinFrame (generic count index : Nat) (bound : index < count) :
    wholeSlotOffset generic index + 8 ≤ wholeSlotOffset generic count := by
  exact wholeSlotsDisjoint generic index count bound

theorem wholeFrameZeroWords (generic count : Nat) :
    wholeSlotOffset generic count / 8 * 8 = wholeSlotOffset generic count := by
  unfold wholeSlotOffset
  omega

theorem wholeFrameNoLarger (generic count : Nat) :
    wholeSlotOffset generic count ≤ (generic + count) * 32 := by
  unfold wholeSlotOffset
  omega

def alignedScalarFrame (used alignment : Nat) : Nat :=
  ((used + alignment + 15) / 16) * 16 - alignment

theorem scalarAbiClassesDisjoint (gp fp stack : Nat) (gpBound : gp < 16) (fpBound : fp < 8) :
    gp < 16 + fp ∧ 16 + fp < 24 + stack := by
  omega

theorem scalarStackArgumentsDisjoint (i j : Nat) (order : i < j) :
    i * 8 + 8 ≤ j * 8 := by
  omega

theorem scalarOutgoingBounds (words index : Nat) (bound : index < words) :
    index * 8 + 8 ≤ ((words * 8 + 15) / 16) * 16 := by
  omega

def compactCallFrame (spills saved : Nat) : Nat :=
  ((spills * 8 + 23) / 16) * 16 + 8 * (3 + saved) + 128

theorem compactCallBounds (actual spills saved alignment pushes : Nat)
    (spillBound : actual ≤ spills) (alignmentBound : alignment ≤ 8)
    (pushBound : pushes ≤ 3 + saved) :
    alignedScalarFrame (actual * 8) alignment + 8 * pushes + 128 ≤ compactCallFrame spills saved := by
  unfold alignedScalarFrame compactCallFrame
  omega

def packedSlotOffset (generic whole packed : Nat) : Nat :=
  wholeSlotOffset generic (whole + 2 * packed)

theorem packedSlotDisjoint (generic whole i j : Nat) (order : i < j) :
    packedSlotOffset generic whole i + 16 ≤ packedSlotOffset generic whole j := by
  unfold packedSlotOffset wholeSlotOffset
  omega

theorem packedSlotAfterWhole (generic whole i : Nat) :
    wholeSlotOffset generic whole ≤ packedSlotOffset generic whole i := by
  unfold packedSlotOffset wholeSlotOffset
  omega

theorem descriptorFreeWholeStartsAtZero (count : Nat) :
    wholeSlotOffset 0 count = count * 8 := by
  simp [wholeSlotOffset]

theorem omitDummySlot (count : Nat) :
    wholeSlotOffset 1 count = wholeSlotOffset 0 count + 32 := by
  unfold wholeSlotOffset
  omega

theorem descriptorFreeSpillsDisjoint (owned left right : Nat) (order : left < right) :
    wholeSlotOffset 0 owned + left * 8 + 8 ≤ wholeSlotOffset 0 owned + right * 8 := by
  omega

def wholeOwnerContribution (owner : Nat) (slot : Option Nat) : Nat :=
  if slot = some owner then 1 else 0

theorem wholeCopyReferences (owner : Nat) (source destination : Option Nat) :
    wholeOwnerContribution owner source + wholeOwnerContribution owner destination +
      wholeOwnerContribution owner source - wholeOwnerContribution owner destination =
    wholeOwnerContribution owner source + wholeOwnerContribution owner source := by
  omega

theorem wholeMoveReferences (owner : Nat) (source destination : Option Nat) :
    wholeOwnerContribution owner source + wholeOwnerContribution owner destination -
      wholeOwnerContribution owner destination =
    wholeOwnerContribution owner none + wholeOwnerContribution owner source := by
  simp [wholeOwnerContribution]

theorem sliceLastUseReferenceBalance (owner : Nat) (source destination : Option Nat) :
    wholeOwnerContribution owner source + wholeOwnerContribution owner destination +
      wholeOwnerContribution owner source - wholeOwnerContribution owner destination -
      wholeOwnerContribution owner source =
    wholeOwnerContribution owner source + wholeOwnerContribution owner destination -
      wholeOwnerContribution owner destination := by
  omega

theorem staticTextAfterOwners (generic owned index : Nat) :
    wholeSlotOffset generic owned ≤ wholeSlotOffset generic (owned + index) := by
  unfold wholeSlotOffset
  omega

theorem staticTextWithinFrame (generic owned staticCount index : Nat) (bound : index < staticCount) :
    wholeSlotOffset generic (owned + index) + 8 ≤ wholeSlotOffset generic (owned + staticCount) := by
  unfold wholeSlotOffset
  omega

theorem wholeCombinedLengthBound (maximum first second : Nat)
    (firstBound : first ≤ maximum) (secondBound : second ≤ maximum - first) :
    first + second ≤ maximum := by
  omega

theorem wholeAppendWithinDestination (old added index : Nat) (bound : index < added) :
    old + index < old + added := by
  omega

theorem wholeSelfAppendDisjoint (length source destination : Nat) (sourceBound : source < length) :
    source < length + destination := by
  omega

structure CaughtOutcome where
  tag : Nat
  reason : Nat
  primaryOwner : Bool
  secondaryOwner : Bool

def discardCaught (outcome : CaughtOutcome) : CaughtOutcome × Nat :=
  (⟨0, 0, false, false⟩,
    (if outcome.primaryOwner then 1 else 0) + (if outcome.secondaryOwner then 1 else 0))

theorem discardCaughtResets (outcome : CaughtOutcome) :
    (discardCaught outcome).1.tag = 0 ∧ (discardCaught outcome).1.reason = 0 ∧
    (discardCaught outcome).1.primaryOwner = false ∧ (discardCaught outcome).1.secondaryOwner = false := by
  simp [discardCaught]

theorem discardCaughtOwnerBound (outcome : CaughtOutcome) :
    (discardCaught outcome).2 ≤ 2 := by
  cases outcome with
  | mk tag reason primary secondary =>
    cases primary <;> cases secondary <;> simp [discardCaught]

theorem wholeSuffixRange (length count : Nat) (bound : count ≤ length) :
    length - count + count = length := by
  omega

theorem wholeSuffixByte (length count index : Nat)
    (bound : count ≤ length) (byteBound : index < count) :
    length - count + index < length := by
  omega

def dynamicSliceSlotOffset (generic whole packed index : Nat) : Nat :=
  packedSlotOffset generic whole packed + 24 * index

theorem dynamicSlicesAfterPacked (generic whole packed index : Nat) :
    packedSlotOffset generic whole packed ≤ dynamicSliceSlotOffset generic whole packed index := by
  unfold dynamicSliceSlotOffset
  omega

theorem dynamicSliceSlotsDisjoint (generic whole packed i j : Nat) (ordered : i < j) :
    dynamicSliceSlotOffset generic whole packed i + 24 ≤ dynamicSliceSlotOffset generic whole packed j := by
  unfold dynamicSliceSlotOffset
  omega

theorem dynamicSliceSlotWithinFrame (generic whole packed count index : Nat) (bound : index < count) :
    dynamicSliceSlotOffset generic whole packed index + 24 ≤ dynamicSliceSlotOffset generic whole packed count := by
  unfold dynamicSliceSlotOffset
  omega

theorem searchMatchByteWithinText (length count start index : Nat)
    (fits : start + count ≤ length) (inside : index < count) :
    start + index < length := by
  omega

theorem searchNonoverlappingAdvance (length count start : Nat)
    (nonempty : 0 < count) (fits : start + count ≤ length) :
    start < start + count ∧ start + count ≤ length := by
  omega

theorem searchEmptyPatternCount (length maximum : Nat) (bounded : length ≤ maximum) :
    length + 1 ≤ maximum + 1 := by
  omega

theorem scalarInsertionTail (length index width : Nat) (bound : index ≤ length) :
    index * width + width + (length - index) * width = (length + 1) * width := by
  have h : index + (length - index) = length := by omega
  calc
    index * width + width + (length - index) * width =
        (index + (length - index)) * width + width := by rw [Nat.add_mul]; omega
    _ = length * width + width := by rw [h]
    _ = (length + 1) * width := by simp [Nat.add_mul]

theorem scalarRemovalTail (length index width : Nat) (bound : index < length) :
    index * width + (length - index - 1) * width = (length - 1) * width := by
  have h : index + (length - index - 1) = length - 1 := by omega
  rw [← Nat.add_mul, h]

theorem scalarSelfExtensionDisjoint (length width index : Nat) (source : index < length) :
    index * width + width ≤ length * width := by
  have h : index + 1 ≤ length := by omega
  have product := Nat.mul_le_mul_right width h
  simpa [Nat.add_mul] using product

theorem scalarExtensionTailWithin (length added width index : Nat) (source : index < added) :
    (length + index) * width + width ≤ (length + added) * width := by
  have h : length + index + 1 ≤ length + added := by omega
  have product := Nat.mul_le_mul_right width h
  simpa [Nat.add_mul, Nat.add_assoc] using product


theorem argumentSpanRelative (prior fields index : Nat)
    (lower : prior ≤ index) (upper : index < prior + fields) :
    index - prior < fields ∧ prior + (index - prior) = index := by
  omega

theorem argumentSpanSkip (prior fields remaining index : Nat)
    (lower : prior + fields ≤ index)
    (upper : index < prior + fields + remaining) :
    (index - prior) - fields = index - (prior + fields) ∧
      index - (prior + fields) < remaining := by
  omega


theorem aggregateResultWord (offset width index : Nat)
    (fits : offset + width ≤ 16) (inside : index < width)
    (oneWord : offset / 8 = (offset + width - 1) / 8) :
    offset + index < 16 ∧ (offset + index) / 8 = offset / 8 := by
  omega

theorem aggregateResultShift (offset width : Nat)
    (oneWord : offset / 8 = (offset + width - 1) / 8) :
    offset % 8 * 8 + width * 8 ≤ 64 := by
  omega


theorem memoryResultDisjoint (outgoing start bytes reserved offset width : Nat)
    (argumentBound : outgoing ≤ start) (sizeBound : bytes ≤ reserved)
    (fieldBound : offset + width ≤ bytes) :
    outgoing ≤ start + offset ∧ start + offset + width ≤ start + reserved := by
  omega


theorem typedArgumentPacketDisjoint (count i j reserved : Nat)
    (bound : count * 8 ≤ reserved) (ordered : i < j) (inside : j < count) :
    8 * i + 8 ≤ 8 * j ∧ 8 * j + 8 ≤ reserved := by
  omega


theorem wholeTextArgumentHeader (header headerBytes : Nat) :
    header + headerBytes - headerBytes = header := by
  omega


def checkedJoinLength (limit : Nat) : Nat → List Nat → Option Nat
  | length, [] => some length
  | length, part :: rest =>
    if length ≤ limit ∧ part ≤ limit - length then checkedJoinLength limit (length + part) rest
    else none

theorem checkedJoinLength_correct (limit length : Nat) (parts : List Nat)
    (startBound : length ≤ limit) :
    checkedJoinLength limit length parts =
      if length + parts.sum ≤ limit then some (length + parts.sum) else none := by
  induction parts generalizing length with
  | nil => simp [checkedJoinLength, startBound]
  | cons part rest ih =>
    by_cases step : length ≤ limit ∧ part ≤ limit - length
    · have nextBound : length + part ≤ limit := by omega
      simp only [checkedJoinLength, if_pos step, List.sum_cons]
      rw [ih (length + part) nextBound]
      rw [Nat.add_assoc] <;> rfl
    · have exceeds : ¬ length + (part + rest.sum) ≤ limit := by omega
      simp [checkedJoinLength, step, exceeds]

theorem wholeTextJoinCopyWithin (start part rest total index : Nat)
    (length : start + part + rest = total) (inside : index < part) :
    start + index < total := by omega

theorem localArgumentPacketRegionsDisjoint (base firstCount index nextIndex : Nat)
    (inFirst : index < firstCount) :
    base + index * 8 + 8 ≤ base + firstCount * 8 + nextIndex * 8 := by omega
theorem argumentLayoutNodesWithin (index count : Nat) (inside : index < count) :
    2 * index < 2 * count ∧ 2 * index + 1 < 2 * count := by omega

theorem argumentLayoutNodesDisjoint (left right : Nat) (distinct : left ≠ right) :
    2 * left ≠ 2 * right ∧ 2 * left + 1 ≠ 2 * right + 1 ∧ 2 * left ≠ 2 * right + 1 := by omega

theorem variableArgumentPacketAdjacent (index pairs : Nat) (pair : Bool) :
    (index + pairs) * 8 + (if pair then 16 else 8) =
    (index + 1 + pairs + (if pair then 1 else 0)) * 8 := by
  cases pair <;> simp <;> omega

theorem contiguousSliceCountBounds (first last length : Nat)
    (startBound : first ≤ length) (endBound : last ≤ length) :
    first + (last - first) ≤ length := by
  omega

theorem contiguousSliceElement (first last length index width : Nat)
    (endBound : last ≤ length)
    (inSlice : index < last - first) :
    (first + index + 1) * width ≤ length * width := by
  have position : first + index + 1 ≤ length := by omega
  exact Nat.mul_le_mul_right width position

theorem borrowedContiguousSpanAccess (owner header offset first index count length width : Nat)
    (window : first + count ≤ length) (inside : index < count) :
    (owner + header + offset + first * width) + index * width + width =
      owner + header + offset + (first + index + 1) * width ∧
    (owner + header + offset + first * width) + index * width + width ≤
      owner + header + offset + length * width := by
  constructor
  · simp [Nat.add_mul, Nat.add_assoc]
  · have bound : first + index + 1 ≤ length := by omega
    have scaled := Nat.mul_le_mul_right width bound
    simp only [Nat.add_mul, Nat.one_mul] at scaled
    omega

theorem nativeTextRelativeIndex (length index : Int)
    (bounded : 0 ≤ length ∧ length ≤ 2147483647)
    (literal : -9223372036854775808 ≤ index ∧ index < 0) :
    -9223372036854775808 ≤ length + index ∧ length + index < 9223372036854775808 := by
  omega

theorem nativeTextUnsignedIndex (length index : Int)
    (bounded : 0 ≤ length ∧ length ≤ 2147483647)
    (signed : -9223372036854775808 ≤ index ∧ index < 9223372036854775808) :
    index % 18446744073709551616 < length ↔ 0 ≤ index ∧ index < length := by
  omega

theorem nativeTextCursorStep (base units index width : Nat)
    (encoding : width = 1 ∨ width = 2)
    (inside : index < units)
    (addressBound : base + units * width < 18446744073709551616) :
    base + index * width < base + units * width ∧
    base + index * width + width ≤ base + units * width ∧
    base + index * width + width < 18446744073709551616 ∧
    base + index * width + width = base + (index + 1) * width := by
  rcases encoding with h | h <;> subst width <;> omega

theorem nativeFormatPacketStep (words width parts : Nat)
    (previous : words ≤ 2 * parts) (partWidth : width ≤ 2) :
    words + width ≤ 2 * (parts + 1) := by
  omega

theorem ownedTextNestedSliceBounds (capacity offset length first count next result : Nat)
    (base : offset + length ≤ capacity) (outer : first + count ≤ length)
    (inner : next + result ≤ count) :
    offset + first + next + result ≤ capacity := by
  omega

theorem ownedTextEmptySliceOffset (capacity offset length : Nat)
    (base : offset + length ≤ capacity) : offset + 0 ≤ capacity := by
  omega

theorem borrowedPacketOwnerOutsideWrite (first count owner : Nat) :
    (0 < first ∧ first ≤ owner ∧ owner - first < count) ↔
    (0 < first ∧ first ≤ owner ∧ owner < first + count) := by omega

theorem readOnlyBorrowedCopiesPreserveReferenceBalance (live copies : Nat) :
    live + copies - copies = live := by omega

-- Contiguous borrowed subviews carry a pointer and a count. The element
-- width comes from the type, including when subviews are nested.
theorem borrowedSubviewByteAccess (base first index width : Int) :
    (base + first * width) + index * width = base + (first + index) * width := by
  simp [Int.add_mul, Int.add_assoc]

theorem borrowedNestedSubviewByteAccess (base first next index width : Int) :
    ((base + first * width) + next * width) + index * width =
      base + (first + next + index) * width := by
  simp [Int.add_mul, Int.add_assoc]

theorem textSpanJoinRebasedAliasWithin (base before after offset count index : Nat)
    (preserved : before ≤ after) (sourceWithin : offset + count ≤ before) (inside : index < count) :
    base + offset + index < base + after := by omega

theorem nativeTextAllocation64 (length width : Nat)
    (bounded : length ≤ 2147483647) (unitWidth : width = 1 ∨ width = 2) :
    8 + (length + 1) * width < 2 ^ 64 := by
  rcases unitWidth with rfl | rfl <;> omega

theorem nativeTextTerminator (length width byte : Nat)
    (unitWidth : width = 1 ∨ width = 2) (within : byte < width) :
    8 + length * width + byte < 8 + (length + 1) * width := by
  rcases unitWidth with rfl | rfl <;> omega

theorem wideAffixByteBounds (length count offset : Nat)
    (inside : offset + count ≤ length) : 2 * offset + 2 * count ≤ 2 * length := by omega

theorem wideTextViewOffset (offset first count length : Nat)
    (inside : first + count ≤ length) :
    offset + 2 * first + 2 * count ≤ offset + 2 * length := by omega

-- A Unicode case mapping emits at most three scalars; each UTF-8
-- encoded scalar occupies at most four bytes. The UTF-16 bound is tighter.
theorem caseConversionCountStep (position consumed produced emitted : Nat)
    (previous : produced ≤ 12 * position) (nonzero : 0 < consumed) (mapped : emitted ≤ 12) :
    produced + emitted ≤ 12 * (position + consumed) := by omega

theorem caseConversionCount64 (input output : Nat)
    (bounded : input ≤ 2147483647) (expansion : output ≤ 12 * input) :
    output < 2 ^ 64 := by omega

-- Progress of a validated scalar or ASCII run, assuming that the
-- decoder/scan has established the returned width and bounds.
theorem nativeValidationProgress (position length decoded : Nat)
    (remaining : decoded ≤ length - position) (inside : position < length)
    (nonzero : 0 < decoded) :
    position < position + decoded ∧ position + decoded ≤ length := by omega

theorem nativeTrimWindowFits (length start finish : Nat)
    (ordered : start ≤ finish) (within : finish ≤ length) :
    start + (finish - start) ≤ length := by omega

-- With nonoverlapping matches, the original and resulting lengths are
-- the same untouched gaps plus the respective matched/replacement widths.
theorem replacementLength (source gaps count needle replacement : Nat)
    (partition : source = gaps + count * needle) :
    source - count * needle + count * replacement = gaps + count * replacement := by omega

theorem replacementPrefixFits (gaps restGaps matched restMatches replacement : Nat) :
    gaps + matched * replacement ≤
      gaps + matched * replacement + restGaps + restMatches * replacement := by omega

/-- Round direct scalar frame storage up to the existing 16-byte frame
alignment. Both a scalar access and a final full-word zero store fit. -/
theorem fixedFrameRounding (payload : Nat) (fits : payload ≤ 524288) :
    payload ≤ (payload + 15) / 16 * 16 ∧
    (payload + 15) / 16 * 16 < payload + 16 ∧
    (payload + 7) / 8 * 8 ≤ (payload + 15) / 16 * 16 ∧
    (payload + 15) / 16 * 16 ≤ 524288 := by omega

theorem fixedFrameElement (count width index : Nat) (inside : index < count) :
    index * width + width ≤ count * width := by
  have next : index + 1 ≤ count := by omega
  simpa [Nat.add_mul] using Nat.mul_le_mul_right width next

/-- The direct stack charge has exactly the same guard and restoration
as an ordinary default frame. The bound is checked before addition, and
nested charges restore their caller's amount in reverse order. This models
the accounting arithmetic; the generated instructions still need refinement. -/
theorem directStackCharge (used limit budget : Nat)
    (under : used ≤ limit) (fits : budget ≤ limit - used) :
    used + budget ≤ limit ∧ used + budget - budget = used := by omega

theorem nestedStackCharge (used first second limit : Nat)
    (under : used ≤ limit) (outer : first ≤ limit - used)
    (inner : second ≤ limit - (used + first)) :
    used + first + second ≤ limit ∧
    used + first + second - second = used + first ∧
    used + first + second - second - first = used := by omega

/-- Given a sound whole-program frame-path upper bound and an unchanged
default stack ceiling, the existing guard is redundant at every prefix.
This arithmetic lemma does not prove the C graph analysis or startup layout. -/
theorem staticStackGuardRedundant (used frame peak ceiling : Nat)
    (path : used + frame ≤ peak) (fits : peak ≤ ceiling) :
    used ≤ ceiling ∧ frame ≤ ceiling - used := by omega

/-- Redundant native charges can be erased under the same static ceiling
proof: a smaller accounted prefix still satisfies every remaining dynamic
guard, and the retained frame's balanced charge restores its entry amount.
This models arithmetic, not a proof of completeness of the effect audit. -/
theorem omitStaticNativeCharge (accounted omitted frame peak ceiling : Nat)
    (path : accounted + omitted + frame ≤ peak) (fits : peak ≤ ceiling) :
    accounted ≤ ceiling ∧ frame ≤ ceiling - accounted ∧
    accounted + frame - frame = accounted := by omega

/-- The native repetition length check uses a checked 31-bit-by-31-bit
product instead of variable division. This lemma establishes machine width
bounds and the equivalent nonempty reference admission condition. -/
theorem repeatProductFits (units times : Nat)
    (u : units ≤ 2147483647) (t : times ≤ 2147483647) :
    units * times < 2^64 :=
  Nat.lt_of_le_of_lt (Nat.mul_le_mul u t) (by decide)

theorem repeatReferenceCheck (units times maximum : Nat) (nonempty : 0 < units) :
    times ≤ maximum / units ↔ units * times ≤ maximum := by
  rw [Nat.le_div_iff_mul_le nonempty, Nat.mul_comm]

theorem repeatCopyProgress (filled length : Nat)
    (nonempty : 0 < filled) (remaining : filled < length) :
    let count := min (length - filled) filled
    count > 0 ∧ count ≤ filled ∧ filled + count ≤ length := by
  dsimp
  omega


inductive OwnedTextOrigin (seed blocked : Nat → Prop) (edge : Nat → Nat → Prop) : Nat → Prop where
  | establish (node : Nat) (clear : ¬blocked node)
      (defined : seed node ∨ ∃ source, edge source node)
      (dependencies : ∀ source, edge source node → OwnedTextOrigin seed blocked edge source) :
      OwnedTextOrigin seed blocked edge node

theorem ownedTextOriginSound (seed blocked actual : Nat → Prop) (edge : Nat → Nat → Prop)
    (classify : ∀ node, ¬blocked node → (seed node ∨ ∃ source, edge source node) →
      (∀ source, edge source node → actual source) → actual node)
    {node : Nat} (origin : OwnedTextOrigin seed blocked edge node) : actual node := by
  induction origin with
  | establish node clear defined dependencies ih =>
      exact classify node clear defined ih

theorem ownedRepeatRetainBeforeRelease (references : Nat) (live : 0 < references) :
    0 < references + 1 ∧ (references + 1) - 1 = references ∧ 0 < (references + 1) - 1 := by omega

theorem fixedLifetimeSequentialEntry (definition last previous next : Nat)
    (beforeOrAfter : previous < definition ∨ last < previous)
    (inside : definition < next ∧ next ≤ last) :
    next ≠ previous + 1 := by omega

theorem fixedLifetimeNoInteriorEntry (definition last previous next earliest latest : Nat)
    (beforeOrAfter : previous ≤ definition ∨ last < previous)
    (_inside : definition < next ∧ next ≤ last)
    (bounds : earliest ≤ previous ∧ previous ≤ latest)
    (admitted : definition < earliest ∧ latest ≤ last) : False := by omega

theorem fixedLifetimeReentryNeedsDefinition (definition last previous next : Nat)
    (inside : definition ≤ next ∧ next ≤ last)
    (entry : previous < definition ∨ last < previous)
    (edge : next = previous + 1 ∨ next = definition) :
    next = definition := by omega

theorem quantitySuffixIndex (length units index : Nat)
    (hasPrefix : units < length) (inside : index < units) :
    0 < length - units ∧ length - units + index < length := by omega

theorem quantitySuffixReverseIndex (length units index gap : Nat)
    (hasPrefix : units < length) (inside : index < units) :
    (length - 1) * gap = (length - units + index) * gap + (units - 1 - index) * gap := by
  rw [← Nat.add_mul]
  congr 1
  omega

theorem quantitySuffixOffsetBound (length units index gap : Nat)
    (hasPrefix : units < length) (inside : index < units)
    (short : length ≤ 2147483647) (smallGap : gap ≤ 2147483647) :
    (length - units + index) * gap ≤ 4611686014132420609 := by
  have bound : length - units + index ≤ 2147483647 := by omega
  exact Nat.mul_le_mul bound smallGap

theorem unitRoundedMagnitudeFits (quotient limit : Nat) (increment : Bool)
    (within : quotient ≤ limit) (atLimit : quotient = limit → increment = false) :
    quotient + (if increment then 1 else 0) ≤ limit := by
  cases increment <;> simp_all <;> omega

theorem unitRoundHalfCompare (remainder denominator : Nat) (bound : remainder ≤ denominator) :
    remainder > denominator - remainder ↔ 2 * remainder > denominator := by omega

theorem taskWordPayloadQuarter (arguments results : Nat) :
    4 * ((arguments + results) * 8) = (arguments + results) * 32 := by omega

theorem taskWordResultOffset (arguments resultIndex results : Nat)
    (inBounds : resultIndex < results) :
    arguments * 8 + resultIndex * 8 + 8 ≤ (arguments + results) * 8 := by omega

theorem taskWordArgumentOffset (arguments results argumentIndex : Nat)
    (inBounds : argumentIndex < arguments) :
    argumentIndex * 8 + 8 ≤ arguments * 8 ∧ arguments * 8 ≤ (arguments + results) * 8 := by omega

theorem compactTaskDiagnosticSavings (arguments : Nat) :
    2 * 40 + (arguments + 1) * 8 = 2 * 16 + (arguments + 1) * 8 + 48 := by omega

theorem taskReasonPayloadAfterResult (arguments results wordBytes : Nat)
    (index : Nat) (inBounds : index < results) :
    (arguments + index + 1) * wordBytes ≤ (arguments + results) * wordBytes :=
  Nat.mul_le_mul_right wordBytes (by omega)

theorem restSlotReplacementPreservesBound (position count limit : Nat)
    (existing : position < count) (capacity : count ≤ limit) :
    position < limit := by omega

theorem restSlotAppendPreservesBound (count limit : Nat) (room : count < limit) :
    count < limit ∧ count + 1 ≤ limit := by omega

def keywordLookup (name : Nat) : List (Nat × Nat) → Option Nat
  | [] => none
  | (label, value) :: tail => if label = name then some value else keywordLookup name tail

def keywordFallback (name : Nat) (fields : List (Nat × Nat)) (fallback : Nat × Nat) : Nat × Nat :=
  match keywordLookup name fields with
  | some value => (value, 0)
  | none => fallback

theorem presentKeywordIgnoresFallback (name value : Nat) (fields : List (Nat × Nat))
    (fallback : Nat × Nat) (present : keywordLookup name fields = some value) :
    keywordFallback name fields fallback = (value, 0) := by simp [keywordFallback, present]

theorem missingKeywordUsesFallback (name : Nat) (fields : List (Nat × Nat))
    (fallback : Nat × Nat) (missing : keywordLookup name fields = none) :
    keywordFallback name fields fallback = fallback := by simp [keywordFallback, missing]

theorem earlierKeywordWins (name value : Nat) (tail : List (Nat × Nat)) :
    keywordLookup name ((name, value) :: tail) = some value := by simp [keywordLookup]

theorem staticTaskReasonHeaderSavings (arguments : Nat) :
    2 * 24 + (arguments + 1) * 8 = 2 * 8 + (arguments + 1) * 8 + 32 := by omega

def restTupleAccepts (count : Nat) (suppliedNames keywordRest : Bool) : Bool :=
  count == 0 || suppliedNames == keywordRest

theorem emptyRestTupleAccepts (names keywords : Bool) :
    restTupleAccepts 0 names keywords = true := by simp [restTupleAccepts]

theorem nonemptyRestTupleMatches (n : Nat) (positive : 0 < n) (names keywords : Bool) :
    restTupleAccepts n names keywords = (names == keywords) := by
  simp [restTupleAccepts, Nat.ne_of_gt positive]

end Quicksand

-- Transferring an allocation-backed text reason retains the original owner.
-- Its length remains in the text header; the temporary frame can be released.
theorem ownedReasonReferenceBalance (other : Nat) :
    (other + 1 + 1) - 1 = other + 1 := by omega

theorem ownedReasonReplaceSameOwner (other : Nat) :
    (other + 2 + 1) - 1 = other + 2 := by omega

-- A deferred guard does not become an established reason merely by propagating
-- through a call or being remapped to its caller's reason label.
def forwardGuardReason (present handled replaced replaceLabel : Bool) : Bool :=
  (present && !handled) || (present && replaced && replaceLabel)

theorem deferredGuardDoesNotCreateKnown (handled replaced replacement : Bool) :
    forwardGuardReason false handled replaced replacement = false := by
  simp [forwardGuardReason]

theorem handledGuardDoesNotEscape (present : Bool) :
    forwardGuardReason present true false false = false := by
  simp [forwardGuardReason]

theorem remappedGuardStaysConditional (present : Bool) :
    forwardGuardReason present true true true = present := by
  simp [forwardGuardReason]

-- A native text diagnostic uses one address, optional view owner, and two
-- 32-bit view dimensions. Whole strings instead refer to their existing header.
theorem typedDiagnosticPayloadSavings (arguments : Nat) :
    2 * 32 + (arguments + 1) * 8 = 2 * 24 + (arguments + 1) * 8 + 16 := by omega

theorem textReasonCountFitsWord (count : Nat) (limit : count ≤ 2147483647) :
    count < 4294967296 := by omega

-- The linker may erase custom-text handling only when no producer or external
-- state is admitted. The runtime dependency closure supplies these premises.
def builtinDiagnosticsOnly (outside generic staticHeader ownedHeader : Bool) : Bool :=
  !(outside || generic || staticHeader || ownedHeader)

theorem builtinDiagnosticsRequiresNoProducer (outside generic staticHeader ownedHeader : Bool)
    (only : builtinDiagnosticsOnly outside generic staticHeader ownedHeader = true) :
    outside = false ∧ generic = false ∧ staticHeader = false ∧ ownedHeader = false := by
  cases outside <;> cases generic <;> cases staticHeader <;> cases ownedHeader <;> simp_all [builtinDiagnosticsOnly]

-- A header-only image may have static or owned native string producers,
-- but neither external state nor the generic Value-backed view producer.
theorem headerDiagnosticsRequiresNoView (outside generic : Bool)
    (only : !(outside || generic) = true) : outside = false ∧ generic = false := by
  cases outside <;> cases generic <;> simp_all

-- Closing a scheduler during unwinding and awaiting later failed jobs are
-- nested cleanup entries on the parent stack, not alternative expenses.
theorem schedulerDrainStackCharge (frame task cleanup worker : Nat) :
    frame + cleanup + cleanup + task + worker = frame + (task + 2 * cleanup) + worker := by omega

theorem separateWorkerNeedsNoParentCleanup (task cleanup worker : Nat) :
    task + cleanup + worker ≤ task + 2 * cleanup + worker := by omega

theorem reverseCursorAccessWithinLength (length remaining : Nat)
    (nonempty : 0 < remaining) (within : remaining ≤ length) :
    remaining - 1 < length ∧ remaining - 1 < remaining := by omega

theorem reverseCursorVisitsDescendingIndex (length consumed : Nat)
    (more : consumed < length) :
    length - consumed - 1 = length - (consumed + 1) ∧
    length - (consumed + 1) < length := by omega

theorem reverseCursorExhausted (length consumed : Nat)
    (within : consumed ≤ length) :
    length - consumed = 0 ↔ consumed = length := by omega

theorem textViewListCellBounds (count index : Nat) (inside : index < count) :
    8 ≤ 8 + 16 * index ∧ 8 + 16 * index + 16 ≤ 8 + 16 * count := by omega

theorem textViewListAppendPayload (count : Nat) :
    8 + 16 * (count + 1) = (8 + 16 * count) + 16 := by omega

theorem textViewListAddressBounds (count index : Nat) (inside : index < count) :
    16 + 16 * index + 16 ≤ 16 + 16 * count := by omega

theorem intervalMembershipNegated (x low high : Int) :
    ¬ (low ≤ x ∧ x ≤ high) ↔ x < low ∨ high < x := by omega

theorem contiguousTextViewPartWithinSource (start count length width : Nat)
    (within : start + count ≤ length) :
    start * width + count * width ≤ length * width := by
  rw [← Nat.add_mul]
  exact Nat.mul_le_mul_right width within

def sharedViewSourceRefs (external aliases escaped : Nat) : Nat :=
    external + (if aliases = 0 then 0 else 1) + escaped

theorem sharedViewCopyPreservesSourceRefs (external aliases escaped : Nat) (live : 0 < aliases) :
    sharedViewSourceRefs external (aliases + 1) escaped = sharedViewSourceRefs external aliases escaped := by
  have positive : aliases ≠ 0 := by omega
  simp [sharedViewSourceRefs, positive]

theorem sharedViewDropLastSourceRef (external escaped : Nat) :
    sharedViewSourceRefs external 1 escaped = sharedViewSourceRefs external 0 escaped + 1 := by
  simp [sharedViewSourceRefs]
  omega

theorem sharedViewDropSharedSourceRef (external aliases escaped : Nat) (shared : 1 < aliases) :
    sharedViewSourceRefs external (aliases - 1) escaped = sharedViewSourceRefs external aliases escaped := by
  have positive : aliases ≠ 0 := by omega
  have remaining : aliases - 1 ≠ 0 := by omega
  simp [sharedViewSourceRefs, positive, remaining]

theorem sharedViewEscapeAddsSourceRef (external aliases escaped : Nat) :
    sharedViewSourceRefs external aliases (escaped + 1) = sharedViewSourceRefs external aliases escaped + 1 := by
  simp [sharedViewSourceRefs, Nat.add_assoc]

theorem sharedViewBorrowSourceAlive (external aliases escaped : Nat) (live : 0 < aliases) :
    0 < sharedViewSourceRefs external aliases escaped := by
  have positive : aliases ≠ 0 := by omega
  simp [sharedViewSourceRefs, positive]
  omega

-- Arithmetic refinement for native SoA extent-derived capacity.
theorem rowCapacityReciprocal (n d m base : Nat)
    (dPos : 0 < d)
    (roundedUp : base ≤ d * m) (roundedBound : d * m < base + d)
    (extentBound : n * d < base) :
    n * m / base = n / d := by
  have lo : d * (n / d) ≤ n := by
    have h := Nat.div_add_mod n d
    omega
  have hi : n + 1 ≤ d * (n / d + 1) := by
    have h := Nat.div_add_mod n d
    have r := Nat.mod_lt n dPos
    rw [Nat.mul_add, Nat.mul_one]
    omega
  have loScaled : d * ((n / d) * base) ≤ d * (n * m) := by
    calc
      d * ((n / d) * base) = (d * (n / d)) * base := by ac_rfl
      _ ≤ n * base := Nat.mul_le_mul_right base lo
      _ ≤ n * (d * m) := Nat.mul_le_mul_left n roundedUp
      _ = d * (n * m) := by ac_rfl
  have hiScaled : d * (n * m) < d * ((n / d + 1) * base) := by
    calc
      d * (n * m) = n * (d * m) := by ac_rfl
      _ ≤ n * (base + d) := Nat.mul_le_mul_left n (Nat.le_of_lt roundedBound)
      _ = n * base + n * d := Nat.mul_add n base d
      _ < n * base + base := Nat.add_lt_add_left extentBound _
      _ = (n + 1) * base := by rw [Nat.add_mul, Nat.one_mul]
      _ ≤ (d * (n / d + 1)) * base := Nat.mul_le_mul_right base hi
      _ = d * ((n / d + 1) * base) := by ac_rfl
  have low : (n / d) * base ≤ n * m := by
    apply Nat.le_of_mul_le_mul_right (c := d) _ dPos
    simpa [Nat.mul_comm d] using loScaled
  have high : n * m < (n / d + 1) * base := by
    apply Nat.lt_of_mul_lt_mul_right (a := d)
    simpa [Nat.mul_comm d] using hiScaled
  exact Nat.div_eq_of_lt_le low high

theorem rowExtentCapacity (n d : Nat) (dBig : 1 < d)
    (nBound : n ≤ 2^28) (dBound : d < 2^32) :
    n * ((2^64 - 1) / d + 1) / 2^64 = n / d := by
  apply rowCapacityReciprocal
  · omega
  · have h := Nat.div_add_mod (2^64 - 1) d
    have r := Nat.mod_lt (2^64 - 1) (by omega : 0 < d)
    rw [Nat.mul_add, Nat.mul_one]
    omega
  · have h := Nat.div_add_mod (2^64 - 1) d
    rw [Nat.mul_add, Nat.mul_one]
    omega
  · have h : n * d ≤ 2^28 * 2^32 :=
      Nat.mul_le_mul nBound (Nat.le_of_lt dBound)
    omega

theorem nativeSoAColumnFits (capacity row offset width pitch leaf bytes : Nat)
    (rowBound : row < capacity) (columnBound : offset + width ≤ pitch)
    (leafBound : leaf + bytes ≤ width) :
    capacity * offset + row * width + leaf + bytes ≤ capacity * pitch := by
  have h1 : (row + 1) * width ≤ capacity * width :=
    Nat.mul_le_mul_right width (by omega)
  have h2 : capacity * (offset + width) ≤ capacity * pitch :=
    Nat.mul_le_mul_left capacity columnBound
  rw [Nat.add_mul, Nat.one_mul] at h1
  rw [Nat.mul_add] at h2
  omega

theorem nativeBlockedRowColumnFits (units groups lane block offset width pitch leaf bytes : Nat)
    (groupBound : groups < units) (laneBound : lane < block)
    (columnBound : offset + block * width ≤ pitch)
    (leafBound : leaf + bytes ≤ width) :
    groups * pitch + offset + lane * width + leaf + bytes ≤ units * pitch := by
  have h1 : (lane + 1) * width ≤ block * width :=
    Nat.mul_le_mul_right width (by omega)
  have h2 : (groups + 1) * pitch ≤ units * pitch :=
    Nat.mul_le_mul_right pitch (by omega)
  rw [Nat.add_mul, Nat.one_mul] at h1 h2
  omega

-- During a SoA remap, process columns in descending order. The new
-- destination of a later column cannot overlap any unread earlier one.
theorem nativeSoABackwardsGrowth (used oldCapacity newCapacity earlier width later : Nat)
    (usedBound : used ≤ oldCapacity) (growth : oldCapacity ≤ newCapacity)
    (separated : earlier + width ≤ later) :
    oldCapacity * earlier + used * width ≤ newCapacity * later := by
  have h1 := Nat.mul_le_mul_right width usedBound
  have h2 := Nat.mul_le_mul_left oldCapacity separated
  have h3 := Nat.mul_le_mul_right later growth
  rw [Nat.mul_add] at h2
  omega

-- The lifetime of one local owner plus its overlapping read-only loan
-- is one continuous interval. A deferred static destruction point has
-- the same allocation liveness as the former retained reference.
theorem nativeRowLoanLifetime (born directEnd loanBorn loanEnd pc : Nat)
    (ownerAlive : born ≤ loanBorn ∧ loanBorn ≤ directEnd) :
    ((born ≤ pc ∧ pc < directEnd) ∨ (loanBorn ≤ pc ∧ pc < loanEnd)) ↔
    (born ≤ pc ∧ pc < max directEnd loanEnd) := by
  omega

-- Private sort buffer exchange: each store targets an empty owner home.
-- The final permutation has exactly the original allocations, swapped.
def moveOrderOwner (destination source : Option Nat) : Option (Option Nat × Option Nat) :=
  if destination.isNone then some (source, none) else none

def exchangeOrderOwners (a b : Nat) : Option (Option Nat × Option Nat × Option Nat) := do
  let (temp, first) ← moveOrderOwner none (some a)
  let (first, second) ← moveOrderOwner first (some b)
  let (second, temp) ← moveOrderOwner second temp
  return (first, second, temp)

theorem nativeOrderExchange (a b : Nat) :
    exchangeOrderOwners a b = some (some b, some a, none) := by
  rfl

-- An AoS view begins at first*pitch and uses a pointer plus a count.
-- Every valid field access stays in the original contiguous allocation.
theorem nativeAoSRowSliceFits (first count row length pitch offset bytes : Nat)
    (window : first + count ≤ length) (index : row < count)
    (field : offset + bytes ≤ pitch) :
    (first + row) * pitch + offset + bytes ≤ length * pitch := by
  have h : (first + row + 1) * pitch ≤ length * pitch :=
    Nat.mul_le_mul_right pitch (by omega)
  rw [Nat.add_mul, Nat.one_mul] at h
  omega

-- A split-row local borrow has a statically identified source; its
-- first/count packet restores exactly the logical row of that source.
theorem nativeAnchoredRowSliceFits (first count row length : Nat)
    (window : first + count ≤ length) (index : row < count) :
    first + row < length := by
  omega

-- With positive extents, comparing the difference of ordered addresses is
-- equivalent to disjoint half-open byte intervals, without forming an
-- overflowing one-past address.
theorem nativePointerRangeDisjoint (a b left right : Nat)
    (hl : 0 < left) (hr : 0 < right) :
    (if a ≤ b then left ≤ b - a else right ≤ a - b) ↔
      (a + left ≤ b ∨ b + right ≤ a) := by
  split <;> omega

-- A nested field's physical extent lies within its parent column.
theorem nativeNestedPointerFits (column outer inner child : Nat)
    (outerFits : outer ≤ column) (childFits : inner + child ≤ column - outer) :
    outer + inner + child ≤ column := by omega

-- Plain Swiss table columns are disjoint and contain the complete physical
-- scalar cells at every occupied index. Layout metadata remains static.
theorem nativeTableKeyCellFits (header capacity pos keyWidth : Nat)
    (inside : pos < capacity) :
    header + pos * keyWidth + keyWidth ≤ header + capacity * keyWidth := by
  have h : (pos + 1) * keyWidth ≤ capacity * keyWidth :=
    Nat.mul_le_mul_right keyWidth (by omega)
  rw [Nat.add_mul, Nat.one_mul] at h
  omega

theorem nativeTableValueCellFits (header capacity pos keyWidth valueWidth : Nat)
    (inside : pos < capacity) :
    header + capacity * keyWidth + pos * valueWidth + valueWidth ≤
      header + capacity * keyWidth + capacity * valueWidth := by
  have h : (pos + 1) * valueWidth ≤ capacity * valueWidth :=
    Nat.mul_le_mul_right valueWidth (by omega)
  rw [Nat.add_mul, Nat.one_mul] at h
  omega

-- The text key's header pointer occupies exactly eight bytes. No
-- descriptor is needed in the key column, regardless of text length.
theorem staticTextTableKeyCellFits (header capacity pos : Nat)
    (inside : pos < capacity) :
    header + 8 * pos + 8 ≤ header + 8 * capacity := by omega

-- Source key ownership persists until the capacity preflight succeeds.
-- A duplicate consumes the incoming key without replacing the existing key.
theorem uniqueTextKeyTransfer (preflight duplicate : Bool) :
    let caller := if preflight || duplicate then 0 else 1
    let inserted := if preflight && !duplicate then 1 else 0
    let discarded := if duplicate then 1 else 0
    caller + inserted + discarded = (1 : Nat) := by
  cases preflight <;> cases duplicate <;> decide

-- Replacing an owning item transfers the incoming header and releases
-- exactly the preceding cell owner. Failed preflight changes neither.
theorem uniqueTextHeaderExchange (preflight : Bool) :
    let incomingSource := if preflight then 0 else 1
    let incomingDest := if preflight then 1 else 0
    let previousDest := if preflight then 0 else 1
    let previousRelease := if preflight then 1 else 0
    incomingSource + incomingDest = (1 : Nat) ∧
    previousDest + previousRelease = (1 : Nat) := by
  cases preflight <;> decide

-- A result borrowed on either control-flow path requires every
-- possible originating caller owner to outlive the result.
theorem tableOriginJoin (left right live : Nat → Prop) :
    (∀ p, left p ∨ right p → live p) ↔
    ((∀ p, left p → live p) ∧ (∀ p, right p → live p)) := by
  constructor
  · intro h
    exact ⟨fun p hp => h p (Or.inl hp), fun p hp => h p (Or.inr hp)⟩
  · intro h p hp
    cases hp with
    | inl hl => exact h.1 p hl
    | inr hr => exact h.2 p hr

-- A preflighted table update needs no growth during its insertion phase.
theorem nativeTableReservedInsert (length additions index limit : Nat)
    (reserve : length + additions ≤ limit) (next : index < additions) :
    length + index < limit := by omega


-- Normal lexical fallthrough from a live borrowed-use region either
-- stays inside it or reaches the exact terminal destruction point.
theorem nativeLoanFallthrough (first last pc : Nat)
    (inside : first < pc ∧ pc < last) :
    (first < pc + 1 ∧ pc + 1 < last) ∨ pc + 1 = last := by
  omega

-- Native immutable-home coalescing: every non-exit edge leaving the
-- definition or a later instruction stays strictly past the definition.
-- Consequently a root proved single-write by the backend cannot be
-- executed again on any finite trace, however many copies it contains.
def nativePastDefinition (d p : Nat) : List Nat → Prop
  | [] => True
  | q :: tail => (d ≤ p → d < q) ∧ nativePastDefinition d q tail

theorem nativeImmutableRootNoSecondDefinition (d p : Nat) (tail : List Nat)
    (edges : nativePastDefinition d p tail) (atRoot : d ≤ p) :
    ∀ q ∈ tail, d < q := by
  induction tail generalizing p with
  | nil => simp
  | cons q rest ih =>
    change (d ≤ p → d < q) ∧ nativePastDefinition d q rest at edges
    have past := edges.1 atRoot
    intro x mem
    simp only [List.mem_cons] at mem
    rcases mem with rfl | mem
    · exact past
    · exact ih q edges.2 (Nat.le_of_lt past) x mem
