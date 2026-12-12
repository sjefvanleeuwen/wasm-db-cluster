import assert from 'node:assert/strict';
import { fileURLToPath } from 'node:url';
import { Client } from '@modelcontextprotocol/client';
import { StdioClientTransport } from '@modelcontextprotocol/client/stdio';

const caseRevision = Number(process.env.RAFTDB_TEST_CASE_REVISION);
const revision = Number(process.env.RAFTDB_TEST_RECORDING_REVISION);
const selectedRevision = Number(process.env.RAFTDB_TEST_SELECTED_REVISION);
const mode = process.argv[2] ?? 'full';
assert.ok(Number.isSafeInteger(caseRevision) && caseRevision > 0);
assert.ok(Number.isSafeInteger(revision) && revision > 0);
assert.ok(Number.isSafeInteger(selectedRevision) && selectedRevision >= 0);

const client = new Client({ name: 'raftdb-mcp-decision-preview', version: '0.1.0' });
await client.connect(new StdioClientTransport({
  command: process.execPath,
  args: [fileURLToPath(new URL('./server.mjs', import.meta.url))],
  env: {
    RAFTDB_HTTPS_ORIGIN: process.env.RAFTDB_HTTPS_ORIGIN,
    RAFTDB_HTTPS_CA: process.env.RAFTDB_HTTPS_CA,
    RAFTDB_ACCESS_TOKEN: process.env.RAFTDB_ACCESS_TOKEN,
  },
}));
try {
  const { tools } = await client.listTools();
  const previewTool = tools.find(candidate => candidate.name === 'preview_decision');
  assert.ok(previewTool);
  assert.equal(previewTool.annotations.readOnlyHint, true);
  assert.equal(previewTool.annotations.openWorldHint, false);
  const candidateTool = tools.find(candidate => candidate.name === 'preview_candidate_rule');
  assert.ok(candidateTool);
  assert.equal(candidateTool.annotations.readOnlyHint, true);
  assert.equal(candidateTool.annotations.openWorldHint, false);
  assert.ok(tools.some(candidate => candidate.name === 'read_workflow_state'));

  const candidateDmnMode = mode === 'candidate-dmn';
  const feelDecimalMode = mode === 'feel-decimal-candidate';
  const stateArgs = { tenant: 'A', instance: feelDecimalMode ? 'risk-feel-decimal-boundary' :
    candidateDmnMode ? 'risk-candidate-dmn-preview' : 'risk-order-1' };
  let before;
  if (mode !== 'tenant-denied') {
    before = await client.callTool({ name: 'read_workflow_state', arguments: stateArgs });
    assert.ok(before.structuredContent, JSON.stringify(before.content));
  }
  if (feelDecimalMode) {
    const arguments_ = { tenant: 'A', instance: 'risk-feel-decimal-boundary', caseRevision, revision, selectedRevision };
    const baseline = await client.callTool({ name: 'preview_decision', arguments: arguments_ });
    assert.notEqual(baseline.isError, true, JSON.stringify(baseline.content));
    assert.equal(baseline.structuredContent.preview.outcome, 'matched');
    assert.equal(baseline.structuredContent.preview.event, 'approve');
    assert.equal(baseline.structuredContent.preview.selectedRevision, selectedRevision);
    const candidateRules = [{ when: { amount: '>= 100.00', guard: '-' }, result: 'approve' }];
    const candidate = await client.callTool({ name: 'preview_candidate_rule',
      arguments: { ...arguments_, candidateRules } });
    assert.notEqual(candidate.isError, true, JSON.stringify(candidate.content));
    assert.equal(candidate.structuredContent.baseline.event, 'approve');
    assert.equal(candidate.structuredContent.candidate.outcome, 'matched');
    assert.equal(candidate.structuredContent.candidate.event, 'approve');
    assert.equal(candidate.structuredContent.candidate.ruleSource, 'candidate');
    const replay = await client.callTool({ name: 'preview_candidate_rule',
      arguments: { ...arguments_, candidateRules } });
    assert.deepEqual(replay.structuredContent, candidate.structuredContent);
    const after = await client.callTool({ name: 'read_workflow_state', arguments: stateArgs });
    assert.deepEqual(after.structuredContent.state, before.structuredContent.state);
    console.log('PASS: MCP decimal FEEL baseline/candidate preview is deterministic and read-only');
  } else if (candidateDmnMode) {
    const arguments_ = { tenant: 'A', instance: 'risk-candidate-dmn-preview', caseRevision, revision, selectedRevision };
    const overlappingCandidates = [
      { when: { risk: 'medium', reviewStatus: 'not-applicable' }, result: 'approve' },
      { when: { risk: 'medium', reviewStatus: 'not-applicable' }, result: 'manual' },
    ];
    const firstHit = await client.callTool({
      name: 'preview_candidate_rule',
      arguments: { ...arguments_, candidateRules: overlappingCandidates, candidateHitPolicy: 'first' },
    });
    assert.notEqual(firstHit.isError, true, JSON.stringify(firstHit.content));
    assert.equal(firstHit.structuredContent.baseline.event, 'manual');
    assert.equal(firstHit.structuredContent.baseline.hitPolicy, 'unique');
    assert.equal(firstHit.structuredContent.candidate.event, 'approve');
    assert.equal(firstHit.structuredContent.candidate.hitPolicy, 'first');
    const uniqueHit = await client.callTool({
      name: 'preview_candidate_rule',
      arguments: { ...arguments_, candidateRules: overlappingCandidates, candidateHitPolicy: 'unique' },
    });
    assert.equal(uniqueHit.isError, true, JSON.stringify(uniqueHit.content));
    const fallbackRules = [{ when: { risk: 'high', reviewStatus: 'manual' }, result: 'manual' }];
    const defaultPreview = await client.callTool({
      name: 'preview_candidate_rule',
      arguments: { ...arguments_, candidateRules: fallbackRules, candidateDefault: 'approve' },
    });
    assert.notEqual(defaultPreview.isError, true, JSON.stringify(defaultPreview.content));
    assert.equal(defaultPreview.structuredContent.baseline.event, 'manual');
    assert.equal(defaultPreview.structuredContent.candidate.outcome, 'defaulted');
    assert.equal(defaultPreview.structuredContent.candidate.event, 'approve');
    const after = await client.callTool({ name: 'read_workflow_state', arguments: stateArgs });
    assert.deepEqual(after.structuredContent.state, before.structuredContent.state);
    assert.ok(after.structuredContent.asOfRevision >= before.structuredContent.asOfRevision);
    console.log('PASS: MCP candidate DMN hit policy, default event and read-only state on candidate case');
  } else if (mode === 'tenant-denied') {
    // Alice's existing tenant-A candidate is known to succeed in full mode.
    // The tenant-B caller must be denied for that same object, not a missing B object.
    const denied = await client.callTool({
      name: 'preview_candidate_rule',
      arguments: {
        tenant: 'A', instance: 'risk-order-1', caseRevision, revision, selectedRevision,
        candidateRules: [
          { when: { risk: 'low' }, result: 'approve' },
          { when: { risk: 'high' }, result: 'approve' },
        ],
      },
    });
    assert.equal(denied.isError, true, JSON.stringify(denied.content));
    console.log('PASS: tenant-B caller is denied for existing tenant-A candidate');
  } else if (mode === 'masked') {
    const maskedCandidate = await client.callTool({
      name: 'preview_candidate_rule',
      arguments: {
        tenant: 'A', instance: 'risk-order-1', caseRevision, revision, selectedRevision,
        candidateRules: [{ when: { risk: 'high' }, result: 'approve' }],
      },
    });
    assert.equal(maskedCandidate.isError, true, JSON.stringify(maskedCandidate.content));
    const after = await client.callTool({ name: 'read_workflow_state', arguments: stateArgs });
    assert.deepEqual(after.structuredContent.state, before.structuredContent.state);
    console.log('PASS: masked source evidence is unavailable to MCP candidate preview');
  } else {
    const arguments_ = { tenant: 'A', instance: 'risk-order-1', caseRevision, revision, selectedRevision };
  const result = await client.callTool({ name: 'preview_decision', arguments: arguments_ });
  assert.notEqual(result.isError, true, JSON.stringify(result.content));
  assert.ok(result.structuredContent, JSON.stringify(result.content));
  const replay = await client.callTool({ name: 'preview_decision', arguments: arguments_ });
  assert.deepEqual(replay.structuredContent, result.structuredContent);
  const { preview } = result.structuredContent;
  assert.equal(result.structuredContent.kind, 'counterfactual-preview');
  assert.equal(preview.outcome, 'matched');
  assert.equal(preview.selectedRevision, selectedRevision);
  assert.equal(preview.validTime, 202);
  assert.equal(preview.event, 'manual');
  assert.equal(preview.nextStep, 'ManualReview');
  assert.deepEqual(preview.inputs, { risk: 'high' });
  assert.equal(preview.inputEvidence.risk.entityKey, 'order-1');
  assert.equal(preview.inputEvidence.risk.selectedRevision, selectedRevision);

  const candidateRules = [
    { when: { risk: 'low' }, result: 'approve' },
    { when: { risk: 'high' }, result: 'approve' },
  ];
  const candidateArgs = { ...arguments_, candidateRules };
  const candidateResult = await client.callTool({
    name: 'preview_candidate_rule', arguments: candidateArgs,
  });
  assert.notEqual(candidateResult.isError, true, JSON.stringify(candidateResult.content));
  assert.ok(candidateResult.structuredContent, JSON.stringify(candidateResult.content));
  assert.equal(candidateResult.structuredContent.kind, 'candidate-rule-preview');
  assert.equal(candidateResult.structuredContent.recorded.recordingRevision, revision);
  assert.equal(candidateResult.structuredContent.baseline.event, 'manual');
  assert.equal(candidateResult.structuredContent.baseline.nextStep, 'ManualReview');
  assert.equal(candidateResult.structuredContent.candidate.event, 'approve');
  assert.equal(candidateResult.structuredContent.candidate.nextStep, 'Approved');
  assert.deepEqual(candidateResult.structuredContent.candidate.candidateRules, candidateRules);
  assert.deepEqual(candidateResult.structuredContent.comparison,
    { outcomeChanged: false, eventChanged: true });
  const candidateReplay = await client.callTool({
    name: 'preview_candidate_rule', arguments: candidateArgs,
  });
  assert.deepEqual(candidateReplay.structuredContent, candidateResult.structuredContent);

  const overlappingCandidates = [
    { when: { risk: 'high' }, result: 'approve' },
    { when: { risk: 'high' }, result: 'manual' },
  ];
  const firstHit = await client.callTool({
    name: 'preview_candidate_rule',
    arguments: { ...arguments_, candidateRules: overlappingCandidates, candidateHitPolicy: 'first' },
  });
  assert.notEqual(firstHit.isError, true, JSON.stringify(firstHit.content));
  assert.equal(firstHit.structuredContent.baseline.hitPolicy, 'unique');
  assert.equal(firstHit.structuredContent.candidate.hitPolicy, 'first');
  assert.equal(firstHit.structuredContent.candidate.event, 'approve');
  const uniqueHit = await client.callTool({
    name: 'preview_candidate_rule',
    arguments: { ...arguments_, candidateRules: overlappingCandidates, candidateHitPolicy: 'unique' },
  });
  assert.equal(uniqueHit.isError, true, JSON.stringify(uniqueHit.content));
  const invalidHitPolicy = await client.callTool({
    name: 'preview_candidate_rule',
    arguments: { ...arguments_, candidateRules, candidateHitPolicy: 'collect' },
  });
  assert.equal(invalidHitPolicy.isError, true, JSON.stringify(invalidHitPolicy.content));
  const unsupportedCandidateDefault = await client.callTool({
    name: 'preview_candidate_rule',
    arguments: { ...arguments_, candidateRules, candidateDefault: 'approve' },
  });
  assert.equal(unsupportedCandidateDefault.isError, true, JSON.stringify(unsupportedCandidateDefault.content));

  const rejectedCandidates = [
    ['unknown input field', [{ when: { 'not-an-input': 'high' }, result: 'approve' }]],
    ['invalid result event', [{ when: { risk: 'high' }, result: 'unpublished-event' }]],
    ['too many candidate rows', Array.from({ length: 65 }, (_, index) =>
      ({ when: { risk: String(index) }, result: 'approve' }))],
    ['candidate table byte limit', Array.from({ length: 20 }, () =>
      ({ when: { risk: 'x'.repeat(240) }, result: 'approve' }))],
  ];
  for (const [label, candidateRules] of rejectedCandidates) {
    const rejected = await client.callTool({
      name: 'preview_candidate_rule', arguments: { ...arguments_, candidateRules },
    });
    assert.equal(rejected.isError, true, label + ': ' + JSON.stringify(rejected.content));
  }
  const crossTenant = await client.callTool({
    name: 'preview_candidate_rule',
    arguments: { ...candidateArgs, tenant: 'B' },
  });
  assert.equal(crossTenant.isError, true, JSON.stringify(crossTenant.content));

  const after = await client.callTool({ name: 'read_workflow_state', arguments: stateArgs });
  assert.deepEqual(after.structuredContent.state, before.structuredContent.state);
  assert.equal(after.structuredContent.state.instanceRevision,
    before.structuredContent.state.instanceRevision);
  assert.equal(after.structuredContent.state.dataRevision,
    before.structuredContent.state.dataRevision);
  assert.ok(after.structuredContent.asOfRevision >= before.structuredContent.asOfRevision);
  console.log('PASS: authenticated deterministic read-only workflow decision preview and candidate-rule rejection cases');
  }
} finally {
  await client.close();
}
