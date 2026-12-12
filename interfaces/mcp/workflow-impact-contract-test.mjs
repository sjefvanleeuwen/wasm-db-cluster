import assert from 'node:assert/strict';
import { Client, InMemoryTransport } from '@modelcontextprotocol/client';
import { createMcpServer } from './server.mjs';

const dispatched = [];
const server = createMcpServer(() => async operation => {
  dispatched.push(operation);
  return {
    root: operation.node,
    checkpoint: { revision: 12 },
    freshness: { status: operation.revision === undefined ? 'current' : 'historical' },
    coverage: { complete: true, issues: [] },
    paths: [],
    cases: [],
  };
});
const client = new Client({ name: 'raftdb-mcp-workflow-impact-contract', version: '0.1.0' });
const [clientTransport, serverTransport] = InMemoryTransport.createLinkedPair();
await server.connect(serverTransport);
await client.connect(clientTransport);

try {
  const { tools } = await client.listTools();
  const tool = tools.find(item => item.name === 'read_workflow_impact');
  assert.ok(tool, 'missing MCP tool read_workflow_impact');
  assert.equal(tool.annotations?.readOnlyHint, true);

  const args = {
    tenant: 'A', catalog: 'procurement', node: ['operation', 'v1', 'supplier-id-source'],
    revision: 7, at: 175, depth: 4, caseDepth: 32, limit: 16,
  };
  const result = await client.callTool({ name: 'read_workflow_impact', arguments: args });
  assert.ok(result.structuredContent, JSON.stringify(result.content));
  assert.deepEqual(result.structuredContent.root, args.node);
  assert.deepEqual(dispatched, [{ op: 'workflowImpact', ...args }],
    'operation root and all optional coordinates/bounds must reach the executor unchanged');

  for (const invalid of [{ ...args, op: 'workflowState' }, { ...args, limit: 129 }]) {
    const rejected = await client.callTool({ name: 'read_workflow_impact', arguments: invalid });
    assert.equal(rejected.isError, true, JSON.stringify(rejected));
  }
  assert.equal(dispatched.length, 1, 'invalid input must be rejected before gateway dispatch');
  console.log('MCP workflow impact strict schema and argument forwarding passed.');
} finally {
  await client.close();
  await server.close();
}
