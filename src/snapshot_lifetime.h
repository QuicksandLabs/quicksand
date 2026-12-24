#ifndef QS_SNAPSHOT_LIFETIME_H
#define QS_SNAPSHOT_LIFETIME_H

#include <stdbool.h>

/* All coordinates are compiler instruction positions. A view's last
 * actual read, not its no-op cleanup, ends its required live interval.
 * A direct or indirect mutation or source destruction in that interval
 * requires independent storage at the point of slice formation. */
static inline bool snapshot_lifetime_conflict(int formed, int last, int event, bool invalidates) {
    return event > formed && event <= last && invalidates;
}

#endif
