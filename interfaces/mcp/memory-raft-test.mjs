import assert from 'node:assert/strict';
import { fileURLToPath } from 'node:url';
import { Client } from '@modelcontextprotocol/client';
import { StdioClientTransport } from '@modelcontextprotocol/client/stdio';

const client = new Client({ name: 'raftdb-mcp-note-integration', version: '0.1.0' });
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
  const scope = { tenant: 'A', catalog: 'memory', version: 'v1' };
  const evidence = JSON.parse(process.env.RAFTDB_TEST_NOTE_EVIDENCE);
  const note = { ...scope, note: 'mcp-note', text: 'Saved from MCP', source: 'urn:note:mcp', from: 0, ik: 'mcp-note-0001',
    evidence };
  async function tool(name, args) {
    const result = await client.callTool({ name, arguments: args });
    assert.ok(result.structuredContent, JSON.stringify(result.content));
    return result.structuredContent;
  }
  const receipt = await tool('append_note', note);
  const historyArgs = { ...scope, note: note.note, from: 6, to: 25, limit: 1 };
  if (process.argv[2] === 'minority') {
    assert.deepEqual(receipt, { state: 'unconfirmed', ik: note.ik, retryWithSameKey: true });
    const history = await client.callTool({ name: 'read_note_history', arguments: historyArgs });
    assert.equal(history.isError, true);
    assert.equal(history.structuredContent, undefined);
  } else {
    assert.equal(receipt.state, 'committed');
    assert.deepEqual(await tool('append_note', note), receipt);
    const result = await tool('read_note', { ...scope, note: note.note, at: 20 });
    assert.equal(result.note.recordingRevision, receipt.revision);
    assert.equal(result.note.recordedBy, 'alice');
    assert.equal(result.note.source, note.source);
    assert.equal(result.note.evidence.at, evidence.at);
    assert.equal(result.note.evidence.revision, evidence.revision);
    assert.equal(result.note.evidence.assertion.assertion, evidence.assertion);
    assert.equal(result.note.evidence.assertion.source, 'urn:evidence:signed-receipt');
    const history = await tool('read_note_history', { ...historyArgs, revision: receipt.revision });
    assert.deepEqual(history, { kind: 'asserted', ...scope, note: note.note, revision: receipt.revision,
      from: 6, to: 25, nextFrom: null, rows: [{ validFrom: 6, validTo: 25, note: result.note }] });
    const correction = { ...note, proposal: 'mcp-proposal', source: 'urn:note:correction', text: 'Corrected from MCP',
      expected: receipt.revision, ik: 'mcp-note-0002' };
    const proposed = await tool('propose_note_correction', correction);
    assert.equal(proposed.state, 'pending');
    const status = await tool('read_note_proposal', { ...scope, proposal: correction.proposal });
    assert.equal(status.proposal.state, 'pending');
    assert.deepEqual(status.proposal.evidence, result.note.evidence);
    const afterProposal = await tool('read_note_history', historyArgs);
    assert.deepEqual(afterProposal.rows, history.rows);
    const denied = await tool('review_note_correction', {
      ...scope, proposal: correction.proposal, decision: 'approve', ik: 'mcp-note-0003',
    });
    assert.deepEqual(denied, { state: 'rejected', ik: 'mcp-note-0003', reason: 'Authorization denied' });
  }
} finally {
  await client.close();
}
