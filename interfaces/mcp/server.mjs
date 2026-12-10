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
const argsImpact = z.object({
  tenant: stableId, draft: stableId, revision: revisionType, at: validTime,
  mapping: z.record(stableId, z.array(stableId).min(1).max(16)).optional(),
  limit: z.number().int().min(1).max(128).optional(),
});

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
  function readTool(name, description, inputSchema, read) {
    server.registerTool(name, {
      description, inputSchema, annotations: { readOnlyHint: true, openWorldHint: false },
    }, async args => {
      try {
        return toolResult(await read(args, createExecutor()));
      } catch (error) {
        const status = error instanceof GatewayError ? error.status : 502;
        const message = status === 503 ? 'RaftDB quorum unavailable' : 'Requested fact or catalog unavailable';
        return { isError: true, content: [{ type: 'text', text: message }] };
      }
    });
  }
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
    argsRecall, async (args, run) => {
      const schema = await getSchema(args, run);
      const relationship = schema.relationships.find(rel => rel.id === args.evidencePredicate);
      if (!relationship || relationship.source !== args.classId) throw new GatewayError(404);
      const note = await readFacts(args, run, schema);
      if (note.facts.length === 0) return { ...note, kind: 'asserted', assertions: [] };
      const { assertions } = await traverse({
        ...scopeOf(args), predicate: args.evidencePredicate, entity: args.key, direction: 'outgoing',
        revision: note.revision, at: note.facts[0].validFrom,
      }, run);
      return { ...note, kind: 'asserted', assertions };
    });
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
  return server;
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  const { RAFTDB_HTTPS_ORIGIN: origin, RAFTDB_HTTPS_CA: caFile, RAFTDB_ACCESS_TOKEN: token } = process.env;
  if (!origin || !token) throw new Error('Set RAFTDB_HTTPS_ORIGIN and RAFTDB_ACCESS_TOKEN');
  const ca = caFile ? await readFile(caFile) : undefined;
  await createMcpServer(() => gateway(origin, 'Bearer ' + token, ca)).connect(new StdioServerTransport());
}
