#include "task_reason.h"

void rt_release_reason_owned_header_native(const ReasonPayload *reason) {
    if (reason->form != REASON_NATIVE) {
        release_legacy_reason(reason);
        return;
    }
    drop_native_outcome_fields_ex(*reason, release_unique_whole_text, release_unique_packed, NULL, release_unique_header_list);
}

void rt_release_reason_header_native_only(const ReasonPayload *reason) {
    if (reason->form == REASON_NATIVE)
        drop_native_outcome_fields_ex(*reason, release_unique_whole_text, release_unique_packed, NULL, release_unique_header_list);
}

void rt_release_reason_owned_nested_header_native(const ReasonPayload *reason) {
    if (reason->form != REASON_NATIVE) {
        release_legacy_reason(reason);
        return;
    }
    drop_native_outcome_fields_ex(*reason, release_unique_whole_text, release_unique_packed,
                                  release_unique_nested_list, release_unique_header_list);
}

void rt_release_reason_nested_header_native_only(const ReasonPayload *reason) {
    if (reason->form == REASON_NATIVE)
        drop_native_outcome_fields_ex(*reason, release_unique_whole_text, release_unique_packed,
                                      release_unique_nested_list, release_unique_header_list);
}


void rt_release_reason_pattern_header_native_only(const ReasonPayload *reason) {
    if (reason->form == REASON_NATIVE)
        drop_native_outcome_fields_pattern(*reason,release_unique_whole_text,release_unique_packed,
                                           NULL,release_unique_header_list,release_header_list_except);
}
void rt_release_reason_owned_pattern_header_native(const ReasonPayload *reason) {
    if (reason->form != REASON_NATIVE) { release_legacy_reason(reason); return; }
    rt_release_reason_pattern_header_native_only(reason);
}
void rt_release_reason_nested_pattern_header_native_only(const ReasonPayload *reason) {
    if (reason->form == REASON_NATIVE)
        drop_native_outcome_fields_pattern(*reason,release_unique_whole_text,release_unique_packed,
                                           release_unique_nested_list,release_unique_header_list,release_header_list_except);
}
void rt_release_reason_owned_nested_pattern_header_native(const ReasonPayload *reason) {
    if (reason->form != REASON_NATIVE) { release_legacy_reason(reason); return; }
    rt_release_reason_nested_pattern_header_native_only(reason);
}
