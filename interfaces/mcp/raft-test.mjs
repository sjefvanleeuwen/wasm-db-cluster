import assert from 'node:assert/strict';
import { fileURLToPath } from 'node:url';
import { Client } from '@modelcontextprotocol/client';
import { StdioClientTransport } from '@modelcontextprotocol/client/stdio';

const client = new Client({ name: 'raftdb-mcp-integration', version: '0.1.0' });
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
  assert.deepEqual(tools.map(tool => tool.name).sort(),
    ['append_note', 'apply_workflow_migration', 'execute_workflow_action', 'explain_decision', 'explain_inference', 'preview_candidate_rule', 'preview_decision', 'preview_ontology_impact', 'preview_token_program_migration',
      'propose_note_correction', 'propose_token_program_migration', 'propose_workflow_action',
      'read_fact', 'read_history', 'read_note', 'read_note_history', 'read_note_proposal', 'read_task', 'read_workflow_action', 'read_workflow_impact', 'read_workflow_state',
      'recall', 'review_note_correction', 'review_workflow_action', 'review_workflow_migration', 'traverse']);
  const scope = { tenant: 'A', catalog: 'trade', version: 'v1', at: 10 };
  const coordinates = { ...scope, classId: 'order', key: 'p1', evidencePredicate: 'supplier-link' };
  const note = await client.callTool({ name: 'recall', arguments: coordinates });
  const inferred = await client.callTool({ name: 'explain_inference', arguments: {
    ...scope, predicate: 'supplies', entity: 's1', direction: 'outgoing',
  } });
  if (process.argv[2] === 'revoked') {
    assert.equal(note.isError, true);
    assert.equal(note.structuredContent, undefined);
    assert.equal(inferred.isError, true);
  } else {
    assert.notEqual(note.isError, true, JSON.stringify(note.content));
    const data = note.structuredContent;
    assert.equal(data.facts[0].properties.total['$raftdb.scalar/v1'].value, '0.10');
    const beforeAdoption = await client.callTool({ name: 'recall', arguments: {
      ...coordinates, revision: Number(process.env.RAFTDB_TEST_SCHEMA_REVISION) - 1,
    } });
    assert.equal(beforeAdoption.isError, true);
    assert.equal(beforeAdoption.structuredContent, undefined);
    if (process.argv[2] === 'masked') {
      assert.deepEqual(data.assertions, []);
      assert.deepEqual(inferred.structuredContent.conclusions, []);
      assert.doesNotMatch(JSON.stringify(note), /urn:graphql:(invoice|contract)|recordingRevision/);
    } else {
      assert.ok(data.assertions.some(row => row.values.source === 'urn:graphql:invoice'));
      assert.ok(data.assertions[0].values.recordingRevision <= data.revision);
      assert.equal(inferred.structuredContent.kind, 'inferred');
      const proofs = inferred.structuredContent.conclusions[0].values.proofs;
      assert.equal(proofs.length, process.argv[2] === 'one-proof' ? 1 : 2);
      if (process.argv[2] === 'one-proof') assert.doesNotMatch(JSON.stringify(proofs), /purchase-contract/);
      const draft = await client.callTool({ name: 'preview_ontology_impact', arguments: {
        tenant: 'A', draft: 'graph-v2', revision: Number(process.env.RAFTDB_TEST_DRAFT_REVISION), at: 10,
      } });
      assert.equal(draft.structuredContent?.kind, 'proposal', JSON.stringify(draft.content));
      assert.equal(draft.structuredContent.preview.base.version, 'v1');
      assert.equal(draft.structuredContent.preview.draft.version, 'v2');
      if (process.argv[2] === 'one-proof') {
        assert.doesNotMatch(JSON.stringify(draft.structuredContent.preview.facts), /purchase-contract/);
      }
      const traversal = await client.callTool({ name: 'traverse', arguments: {
        ...scope, direction: 'outgoing', entity: 'p1', predicate: 'supplier-link',
      } });
      assert.equal(traversal.structuredContent.assertions[0].values.object, 's1');
      const { at, ...historyScope } = scope;
      const history = await client.callTool({ name: 'read_history', arguments: {
        ...historyScope, classId: 'order', key: 'p1', from: 0, to: 11,
      } });
      assert.equal(history.structuredContent.facts[0].validTo, 11);
      const foreign = await client.callTool({ name: 'recall', arguments: { ...coordinates, tenant: 'B' } });
      assert.equal(foreign.isError, true);
    }
  }
} finally {
  await client.close();
}
