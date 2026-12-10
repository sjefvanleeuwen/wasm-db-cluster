import assert from 'node:assert/strict';
import { execFile } from 'node:child_process';
import { mkdtemp, rm, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { promisify } from 'node:util';
import { generateClient } from './generate-sdk.mjs';

const compileClient = promisify(execFile);

const origin = process.env.RAFTDB_SDK_ORIGIN;
const token = process.env.RAFTDB_SDK_TOKEN;
const historical = process.env.RAFTDB_SDK_HISTORICAL;
const schemaRevision = process.env.RAFTDB_SDK_SCHEMA;
const migrationRevision = process.env.RAFTDB_SDK_MIGRATION;
assert.ok(origin && token && historical && schemaRevision && migrationRevision);

const paths = ['/v1/graphql/A/trade/v1', '/v1/graphql/A/trade/v2'];
const headers = { authorization: 'Bearer ' + token, 'content-type': 'application/json' };
const base = resolve(tmpdir());
const directory = await mkdtemp(join(base, 'raftdb-sdk-https-'));
assert.equal(dirname(directory), base);

try {
  await writeFile(join(directory, 'package.json'), '{"type":"module"}');
  await Promise.all(paths.map(async (path, index) => {
    const response = await fetch(origin + path + '/schema', { headers, redirect: 'error' });
    assert.equal(response.status, 200);
    await writeFile(join(directory, 'client' + index + '.ts'), generateClient(await response.text(), path));
  }));
  const compiler = fileURLToPath(new URL('./node_modules/typescript/lib/tsc.js', import.meta.url));
  await compileClient(process.execPath, [
    compiler, '--strict', '--module', 'NodeNext', '--target', 'ES2022', '--lib', 'ES2022,DOM',
    '--outDir', 'build', 'client0.ts', 'client1.ts',
  ], { cwd: directory });
  const [{ RaftDBGraphQLClient: Older }, { RaftDBGraphQLClient: Newer }] = await Promise.all(
    [0, 1].map(index => import(pathToFileURL(join(directory, 'build', 'client' + index + '.js')).href)),
  );
  const old = new Older({ endpoint: origin + paths[0], token: () => token });
  const reviewed = new Older({ endpoint: origin + paths[0], token: () => token, reviewedConsumer: 'order-sdk' });
  const next = new Newer({ endpoint: origin + paths[1], token: () => token });
  const zero = '1970-01-01T00:00:00.000Z';
  const at = '1970-01-01T00:00:00.015Z';
  const nanos = '2026-03-04T11:00:00.123456789Z';
  const select = { total: true, delivery: true, supplier_hlink: { label: true } };
  const historicalRead = { key: 'p1', revision: historical, at, select };
  assert.deepEqual(await old.find_order(historicalRead), { total: '0.10', delivery: nanos, supplier_hlink: { label: 'Acme' } });
  assert.deepEqual(await reviewed.find_order(historicalRead), await old.find_order(historicalRead));
  assert.equal((await reviewed.compatibility()).migrationRevision, migrationRevision);

  const pointPage = after => old.find_order({ key: 'p1', at, include: {
    supplier_hlink: { _page_supplies: {
      $page: { first: 1, ...(after ? { after } : {}) },
      select: { nodes: { _key: true, _revision: true }, nextCursor: true },
    } },
  } });
  const firstPoint = (await pointPage()).supplier_hlink._page_supplies;
  assert.equal(firstPoint.nodes[0]._key, 'p1');
  assert.ok(firstPoint.nextCursor);
  const secondPoint = (await pointPage(firstPoint.nextCursor)).supplier_hlink._page_supplies;
  assert.equal(secondPoint.nodes[0]._key, 'p2');
  assert.equal(secondPoint.nodes[0]._revision, firstPoint.nodes[0]._revision);

  const input = {
    idempotencyKey: 'sdk-typed-create', schemaRevision, dataRevision: migrationRevision,
    from: zero, source: 'urn:sdk:created', edits: [
      { create_order: { key: 'sdk-p1', fields: { total: '2.30', delivery: nanos } } },
      { connect_supplier_hlink: { assertion: 'sdk-edge', subject: 'sdk-p1', object: 's1' } },
    ],
  };
  const initial = await next.write(input);
  assert.equal(initial.committed, true);
  assert.deepEqual(await next.write(input), initial);
  const corrected = await next.write({
    idempotencyKey: 'sdk-typed-correction', schemaRevision, dataRevision: initial.revision,
    from: '1970-01-01T00:00:00.010Z', to: '1970-01-01T00:00:00.020Z',
    edits: [{ correct_order: { key: 'sdk-p1', fields: { total: '2.50' } } }],
  });
  const current = { key: 'sdk-p1', at, select };
  const expected = { total: '2.50', delivery: nanos, supplier_hlink: { label: 'Updated' } };
  assert.deepEqual(await next.find_order(current), expected);
  assert.deepEqual(await reviewed.find_order(current), expected);
  assert.equal((await old.find_order(current)).supplier_hlink, null);
  const direct = await fetch(origin + paths[1], {
    method: 'POST', headers, redirect: 'error',
    body: JSON.stringify({ query: `{order(key:"sdk-p1",at:"${at}"){total delivery supplier_hlink{label}}}` }),
  });
  assert.equal(direct.status, 200);
  assert.deepEqual((await direct.json()).data.order, expected);

  const timeline = { key: 'sdk-p1', revision: corrected.revision, from: zero, to: '1970-01-01T00:00:00.030Z',
    first: 1, select: { _validFrom: true, _validTo: true, total: true } };
  const page = await next.history_order(timeline);
  assert.ok(page.hasNext && page.nextCursor);
  const resumed = await next.history_order({ ...timeline, after: page.nextCursor });
  assert.equal(page.nodes[0].total, '2.30');
  assert.equal(resumed.nodes[0].total, '2.50');
  assert.equal(resumed.nodes[0]._validTo, '1970-01-01T00:00:00.020Z');
  const compatiblePage = await reviewed.history_order(timeline);
  assert.deepEqual(compatiblePage.nodes, page.nodes);
  assert.equal(compatiblePage.hasNext, page.hasNext);
  assert.ok(compatiblePage.nextCursor);
  console.log('PASS: compiled v1/v2 SDKs, exact atomic writes, nested cursors, and reviewed historical/current reads over Raft HTTPS');
} finally {
  await rm(directory, { recursive: true, force: true });
}
