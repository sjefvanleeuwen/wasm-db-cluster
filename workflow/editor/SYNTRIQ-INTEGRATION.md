# Syntriq BPMN designer host seam

RaftDB should embed the BPMN authoring UI from the Syntriq `@syntriq/bpmn-designer` package. This adapter does not render a diagram or provide a second canvas. It supplies the existing component's `initialXml`, `onChange`, `onSnapshot`, and async `onSave` props, plus helpers for an application-owned operation selection panel.

The host owns the React mount and obtains authorized operation records for the selected ontology. The package source currently exists in the user's separate private Syntriq `components` workspace; it is not a dependency in this repository or an installable dependency in RaftDB CI. The host can import this module after the component workspace is made available, without copying or forking the Syntriq canvas.

`onSave` calls only the host's draft-save callback and propagates save errors so the designer can retain its unsaved state. It never publishes. `listRegisteredOperationChoices` filters the authorized registry snapshot to string property operations registered for the exact tenant-selected catalog, ontology version, publication revision, and adopted schema revision. `pinWorkflowOperation` captures the immutable operation revision and evaluator together with those ontology revisions. `diagnoseOperationBindings` is a local draft diagnostic over that authorized snapshot; RaftDB's publication validator remains authoritative.

The current same-origin gateway does not expose a workflow-operation listing or a non-publishing draft-diagnostics endpoint. This adapter therefore intentionally accepts registry records from its host and does not invent a RaftDB operation name or call `workflowDeploy` during validation. A later integration step must provide an authorized listing path and a server-side draft-validation path before this can be presented as end-to-end Phase 6.7 completion. The current workflow gateway continues to own immutable publication and version pinning.

## Host usage

```tsx
import { BpmnDesigner } from '@syntriq/bpmn-designer'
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

// Render BpmnDesigner in the Syntriq editor pane. Render operation choices and
// diagnostics in the host's adjacent inspector; do not build a second canvas.
```

The adapter contract tests run with `node --test workflow/editor/syntriq-adapter.test.mjs` and do not require React or a copy of the designer package.

