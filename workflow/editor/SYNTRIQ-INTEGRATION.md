# Syntriq workflow and ontology components

Phase 6.7 must embed Syntriq's BPMN authoring component instead of extending a second RaftDB canvas. The existing Syntriq components workspace contains `@syntriq/bpmn-designer` v0.1.0 and `@syntriq/ontology-viewer`; the viewer is built on the reusable `@syntriq/ontology-diagram` and `@syntriq/ontology-inspector` packages. The package workspace is private. This repository does not declare those packages as dependencies, and public npm availability has not been verified. Keep the product integration in the Syntriq host until the package distribution path is established; do not copy the component source into RaftDB.

The BPMN package is a standalone React component and does not require the full Syntriq desktop shell. Its public editor props are `initialXml`, `initialFileName`, `onChange`, `onSnapshot`, and async-capable `onSave`. The adapter below matches those props. It leaves diagram rendering and editing to Syntriq's component. `onSave` persists a local draft only; publication remains an explicit RaftDB operation.

## Operation selection and draft diagnostics

The authenticated RaftDB editor gateway already allowlists the `workflowOperations` read at `/v1/execute`. It returns an operation snapshot scoped to tenant, catalog and ontology version, with a read revision, checkpoint revision, and only caller-visible rows. The host should pass the snapshot and the selected published/adopted ontology pin (`tenant`, `catalog`, `version`, `publicationRevision`, `schemaRevision`) to this adapter. Choices are restricted to complete, registered string-property operations because that is the supported evaluator profile on current RaftDB main. A later runtime that supports additional property types can widen this profile with its own acceptance tests.

The adapter pins the operation name/version, registry revision, evaluator, publication revision and adopted schema revision into the BPMN binding. Local draft diagnostics catch missing, inaccessible, stale and type/class-mismatched selections. They are advisory: the authenticated RaftDB publisher remains authoritative and rechecks authorization and immutable references when publishing. The registry snapshot's authorization and revision fence must not be cached across an identity or policy change.

The same-origin gateway also exposes RaftDB's authenticated, read-only `workflowDraftValidate` command. `createWorkflowDesignerApi` binds the tenant at construction and forwards registry and staged-draft reads through the host's existing authenticated `execute` callback. The callback retains the user's current credentials and fixed gateway origin; the adapter never accepts a caller-selected tenant or server URL. Draft validation requires a draft that the host has already staged, returns the server's authorized diagnostics, and never publishes.

## Explicit publication bridge

Designer **Save** and reopen are local project operations. `createSyntriqDesignerProps` calls only the host's local `saveDraft`; the component has no publish callback. Publication is a separate, explicit host action through `workflowApi.publishWorkflow(...)`. Supply the currently selected ontology pin, project bindings and BPMN file map; the adapter rejects a tenant override, malformed project IDs or paths, a missing entry document, and bindings whose catalog/version differ from the selected ontology. The host's publish callback sends the scoped payload to the same-origin `/v1/workflow/publish` endpoint with the user's current credential. RaftDB remains authoritative: the gateway rereads the selected ontology and publication validates its immutable bindings and current authorization. A rejected or stale publish is returned to the host without an implicit retry.

## Syntriq host usage

```tsx
import { BpmnDesigner } from '@syntriq/bpmn-designer'
import { OntologyViewer } from '@syntriq/ontology-viewer'
import '@syntriq/bpmn-designer/styles.css'
import '@syntriq/ontology-viewer/styles.css'
import {
  createSyntriqDesignerProps,
  createWorkflowDesignerApi,
  listRegisteredOperationChoices,
  diagnoseOperationBindings,
  createWorkflowDesignerApi,
} from './syntriq-adapter.mjs'

const designerProps = createSyntriqDesignerProps({
  xml: draft.xml,
  fileName: 'approval.bpmn',
  onDraftChange: change => setDraft(current => ({ ...current, ...change })),
  saveDraft: saveWorkflowDraft,
})

const workflowApi = createWorkflowDesignerApi({
  tenant: currentTenant,
  execute: command => executeInRaftDb(command),
})
const registry = await workflowApi.listOperations({
  catalog: ontology.catalog,
  ontologyVersion: ontology.version,
})
const choices = listRegisteredOperationChoices(registry.operations, ontology)
const draftReport = await workflowApi.validateDraft({ draft: stagedDraft.id })

const workflowApi = createWorkflowDesignerApi({
  tenant: currentTenant,
  execute: command => executeInRaftDb(command),
  publish: project => publishThroughAuthenticatedGateway(project),
})
// Invoke only from a distinct user action. Saving or reopening local drafts does not publish.
await workflowApi.publishWorkflow({
  ontology: selectedOntologyPin,
  definition: 'approval', version: 'v2', draft: 'approval-v2',
  entry: draft.entry, files: draft.files, bindings: draft.bindings,
})

// Render BpmnDesigner for authoring. Render OntologyViewer for browsing the
// host-adapted, authorized catalog data. Keep selection and validation in the
// host inspector; do not add another BPMN canvas to RaftDB.
```

The ontology viewer accepts display records (`classes` and `relations`) from a host adapter and supports controlled selection. It is a read/display surface, not an OWL/SHACL parser or validator. Map only records returned by the authorized RaftDB catalog read; retain stable RaftDB IDs for inspector actions and provenance.

Contract tests run with `node --test workflow/editor/syntriq-adapter.test.mjs` and do not require React or a local copy of the Syntriq package. They cover operation pinning, tenant binding, registry revision forwarding, read-only staged-draft validation, local save/reopen without publication, explicit publish callback scoping, malformed binding rejection and authorization-error propagation. This is RaftDB's host bridge contract, not evidence that the private Syntriq host has mounted the component. Full Phase 6.7 acceptance still requires a host-side browser acceptance that mounts the actual component and verifies create/edit/save/reopen/publish, operation pins and v1/v2 compatibility in one flow.

