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
  assert.deepEqual(tools.map(tool => tool.name).sort(), ['read_fact', 'read_history', 'recall', 'traverse']);
  const scope = { tenant: 'A', catalog: 'trade', version: 'v1', at: 10 };
  const coordinates = { ...scope, classId: 'order', key: 'p1', evidencePredicate: 'supplier-link' };
  const note = await client.callTool({ name: 'recall', arguments: coordinates });
  if (process.argv[2] === 'revoked') {
    assert.equal(note.isError, true);
    assert.equal(note.structuredContent, undefined);
  } else {
    assert.notEqual(note.isError, true, JSON.stringify(note.content));
    const data = note.structuredContent;
    assert.equal(data.facts[0].properties.total['$raftdb.scalar/v1'].value, '0.10');
    if (process.argv[2] === 'masked') {
      assert.deepEqual(data.assertions, []);
      assert.doesNotMatch(JSON.stringify(note), /urn:graphql:invoice|recordingRevision/);
    } else {
      assert.equal(data.assertions[0].values.source, 'urn:graphql:invoice');
      assert.ok(data.assertions[0].values.recordingRevision <= data.revision);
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
