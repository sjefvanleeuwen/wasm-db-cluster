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
const externalMode = mode.startsWith('external-');
const unavailableMode = ['external-hidden', 'external-unavailable', 'external-ambiguous'].includes(mode);
const instance = externalMode ? process.env.RAFTDB_TEST_EXTERNAL_INSTANCE : 'order42';
assert.ok(instance);
const alice = await connect(process.env.RAFTDB_ACCESS_TOKEN);
try {
  const args = { tenant: 'A', instance };
  if (externalMode && !unavailableMode) {
    const { tools } = await alice.listTools();
    const impactTool = tools.find(item => item.name === 'read_workflow_impact');
    assert.ok(impactTool, 'missing MCP tool read_workflow_impact');
    assert.equal(impactTool.annotations?.readOnlyHint, true);
  }
  const current = await alice.callTool({ name: 'read_workflow_state', arguments: args });
  if (unavailableMode) {
    assert.equal(current.isError, true);
    assert.equal(current.structuredContent, undefined);
    if (mode === 'external-hidden') {
      const impact = await alice.callTool({ name: 'read_workflow_impact', arguments: {
        tenant: 'A', catalog: 'external-catalog', node: ['property', 'v1', 'approval-status'],
      } });
      assert.ok(impact.structuredContent, JSON.stringify(impact.content));
      const report = impact.structuredContent;
      const hiddenFeed = report.coverage.externalCheckpoints.find(
        item => item.engine === 'approval-engine');
      assert.ok(hiddenFeed, JSON.stringify(report.coverage));
      assert.equal(hiddenFeed.status, 'unavailable');
      assert.ok(report.coverage.issues.includes('external-engine-checkpoint-policy-filtered'));
      assert.equal(report.paths.some(item => item.engine === 'approval-engine'), false);
      assert.equal(report.cases.some(item => item.engine === 'approval-engine'), false);
      assert.equal(report.coverage.complete, false);
    } else if (mode === 'external-ambiguous') {
      const impact = await alice.callTool({ name: 'read_workflow_impact', arguments: {
        tenant: 'A', catalog: 'external-catalog', node: ['property', 'v1', 'approval-status'],
      } });
      assert.ok(impact.structuredContent, JSON.stringify(impact.content));
      const report = impact.structuredContent;
      const maskedFeed = report.coverage.externalCheckpoints.find(
        item => item.engine === 'approval-engine-masked');
      assert.ok(maskedFeed, JSON.stringify(report.coverage));
      assert.equal(maskedFeed.status, 'incomplete');
      assert.ok(report.coverage.issues.includes('external-details-policy-filtered'));
      assert.equal(report.cases.some(item => item.engine === 'approval-engine-masked'), false);
      assert.equal(JSON.stringify(report.cases).includes('MaskedApproval'), false);
    }
  } else {
    assert.ok(current.structuredContent, JSON.stringify(current.content));
    assert.deepEqual(Object.keys(current.structuredContent).sort(), ['actions', 'activeStep', 'asOfRevision', 'caseRevision', 'checkpoint', 'freshness', 'instance', 'processVersion', 'proposalActions', 'state', 'tenant']);
    assert.equal(current.structuredContent.tenant, 'A');
    assert.equal(current.structuredContent.instance, instance);

  if (externalMode && !unavailableMode) {
    const expected = mode.slice('external-'.length);
    assert.ok(['current', 'stale', 'incomplete', 'gap'].includes(expected));
    const expectedFreshness = expected === 'gap' ? 'incomplete' : expected;
    const observation = current.structuredContent;
    assert.equal(observation.state.state, 'review');
    assert.equal(observation.state.definition, 'ExternalApproval');
    assert.equal(observation.state.version, 'v1');
    assert.equal(observation.activeStep, 'review');
    assert.deepEqual(observation.processVersion, { definition: 'ExternalApproval', version: 'v1' });
    assert.equal(observation.caseRevision, 1);
    assert.equal(observation.checkpoint.kind, 'external-engine');
    assert.equal(observation.checkpoint.sourceFreshness, expectedFreshness);
    assert.equal(observation.checkpoint.freshness, expectedFreshness);
    assert.equal(observation.freshness.status, expectedFreshness);
    assert.equal(observation.checkpoint.engine, 'approval-engine');
    const expectedSourceSequence = expected === 'current' ? '1' : expected === 'stale' ? '2' : expected === 'gap' ? '5' : '3';
    assert.equal(observation.checkpoint.sourceRevision, 'source-' + expectedSourceSequence);
    assert.equal(observation.checkpoint.sourceDataRevision, 17);
    assert.equal(observation.asOfRevision, observation.checkpoint.observedRevision);
    assert.ok(observation.checkpoint.fenceRevision >= observation.checkpoint.observedRevision);
    assert.deepEqual(observation.actions, []);
    assert.deepEqual(observation.proposalActions, []);
    const impact = await alice.callTool({ name: 'read_workflow_impact', arguments: {
      tenant: 'A', catalog: 'external-catalog', node: ['property', 'v1', 'approval-status'],
    } });
    assert.ok(impact.structuredContent, JSON.stringify(impact.content));
    const report = impact.structuredContent;
    assert.deepEqual(report.root, ['property', 'v1', 'approval-status']);
    assert.equal(report.freshness.status, 'current');
    assert.equal(report.checkpoint.revision, report.freshness.checkpointRevision);
    const feed = report.coverage.externalCheckpoints.find(item => item.engine === 'approval-engine');
    assert.ok(feed, JSON.stringify(report.coverage));
    assert.equal(feed.status, expected === 'current' ? 'current' : expectedFreshness);
    const projectedPaths = report.paths.filter(item => item.engine === 'approval-engine');
    const projectedCases = report.cases.filter(item => item.engine === 'approval-engine');
    if (expected === 'current') {
      assert.equal(projectedPaths.length, 1, JSON.stringify(report));
      assert.equal(projectedPaths[0].step, 'review');
      assert.equal(projectedPaths[0].checkpointStatus, 'current');
      assert.equal(projectedCases.length, 1, JSON.stringify(report));
      assert.equal(projectedCases[0].instance, instance);
      assert.equal(projectedCases[0].checkpointStatus, 'current');
    } else {
      assert.deepEqual(projectedPaths, []);
      assert.deepEqual(projectedCases, []);
      assert.equal(report.coverage.complete, false);
    }
    const task = await alice.callTool({ name: 'read_task', arguments: args });
    assert.ok(task.structuredContent, JSON.stringify(task.content));
    assert.deepEqual(task.structuredContent.actions, []);
    assert.deepEqual(task.structuredContent.proposalActions, []);
    assert.equal(task.structuredContent.checkpoint.sourceFreshness, expectedFreshness);
  } else if (mode === 'readable') {
    const { state, asOfRevision } = current.structuredContent;
    assert.equal(state.state, 'review');
    assert.equal(state.definition, 'OrderApproval');
    assert.equal(state.version, 'v1');
    assert.equal(state.instanceRevision, 2);
    assert.ok(Number.isSafeInteger(asOfRevision) && asOfRevision >= state.dataRevision);
    assert.deepEqual(current.structuredContent.processVersion, { definition: 'OrderApproval', version: 'v1' });
    assert.equal(current.structuredContent.activeStep, 'review');
    assert.equal(current.structuredContent.caseRevision, state.instanceRevision);
    assert.equal(current.structuredContent.freshness.status, 'current');
    assert.equal(current.structuredContent.freshness.dataRevision, asOfRevision);
    assert.ok(current.structuredContent.freshness.checkpointRevision >= asOfRevision);
    const task = await alice.callTool({ name: 'read_task', arguments: args });
    assert.ok(task.structuredContent, JSON.stringify(task.content));
    assert.equal(task.structuredContent.state.state, 'review');
    assert.deepEqual(task.structuredContent.actions, [{ kind: 'signal', event: 'approve' }]);
    assert.deepEqual(current.structuredContent.actions, task.structuredContent.actions);
    assert.equal(task.structuredContent.checkpoint.freshness, 'current');
    assert.ok(task.structuredContent.checkpoint.fenceRevision >= task.structuredContent.checkpoint.observedRevision);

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
    assert.deepEqual(historical.structuredContent.processVersion, { definition: 'OrderApproval', version: 'v1' });
    assert.equal(historical.structuredContent.activeStep, 'draft');
    assert.equal(historical.structuredContent.freshness.status, 'historical');
    assert.deepEqual(historical.structuredContent.actions, []);
    assert.deepEqual(historical.structuredContent.proposalActions, []);
    const historicalTask = await alice.callTool({
      name: 'read_task', arguments: { ...args, at: 250, revision: startRevision },
    });
    assert.ok(historicalTask.structuredContent, JSON.stringify(historicalTask.content));
    assert.deepEqual(historicalTask.structuredContent.actions, []);
    assert.equal(historicalTask.structuredContent.checkpoint.freshness, 'historical');

    const bob = await connect(process.env.RAFTDB_TEST_FOREIGN_TOKEN);
    try {
      const foreign = await bob.callTool({ name: 'read_workflow_state', arguments: args });
      assert.equal(foreign.isError, true);
      assert.equal(foreign.structuredContent, undefined);
      const foreignObservation = await bob.callTool({ name: 'read_workflow_state', arguments: args });
      assert.equal(foreignObservation.isError, true);
      assert.equal(foreignObservation.structuredContent, undefined);
      const foreignTask = await bob.callTool({ name: 'read_task', arguments: args });
      assert.equal(foreignTask.isError, true);
      assert.equal(foreignTask.structuredContent, undefined);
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
  } else if (mode === 'write-denied') {
    const observation = await alice.callTool({ name: 'read_workflow_state', arguments: args });
    assert.ok(observation.structuredContent, JSON.stringify(observation.content));
    assert.deepEqual(observation.structuredContent.actions, []);
    assert.deepEqual(observation.structuredContent.proposalActions, []);
    const task = await alice.callTool({ name: 'read_task', arguments: args });
    assert.ok(task.structuredContent, JSON.stringify(task.content));
    assert.equal(task.structuredContent.state.state, 'review');
    assert.deepEqual(task.structuredContent.actions, []);
  } else if (mode === 'definition-hidden') {
    const observation = await alice.callTool({ name: 'read_workflow_state', arguments: args });
    assert.ok(observation.structuredContent, JSON.stringify(observation.content));
    // WorkflowCase pins are authorized, while the WorkflowDefinition body is not.
    assert.deepEqual(observation.structuredContent.processVersion, { definition: 'OrderApproval', version: 'v1' });
    assert.equal('graph' in observation.structuredContent.state, false);
    assert.equal('bindings' in observation.structuredContent.state, false);
    assert.deepEqual(observation.structuredContent.actions, []);
    assert.deepEqual(observation.structuredContent.proposalActions, []);
    const task = await alice.callTool({ name: 'read_task', arguments: args });
    assert.ok(task.structuredContent, JSON.stringify(task.content));
    assert.equal(task.structuredContent.state.state, 'review');
    assert.deepEqual(task.structuredContent.actions, []);
  } else if (mode === 'terminal') {
    const observation = await alice.callTool({ name: 'read_workflow_state', arguments: args });
    assert.ok(observation.structuredContent, JSON.stringify(observation.content));
    assert.equal(observation.structuredContent.state.terminal, true);
    assert.deepEqual(observation.structuredContent.actions, []);
    assert.deepEqual(observation.structuredContent.proposalActions, []);
    const task = await alice.callTool({ name: 'read_task', arguments: args });
    assert.ok(task.structuredContent, JSON.stringify(task.content));
    assert.equal(task.structuredContent.state.terminal, true);
    assert.deepEqual(task.structuredContent.actions, []);
  } else {
    throw new Error(`Unknown test mode: ${mode}`);
  }
  }
} finally {
  await alice.close();
}
