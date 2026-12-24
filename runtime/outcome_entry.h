#ifndef QS_OUTCOME_ENTRY_H
#define QS_OUTCOME_ENTRY_H
#include "runtime.h"

/* The small native flat-result ABI returns a tag and one payload word.
 * Larger typed failures use an exact caller-owned destination in r8. */
typedef struct { uint64_t tag, payload; } NativeOutcomePair;
typedef NativeOutcomePair (*NativeOutcomeRegisterEntry)(State *, uint64_t *, const uint64_t *, uint64_t, unsigned char *);
typedef unsigned (*NativeOutcomeIndirectEntry)(State *, uint64_t *, const uint64_t *, uint64_t, unsigned char *);

typedef NativeOutcomePair (*NativeDiagnosticRegisterEntry)(State *, uint64_t *, const uint64_t *, uint64_t, unsigned char *, const NativeDiagnosticTarget *);
typedef unsigned (*NativeDiagnosticIndirectEntry)(State *, uint64_t *, const uint64_t *, uint64_t, unsigned char *, const NativeDiagnosticTarget *);

#endif
