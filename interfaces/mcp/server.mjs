import { readFile } from 'node:fs/promises';
import { pathToFileURL } from 'node:url';
import { McpServer } from '@modelcontextprotocol/server';
import { StdioServerTransport } from '@modelcontextprotocol/server/stdio';
import { z } from 'zod';
import { gateway, GatewayError } from '../raftdb-https.mjs';

const stableId = z.string().regex(/^[A-Za-z0-9][A-Za-z0-9_-]{0,47}$/);
const entityKey = z.string().min(1).refine(key => Buffer.byteLength(key) <= 100 && !key.includes('\0'));
const revisionType = z.number().int().safe().nonnegative();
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
const idempotencyKey = z.string().regex(/^[A-Za-z0-9_-]{8,64}$/);
const boundedText = limit => z.string().min(1).refine(value => Buffer.byteLength(value) <= limit);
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
  function writeTool(name, description, inputSchema, operation, destructiveHint = false) {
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
          status === 409 ? 'Conflicting memory operation' : 'Invalid or unavailable memory operation' });
      }
    });
  }
  readTool('read_workflow_state', 'Read the authenticated, tenant-scoped state of one workflow case at an optional valid time and recording revision.',
    argsWorkflowState, async (args, run) => {
      const result = await run({
        op: 'workflowState', tenant: args.tenant, instance: args.instance, ...coordinatesOf(args),
      });
      return { tenant: args.tenant, instance: args.instance,
        state: result.state, asOfRevision: result.asOfRevision };
    });
  readTool('explain_decision',
    'Reproduce one recorded exact-match workflow decision from its committed case event and immutable definition.',
    argsDecisionExplain, async (args, run) => ({
      kind: 'recorded-decision', reproduction: 'matched',
      decision: await run({ op: 'workflowDecisionExplain', ...args }),
    }), { unavailable: 'Requested decision or its authorized original evidence is unavailable' });
  readTool('preview_decision',
    'Preview the pinned exact-match decision using one ontology property value at a selected recording revision; this is counterfactual and never advances the workflow.',
    argsDecisionPreview, (args, run) => run({ op: 'workflowDecisionPreview', ...args }),
    { unavailable: 'Decision preview or its authorized source evidence is unavailable' });
  readTool('read_task', 'Read the active task and signal actions available to this caller at the current workflow checkpoint. Historical reads never offer actions.',
    argsWorkflowState, async (args, run) => run({
      op: 'workflowTask', tenant: args.tenant, instance: args.instance, ...coordinatesOf(args),
    }));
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
