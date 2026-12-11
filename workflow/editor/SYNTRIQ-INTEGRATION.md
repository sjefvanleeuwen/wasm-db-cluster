# Syntriq workflow and ontology components

Phase 6.7 must embed Syntriq's BPMN authoring component instead of extending a second RaftDB canvas. The existing Syntriq components workspace contains `@syntriq/bpmn-designer` v0.1.0 and `@syntriq/ontology-viewer`; the viewer is built on the reusable `@syntriq/ontology-diagram` and `@syntriq/ontology-inspector` packages. The package workspace is private. This repository does not declare those packages as dependencies, and public npm availability has not been verified. Keep the product integration in the Syntriq host until the package distribution path is established; do not copy the component source into RaftDB.

The BPMN package is a standalone React component and does not require the full Syntriq desktop shell. Its public editor props are `initialXml`, `initialFileName`, `onChange`, `onSnapshot`, and async-capable `onSave`. The adapter below matches those props. It leaves diagram rendering and editing to Syntriq's component. `onSave` persists a local draft only; publication remains an explicit RaftDB operation.

## Operation selection and draft diagnostics

The authenticated RaftDB editor gateway already allowlists the `workflowOperations` read at `/v1/execute`. It returns an operation snapshot scoped to tenant, catalog and ontology version, with a read revision, checkpoint revision, and only caller-visible rows. The host should pass the snapshot and the selected published/adopted ontology pin (`tenant`, `catalog`, `version`, `publicationRevision`, `schemaRevision`) to this adapter. Choices are restricted to complete, registered string-property operations because that is the supported evaluator profile on current RaftDB main. A later runtime that supports additional property types can widen this profile with its own acceptance tests.

The adapter pins the operation name/version, registry revision, evaluator, publication revision and adopted schema revision into the BPMN binding. Local draft diagnostics catch missing, inaccessible, stale and type/class-mismatched selections. They are advisory: the authenticated RaftDB publisher remains authoritative and rechecks authorization and immutable references when publishing. The registry snapshot's authorization and revision fence must not be cached across an identity or policy change.

## Syntriq host usage

```tsx
import { BpmnDesigner } from '@syntriq/bpmn-designer'
import { OntologyViewer } from '@syntriq/ontology-viewer'
import '@syntriq/bpmn-designer/styles.css'
import '@syntriq/ontology-viewer/styles.css'
import {
  createSyntriqDesignerProps,
  listRegisteredOperationChoices,
  diagnoseOperationBindings,
} from './syntriq-adapter.mjs'

const designerProps = createSyntriqDesignerProps({
  xml: draft.xml,
  fileName: 'approval.bpmn',
  onDraftChange: change => setDraft(current => ({ ...current, ...change })),
  saveDraft: saveWorkflowDraft,
})

// Render BpmnDesigner for authoring. Render OntologyViewer for browsing the
// host-adapted, authorized catalog data. Keep selection and validation in the
// host inspector; do not add another BPMN canvas to RaftDB.
```

The ontology viewer accepts display records (`classes` and `relations`) from a host adapter and supports controlled selection. It is a read/display surface, not an OWL/SHACL parser or validator. Map only records returned by the authorized RaftDB catalog read; retain stable RaftDB IDs for inspector actions and provenance.

Contract tests run with `node --test workflow/editor/syntriq-adapter.test.mjs` and do not require React or a local copy of the Syntriq package. This is the host adapter and operation-binding slice only; full Phase 6.7 acceptance still requires the Syntriq host to mount the component, wire draft persistence/reopen and publication, and verify those flows end to end.

