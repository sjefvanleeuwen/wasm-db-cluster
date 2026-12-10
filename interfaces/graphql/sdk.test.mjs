import assert from 'node:assert/strict';
import { execFileSync } from 'node:child_process';
import { mkdtemp, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import test from 'node:test';
import { parse, printSchema } from 'graphql';
import { reviewedCompatibility, CompatibilityError } from './compatibility.mjs';
import { generateClient } from './generate-sdk.mjs';
import { publishedSchema } from './schema.mjs';

const scope = { tenant: 'A', catalog: 'trade', version: 'v1' };
const path = '/v1/graphql/A/trade/v1';
const publication = {
  ...scope, publicationRevision: 20,
  definition: {
    classes: [{ id: 'order', name: 'Order' }, { id: 'supplier', name: 'Supplier' }],
    properties: [
      { id: 'total', name: 'Total', class: 'order', type: 'decimal', required: true },
      { id: 'delivery', name: 'Delivery', class: 'order', type: 'instant' },
      { id: 'balance', name: 'Balance', class: 'order', type: 'bigint' },
      { id: 'label', name: 'Label', class: 'supplier', type: 'string' },
    ],
    relationships: [{ id: 'supplied-by', name: 'Supplied by', source: 'order', target: 'supplier' }],
    rules: [],
  },
};
const adoption = {
  ...scope, publicationRevision: 20, schemaRevision: 22,
  classes: Object.fromEntries(publication.definition.classes.map(({ id }) => [id, {
    relation: id, legacy: false, key: ['tenant', 'entityKey'],
    properties: publication.definition.properties.filter(property => property.class === id)
      .map(property => ({ ...property, field: property.id })),
  }])),
};

const typeCases = `
import { RaftDBGraphQLClient, type Decimal, type Instant } from './client.js';
export async function check(client: RaftDBGraphQLClient) {
  const selected = await client.find_order({ key: 'p', select: { total: true, supplied_hby: { label: true } } });
  const exact: Decimal | null | undefined = selected?.total;
  const label: string | null | undefined = selected?.supplied_hby?.[0]?.label;
  // @ts-expect-error Unselected fields are unavailable.
  void selected?.delivery;
  // @ts-expect-error Nested fields must exist in the generated contract.
  void client.find_order({ key: 'p', select: { total: true, supplied_hby: { invented: true } } });
  // @ts-expect-error An extra scalar next to a real one is still invalid.
  void client.find_order({ key: 'p', select: { total: true, invented: true } });
  const included = await client.find_order({ key: 'p', include: { supplied_hby: { label: true } } });
  const time: Instant | null | undefined = included?.delivery;
  // @ts-expect-error Include selects relationships and pages.
  void client.find_order({ key: 'p', include: { total: true } });
  const page = await client.history_order({ key: 'p', from: '1970-01-01T00:00:00Z',
    select: { _validFrom: true, supplied_hby: { $page: { first: 1 }, select: { nodes: { label: true }, nextCursor: true } } }
  });
  const pageLabel: string | null | undefined = page?.nodes[0]?.supplied_hby?.nodes[0]?.label;
  void client.write({ idempotencyKey: 'typescript-edit', schemaRevision: '22', dataRevision: '45',
    edits: [{ create_order: { key: 'p', fields: { total: '0.10' } } }] });
  // @ts-expect-error Decimal literals travel as strings.
  void client.write({ idempotencyKey: 'bad-decimal', schemaRevision: '22', dataRevision: '45', edits: [{ create_order: { key: 'p', fields: { total: 0.1 } } }] });
  // @ts-expect-error Correct and create cannot appear in one edit.
  void client.write({ idempotencyKey: 'bad-edit', schemaRevision: '22', dataRevision: '45', edits: [{ create_order: { key: 'p', fields: { total: '0.10' } }, correct_order: { key: 'p', fields: { total: '0.20' } } }] });
  return { exact, label, time, pageLabel };
}
`;

test('generated SDK compiles precise projections and executes point, cursor and mutation requests', async t => {
  const schema = await publishedSchema(scope, command => command.op === 'ontologyGet' ? publication : adoption);
  const sdl = printSchema(schema);
  const sdk = generateClient(sdl, path);
  assert.equal(sdk, generateClient(sdl, path));
  const base = resolve(tmpdir());
  const directory = await mkdtemp(join(base, 'raftdb-sdk-'));
  assert.equal(dirname(directory), base);
  t.after(() => rm(directory, { recursive: true, force: true }));
  await Promise.all([
    writeFile(join(directory, 'package.json'), '{"type":"module"}'),
    writeFile(join(directory, 'client.ts'), sdk),
    writeFile(join(directory, 'consumer.ts'), typeCases),
  ]);
  const compiler = fileURLToPath(new URL('./node_modules/typescript/lib/tsc.js', import.meta.url));
  execFileSync(process.execPath, [
    compiler, '--strict', '--module', 'NodeNext', '--target', 'ES2022', '--lib', 'ES2022,DOM',
    '--outDir', 'build', 'client.ts', 'consumer.ts',
  ], { cwd: directory, stdio: 'pipe' });
  const { RaftDBGraphQLClient } = await import(pathToFileURL(join(directory, 'build', 'client.js')).href);
  const requests = [];
  const cursor = 'rd.cursor/opaque';
  const nanos = '2026-03-04T11:00:00.123456789Z';
  const at = '1970-01-01T00:00:00.015Z';
  const compatibility = { ...scope, baseVersion: 'v1', targetVersion: 'v2', consumer: 'order-sdk', migrationRevision: '47' };
  let numeric = false;
  const send = async (endpoint, init) => {
    assert.equal(init.redirect, 'error');
    assert.equal(init.headers.authorization, 'Bearer fixture-token');
    if (!init.body) {
      assert.equal(new URL(endpoint).pathname, path + '/compatibility/order-sdk');
      return Response.json(compatibility);
    }
    const body = JSON.parse(init.body);
    const selection = parse(body.query).definitions[0].selectionSet.selections[0];
    requests.push({ path: new URL(endpoint).pathname, ...body });
    const data = selection.name.value === 'order' ? {
      _key: 'p', _revision: '45', _at: at, total: numeric ? 0.1 : '0.10', delivery: nanos,
      balance: '9007199254740993', supplied_hby: [{ label: 'Acme' }],
    } : selection.name.value === '_history_order' ? {
      hasNext: false, nextCursor: null,
      nodes: [{ _validFrom: at, supplied_hby: { nodes: [{ label: 'Acme' }], nextCursor: cursor } }],
    } : { requestId: '4', revision: '48', committed: true, outcome: 'applied' };
    return Response.json({ data: { [selection.name.value]: data } });
  };
  const options = { endpoint: 'https://service.test' + path, token: () => 'fixture-token', fetch: send };
  const client = new RaftDBGraphQLClient(options);
  assert.throws(() => new RaftDBGraphQLClient({ ...options, endpoint: options.endpoint + '/new' }), /generated catalog version/);
  assert.deepEqual(await client.find_order({ key: 'p', at, revision: '45',
    select: { total: true, delivery: true, balance: true, supplied_hby: { label: true } },
  }), { total: '0.10', delivery: nanos, balance: '9007199254740993', supplied_hby: [{ label: 'Acme' }] });
  assert.equal((await client.find_order({ key: 'p', include: { supplied_hby: { label: true } } })).delivery, nanos);
  const history = await client.history_order({ key: 'p', revision: '45', from: at,
    select: { _validFrom: true, supplied_hby: { $page: { first: 1, after: cursor }, select: { nodes: { label: true }, nextCursor: true } } },
  });
  assert.equal(history.nodes[0].supplied_hby.nextCursor, cursor);
  assert.ok(Object.values(requests.at(-1).variables).includes(cursor));
  assert.match(requests.at(-1).query, /supplied_hby\(first:\$v\d+,after:\$v\d+\)/);
  const input = {
    idempotencyKey: 'write-typed', schemaRevision: '22', dataRevision: '45', from: at, source: 'urn:test',
    edits: [{ create_order: { key: 'q', fields: { total: '0.10', delivery: nanos } } }],
  };
  assert.equal((await client.write(input)).revision, '48');
  assert.deepEqual(Object.values(requests.at(-1).variables), [input]);
  const migrated = new RaftDBGraphQLClient({ ...options, reviewedConsumer: 'order-sdk' });
  assert.deepEqual(await migrated.compatibility(), compatibility);
  await migrated.find_order({ key: 'p', revision: '45', select: { total: true } });
  assert.equal(requests.at(-1).path, path);
  await migrated.find_order({ key: 'p', select: { total: true } });
  assert.equal(requests.at(-1).path, '/v1/graphql/A/trade/v2');
  await assert.rejects(migrated.write(input), /reads only/);
  numeric = true;
  await assert.rejects(client.find_order({ key: 'p', select: { total: true } }), /invalid Decimal/);
});

test('only a completed, same-scope migration can enable stable read compatibility', async () => {
  const activation = {
    tenant: 'A', catalog: 'trade', baseVersion: 'v1', targetVersion: 'v2',
    fromConsumer: ['consumer', 'client-v1', 'order-sdk'], toConsumer: ['consumer', 'client-v2', 'order-sdk'],
    migrationRevision: 47, reviewedAt: 46, reviewer: 'reviewer', publisher: 'root', bindings: {},
  };
  const next = structuredClone(publication);
  next.version = 'v2';
  next.definition.classes[0].name = 'Purchase order';
  const target = { ...adoption, version: 'v2' };
  async function run(body) {
    if (body.op === 'ontologyConsumerActivation') return activation;
    if (body.op === 'ontologyGet') return body.version === 'v1' ? publication : next;
    return body.version === 'v1' ? adoption : target;
  }
  assert.equal((await reviewedCompatibility(scope, 'order-sdk', run)).migrationRevision, '47');
  activation.bindings = { total: 'adjusted-total' };
  await assert.rejects(reviewedCompatibility(scope, 'order-sdk', run), CompatibilityError);
  activation.bindings = {};
  next.definition.properties[0].type = 'number';
  await assert.rejects(reviewedCompatibility(scope, 'order-sdk', run), CompatibilityError);
});
