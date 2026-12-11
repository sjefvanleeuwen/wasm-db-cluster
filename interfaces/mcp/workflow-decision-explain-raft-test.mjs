import assert from 'node:assert/strict';
import { fileURLToPath } from 'node:url';
import { Client } from '@modelcontextprotocol/client';
import { StdioClientTransport } from '@modelcontextprotocol/client/stdio';

const mode = process.argv[2];
const caseRevision = Number(process.env.RAFTDB_TEST_CASE_REVISION);
const revision = Number(process.env.RAFTDB_TEST_RECORDING_REVISION);
assert.ok(Number.isSafeInteger(caseRevision) && caseRevision > 0);
assert.ok(Number.isSafeInteger(revision) && revision > 0);

const client = new Client({ name: 'raftdb-mcp-decision-explanation', version: '0.1.0' });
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
  const tool = tools.find(candidate => candidate.name === 'explain_decision');
  assert.ok(tool);
  assert.equal(tool.annotations.readOnlyHint, true);
  assert.equal(tool.annotations.openWorldHint, false);

  const arguments_ = { tenant: 'A', instance: 'risk-order-1', caseRevision, revision };
  if (mode === 'missing') {
    const result = await client.callTool({ name: 'explain_decision', arguments: {
      ...arguments_, caseRevision: caseRevision + 500,
    } });
    assert.equal(result.isError, true);
    assert.equal(result.structuredContent, undefined);
  } else {
    const result = await client.callTool({ name: 'explain_decision', arguments: arguments_ });
    if (mode !== 'visible') {
      assert.equal(result.isError, true);
      assert.equal(result.structuredContent, undefined);
    } else {
      assert.ok(result.structuredContent, JSON.stringify(result.content));
    const replay = await client.callTool({ name: 'explain_decision', arguments: arguments_ });
    assert.deepEqual(replay.structuredContent, result.structuredContent);

    const { decision } = result.structuredContent;
    assert.equal(result.structuredContent.kind, 'recorded-decision');
    assert.equal(result.structuredContent.reproduction, 'matched');
    assert.equal(decision.recorded.tenant, 'A');
    assert.equal(decision.recorded.instance, 'risk-order-1');
    assert.equal(decision.recorded.caseRevision, caseRevision);
    assert.equal(decision.recorded.recordingRevision, revision);
    assert.equal(decision.recorded.definition.id, 'RiskReview');
    assert.equal(decision.recorded.definition.version, 'v1');
    assert.equal(decision.recorded.operation, 'decision-table-exact-match-v1');
    assert.deepEqual(decision.recorded.inputs, { risk: 'high' });
    assert.deepEqual(decision.recorded.outputs, { decisionResult: 'manual' });
    assert.equal(decision.recorded.event, 'manual');
    assert.equal(decision.recorded.nextStep, 'ManualReview');
    assert.equal(decision.evidence.tableSource, 'workflow-definition');
    assert.deepEqual(decision.evidence.inputs, { risk: 'high' });
    assert.equal(decision.evidence.matchedRule.index, 1);
    assert.deepEqual(decision.evidence.matchedRule.when, { risk: 'high' });
      assert.equal(decision.evidence.matchedRule.result, 'manual');
    }
  }
  console.log('PASS: authenticated deterministic workflow decision explanation (' + mode + ')');
} finally {
  await client.close();
}
