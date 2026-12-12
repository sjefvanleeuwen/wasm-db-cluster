# Live workflow migration: bounded Phase 6.10 increment

Phase 6.10 has a bounded preview and a reviewed apply path for the current deterministic event-graph workflow profile. It supports explicit one-to-one mappings and, with separate reviewer approval, additive signal paths that terminate in target-only steps. It does not claim migration support for arbitrary BPMN token programs, dynamic bindings, subprocesses, relationship splits/merges or transformations, or general ontology evolution.

## Preview

`workflowMigrationPreview` is read-only. It binds a live case, source and target workflow versions, expected instance and case-data checkpoint revisions, and a complete step mapping. It validates the case's reachable subgraph against the target at one current authorization/read fence.

The published definition limit is 24 steps and 24 outgoing signals per step. Preview accepts at most 24 mappings, visits at most 24 steps and traverses at most 512 edges. The 512-edge preview ceiling is lower than the runtime's theoretical 576-edge maximum. The step mapping is one-to-one; every existing source edge, mapped signal label and task contract must remain unchanged. A cross-version ontology binding may add an explicit `relationshipMapping`: each old relationship must either retain the same identifier and exact contract, or map to one unique new identifier with identical source/target endpoints and every contract field except identifier and display name. Classes, properties and rules must remain exactly equal. The complete normalized relationship map is capped at 24 entries. Existing parallel relationships may remain mapped one-to-one, but a target cannot introduce additional relationships with the same endpoints; this rejects a split without rejecting a pre-existing parallel set. The 24-entry limit is structural; each command must also fit the shared 512-byte Raft log payload, including JSON fields, authenticated actor, timestamp, idempotency key and mapping. Long identifiers or maps can therefore exceed the transport envelope before reaching the structural entry limit. This is metadata-only compatibility; it never copies, rewrites or repins ontology assertions. A response marks whether the workflows are ontology-bound. Bound workflows return the actual source and target ontology `publicationRevision`; unbound workflows return `relationshipBound: false`, an empty map, and null publication revisions. By default the target reachable subgraph must match exactly. A proposal may explicitly set `allowAdditiveFlows: true` to add new signals from mapped steps into a separate target-only branch. Every target-only step must be reachable through one of those added signals, and target-only branches may not join back into mapped steps. Added paths are listed in the preview and stored in the reviewed proposal/audit receipt. Missing opt-in, changed existing edges, or a target-only path that reconnects to mapped behavior fails closed. Cycles terminate using a visited set. Exceeding a bound or encountering unsupported profile details fails closed.

`expectedDataRevision` is the case state's retained event `tx_from` checkpoint. It is not the selected Raft read-fence revision. A newer read fence alone does not stale the preview; a later workflow transition does. A ready response reports the selected revision separately as `observedRevision`. Masked or inaccessible details yield a generic unavailable/incomplete result without protected IDs, counts or field names.

## Reviewed apply API

Each operation has an exact field allowlist. The gateway injects the authenticated actor and command timestamp before secured validation. Every request carries its own idempotency key (`ik`).

### Propose

`workflowMigrationPropose` accepts `tenant`, `migrationId`, `instance`, `definition`, `fromVersion`, `toVersion`, `expectedInstanceRevision`, `expectedDataRevision`, `steps`, and an optional `relationshipMapping` object of old relationship IDs to new IDs. The author must have current write access to the case under both version scopes and to `WorkflowMigrationProposal`. The command recomputes a ready preview before storing the immutable proposal, including the original requested map, normalized complete relationship map, bound/unbound state, and actual source/target ontology publication revisions. Exact retries are deduplicated and changed requests conflict before the current case checkpoint is revalidated. Reusing the migration ID for different proposal content conflicts; an exact retry is deduplicated.

### Review

`workflowMigrationReview` accepts `tenant`, `migrationId`, and `decision` (`approve` or `reject`). The reviewer must be distinct from the author and have current write access to the case under both version scopes and to `WorkflowMigrationReview`. The review record copies the exact proposal, including source/target pins, checkpoint, complete workflow-step mapping, normalized relationship map, bound/unbound state and ontology publication revisions. Review rechecks the map and revisions as well as current compatibility and checkpoint state. A later change makes the pending proposal stale.

### Apply

`workflowMigrationApply` accepts `tenant` and `migrationId`. Only the reviewer who approved that exact proposal may apply it; the author cannot approve or apply. The apply transaction checks current reviewer and author grants, approval identity, the unchanged proposal, and the live case. It recomputes the preview at the command's previous Raft revision and rechecks the expected instance and retained data checkpoint. The normal workflow journal commits one migration event to the target version and mapped active step. The migration audit receipt is stored in the same Raft transaction.

The receipt records the author, reviewer, apply actor, source and target version pins, workflow-step mapping, normalized relationship map, bound/unbound state and actual ontology publication revisions (null when unbound), old and new active steps, case revision, valid time and migration/data revisions. The apply actor must equal the reviewer. Same-command retries return the original receipt; another key for an already completed migration ID returns the same audit receipt as a duplicate. A stale checkpoint or changed authorization prevents the transition and receipt from being written.

## Compatibility and evidence boundary

The migration event becomes the first case event pinned to the target version. Earlier event, decision and ontology assertion records retain their original workflow, ontology, operation and evidence pins. A metadata mapping does not transform or duplicate relationship facts. New signals and decisions use the target workflow version. Other cases remain on their existing versions, while new cases may start on the newly published version.

This increment migrates the bounded deterministic event-graph profile with an explicit one-to-one mapping for all previously reachable steps. It can also adopt explicitly reviewed additive signal paths and compatible relationship renames under the rules above. A changed mapped task contract is detected and rejected during preview with a generic incompatibility code; this increment does not define a conversion for changed task semantics. Relationship splits, merges, contract changes and transformations, dynamic bindings, token execution, subprocesses and arbitrary ontology evolution remain unsupported. Phase 6.10 stays open until those profiles have defined compatibility/mapping semantics and acceptance coverage.

## Large mapping transport

A relationship map can be staged before proposal through `workflowMigrationMapBegin` and `workflowMigrationMapPart`. The immutable upload is keyed by tenant, migration ID and upload ID and binds the author and exact workflow case/version scope. Begin declares 1–24 entries, the part count and the SHA-256 digest of the canonical JSON object. Parts carry at most 96 bytes and may arrive out of order. An identical repeated begin or part is idempotent; changed metadata or a changed duplicate part conflicts. The whole canonical object is reconstructed and checked for completeness, entry count, digest, valid identifiers and unique targets at preview, proposal, review and apply. Missing parts, altered digest, unrecognized scope and oversized commands fail closed. Upload records are replicated Raft state and survive process restart.

Every command is checked against the fixed 512-byte consensus envelope, including the trusted actor and timestamp. Upload commands cap actor, tenant, migration, upload, definition and version identifiers at 22 characters, and the instance identifier at 30 (the broader security identifier limit is 48); idempotency keys cap at 24. A maximal begin envelope is 507 bytes and a maximal 96-byte part envelope with worst-case JSON escaping is 455 bytes. Acceptance asserts both measurements, and the runtime still rejects any oversized serialized request before appending it. A maximum 24-pair map using 48-character source and target identifiers serializes to 2,449 bytes and needs 26 parts, below the 128-part/12,288-byte artifact ceiling. The 24-entry bound is structural. It does not permit any individual command to exceed the frame limit, and multipart staging does not change atomic proposal/review/apply semantics or rewrite historical facts.

## Native acceptance

The focused native acceptance covers a v1 relationship rename plus identity mappings for pre-existing parallel links, rejection of a newly introduced split, missing maps, duplicate targets, endpoint/cardinality changes, non-relationship ontology drift and a same-pin no-op. It checks the 24-entry map limit, actual bound ontology publication revisions and the explicit empty/null result for unbound workflows. It exercises maximum-envelope preflight, then uploads a real maximum-size 24-pair map whose source and target identifiers are each 48 characters (2,449 canonical JSON bytes in exactly 26 reverse-ordered parts) through reconstruction, preview, proposal, reviewer approval and apply, asserting that the complete mapping remains in the audit receipt. It also checks malformed/oversized part rejection, out-of-order upload, identical and conflicting duplicate chunks, incomplete and digest-mismatched uploads, follower restart/replay verified with the node-local applied index via its status pipe before checking the reconstructed map through the leader-only HTTPS API, uploaded-map preview, proposal retry deduplication and changed-content conflicts after the case advances. It confirms the prior assertion is still queryable only under its original v1 pin and recording revision.

The broader integration acceptance covers:

- Preview and apply with a renamed active step in a topology-preserving v2 graph.
- Distinct author, reviewer and apply actor claims; author self-review/apply is denied.
- Proposal/review binding to exact source/target versions, mapping and case checkpoint.
- Reviewer and author grant revocation before apply; denied apply leaves the case unchanged.
- Stale case transition after approval; apply conflicts and leaves the target version unapplied.
- Atomic target-version transition and migration receipt; identical retry and second-key duplicate return the same receipt.
- v1/v2 coexistence: prior v1 decision evidence is unchanged in a pinned historical case-state read after migrating one case; subsequent decisions for it use v2, while another running case and new instances use their selected version.
- A new v2 signal path is rejected without opt-in and accepted with `allowAdditiveFlows: true`; the preview and audit list the target-only branch. A target-only path that reconnects to a mapped step is rejected even with opt-in. Separate migrated cases prove both the original mapped signal and the new v2 signal still work.
- A changed operation rule on a mapped task is rejected during migration preview with `incompatible-workflow-binding`; the running case remains on its original version, active step and checkpoint.
- Read-fence movement without a case checkpoint change remains fresh; a committed case transition stales the older preview.

Boundary, privacy, masking, cycle and traversal-limit cases for preview are specified above and covered by the preview acceptance in `workflow/publication_tests.py`. Exact-head CI is required to verify this implementation across the required targets.

## Implementation boundary

Historical migration prototypes use an older schema and are reference material only. The current secured operations, workflow journal and native acceptance define this contract.
