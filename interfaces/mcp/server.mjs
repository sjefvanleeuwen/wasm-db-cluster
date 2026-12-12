import { readFile } from 'node:fs/promises';
import { pathToFileURL } from 'node:url';
import { McpServer } from '@modelcontextprotocol/server';
import { StdioServerTransport } from '@modelcontextprotocol/server/stdio';
import { z } from 'zod';
import { gateway, GatewayError } from '../raftdb-https.mjs';

const stableId = z.string().regex(/^[A-Za-z0-9][A-Za-z0-9_-]{0,47}$/);
const entityKey = z.string().min(1).refine(key => Buffer.byteLength(key) <= 100 && !key.includes('\0'));
const revisionType = z.number().int().safe().nonnegative();
const idempotencyKey = z.string().regex(/^[A-Za-z0-9_-]{8,64}$/);
const validTime = z.number().int().min(-8640000000000000).max(8640000000000000);
const scopeShape = { tenant: stableId, catalog: stableId, version: stableId };
const pointShape = { at: validTime.optional(), revision: revisionType.optional() };
const entityShape = { ...scopeShape, classId: stableId, key: entityKey };
const argsAt = z.object({ ...entityShape, ...pointShape });
const argsHistory = z.object({
  ...entityShape, revision: revisionType.optional(), from: validTime, to: validTime,
}).refine(value => value.from < value.to, { message: 'Validity interval must be increasing' });
const argsTraverse = z.object({
  ...scopeShape, ...pointShape, predicate: stableId, entity: entityKey,
  direction: z.enum(['incoming', 'outgoing']),
});
const argsRecall = z.object({ ...entityShape, ...pointShape, evidencePredicate: stableId });
const argsWorkflowState = z.object({ tenant: stableId, instance: stableId, ...pointShape });
const argsWorkflowImpact = z.strictObject({
  tenant: stableId, catalog: stableId,
  node: z.tuple([z.enum(['property', 'rule', 'class', 'operation']), stableId, stableId]),
  ...pointShape,
  depth: z.number().int().min(1).max(16).optional(),
  caseDepth: z.number().int().min(1).max(256).optional(),
  limit: z.number().int().min(1).max(128).optional(),
});
const tokenMigrationFields = {
  tenant: stableId, instance: stableId, definition: stableId, fromVersion: stableId, toVersion: stableId,
  expectedInstanceRevision: revisionType.positive(), expectedDataRevision: revisionType,
  steps: z.strictObject({}), tokenProgramMapping: z.literal('identical-source-v1'),
};
const argsTokenMigrationPreview = z.strictObject(tokenMigrationFields);
const argsTokenMigrationProposal = z.strictObject({
  ...tokenMigrationFields, migrationId: stableId, ik: idempotencyKey,
});
const argsWorkflowMigrationReview = z.strictObject({
  tenant: stableId, migrationId: stableId, decision: z.enum(['approve', 'reject']), ik: idempotencyKey,
});
const argsWorkflowMigrationApply = z.strictObject({
  tenant: stableId, migrationId: stableId, ik: idempotencyKey,
});
const workflowSignal = z.strictObject({ kind: z.literal('signal'), event: stableId });
const workflowActionValue = z.union([
  z.strictObject({ entity: stableId }),
  z.strictObject({ literal: z.string().min(1).refine(value => Buffer.byteLength(JSON.stringify(value)) <= 256) }),
]);
const workflowAdvance = z.union([
  z.strictObject({
    kind: z.literal('advance'), operation: z.enum(['decision-table-exact-match-v1', 'decision-table-default-v1']),
    input: stableId, literalAllowed: z.literal(true).optional(), value: workflowActionValue,
  }),
  z.strictObject({
    kind: z.literal('advance'), operation: z.enum(['decision-table-exact-match-v1', 'decision-table-default-v1']),
    inputNames: z.array(stableId).min(2).max(32), literalInputs: z.array(stableId).max(32),
    values: z.record(stableId, workflowActionValue),
  }).superRefine((action, context) => {
    const sortedNames = [...action.inputNames].sort();
    const sortedLiterals = [...action.literalInputs].sort();
    if (new Set(action.inputNames).size !== action.inputNames.length ||
        action.inputNames.some((name, index) => name !== sortedNames[index])) {
      context.addIssue({ code: 'custom', message: 'Decision input names must be unique and sorted' });
    }
    if (new Set(action.literalInputs).size !== action.literalInputs.length ||
        action.literalInputs.some((name, index) => name !== sortedLiterals[index] ||
          !action.inputNames.includes(name))) {
      context.addIssue({ code: 'custom', message: 'Literal input names must be unique, sorted and declared' });
    }
    const valueNames = Object.keys(action.values).sort();
    if (valueNames.length !== action.inputNames.length ||
        action.inputNames.some((name, index) => name !== valueNames[index])) {
      context.addIssue({ code: 'custom', message: 'Decision values must match the declared inputs' });
    }
    for (const [name, value] of Object.entries(action.values)) {
      if ('literal' in value) {
        if (!action.literalInputs.includes(name)) {
          context.addIssue({ code: 'custom', message: 'Literal value is not enabled for this input' });
        }
        if (Buffer.byteLength(JSON.stringify(value.literal)) > 256) {
          context.addIssue({ code: 'custom', message: 'Encoded literal exceeds 256 bytes' });
        }
      }
    }
  }),
]);
const argsWorkflowActionProposal = z.strictObject({
  tenant: stableId, instance: stableId, delegate: stableId, expected: revisionType.positive(),
  stepToken: revisionType.positive(), action: z.union([workflowSignal, workflowAdvance]), ik: idempotencyKey,
});
const argsWorkflowActionReview = z.strictObject({
  tenant: stableId, proposal: idempotencyKey, expected: revisionType.positive(),
  decision: z.enum(['approve', 'reject']), ik: idempotencyKey,
});
const argsWorkflowActionExecute = z.strictObject({
  tenant: stableId, proposal: idempotencyKey, expected: revisionType.positive(), ik: idempotencyKey,
});
const argsWorkflowActionRead = z.strictObject({
  tenant: stableId, proposal: idempotencyKey, revision: revisionType.optional(),
});
const argsDecisionExplain = z.strictObject({
  tenant: stableId, instance: stableId, caseRevision: revisionType.positive(), revision: revisionType.optional(),
});
const argsDecisionPreview = z.strictObject({
  tenant: stableId, instance: stableId, caseRevision: revisionType.positive(),
  revision: revisionType.optional(), selectedRevision: revisionType,
});
const argsImpact = z.object({
  tenant: stableId, draft: stableId, revision: revisionType, at: validTime,
  mapping: z.record(stableId, z.array(stableId).min(1).max(16)).optional(),
  limit: z.number().int().min(1).max(128).optional(),
});
const boundedText = limit => z.string().min(1).refine(value => Buffer.byteLength(value) <= limit);
const candidateDecisionRule = z.strictObject({
  when: z.record(stableId, boundedText(256)).superRefine((when, context) => {
    if (Object.keys(when).length > 32) context.addIssue({ code: 'custom', message: 'Too many decision conditions' });
  }),
  result: stableId,
});
const argsDecisionCandidatePreview = z.strictObject({
  tenant: stableId, instance: stableId, caseRevision: revisionType.positive(),
  revision: revisionType.optional(), selectedRevision: revisionType,
  candidateRules: z.array(candidateDecisionRule).min(1).max(64),
  candidateHitPolicy: z.enum(['first', 'unique']).optional(),
  candidateDefault: stableId.optional(),
}).superRefine((args, context) => {
  if (Buffer.byteLength(JSON.stringify(args.candidateRules)) > 4096) {
    context.addIssue({ code: 'custom', message: 'Candidate rule table is too large' });
  }
});
const noteShape = {
  ...scopeShape, note: stableId, text: boundedText(160), source: boundedText(96),
  from: validTime, to: validTime.optional(), ik: idempotencyKey,
  evidence: z.object({ assertion: stableId, revision: revisionType.positive(), at: validTime }).nullable().optional(),
};
const argsNoteHistory = z.object({
  ...scopeShape, note: stableId, from: validTime, to: validTime.nullable().optional(),
  revision: revisionType.optional(), limit: z.number().int().min(1).max(128).optional(),
}).refine(value => value.to == null || value.from < value.to, { message: 'Validity interval must be increasing' });

function scopeOf({ tenant, catalog, version }) {
  return { tenant, catalog, version };
}

function coordinatesOf({ revision, at, from, to }) {
  return Object.fromEntries(Object.entries({ revision, at, from, to }).filter(([, value]) => value !== undefined));
}

async function getSchema(args, run) {
  return run({ op: 'ontologySchemaGet', ...scopeOf(args) });
}

async function readFacts(args, run, schema) {
  const { classId, key } = args;
  if (!Object.hasOwn(schema.classes, classId)) throw new GatewayError(404);
  const binding = schema.classes[classId];
  const result = await run({
    op: 'query', plan: { op: 'scan', table: binding.relation, key }, ...coordinatesOf(args),
  });
  return {
    ...scopeOf(args), classId, key, revision: result.revision, mode: result.mode,
    facts: result.rows.map(row => ({
      validFrom: row.validFrom, validTo: row.validTo,
      properties: Object.fromEntries(binding.properties.filter(prop => Object.hasOwn(row.values, prop.field))
        .map(prop => [prop.id, row.values[prop.field]])),
    })),
  };
}

async function traverse(args, run) {
  const result = await run({
    op: 'ontologyAssertions', ...scopeOf(args), predicate: args.predicate, entity: args.entity,
    direction: args.direction, ...coordinatesOf(args),
  });
  return { ...scopeOf(args), revision: result.revision, kind: 'asserted', assertions: result.rows };
}

function toolResult(value) {
  return { structuredContent: value, content: [{ type: 'text', text: JSON.stringify(value) }] };
}

export function createMcpServer(createExecutor) {
  const server = new McpServer({ name: 'raftdb-ontology', version: '0.1.0' });
  function readTool(name, description, inputSchema, read, options = {}) {
    server.registerTool(name, {
      description, inputSchema, annotations: { readOnlyHint: true, openWorldHint: false },
    }, async args => {
      try {
        return toolResult(await read(args, createExecutor()));
      } catch (error) {
        const status = error instanceof GatewayError ? error.status : 502;
        const message = status === 503 ? 'RaftDB quorum unavailable' :
          options.unavailable || 'Requested fact or catalog unavailable';
        return { isError: true, content: [{ type: 'text', text: message }] };
      }
    });
  }
  function writeTool(name, description, inputSchema, operation, destructiveHint = false,
    { conflict = 'Conflicting memory operation', unavailable = 'Invalid or unavailable memory operation' } = {}) {
    server.registerTool(name, {
      description, inputSchema,
      annotations: { readOnlyHint: false, idempotentHint: true, destructiveHint, openWorldHint: false },
    }, async args => {
      try {
        return toolResult(await createExecutor()({ op: operation, ...args }));
      } catch (error) {
        const status = error instanceof GatewayError ? error.status : 502;
        if (status === 503 || status === 502) {
          return toolResult({ state: 'unconfirmed', ik: args.ik, retryWithSameKey: true });
        }
        return toolResult({ state: 'rejected', ik: args.ik, reason: status === 403 ? 'Authorization denied' :
          status === 409 ? conflict : unavailable });
      }
    });
  }
  readTool('read_workflow_state', 'Read an authenticated workflow observation with process version, active step, checkpoint freshness and actions permitted to this caller.',
    argsWorkflowState, async (args, run) => {
      const result = await run({
        op: 'workflowTask', tenant: args.tenant, instance: args.instance, ...coordinatesOf(args),
      });
      const state = result.state ?? {};
      const checkpoint = result.checkpoint ?? {};
      const freshness = {
        status: checkpoint.freshness ?? 'unknown',
        checkpointRevision: checkpoint.fenceRevision,
        dataRevision: checkpoint.observedRevision,
      };
      return {
        tenant: args.tenant, instance: args.instance, state,
        processVersion: typeof state.definition === 'string' && typeof state.version === 'string'
          ? { definition: state.definition, version: state.version } : null,
        activeStep: typeof state.state === 'string' ? state.state : null,
        caseRevision: Number.isSafeInteger(state.instanceRevision) ? state.instanceRevision : null,
        asOfRevision: Number.isSafeInteger(checkpoint.observedRevision) ? checkpoint.observedRevision : null,
        checkpoint, freshness,
        actions: Array.isArray(result.actions) ? result.actions : [],
        proposalActions: Array.isArray(result.proposalActions) ? result.proposalActions : [],
      };
    });
  readTool('read_workflow_impact', 'Read authorized workflow dependencies and running cases affected by one versioned ontology term or registered API operation at a selected revision and checkpoint. Bounded scans report incomplete coverage when references or traversal cannot be resolved.',
    argsWorkflowImpact, (args, run) => run({ op: 'workflowImpact', ...args }),
    { unavailable: 'Workflow impact or its authorized evidence is unavailable' });
  readTool('explain_decision',
    'Reproduce one recorded decision from its committed case event and immutable definition; the default profile reproduces its explicit route on no-match.',
    argsDecisionExplain, async (args, run) => {
      const decision = await run({ op: 'workflowDecisionExplain', ...args });
      return { kind: 'recorded-decision', reproduction: decision?.reproduction ?? 'matched', decision };
    }, { unavailable: 'Requested decision or its authorized original evidence is unavailable' });
  readTool('preview_decision',
    'Preview the pinned exact-match decision profile using ontology property values at a selected recording revision; the default profile uses its explicit outgoing event on no-match. This is counterfactual and never advances the workflow.',
    argsDecisionPreview, (args, run) => run({ op: 'workflowDecisionPreview', ...args }),
    { unavailable: 'Decision preview or its authorized source evidence is unavailable' });
  readTool('preview_candidate_rule',
    'Compare a pinned decision profile with a bounded candidate rule table using the same authorized case event and ontology evidence. Optionally compare first or unique hit policy; on the default profile, test an outgoing candidate default event. This read-only preview never publishes rules or advances the workflow.',
    argsDecisionCandidatePreview, (args, run) => run({ op: 'workflowDecisionCandidatePreview', ...args }),
    { unavailable: 'Candidate decision preview or its authorized source evidence is unavailable' });
  readTool('read_task', 'Read the active task, direct signals and governed signal or registered decision actions available to this caller. Historical reads never offer actions.',
    argsWorkflowState, async (args, run) => run({
      op: 'workflowTask', tenant: args.tenant, instance: args.instance, ...coordinatesOf(args),
    }));
  readTool('preview_token_program_migration',
    'Preview an identity-only BPMN token migration. It requires identical source XML and complete bindings, then validates the running checkpoint under the target version; it does not change the case.',
    argsTokenMigrationPreview, (args, run) => run({ op: 'workflowMigrationPreview', ...args }),
    { unavailable: 'Token-program migration preview or its authorized evidence is unavailable' });
  const migrationErrors = {
    conflict: 'Conflicting workflow migration',
    unavailable: 'Invalid or unavailable workflow migration',
  };
  writeTool('propose_token_program_migration',
    'Propose a reviewed BPMN token migration using identical-source-v1. The source XML and all bindings must be unchanged.',
    argsTokenMigrationProposal, 'workflowMigrationPropose', false, migrationErrors);
  writeTool('review_workflow_migration',
    'Approve or reject a workflow migration as a reviewer distinct from its proposer.',
    argsWorkflowMigrationReview, 'workflowMigrationReview', false, migrationErrors);
  writeTool('apply_workflow_migration',
    'Apply an approved, still-current workflow migration after current authorization, fingerprint and checkpoint checks.',
    argsWorkflowMigrationApply, 'workflowMigrationApply', true, migrationErrors);
  readTool('read_workflow_action', 'Read an authorized action proposal and its review or execution outcome.',
    argsWorkflowActionRead, (args, run) => run({ op: 'workflowActionGet', ...args }),
    { unavailable: 'Workflow action proposal unavailable' });
  const actionErrors = {
    conflict: 'Conflicting workflow action',
    unavailable: 'Invalid or unavailable workflow action',
  };
  writeTool('propose_workflow_action', 'Propose a named signal or one of the registered exact-match decision profiles using entity references or binding-opted-in literals for a delegate at the exact task revision and token.',
    argsWorkflowActionProposal, 'workflowActionPropose', false, actionErrors);
  writeTool('review_workflow_action', 'Approve or reject a workflow action proposal as an independent reviewer.',
    argsWorkflowActionReview, 'workflowActionReview', false, actionErrors);
  writeTool('execute_workflow_action', 'Execute an approved signal or registered decision as its delegate, subject to current grants and task token.',
    argsWorkflowActionExecute, 'workflowActionExecute', true, actionErrors);
  readTool('read_fact', 'Read visible properties of one named record at a valid time and recording revision.',
    argsAt, async (args, run) => readFacts(args, run, await getSchema(args, run)));
  readTool('read_history', 'Read visible effective intervals at one recording revision.',
    argsHistory, async (args, run) => readFacts(args, run, await getSchema(args, run)));
  readTool('traverse', 'Follow a named relationship with visible assertion sources and recording references.',
    argsTraverse, async (args, run) => {
      await getSchema(args, run);
      return traverse(args, run);
    });
  readTool('recall', 'Recall a note and its visible evidence assertions at one effective and recording point.',
    argsRecall, (args, run) => run({ op: 'ontologyRecall', ...args }));
  readTool('explain_inference', 'Return a derived relationship with the authorized premises of each proof.',
    argsTraverse, async (args, run) => {
      await getSchema(args, run);
      const { revision, rows } = await run({ op: 'ontologyInferences', ...args });
      return { ...scopeOf(args), revision, kind: 'inferred', conclusions: rows };
    });
  readTool('preview_ontology_impact', 'Compare an ontology draft with the publication active at a pinned historical point.',
    argsImpact, async (args, run) => ({
      kind: 'proposal', preview: await run({ op: 'ontologyImpactPreview', ...args }),
    }));
  readTool('read_note', 'Read a recorded memory note and its visible source, writer and recording revision.',
    z.object({ ...scopeShape, note: stableId, ...pointShape }), async (args, run) => ({
      kind: 'asserted', note: await run({ op: 'ontologyNoteGet', ...args }),
    }));
  readTool('read_note_history', 'Read the authorized validity timeline of a saved note at one recording revision.',
    argsNoteHistory, async (args, run) => ({
      kind: 'asserted', ...await run({ op: 'ontologyNoteHistory', ...args }),
    }));
  readTool('read_note_proposal', 'Read the visible status and review evidence of a proposed note correction.',
    z.object({ ...scopeShape, proposal: stableId, revision: revisionType.optional() }), async (args, run) => ({
      kind: 'proposal', proposal: await run({ op: 'ontologyNoteProposalGet', ...args }),
    }));
  writeTool('append_note', 'Commit a source-linked note under the authenticated caller.',
    z.object(noteShape), 'ontologyNoteAppend');
  writeTool('propose_note_correction', 'Record a correction for review with no change to the committed note.',
    z.object({ ...noteShape, proposal: stableId, expected: revisionType.positive() }), 'ontologyNotePropose');
  writeTool('review_note_correction', 'Apply the caller’s authorized approval or rejection to a pending correction.',
    z.object({ ...scopeShape, proposal: stableId, decision: z.enum(['approve', 'reject']), ik: idempotencyKey }),
    'ontologyNoteReview', true);
  return server;
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  const { RAFTDB_HTTPS_ORIGIN: origin, RAFTDB_HTTPS_CA: caFile, RAFTDB_ACCESS_TOKEN: token } = process.env;
  if (!origin || !token) throw new Error('Set RAFTDB_HTTPS_ORIGIN and RAFTDB_ACCESS_TOKEN');
  const ca = caFile ? await readFile(caFile) : undefined;
  await createMcpServer(() => gateway(origin, 'Bearer ' + token, ca)).connect(new StdioServerTransport());
}
