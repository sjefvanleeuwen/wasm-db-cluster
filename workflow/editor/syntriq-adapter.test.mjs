import assert from 'node:assert/strict';
import test from 'node:test';
import {
  compareOperationBindings,
  createWorkflowDesignerApi,
  createSameOriginWorkflowDesignerApi,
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



test('local designer save and reopen remain separate from explicit tenant-bound publication', async () => {
  const saved = new Map();
  const publications = [];
  const ontology = { tenant: 'tenant-a', catalog: 'procurement', version: 'v1', publicationRevision: 31, schemaRevision: 32 };
  const api = createWorkflowDesignerApi({ tenant: 'tenant-a', execute: async () => ({ outcome: 'applied' }),
    publish: async payload => { publications.push(payload); return { publication: { publicationRevision: 40 } }; } });
  const first = createSyntriqDesignerProps({ xml: '', fileName: 'approval.bpmn', onDraftChange() {},
    saveDraft: async draft => { saved.set('approval', draft); return { saved: true }; } });
  await first.onSave('<definitions id="approval-v2"/>', 'approval.bpmn');
  assert.equal(publications.length, 0, 'designer Save must never publish');
  const reopened = saved.get('approval');
  assert.equal(reopened.xml, '<definitions id="approval-v2"/>');
  const second = createSyntriqDesignerProps({ xml: reopened.xml, fileName: reopened.fileName,
    onDraftChange() {}, saveDraft: async draft => { saved.set('approval', draft); } });
  assert.equal(second.initialXml, reopened.xml);
  assert.equal(publications.length, 0, 'reopening a local project must never publish');

  const project = { ontology, definition: 'approval', version: 'v2', draft: 'approval-v2',
    entry: 'approval.bpmn', files: { 'approval.bpmn': 'PGRlZmluaXRpb25zLz4=' },
    bindings: { ontology: { catalog: 'procurement', version: 'v1' }, tasks: [] } };
  const result = await api.publishWorkflow(project);
  assert.deepEqual(result, { publication: { publicationRevision: 40 } });
  assert.equal(publications.length, 1);
  assert.equal(publications[0].tenant, 'tenant-a');
  assert.equal(publications[0].draft, 'approval-v2');
  assert.equal('ontology' in publications[0], false, 'the selected immutable catalog/version is in the authoritative binding');
});

test('explicit publication rejects invalid or stale binding payloads before gateway access', async () => {
  const calls = [];
  const ontology = { tenant: 'tenant-a', catalog: 'procurement', version: 'v1' };
  const valid = { ontology, definition: 'approval', version: 'v2', draft: 'approval-v2', entry: 'approval.bpmn',
    files: { 'approval.bpmn': 'PGRlZmluaXRpb25zLz4=' },
    bindings: { ontology: { catalog: 'procurement', version: 'v1' }, tasks: [] } };
  const api = createWorkflowDesignerApi({ tenant: 'tenant-a', execute: async () => ({}),
    publish: async payload => { calls.push(payload); throw new Error('stale ontology or publication rejected'); } });
  await assert.rejects(() => api.publishWorkflow({ ...valid, tenant: 'tenant-b' }), /tenant is fixed/);
  await assert.rejects(() => api.publishWorkflow({ ...valid, definition: '../admin' }), /valid workflow identifier/);
  await assert.rejects(() => api.publishWorkflow({ ...valid, entry: 'missing.bpmn' }), /entry must name/);
  await assert.rejects(() => api.publishWorkflow({ ...valid, files: { '../secret.bpmn': 'AA==' } }), /safe paths/);
  await assert.rejects(() => api.publishWorkflow({ ...valid, ontology: { ...ontology, version: 'v2' } }), /match the selected ontology/);
  assert.equal(calls.length, 0);
  await assert.rejects(() => api.publishWorkflow(valid), /stale ontology or publication rejected/);
  assert.equal(calls.length, 1, 'server-side stale/policy diagnostics propagate without retry or implicit publish');
  assert.equal(calls[0].tenant, 'tenant-a');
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


test('same-origin host transport uses caller bearer credentials and fixed workflow gateway routes', async () => {
  const calls = [];
  let credential = 'first.credential';
  const api = createSameOriginWorkflowDesignerApi({
    tenant: 'tenant-a',
    getCredential: () => credential,
    fetchImpl: async (path, options) => {
      calls.push({ path, options });
      return { ok: true, status: 200, json: async () => ({ accepted: true }) };
    },
  });

  assert.deepEqual(await api.listOperations({ catalog: 'procurement', ontologyVersion: 'v1' }), { accepted: true });
  assert.equal(calls[0].path, '/v1/execute');
  assert.equal(calls[0].options.method, 'POST');
  assert.equal(calls[0].options.credentials, 'omit');
  assert.equal(calls[0].options.cache, 'no-store');
  assert.equal(calls[0].options.redirect, 'error');
  assert.equal(calls[0].options.headers.authorization, 'Bearer first.credential');
  assert.deepEqual(JSON.parse(calls[0].options.body), {
    op: 'workflowOperations', tenant: 'tenant-a', catalog: 'procurement', ontologyVersion: 'v1',
  });

  credential = 'rotated.credential';
  const project = {
    ontology: { tenant: 'tenant-a', catalog: 'procurement', version: 'v1' },
    definition: 'approval', version: 'v2', draft: 'approval-v2', entry: 'approval.bpmn',
    files: { 'approval.bpmn': 'PGRlZmluaXRpb25zLz4=' },
    bindings: { ontology: { catalog: 'procurement', version: 'v1' }, tasks: [] },
  };
  await api.publishWorkflow(project);
  assert.equal(calls[1].path, '/v1/workflow/publish');
  assert.equal(calls[1].options.headers.authorization, 'Bearer rotated.credential');
  assert.equal(JSON.parse(calls[1].options.body).draft, 'approval-v2');
});

test('same-origin host transport rejects missing credentials and propagates stale publication errors without retries', async () => {
  let dispatches = 0;
  let credential;
  const api = createSameOriginWorkflowDesignerApi({
    tenant: 'tenant-a',
    getCredential: () => credential,
    fetchImpl: async () => {
      dispatches += 1;
      return { ok: false, status: 409, json: async () => ({ error: 'Selected ontology publication is stale' }) };
    },
  });
  await assert.rejects(() => api.listOperations({ catalog: 'procurement', ontologyVersion: 'v1' }), /bearer credential/);
  assert.equal(dispatches, 0);

  credential = 'valid.credential';
  const project = {
    ontology: { tenant: 'tenant-a', catalog: 'procurement', version: 'v1' },
    definition: 'approval', version: 'v2', draft: 'approval-v2', entry: 'approval.bpmn',
    files: { 'approval.bpmn': 'PGRlZmluaXRpb25zLz4=' },
    bindings: { ontology: { catalog: 'procurement', version: 'v1' }, tasks: [] },
  };
  await assert.rejects(() => api.publishWorkflow(project), /Selected ontology publication is stale/);
  assert.equal(dispatches, 1, 'stale authenticated publications are never retried');
});


test('successful workflow publication propagates malformed JSON and body-read failures without retry', async () => {
  const project = {
    ontology: { tenant: 'tenant-a', catalog: 'procurement', version: 'v1' },
    definition: 'approval', version: 'v2', draft: 'approval-v2', entry: 'approval.bpmn',
    files: { 'approval.bpmn': 'PGRlZmluaXRpb25zLz4=' },
    bindings: { ontology: { catalog: 'procurement', version: 'v1' }, tasks: [] },
  };
  for (const [label, bodyError] of [
    ['truncated JSON', new SyntaxError('Unexpected end of JSON input')],
    ['body read rejection', new TypeError('response stream failed')],
  ]) {
    let dispatches = 0;
    const api = createSameOriginWorkflowDesignerApi({
      tenant: 'tenant-a',
      getCredential: () => 'valid.credential',
      fetchImpl: async () => {
        dispatches += 1;
        return { ok: true, status: 200, json: async () => { throw bodyError; } };
      },
    });
    await assert.rejects(() => api.publishWorkflow(project), error => error === bodyError, label);
    assert.equal(dispatches, 1, `${label} is propagated without retrying publication`);
  }
});
