import assert from 'node:assert/strict';
import { fileURLToPath } from 'node:url';
import { Client } from '@modelcontextprotocol/client';
import { StdioClientTransport } from '@modelcontextprotocol/client/stdio';

async function connect(accessToken) {
  const client = new Client({ name: 'raftdb-mcp-token-migration', version: '0.1.0' });
  await client.connect(new StdioClientTransport({
    command: process.execPath,
    args: [fileURLToPath(new URL('./server.mjs', import.meta.url))],
    env: { RAFTDB_HTTPS_ORIGIN: process.env.RAFTDB_HTTPS_ORIGIN,
      RAFTDB_HTTPS_CA: process.env.RAFTDB_HTTPS_CA, RAFTDB_ACCESS_TOKEN: accessToken },
  }));
  return client;
}

async function call(client, name, args) {
  const result = await client.callTool({ name, arguments: args });
  assert.ok(result.structuredContent, `${name}: ${JSON.stringify(result.content)}`);
  return result.structuredContent;
}

const args = JSON.parse(process.env.RAFTDB_TOKEN_MIGRATION_ARGS || 'null');
assert.ok(args?.instance && Number.isSafeInteger(args.expectedInstanceRevision) &&
  Number.isSafeInteger(args.expectedDataRevision), 'migration case coordinates');
const clients = [];
try {
  clients.push(await connect(process.env.RAFTDB_TOKEN_MIGRATION_PROPOSER));
  clients.push(await connect(process.env.RAFTDB_TOKEN_MIGRATION_REVIEWER));
  const [proposer, reviewer] = clients;
  const { tools } = await proposer.listTools();
  for (const [name, readOnly] of [
    ['preview_token_program_migration', true],
    ['propose_token_program_migration', false],
    ['review_workflow_migration', false],
    ['apply_workflow_migration', false],
  ]) {
    const tool = tools.find(candidate => candidate.name === name);
    assert.ok(tool, name);
    assert.equal(tool.annotations.readOnlyHint, readOnly, name);
  }

  const before = await call(proposer, 'read_workflow_state', {
    tenant: 'A', instance: args.instance,
  });
  assert.equal(before.state.version, 'v1');
  assert.equal(before.state.state, 'waiting');

  const preview = await call(proposer, 'preview_token_program_migration', args);
  assert.equal(preview.ready, true);
  assert.equal(preview.tokenProgramMapping, 'identical-source-v1');
  assert.equal(preview.steps && Object.keys(preview.steps).length, 0);
  assert.ok(preview.sourceProgramFingerprint && preview.targetProgramFingerprint);

  const changedSource = await call(proposer, 'preview_token_program_migration', {
    ...args, toVersion: 'v3',
  });
  assert.equal(changedSource.ready, false);
  assert.equal(changedSource.code, 'incompatible-token-program');

  const changedBinding = await call(proposer, 'preview_token_program_migration', {
    ...args, toVersion: 'v4',
  });
  assert.equal(changedBinding.ready, false);
  assert.equal(changedBinding.code, 'incompatible-workflow-binding');

  const staleArgs = JSON.parse(process.env.RAFTDB_TOKEN_MIGRATION_STALE_ARGS || 'null');
  assert.ok(staleArgs?.instance && Number.isSafeInteger(staleArgs.expectedInstanceRevision) &&
    Number.isSafeInteger(staleArgs.expectedDataRevision), 'stale migration case coordinates');
  const staleBefore = await call(proposer, 'read_workflow_state', {
    tenant: 'A', instance: staleArgs.instance,
  });
  assert.equal(staleBefore.state.version, 'v1');
  assert.equal(staleBefore.state.instanceRevision, staleArgs.expectedInstanceRevision + 1);
  const stalePreview = await call(proposer, 'preview_token_program_migration', staleArgs);
  assert.equal(stalePreview.ready, false);
  assert.equal(stalePreview.code, 'stale-case-checkpoint');
  const staleAfter = await call(proposer, 'read_workflow_state', {
    tenant: 'A', instance: staleArgs.instance,
  });
  assert.deepEqual(staleAfter.state, staleBefore.state,
    'stale preview rejection leaves the complete stale case unchanged');

  const unchangedAfterRejectedPreviews = await call(proposer, 'read_workflow_state', {
    tenant: 'A', instance: args.instance,
  });
  assert.equal(unchangedAfterRejectedPreviews.state.version, 'v1');
  assert.equal(unchangedAfterRejectedPreviews.state.instanceRevision, before.state.instanceRevision);

  const invalid = await proposer.callTool({ name: 'propose_token_program_migration', arguments: {
    ...args, migrationId: 'mcp-token-invalid-map', ik: 'mcp-token-invalid-map-ik',
    steps: { approve: 'approve' },
  } });
  assert.equal(invalid.isError, true, 'token migration rejects a task map at the MCP schema');
  const afterInvalid = await call(proposer, 'read_workflow_state', {
    tenant: 'A', instance: args.instance,
  });
  assert.equal(afterInvalid.state.instanceRevision, before.state.instanceRevision);

  const migrationId = 'mcp-token-program-migration';
  const proposal = await call(proposer, 'propose_token_program_migration', {
    ...args, migrationId, ik: 'mcp-token-migration-propose',
  });
  assert.equal(proposal.outcome, 'applied', JSON.stringify(proposal));
  const review = await call(reviewer, 'review_workflow_migration', {
    tenant: 'A', migrationId, decision: 'approve', ik: 'mcp-token-migration-review',
  });
  assert.equal(review.outcome, 'applied', JSON.stringify(review));
  const applyArgs = {
    tenant: 'A', migrationId, ik: 'mcp-token-migration-apply',
  };
  const applied = await call(reviewer, 'apply_workflow_migration', applyArgs);
  assert.equal(applied.outcome, 'applied', JSON.stringify(applied));
  const appliedRetry = await call(reviewer, 'apply_workflow_migration', applyArgs);
  assert.deepEqual(appliedRetry, applied,
    'same-key MCP apply retry returns the original migration receipt');
  assert.equal(applied.migration.tokenProgramMapping, 'identical-source-v1');
  assert.equal(applied.migration.sourceProgramFingerprint, preview.sourceProgramFingerprint);
  assert.equal(applied.migration.targetProgramFingerprint, preview.targetProgramFingerprint);

  const after = await call(reviewer, 'read_workflow_state', {
    tenant: 'A', instance: args.instance,
  });
  assert.equal(after.state.version, 'v2');
  assert.equal(after.state.state, before.state.state);
  assert.equal(after.state.instanceRevision, before.state.instanceRevision + 1);
  assert.equal(after.state.programFingerprint, preview.targetProgramFingerprint);
  assert.deepEqual(after.state.work, before.state.work);
  assert.deepEqual(after.state.data, before.state.data);
  console.log('PASS: HTTPS/MCP identity token migration preview, reviewed apply, target fingerprint rebind and state preservation');
} finally {
  for (const client of clients.reverse()) await client.close();
}
