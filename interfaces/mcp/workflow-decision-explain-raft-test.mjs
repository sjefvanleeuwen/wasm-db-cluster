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
  const request = mode === 'missing'
    ? { ...arguments_, caseRevision: caseRevision + 500 }
    : arguments_;
  const result = await client.callTool({ name: 'explain_decision', arguments: request });
  if (mode === 'visible') {
    assert.notEqual(result.isError, true);
    const explanation = result.structuredContent;
    assert.equal(explanation.kind, 'recorded-decision');
    assert.equal(explanation.reproduction, 'matched');
    assert.equal(explanation.decision.recorded.caseRevision, caseRevision);
    assert.equal(explanation.decision.recorded.activityId, 'Eligibility');
    assert.equal(explanation.decision.recorded.activityOccurrenceId, `A/risk-order-1:${caseRevision}`);
    assert.equal(explanation.decision.recorded.recordingRevision, revision);
    assert.equal(explanation.decision.recorded.inputSource, 'ontology-property');
    assert.deepEqual(explanation.decision.recorded.inputs, { risk: 'high' });
    assert.equal(explanation.decision.recorded.inputEvidence.risk.entityKey, 'order-1');
    assert.equal(explanation.decision.recorded.actor, 'alice');
    if (process.env.RAFTDB_TEST_RATIONALE !== undefined) {
      assert.equal(explanation.decision.recorded.rationale, process.env.RAFTDB_TEST_RATIONALE);
    }
    assert.equal(explanation.decision.evidence.matchedRule.result, 'manual');
    console.log('PASS: property-backed decision explanation replays pinned source evidence');
  } else {
    assert.equal(result.isError, true);
    assert.equal(result.structuredContent, undefined);
    console.log('PASS: property-backed decision explanation fails closed (' + mode + ')');
  }
} finally {
  await client.close();
}
