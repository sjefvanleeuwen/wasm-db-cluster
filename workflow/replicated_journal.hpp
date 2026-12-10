#pragma once

namespace raftdb::workflow::storage {
// Earlier workflow builds used application-visible relation names. Receipts
// identify records written by the workflow kernel even when an application used
// the same relation and entity key. Apply on open and after installing a snapshot.
inline constexpr char migrate_operator_rows[] = R"SQL(
UPDATE temporal_versions AS v SET relation='@operator/'||v.relation
 WHERE v.relation IN ('workflow_events','workflow_timers','workflow_activities')
 AND EXISTS (
   SELECT 1 FROM temporal_transactions t JOIN local_receipts r ON r.request_id=t.request_id
   WHERE t.tx=v.tx_from AND r.log_index=t.tx AND r.outcome='applied' AND (
     CASE WHEN json_valid(r.command) THEN json_extract(r.command,'$.op') END IN ('workflow','activity')
     OR (v.relation='workflow_events' AND r.request_id=-t.tx AND r.command=v.value_json)
   )
 ))SQL";
}
