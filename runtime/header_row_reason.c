#include "task_reason.h"

void rt_release_reason_header_rows_native_only(const ReasonPayload *reason) {
    if (reason->form==REASON_NATIVE)
        drop_native_outcome_fields_all(*reason,release_unique_whole_text,release_unique_packed,
            release_unique_nested_list,release_unique_header_list,release_header_list_except,release_native_header_rows);
}
void rt_release_reason_owned_header_rows_native(const ReasonPayload *reason) {
    if (reason->form!=REASON_NATIVE) { release_legacy_reason(reason); return; }
    rt_release_reason_header_rows_native_only(reason);
}

void rt_release_reason_nested_header_rows_native_only(const ReasonPayload *reason) {
    if (reason->form==REASON_NATIVE)
        drop_native_outcome_fields_all(*reason,release_unique_whole_text,release_unique_packed,
            release_unique_nested_list,release_unique_header_list,release_header_list_except,release_native_collection_rows);
}
void rt_release_reason_owned_nested_header_rows_native(const ReasonPayload *reason) {
    if (reason->form!=REASON_NATIVE) { release_legacy_reason(reason); return; }
    rt_release_reason_nested_header_rows_native_only(reason);
}

void rt_release_reason_recursive_rows_native_only(const ReasonPayload *reason) {
    if (reason->form==REASON_NATIVE)
        drop_native_outcome_fields_all(*reason,release_unique_whole_text,release_unique_packed,
            release_unique_nested_list,release_unique_header_list,release_header_list_except,release_recursive_or_header_rows);
}
void rt_release_reason_owned_recursive_rows_native(const ReasonPayload *reason) {
    if (reason->form!=REASON_NATIVE) { release_legacy_reason(reason); return; }
    rt_release_reason_recursive_rows_native_only(reason);
}
void rt_release_reason_recursive_collection_rows_native_only(const ReasonPayload *reason) {
    if (reason->form==REASON_NATIVE)
        drop_native_outcome_fields_all(*reason,release_unique_whole_text,release_unique_packed,
            release_unique_nested_list,release_unique_header_list,release_header_list_except,release_recursive_collection_rows);
}
void rt_release_reason_owned_recursive_collection_rows_native(const ReasonPayload *reason) {
    if (reason->form!=REASON_NATIVE) { release_legacy_reason(reason); return; }
    rt_release_reason_recursive_collection_rows_native_only(reason);
}
