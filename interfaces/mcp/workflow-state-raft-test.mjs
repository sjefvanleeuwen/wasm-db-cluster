import assert from 'node:assert/strict';
import { fileURLToPath } from 'node:url';
import { Client } from '@modelcontextprotocol/client';
import { StdioClientTransport } from '@modelcontextprotocol/client/stdio';

async function connect(accessToken) {
  const client = new Client({ name: 'raftdb-mcp-workflow-state', version: '0.1.0' });
  await client.connect(new StdioClientTransport({
    command: process.execPath,
    args: [fileURLToPath(new URL('./server.mjs', import.meta.url))],
    env: {
      RAFTDB_HTTPS_ORIGIN: process.env.RAFTDB_HTTPS_ORIGIN,
      RAFTDB_HTTPS_CA: process.env.RAFTDB_HTTPS_CA,
      RAFTDB_ACCESS_TOKEN: accessToken,
    },
  }));
  return client;
}

const mode = process.argv[2];
const alice = await connect(process.env.RAFTDB_ACCESS_TOKEN);
try {
  const args = { tenant: 'A', instance: 'order42' };
  const current = await alice.callTool({ name: 'read_workflow_state', arguments: args });
  assert.ok(current.structuredContent, JSON.stringify(current.content));
  assert.deepEqual(Object.keys(current.structuredContent).sort(), ['asOfRevision', 'instance', 'state', 'tenant']);
  assert.equal(current.structuredContent.tenant, 'A');
  assert.equal(current.structuredContent.instance, 'order42');

  if (mode === 'readable') {
    const { state, asOfRevision } = current.structuredContent;
    assert.equal(state.state, 'review');
    assert.equal(state.definition, 'OrderApproval');
    assert.equal(state.version, 'v1');
    assert.equal(state.instanceRevision, 2);
    assert.ok(Number.isSafeInteger(asOfRevision) && asOfRevision >= state.dataRevision);

    const startRevision = Number(process.env.RAFTDB_TEST_WORKFLOW_START_REVISION);
    assert.ok(Number.isSafeInteger(startRevision) && startRevision > 0);
    const historical = await alice.callTool({
      name: 'read_workflow_state',
      arguments: { ...args, at: 250, revision: startRevision },
    });
    assert.ok(historical.structuredContent, JSON.stringify(historical.content));
    assert.equal(historical.structuredContent.asOfRevision, startRevision);
    assert.equal(historical.structuredContent.state.state, 'draft');
    assert.equal(historical.structuredContent.state.instanceRevision, 1);

    const bob = await connect(process.env.RAFTDB_TEST_FOREIGN_TOKEN);
    try {
      const foreign = await bob.callTool({ name: 'read_workflow_state', arguments: args });
      assert.equal(foreign.isError, true);
      assert.equal(foreign.structuredContent, undefined);
    } finally {
      await bob.close();
    }
  } else if (mode === 'history-denied') {
    assert.equal(current.structuredContent.state.state, 'review');
    const historical = await alice.callTool({
      name: 'read_workflow_state',
      arguments: { ...args, at: 150, revision: Number(process.env.RAFTDB_TEST_WORKFLOW_START_REVISION) },
    });
    assert.equal(historical.isError, true);
    assert.equal(historical.structuredContent, undefined);
  } else {
    throw new Error(`Unknown test mode: ${mode}`);
  }
} finally {
  await alice.close();
}
