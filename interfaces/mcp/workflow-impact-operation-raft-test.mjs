import assert from 'node:assert/strict';
import { fileURLToPath } from 'node:url';
import { Client } from '@modelcontextprotocol/client';
import { StdioClientTransport } from '@modelcontextprotocol/client/stdio';

const instance = process.env.RAFTDB_TEST_OPERATION_INSTANCE;
assert.ok(instance, 'missing operation-bound test instance');

const client = new Client({ name: 'raftdb-mcp-operation-impact', version: '0.1.0' });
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
  const impactArgs = {
    tenant: 'A', catalog: 'impact-procurement',
    node: ['operation', 'v1', 'supplier-id-source'],
  };
  if (process.argv[2] === 'hidden') {
    const hidden = await client.callTool({ name: 'read_workflow_impact', arguments: impactArgs });
    assert.equal(hidden.isError, true, JSON.stringify(hidden));
    assert.equal(hidden.structuredContent, undefined, JSON.stringify(hidden));
    const message = JSON.stringify(hidden.content);
    assert.match(message, /Workflow impact or its authorized evidence is unavailable/);
    assert.doesNotMatch(message, /supplier-id-source|parallel-case|approve|check/);
  } else {
    assert.equal(process.argv[2], 'visible');
    const { tools } = await client.listTools();
    const impactTool = tools.find(item => item.name === 'read_workflow_impact');
    assert.ok(impactTool, 'missing MCP tool read_workflow_impact');
    assert.equal(impactTool.annotations?.readOnlyHint, true);

    const stateArgs = { tenant: 'A', instance };
    const before = await client.callTool({ name: 'read_workflow_state', arguments: stateArgs });
    assert.ok(before.structuredContent, JSON.stringify(before.content));
    const current = await client.callTool({ name: 'read_workflow_impact', arguments: impactArgs });
    assert.ok(current.structuredContent, JSON.stringify(current.content));
    const report = current.structuredContent;
    assert.deepEqual(report.root, impactArgs.node);
    assert.equal(report.dataRevision, report.checkpoint.revision);
    assert.equal(report.freshness.status, 'current');
    assert.equal(report.checkpoint.revision, report.freshness.checkpointRevision);
    const paths = report.paths.filter(path => path.nodes.at(-1)?.[0] === 'definition' &&
      path.nodes.at(-1)?.[2] === 'parallel');
    assert.equal(paths.length, 2, JSON.stringify(report.paths));
    assert.deepEqual(new Set(paths.map(path => path.step)), new Set(['approve', 'check']));
    assert.ok(paths.every(path => path.nodes[0].join('/') === 'operation/v1/supplier-id-source' &&
      path.definitionRevision > 0));
    const affected = report.cases.find(item => item.instance === instance);
    assert.ok(affected, JSON.stringify(report.cases));
    assert.equal(affected.position, 'at-affected-step');
    assert.equal(affected.eventRevision, Number(process.env.RAFTDB_TEST_OPERATION_REVISION));
    assert.deepEqual(affected.activeStepReachability, [
      { element: 'approve', status: 'at-affected-step' },
      { element: 'check', status: 'at-affected-step' },
    ]);
    assert.equal(report.coverage.complete, false);
    assert.ok(report.coverage.issues.includes('unregistered-binding'));

    const revision = Number(process.env.RAFTDB_TEST_OPERATION_REVISION);
    const historical = await client.callTool({ name: 'read_workflow_impact', arguments: {
      ...impactArgs, revision,
    } });
    assert.ok(historical.structuredContent, JSON.stringify(historical.content));
    assert.equal(historical.structuredContent.dataRevision, revision);
    assert.equal(historical.structuredContent.freshness.status, 'historical');
    assert.ok(historical.structuredContent.checkpoint.revision >= revision);
    assert.ok(historical.structuredContent.cases.some(item => item.instance === instance &&
      item.position === 'at-affected-step'));

    const after = await client.callTool({ name: 'read_workflow_state', arguments: stateArgs });
    assert.ok(after.structuredContent, JSON.stringify(after.content));
    assert.deepEqual(after.structuredContent.state, before.structuredContent.state,
      'read_workflow_impact changed the workflow case state');
    assert.equal(after.structuredContent.caseRevision, before.structuredContent.caseRevision,
      'read_workflow_impact changed the workflow case revision');
  }
  console.log(`MCP operation-root workflow impact ${process.argv[2]} acceptance passed.`);
} finally {
  await client.close();
}
