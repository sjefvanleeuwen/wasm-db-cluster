import assert from 'node:assert/strict';
import test from 'node:test';
import {
  compareOperationBindings,
  createWorkflowDesignerApi,
  createSyntriqDesignerProps,
  diagnoseOperationBindings,
  listRegisteredOperationChoices,
  pinWorkflowOperation,
} from './syntriq-adapter.mjs';

const ontologyV1 = { tenant: 'tenant-a', catalog: 'procurement', version: 'v1', publicationRevision: 31, schemaRevision: 32 };
const stringOperation = {
  tenant: 'tenant-a', operation: 'supplier-risk', version: 'v1', kind: 'property',
  catalog: 'procurement', ontologyVersion: 'v1', publicationRevision: 31, schemaRevision: 32,
  property: 'risk', inputClass: 'supplier', type: 'string', relation: 'supplier', field: 'risk',
  evaluator: 'raftdb-ontology-property-v1', revision: 40,
};
const unsupportedDecimalOperation = {
  ...stringOperation, operation: 'supplier-exposure', property: 'exposure', type: 'decimal', field: 'exposure',
  evaluator: 'property-decimal-v1', revision: 41,
};
const unsupportedEvaluatorOperation = { ...stringOperation, operation: 'supplier-risk-old-evaluator',
  evaluator: 'property-exact-match-v1', revision: 42 };
const registryV1 = { tenant: 'tenant-a', catalog: 'procurement', ontologyVersion: 'v1', revision: 50,
  checkpointRevision: 51, operations: [stringOperation] };

test('designer receives the component public props and draft save errors stay visible to its caller', async () => {
  const changes = [];
  const saves = [];
  const props = createSyntriqDesignerProps({
    xml: '<definitions/>', fileName: 'approval.bpmn', onDraftChange: change => changes.push(change),
    saveDraft: async draft => { saves.push(draft); return { saved: true }; }, onSnapshot: snapshot => snapshot,
  });
  assert.equal(props.initialXml, '<definitions/>');
  assert.equal(props.initialFileName, 'approval.bpmn');
  props.onChange('<definitions id="updated"/>');
  assert.deepEqual(changes, [{ xml: '<definitions id="updated"/>', dirty: true }]);
  assert.deepEqual(await props.onSave('<definitions id="saved"/>', 'saved.bpmn'), { saved: true });
  assert.deepEqual(saves, [{ xml: '<definitions id="saved"/>', fileName: 'saved.bpmn' }]);
  assert.equal('onPublish' in props, false);

  const failing = createSyntriqDesignerProps({ xml: '', fileName: 'draft.bpmn', onDraftChange() {},
    saveDraft: async () => { throw new Error('draft store unavailable'); } });
  await assert.rejects(() => failing.onSave('<definitions/>', 'draft.bpmn'), /draft store unavailable/);
});

test('registered choices accept only the currently supported string-property profile at the exact authorized pin', () => {
  const otherTenant = { ...stringOperation, tenant: 'tenant-b' };
  const stale = { ...stringOperation, ontologyVersion: 'v0' };
  const malformed = { ...stringOperation, revision: 0 };
  const snapshot = { ...registryV1, operations: [otherTenant, stale, malformed, unsupportedDecimalOperation,
    unsupportedEvaluatorOperation, stringOperation] };
  const choices = listRegisteredOperationChoices(snapshot, ontologyV1);
  assert.equal(choices.length, 1);
  assert.deepEqual(choices.find(item => item.type === 'string').value, pinWorkflowOperation(stringOperation));
  assert.match(choices[0].label, /supplier-risk@v1.*string/);
  assert.equal(listRegisteredOperationChoices(snapshot, ontologyV1, { type: 'decimal' }).length, 0);
  assert.deepEqual(listRegisteredOperationChoices({ ...snapshot, tenant: 'tenant-b' }, ontologyV1), []);
  assert.throws(() => pinWorkflowOperation(unsupportedEvaluatorOperation), /complete registered string-property operation/);
});

test('draft diagnostics reject missing, stale, cross-tenant and type-mismatched bindings', () => {
  const bindings = [
    { task: 'Review', input: 'risk', type: 'string', inputClass: 'supplier', sourceOperation: pinWorkflowOperation(stringOperation) },
    { task: 'Review', input: 'unknown', sourceOperation: { operation: 'missing', version: 'v1' } },
    { task: 'Review', input: 'stale', sourceOperation: { ...pinWorkflowOperation(stringOperation), registryRevision: 39 } },
    { task: 'Review', input: 'wrong-type', type: 'decimal', sourceOperation: pinWorkflowOperation(stringOperation) },
    { task: 'Review', input: 'unsupported-evaluator', sourceOperation: { operation: 'supplier-risk-old-evaluator', version: 'v1' } },
  ];
  const withUnsupportedEvaluator = { ...registryV1, operations: [...registryV1.operations, unsupportedEvaluatorOperation] };
  assert.deepEqual(diagnoseOperationBindings(bindings, withUnsupportedEvaluator, ontologyV1).map(item => item.code), [
    'operation-unavailable', 'operation-pin-mismatch', 'binding-type-mismatch', 'operation-unavailable',
  ]);
  assert.equal(diagnoseOperationBindings(bindings, registryV1, { ...ontologyV1, schemaRevision: 33 })[0].code,
    'ontology-pin-mismatch');
  assert.equal(diagnoseOperationBindings(bindings, registryV1, null)[0].code, 'ontology-pin-required');
  assert.equal(diagnoseOperationBindings(bindings, { ...registryV1, tenant: 'tenant-b' }, ontologyV1)[0].code,
    'operation-catalog-unavailable');
  assert.deepEqual(diagnoseOperationBindings(null, null, null), []);
  assert.deepEqual(diagnoseOperationBindings({}, null, ontologyV1), []);
  assert.deepEqual(compareOperationBindings({}, null, ontologyV1), []);
});

test('v1/v2 comparison requires explicit candidate registration and reports changed semantics', () => {
  const binding = { task: 'Review', input: 'risk', sourceOperation: pinWorkflowOperation(stringOperation),
    operationSnapshot: stringOperation };
  const ontologyV2 = { tenant: 'tenant-a', catalog: 'procurement', version: 'v2', publicationRevision: 61, schemaRevision: 62 };
  const operationV2 = { ...stringOperation, ontologyVersion: 'v2', publicationRevision: 61, schemaRevision: 62, revision: 70 };
  const registryV2 = { tenant: 'tenant-a', catalog: 'procurement', ontologyVersion: 'v2', revision: 71,
    checkpointRevision: 72, operations: [operationV2] };
  assert.deepEqual(compareOperationBindings([binding], registryV2, ontologyV2), []);
  assert.equal(compareOperationBindings([binding], { ...registryV2, operations: [] }, ontologyV2)[0].code,
    'operation-requires-rebinding');
  const changed = { ...operationV2, property: 'risk-classification' };
  assert.equal(compareOperationBindings([binding], { ...registryV2, operations: [changed] }, ontologyV2)[0].code,
    'operation-semantics-changed');
});


test('host bridge reads authorized registered operations through its fixed tenant scope', async () => {
  const calls = [];
  const snapshot = { operations: [stringOperation], revision: 45, checkpointRevision: 45 };
  const api = createWorkflowDesignerApi({ tenant: 'A', execute: async command => {
    calls.push(command);
    return snapshot;
  }});
  assert.equal(await api.listOperations({ catalog: 'procurement', ontologyVersion: 'v1', revision: 45 }), snapshot);
  assert.deepEqual(calls, [{
    op: 'workflowOperations', tenant: 'A', catalog: 'procurement',
    ontologyVersion: 'v1', revision: 45,
  }]);
  await assert.rejects(() => api.listOperations({ tenant: 'B', catalog: 'procurement', ontologyVersion: 'v1' }),
    /tenant is fixed/);
});

test('host bridge requests server-side validation only for an already staged draft and forwards diagnostics', async () => {
  const calls = [];
  const report = { kind: 'workflow-draft-validation', ready: false, diagnostics: [{ code: 'malformed-bpmn' }],
    revision: 47, checkpointRevision: 47, draftRevision: 39, sideEffects: false };
  const api = createWorkflowDesignerApi({ tenant: 'A', execute: async command => {
    calls.push(command);
    return report;
  }});
  assert.equal(await api.validateDraft({ draft: 'approval-draft', revision: 47 }), report);
  assert.deepEqual(calls, [{
    op: 'workflowDraftValidate', tenant: 'A', draft: 'approval-draft', revision: 47,
  }]);
  assert.equal(calls.some(command => command.op === 'workflowDeploy'), false);
  assert.equal(report.sideEffects, false);
});

test('host bridge validates scope before dispatch and propagates authenticated gateway failures', async () => {
  let dispatches = 0;
  const api = createWorkflowDesignerApi({ tenant: 'A', execute: async () => {
    dispatches += 1;
    throw new Error('authorization denied');
  }});
  await assert.rejects(() => api.listOperations({ catalog: '', ontologyVersion: 'v1' }), /catalog/);
  await assert.rejects(() => api.validateDraft({ draft: 'draft', revision: -1 }), /revision/);
  await assert.rejects(() => api.validateDraft({ draft: 'draft', tenant: 'B' }), /tenant is fixed/);
  assert.equal(dispatches, 0);
  await assert.rejects(() => api.validateDraft({ draft: 'draft' }), /authorization denied/);
  assert.equal(dispatches, 1);
});
