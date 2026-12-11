import assert from 'node:assert/strict';
import test from 'node:test';
import {
  compareOperationBindings,
  createSyntriqDesignerProps,
  diagnoseOperationBindings,
  listRegisteredOperationChoices,
  pinWorkflowOperation,
} from './syntriq-adapter.mjs';

const ontologyV1 = { catalog: 'procurement', version: 'v1', publicationRevision: 31, schemaRevision: 32 };
const operationV1 = {
  tenant: 'A', operation: 'supplier-risk', version: 'v1', kind: 'property',
  catalog: 'procurement', ontologyVersion: 'v1', publicationRevision: 31, schemaRevision: 32,
  property: 'risk', inputClass: 'supplier', type: 'string', relation: 'supplier', field: 'risk',
  evaluator: 'property-exact-match-v1', revision: 40,
};

test('designer XML changes and save stay draft-only and preserve async save failures', async () => {
  const changes = [];
  const saves = [];
  const props = createSyntriqDesignerProps({
    xml: '<definitions/>', fileName: 'approval.bpmn',
    onDraftChange: change => changes.push(change),
    saveDraft: async draft => { saves.push(draft); return { saved: true }; },
    onSnapshot: snapshot => snapshot,
  });
  assert.equal(props.initialXml, '<definitions/>');
  assert.equal(props.initialFileName, 'approval.bpmn');
  props.onChange('<definitions id="updated"/>');
  assert.deepEqual(changes, [{ xml: '<definitions id="updated"/>', dirty: true }]);
  assert.deepEqual(await props.onSave('<definitions id="saved"/>', 'saved.bpmn'), { saved: true });
  assert.deepEqual(saves, [{ xml: '<definitions id="saved"/>', fileName: 'saved.bpmn' }]);
  assert.equal(Object.keys(props).includes('onPublish'), false);

  const failing = createSyntriqDesignerProps({ xml: '', fileName: 'draft.bpmn', onDraftChange() {},
    saveDraft: async () => { throw new Error('draft store unavailable'); } });
  await assert.rejects(() => failing.onSave('<definitions/>', 'draft.bpmn'), /draft store unavailable/);
});

test('operation choices are limited to complete visible rows for the exact adopted publication', () => {
  const stale = { ...operationV1, version: 'old', ontologyVersion: 'v0' };
  const malformed = { ...operationV1, revision: 0 };
  const choices = listRegisteredOperationChoices([stale, malformed, operationV1], ontologyV1);
  assert.equal(choices.length, 1);
  assert.deepEqual(choices[0].value, pinWorkflowOperation(operationV1));
  assert.equal(choices[0].type, 'string');
  assert.match(choices[0].label, /supplier-risk@v1/);
  assert.equal(listRegisteredOperationChoices([operationV1], ontologyV1, { type: 'decimal' }).length, 0);
});

test('draft diagnostics reject missing, stale, and cross-publication operation selections', () => {
  const pinned = pinWorkflowOperation(operationV1);
  const bindings = [
    { task: 'Review', input: 'risk', sourceOperation: pinned },
    { task: 'Review', input: 'unknown', sourceOperation: { operation: 'missing', version: 'v1' } },
    { task: 'Review', input: 'stale', sourceOperation: { ...pinned, registryRevision: 39 } },
    { task: 'Review', input: 'wrong-type', type: 'decimal', sourceOperation: pinned },
  ];
  const diagnostics = diagnoseOperationBindings(bindings, [operationV1], ontologyV1);
  assert.deepEqual(diagnostics.map(item => item.code), ['operation-unavailable', 'operation-pin-mismatch', 'binding-type-mismatch']);
  assert.equal(diagnoseOperationBindings(bindings, [operationV1], {
    ...ontologyV1, schemaRevision: 33,
  })[0].code, 'ontology-pin-mismatch');
  assert.equal(diagnoseOperationBindings(bindings, [operationV1], null)[0].code, 'ontology-pin-required');
});

test('v1/v2 comparison requires explicit compatible operation registration under the candidate pin', () => {
  const binding = { task: 'Review', input: 'risk', sourceOperation: pinWorkflowOperation(operationV1),
    operationSnapshot: operationV1 };
  const ontologyV2 = { catalog: 'procurement', version: 'v2', publicationRevision: 51, schemaRevision: 52 };
  const operationV2 = { ...operationV1, ontologyVersion: 'v2', publicationRevision: 51,
    schemaRevision: 52, revision: 60 };
  assert.deepEqual(compareOperationBindings([binding], [operationV2], ontologyV2), []);
  assert.equal(compareOperationBindings([binding], [], ontologyV2)[0].code, 'operation-requires-rebinding');
  const changed = { ...operationV2, property: 'risk-classification' };
  assert.equal(compareOperationBindings([binding], [changed], ontologyV2)[0].code, 'operation-semantics-changed');
});

