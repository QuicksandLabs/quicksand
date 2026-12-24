#include "task_reason.h"

void rt_release_reason_owned_list_native(const ReasonPayload *reason) {
    if (reason->form != REASON_NATIVE) {
        release_legacy_reason(reason);
        return;
    }
    drop_native_outcome_fields(*reason, release_unique_whole_text, release_unique_packed);
}

void rt_release_reason_list_native_only(const ReasonPayload *reason) {
    if (reason->form == REASON_NATIVE) drop_native_outcome_fields(*reason, release_unique_whole_text, release_unique_packed);
}
