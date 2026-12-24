#ifndef QS_OUTCOME_ENTRY_H
#define QS_OUTCOME_ENTRY_H
#include "runtime.h"

typedef struct { uint64_t tag, payload; } NativeOutcomePair;
typedef NativeOutcomePair (*NativeOutcomeRegisterEntry)(State *, uint64_t *, const uint64_t *, uint64_t, unsigned char *);
typedef uint64_t (*NativeOutcomeIndirectEntry)(State *, uint64_t *, const uint64_t *, uint64_t, unsigned char *);

#endif
