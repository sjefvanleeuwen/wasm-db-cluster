import assert from 'node:assert/strict';
import { fileURLToPath } from 'node:url';
import { Client } from '@modelcontextprotocol/client';
import { StdioClientTransport } from '@modelcontextprotocol/client/stdio';

async function connect(accessToken) {
  const client = new Client({ name: 'raftdb-mcp-action-integration', version: '0.1.0' });
  await client.connect(new StdioClientTransport({
    command: process.execPath,
    args: [fileURLToPath(new URL('./server.mjs', import.meta.url))],
    env: { RAFTDB_HTTPS_ORIGIN: process.env.RAFTDB_HTTPS_ORIGIN,
      RAFTDB_HTTPS_CA: process.env.RAFTDB_HTTPS_CA, RAFTDB_ACCESS_TOKEN: accessToken },
  }));
  return client;
}

async function action(client, name, args) {
  const result = await client.callTool({ name, arguments: { tenant: 'A', ...args } });
  assert.ok(result.structuredContent, JSON.stringify(result.content));
  return result.structuredContent;
}

const clients = [];
try {
  for (const role of ['PROPOSER', 'REVIEWER', 'DELEGATE'])
    clients.push(await connect(process.env['RAFTDB_ACTION_' + role]));
  const [proposer, reviewer, delegate] = clients;
  const { tools } = await delegate.listTools();
  for (const name of ['read_workflow_action', 'propose_workflow_action',
    'review_workflow_action', 'execute_workflow_action']) {
    const tool = tools.find(candidate => candidate.name === name);
    assert.ok(tool, name);
    assert.equal(tool.annotations.readOnlyHint, name === 'read_workflow_action');
  }

  if (process.env.RAFTDB_ACTION_FAILOVER_REPLAY === '1') {
    const expected = JSON.parse(process.env.RAFTDB_ACTION_RECEIPT_BUNDLE || 'null');
    assert.ok(expected?.winner?.receipt && expected?.stale?.receipt && expected?.caseRevision,
      'failover replay receipt bundle');
    const winnerRead = await action(reviewer, 'read_workflow_action', {
      proposal: expected.winner.proposal,
    });
    assert.equal(winnerRead.state, 'committed');
    assert.equal(winnerRead.executionRevision, expected.winner.receipt.revision);
    assert.deepEqual(await action(delegate, 'execute_workflow_action', expected.winner.execution),
      expected.winner.receipt, 'winner execution replays its committed receipt after failover');
    const staleRead = await action(reviewer, 'read_workflow_action', {
      proposal: expected.stale.proposal,
    });
    assert.equal(staleRead.state, 'rejected');
    assert.equal(staleRead.reason, 'stale-task');
    assert.equal(staleRead.executionRevision, expected.stale.receipt.revision);
    assert.deepEqual(await action(delegate, 'execute_workflow_action', expected.stale.execution),
      expected.stale.receipt, 'stale execution replays its rejection receipt after failover');
    const after = await action(delegate, 'read_task', { instance: expected.instance });
    assert.equal(after.state.instanceRevision, expected.caseRevision,
      'receipt replay after failover does not advance case revision');
    console.log('PASS: HTTPS/MCP committed and stale action receipts replay after leader failover without a new case revision');
  } else if (process.env.RAFTDB_ACTION_MULTI_ONLY === '1') {
    const instance = process.env.RAFTDB_ACTION_DECISION_MULTI_INSTANCE;
    assert.ok(instance, 'multi-input decision fixture instance');
    const task = await action(proposer, 'read_task', { instance });
    assert.deepEqual(task.proposalActions, [{
      kind: 'advance', operation: 'decision-table-exact-match-v1',
      inputNames: ['reviewStatus', 'risk'], literalInputs: ['reviewStatus', 'risk'],
    }]);
    const entityOnly = await proposer.callTool({ name: 'propose_workflow_action', arguments: {
      tenant: 'A', instance, delegate: 'action-delegate',
      expected: task.state.instanceRevision, stepToken: task.state.stepToken,
      action: { ...task.proposalActions[0], values: {
        risk: { entity: 'order-1' }, reviewStatus: { entity: 'order-1' },
      }}, ik: 'mcp-multi-denied-entity-source',
    }});
    assert.ok(entityOnly.isError || (entityOnly.structuredContent?.state === 'rejected' &&
      entityOnly.structuredContent?.reason === 'Authorization denied'),
    'denied review-status source blocks entity input: ' + JSON.stringify(entityOnly));
    const proposal = await action(proposer, 'propose_workflow_action', {
      instance, delegate: 'action-delegate', expected: task.state.instanceRevision,
      stepToken: task.state.stepToken,
      action: { ...task.proposalActions[0], values: {
        risk: { entity: 'order-1' }, reviewStatus: { literal: 'manual' },
      }}, ik: 'mcp-multi-mixed-proposal',
    });
    assert.equal(proposal.state, 'pending');
    const observed = await action(reviewer, 'read_workflow_action', { proposal: proposal.proposal });
    assert.deepEqual(observed.values, {
      risk: { entity: 'order-1' }, reviewStatus: { literal: 'manual' },
    });
    const approval = await action(reviewer, 'review_workflow_action', {
      proposal: proposal.proposal, expected: proposal.revision, decision: 'approve',
      ik: 'mcp-multi-mixed-review',
    });
    const receipt = await action(delegate, 'execute_workflow_action', {
      proposal: proposal.proposal, expected: approval.approvalRevision,
      ik: 'mcp-multi-mixed-execute',
    });
    assert.equal(receipt.state, 'committed');
    const after = await action(delegate, 'read_task', { instance });
    assert.equal(after.state.state, 'ManualReview');
    assert.deepEqual(after.state.decision.inputs, { risk: 'high', reviewStatus: 'manual' });
    assert.deepEqual(after.state.decision.inputSources, {
      risk: 'ontology-property', reviewStatus: 'caller',
    });
    assert.equal(after.state.decision.inputSource, 'mixed');
    const preview = await action(delegate, 'preview_decision', {
      instance, caseRevision: after.state.instanceRevision, revision: receipt.revision,
      selectedRevision: after.state.decision.inputEvidence.risk.selectedRevision,
    });
    assert.equal(preview.kind, 'counterfactual-preview');
    assert.deepEqual(preview.preview.inputs, { risk: 'high', reviewStatus: 'manual' });
    assert.deepEqual(Object.keys(preview.preview.inputEvidence), ['risk']);

    const defaultInstance = process.env.RAFTDB_ACTION_DECISION_DEFAULT_INSTANCE;
    assert.ok(defaultInstance, 'default-profile decision fixture instance');
    const defaultTask = await action(proposer, 'read_task', { instance: defaultInstance });
    assert.equal(defaultTask.proposalActions[0].operation, 'decision-table-default-v1');
    const defaultProposal = await action(proposer, 'propose_workflow_action', {
      instance: defaultInstance, delegate: 'action-delegate',
      expected: defaultTask.state.instanceRevision, stepToken: defaultTask.state.stepToken,
      action: { ...defaultTask.proposalActions[0], values: {
        risk: { entity: 'order-1' }, reviewStatus: { literal: 'pending' },
      }}, ik: 'mcp-default-profile-proposal',
    });
    const defaultApproval = await action(reviewer, 'review_workflow_action', {
      proposal: defaultProposal.proposal, expected: defaultProposal.revision,
      decision: 'approve', ik: 'mcp-default-profile-review',
    });
    const defaultExecuteArgs = {
      proposal: defaultProposal.proposal, expected: defaultApproval.approvalRevision,
      ik: 'mcp-default-profile-execute',
    };
    const defaultReceipt = await action(delegate, 'execute_workflow_action', defaultExecuteArgs);
    assert.equal(defaultReceipt.state, 'committed');
    assert.deepEqual(await action(delegate, 'execute_workflow_action', defaultExecuteArgs), defaultReceipt);
    const defaultAfter = await action(delegate, 'read_task', { instance: defaultInstance });
    assert.equal(defaultAfter.state.state, 'ManualReview');
    assert.equal(defaultAfter.state.decision.event, 'manual');
    assert.equal(defaultAfter.state.decision.inputSource, 'mixed');
    assert.deepEqual(defaultAfter.state.decision.inputSources, {
      risk: 'ontology-property', reviewStatus: 'caller',
    });
    const defaultPreview = await action(delegate, 'preview_decision', {
      instance: defaultInstance, caseRevision: defaultAfter.state.instanceRevision,
      revision: defaultReceipt.revision,
      selectedRevision: defaultAfter.state.decision.inputEvidence.risk.selectedRevision,
    });
    assert.equal(defaultPreview.preview.outcome, 'defaulted');
    assert.equal(defaultPreview.preview.defaultTransition, 'manual');
    assert.equal(defaultPreview.preview.event, 'manual');
    assert.deepEqual(Object.keys(defaultPreview.preview.inputEvidence), ['risk']);

    const literalDefaultInstance = process.env.RAFTDB_ACTION_DECISION_DEFAULT_LITERAL_INSTANCE;
    assert.ok(literalDefaultInstance, 'default-profile caller-only fixture instance');
    const literalDefaultTask = await action(proposer, 'read_task', { instance: literalDefaultInstance });
    const literalDefaultProposal = await action(proposer, 'propose_workflow_action', {
      instance: literalDefaultInstance, delegate: 'action-delegate',
      expected: literalDefaultTask.state.instanceRevision, stepToken: literalDefaultTask.state.stepToken,
      action: { ...literalDefaultTask.proposalActions[0], values: {
        risk: { literal: 'high' }, reviewStatus: { literal: 'pending' },
      }}, ik: 'mcp-default-literal-proposal',
    });
    const literalDefaultApproval = await action(reviewer, 'review_workflow_action', {
      proposal: literalDefaultProposal.proposal, expected: literalDefaultProposal.revision,
      decision: 'approve', ik: 'mcp-default-literal-review',
    });
    const literalDefaultReceipt = await action(delegate, 'execute_workflow_action', {
      proposal: literalDefaultProposal.proposal, expected: literalDefaultApproval.approvalRevision,
      ik: 'mcp-default-literal-execute',
    });
    assert.equal(literalDefaultReceipt.state, 'committed');
    const literalDefaultAfter = await action(delegate, 'read_task', { instance: literalDefaultInstance });
    const explanation = await action(delegate, 'explain_decision', {
      instance: literalDefaultInstance, caseRevision: literalDefaultAfter.state.instanceRevision,
      revision: literalDefaultReceipt.revision,
    });
    assert.equal(explanation.reproduction, 'defaulted');
    assert.equal(explanation.decision.evidence.defaultTransition, 'manual');
    console.log('PASS: HTTPS/MCP mixed preview, explicit default routing, and defaulted-decision replay');
  } else if (process.env.RAFTDB_ACTION_LITERAL_ONLY === '1') {
    const instance = process.env.RAFTDB_ACTION_DECISION_LITERAL_INSTANCE;
    assert.ok(instance, 'literal-only decision fixture instance');
    const task = await action(proposer, 'read_task', { instance });
    assert.deepEqual(task.proposalActions, [{
      kind: 'advance', operation: 'decision-table-exact-match-v1', input: 'risk', literalAllowed: true,
    }]);
    const proposal = await action(proposer, 'propose_workflow_action', {
      instance, delegate: 'action-delegate', expected: task.state.instanceRevision,
      stepToken: task.state.stepToken,
      action: { ...task.proposalActions[0], value: { literal: 'high' } },
      ik: 'mcp-literal-no-operation-proposal',
    });
    assert.equal(proposal.state, 'pending');
    const observed = await action(reviewer, 'read_workflow_action', { proposal: proposal.proposal });
    assert.deepEqual(observed.value, { literal: 'high' });
    const approval = await action(reviewer, 'review_workflow_action', {
      proposal: proposal.proposal, expected: proposal.revision, decision: 'approve',
      ik: 'mcp-literal-no-operation-review',
    });
    const result = await action(delegate, 'execute_workflow_action', {
      proposal: proposal.proposal, expected: approval.approvalRevision,
      ik: 'mcp-literal-no-operation-execute',
    });
    assert.equal(result.state, 'committed');
    console.log('PASS: HTTPS/MCP governed literal executes without WorkflowOperation read/history grants');
  } else {
  const instance = 'governed-mcp';
  const task = await action(proposer, 'read_task', { instance });
  assert.deepEqual(task.actions, []);
  assert.equal(task.checkpoint.freshness, 'current');
  assert.ok(Number.isSafeInteger(task.state.instanceRevision) && task.state.instanceRevision > 0);
  assert.ok(Number.isSafeInteger(task.state.stepToken) && task.state.stepToken > 0);
  assert.ok(Number.isSafeInteger(task.checkpoint.observedRevision));
  assert.ok(Number.isSafeInteger(task.checkpoint.fenceRevision));
  assert.ok(task.checkpoint.fenceRevision >= task.checkpoint.observedRevision);
  assert.deepEqual(task.proposalActions, [{ kind: 'signal', event: process.env.RAFTDB_ACTION_EVENT }]);
  const delegateTask = await action(delegate, 'read_task', { instance });
  assert.deepEqual(delegateTask.actions, []);
  assert.deepEqual(delegateTask.proposalActions, []);
  const proposal = 'mcp-governed-proposal';
  const pending = await action(proposer, 'propose_workflow_action', {
    instance, delegate: 'action-delegate', expected: task.state.instanceRevision,
    stepToken: task.state.stepToken, action: task.proposalActions[0], ik: proposal,
  });
  assert.equal(pending.state, 'pending');
  assert.equal(pending.proposal, proposal);
  assert.equal((await action(reviewer, 'read_workflow_action', { proposal })).state, 'pending');

  // Both proposals use the exact same typed task snapshot. Committing one must stale the other.
  const staleProposal = 'mcp-governed-stale-proposal';
  const stalePending = await action(proposer, 'propose_workflow_action', {
    instance, delegate: 'action-delegate', expected: task.state.instanceRevision,
    stepToken: task.state.stepToken, action: task.proposalActions[0], ik: staleProposal,
  });
  assert.equal(stalePending.state, 'pending');
  assert.equal((await action(reviewer, 'read_workflow_action', { proposal: staleProposal })).state, 'pending');

  const self = await action(proposer, 'review_workflow_action', {
    proposal, expected: pending.revision, decision: 'approve', ik: 'mcp-self-approval-denied',
  });
  assert.equal(self.state, 'rejected');
  assert.equal((await action(delegate, 'read_task', { instance })).state.stepToken, task.state.stepToken);

  const approval = await action(reviewer, 'review_workflow_action', {
    proposal, expected: pending.revision, decision: 'approve', ik: 'mcp-independent-approval',
  });
  assert.equal(approval.state, 'approved');
  const staleApproval = await action(reviewer, 'review_workflow_action', {
    proposal: staleProposal, expected: stalePending.revision, decision: 'approve',
    ik: 'mcp-independent-stale-approval',
  });
  assert.equal(staleApproval.state, 'approved');
  const execution = { proposal, expected: approval.approvalRevision, ik: 'mcp-governed-execute' };
  const committed = await action(delegate, 'execute_workflow_action', execution);
  assert.equal(committed.state, 'committed');
  assert.deepEqual(await action(delegate, 'execute_workflow_action', execution), committed);
  const observed = await action(delegate, 'read_workflow_action', { proposal });
  assert.equal(observed.state, 'committed');
  assert.equal(observed.executionRevision, committed.revision);
  assert.ok(Number.isSafeInteger(committed.revision) && committed.revision > 0);
  assert.ok(Number.isSafeInteger(committed.caseRevision) && committed.caseRevision > task.state.instanceRevision);

  const staleExecution = {
    proposal: staleProposal, expected: staleApproval.approvalRevision, ik: 'mcp-stale-task-execute',
  };
  const staleReceipt = await action(delegate, 'execute_workflow_action', staleExecution);
  assert.equal(staleReceipt.state, 'rejected');
  assert.equal(staleReceipt.reason, 'stale-task');
  assert.ok(Number.isSafeInteger(staleReceipt.revision) && staleReceipt.revision > committed.revision);
  assert.deepEqual(await action(delegate, 'execute_workflow_action', staleExecution), staleReceipt,
    'retry returns the same recorded stale-task receipt');
  const observedStale = await action(reviewer, 'read_workflow_action', { proposal: staleProposal });
  assert.equal(observedStale.state, 'rejected');
  assert.equal(observedStale.reason, 'stale-task');
  assert.equal(observedStale.executionRevision, staleReceipt.revision);

  const after = await action(delegate, 'read_task', { instance });
  assert.equal(after.state.state, 'procurement-review-required-phase-0');
  assert.equal(committed.caseRevision, after.state.instanceRevision, { task: after, receipt: committed });
  assert.equal(after.state.instanceRevision, committed.caseRevision,
    'stale proposal did not change the already committed case');
  console.log('RAFTDB_ACTION_RECEIPT_BUNDLE=' + JSON.stringify({
    instance,
    caseRevision: after.state.instanceRevision,
    winner: { proposal, execution, receipt: committed },
    stale: { proposal: staleProposal, execution: staleExecution, receipt: staleReceipt },
  }));

  const noMatchInstance = process.env.RAFTDB_ACTION_DECISION_NOMATCH_INSTANCE;
  assert.ok(noMatchInstance, 'decision no-match fixture instance');
  const noMatchTask = await action(proposer, 'read_task', { instance: noMatchInstance });
  assert.deepEqual(noMatchTask.proposalActions, [{
    kind: 'advance', operation: 'decision-table-exact-match-v1', input: 'risk',
  }]);
  assert.equal(noMatchTask.state.state, 'Eligibility');
  const noMatchAction = { ...noMatchTask.proposalActions[0], value: { entity: 'order-2' } };
  const noMatchProposal = await action(proposer, 'propose_workflow_action', {
    instance: noMatchInstance, delegate: 'action-delegate',
    expected: noMatchTask.state.instanceRevision, stepToken: noMatchTask.state.stepToken,
    action: noMatchAction, ik: 'mcp-nomatch-propose',
  });
  assert.equal(noMatchProposal.state, 'pending');
  assert.equal((await action(reviewer, 'read_workflow_action', {
    proposal: noMatchProposal.proposal,
  })).state, 'pending');
  const noMatchApproval = await action(reviewer, 'review_workflow_action', {
    proposal: noMatchProposal.proposal, expected: noMatchProposal.revision,
    decision: 'approve', ik: 'mcp-nomatch-review',
  });
  assert.equal(noMatchApproval.state, 'approved');
  const noMatchExecution = {
    proposal: noMatchProposal.proposal, expected: noMatchApproval.approvalRevision,
    ik: 'mcp-nomatch-execute',
  };
  const noMatchReceipt = await action(delegate, 'execute_workflow_action', noMatchExecution);
  assert.equal(noMatchReceipt.state, 'rejected');
  assert.equal(noMatchReceipt.reason, 'action-unavailable');
  assert.deepEqual(await action(delegate, 'execute_workflow_action', noMatchExecution), noMatchReceipt);
  const observedNoMatch = await action(reviewer, 'read_workflow_action', {
    proposal: noMatchProposal.proposal,
  });
  assert.equal(observedNoMatch.state, 'rejected');
  assert.equal(observedNoMatch.reason, 'action-unavailable');
  assert.equal(observedNoMatch.executionRevision, noMatchReceipt.revision);
  const noMatchAfter = await action(delegate, 'read_task', { instance: noMatchInstance });
  assert.equal(noMatchAfter.state.state, 'Eligibility');
  assert.equal(noMatchAfter.state.instanceRevision, noMatchTask.state.instanceRevision);
  assert.equal(noMatchAfter.state.dataRevision, noMatchTask.state.dataRevision);
  const literalInstance = process.env.RAFTDB_ACTION_DECISION_LITERAL_INSTANCE;
  assert.ok(literalInstance, 'decision literal fixture instance');
  const literalTask = await action(proposer, 'read_task', { instance: literalInstance });
  assert.deepEqual(literalTask.proposalActions, [{
    kind: 'advance', operation: 'decision-table-exact-match-v1', input: 'risk', literalAllowed: true,
  }]);
  const overlongUtf8 = await proposer.callTool({ name: 'propose_workflow_action', arguments: {
    tenant: 'A', instance: literalInstance, delegate: 'action-delegate',
    expected: literalTask.state.instanceRevision, stepToken: literalTask.state.stepToken,
    action: { ...literalTask.proposalActions[0], value: { literal: 'é'.repeat(129) } },
    ik: 'mcp-literal-too-many-utf8-bytes',
  } });
  assert.equal(overlongUtf8.isError, true, 'literal input limit counts UTF-8 bytes');
  assert.equal((await action(proposer, 'read_task', { instance: literalInstance })).state.instanceRevision,
    literalTask.state.instanceRevision, 'oversized UTF-8 literal does not submit a proposal');
  const escapedBoundary = '"'.repeat(127); // JSON string encoding is exactly 256 bytes.
  assert.equal(Buffer.byteLength(JSON.stringify(escapedBoundary)), 256);
  const boundaryProposal = await action(proposer, 'propose_workflow_action', {
    instance: literalInstance, delegate: 'action-delegate',
    expected: literalTask.state.instanceRevision, stepToken: literalTask.state.stepToken,
    action: { ...literalTask.proposalActions[0], value: { literal: escapedBoundary } },
    ik: 'mcp-literal-escaped-boundary',
  });
  assert.equal(boundaryProposal.state, 'pending', 'encoded-size boundary is accepted');
  assert.deepEqual((await action(reviewer, 'read_workflow_action', {
    proposal: boundaryProposal.proposal,
  })).value, { literal: escapedBoundary });
  const boundaryApproval = await action(reviewer, 'review_workflow_action', {
    proposal: boundaryProposal.proposal, expected: boundaryProposal.revision,
    decision: 'approve', ik: 'mcp-literal-escaped-review',
  });
  const boundaryResult = await action(delegate, 'execute_workflow_action', {
    proposal: boundaryProposal.proposal, expected: boundaryApproval.approvalRevision,
    ik: 'mcp-literal-escaped-execute',
  });
  assert.equal(boundaryResult.state, 'rejected');
  assert.equal(boundaryResult.reason, 'action-unavailable');
  assert.equal((await action(delegate, 'read_task', { instance: literalInstance })).state.instanceRevision,
    literalTask.state.instanceRevision, 'unmatched boundary literal leaves case state unchanged');
  const literalProposal = await action(proposer, 'propose_workflow_action', {
    instance: literalInstance, delegate: 'action-delegate',
    expected: literalTask.state.instanceRevision, stepToken: literalTask.state.stepToken,
    action: { ...literalTask.proposalActions[0], value: { literal: 'high' } }, ik: 'mcp-literal-proposal',
  });
  assert.equal(literalProposal.state, 'pending');
  assert.deepEqual((await action(reviewer, 'read_workflow_action', {
    proposal: literalProposal.proposal,
  })).value, { literal: 'high' });
  const literalApproval = await action(reviewer, 'review_workflow_action', {
    proposal: literalProposal.proposal, expected: literalProposal.revision,
    decision: 'approve', ik: 'mcp-literal-review',
  });
  const literalResult = await action(delegate, 'execute_workflow_action', {
    proposal: literalProposal.proposal, expected: literalApproval.approvalRevision,
    ik: 'mcp-literal-execute',
  });
  assert.equal(literalResult.state, 'committed');
  const literalAfter = await action(delegate, 'read_task', { instance: literalInstance });
  assert.equal(literalAfter.state.state, 'ManualReview');
  assert.deepEqual(literalAfter.state.decision.inputs, { risk: 'high' });
  assert.equal(literalAfter.state.decision.inputSource, 'caller');

  const decisionInstance = process.env.RAFTDB_ACTION_DECISION_INSTANCE;
  const decisionTask = await action(proposer, 'read_task', { instance: decisionInstance });
  assert.deepEqual(decisionTask.proposalActions, [{
    kind: 'advance', operation: 'decision-table-exact-match-v1', input: 'risk',
  }]);
  const decisionAction = { ...decisionTask.proposalActions[0], value: { entity: 'order-1' } };
  const decisionProposal = await action(proposer, 'propose_workflow_action', {
    instance: decisionInstance, delegate: 'action-delegate',
    expected: decisionTask.state.instanceRevision, stepToken: decisionTask.state.stepToken,
    action: decisionAction, ik: 'mcp-decision-proposal',
  });
  assert.equal(decisionProposal.state, 'pending');
  assert.deepEqual((await action(reviewer, 'read_workflow_action', {
    proposal: decisionProposal.proposal,
  })).value, { entity: 'order-1' });
  const decisionApproval = await action(reviewer, 'review_workflow_action', {
    proposal: decisionProposal.proposal, expected: decisionProposal.revision,
    decision: 'approve', ik: 'mcp-decision-review',
  });
  const decisionResult = await action(delegate, 'execute_workflow_action', {
    proposal: decisionProposal.proposal, expected: decisionApproval.approvalRevision,
    ik: 'mcp-decision-execute',
  });
  assert.equal(decisionResult.state, 'committed');
  const decisionAfter = await action(delegate, 'read_task', { instance: decisionInstance });
  assert.equal(decisionAfter.state.state, 'ManualReview');
  assert.deepEqual(decisionAfter.state.decision.outputs, { decisionResult: 'manual' });
  console.log('PASS: real MCP client uses HTTPS for scoped signal, entity and opted-in literal decisions, review, execution and status');
  }
} finally {
  for (const client of clients.reverse()) await client.close();
}
