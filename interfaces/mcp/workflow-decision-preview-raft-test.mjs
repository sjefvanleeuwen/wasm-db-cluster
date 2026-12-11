import assert from 'node:assert/strict';
import { fileURLToPath } from 'node:url';
import { Client } from '@modelcontextprotocol/client';
import { StdioClientTransport } from '@modelcontextprotocol/client/stdio';

const caseRevision = Number(process.env.RAFTDB_TEST_CASE_REVISION);
const revision = Number(process.env.RAFTDB_TEST_RECORDING_REVISION);
const selectedRevision = Number(process.env.RAFTDB_TEST_SELECTED_REVISION);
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
  assert.ok(tools.some(candidate => candidate.name === 'read_workflow_state'));

  const stateArgs = { tenant: 'A', instance: 'risk-order-1' };
  const before = await client.callTool({ name: 'read_workflow_state', arguments: stateArgs });
  assert.ok(before.structuredContent, JSON.stringify(before.content));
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

  const after = await client.callTool({ name: 'read_workflow_state', arguments: stateArgs });
  assert.deepEqual(after.structuredContent.state, before.structuredContent.state);
  assert.equal(after.structuredContent.state.instanceRevision,
    before.structuredContent.state.instanceRevision);
  assert.equal(after.structuredContent.state.dataRevision,
    before.structuredContent.state.dataRevision);
  assert.ok(after.structuredContent.asOfRevision >= before.structuredContent.asOfRevision);
  console.log('PASS: authenticated deterministic read-only workflow decision preview');
} finally {
  await client.close();
}
