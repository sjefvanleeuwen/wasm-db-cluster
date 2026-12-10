import assert from 'node:assert/strict';
import test from 'node:test';
import { graphql, printSchema } from 'graphql';
import { publishedSchema } from './schema.mjs';
import { encodeScalar, Revision, scalarByType, ValidTime } from './scalars.mjs';

const scope = { tenant: 'A', catalog: 'trade', version: 'v1' };
const classes = [{ id: 'order', name: 'Purchase order' }, { id: 'supplier', name: 'Supplier' }];
const properties = [
  { id: 'total', name: 'Total', class: 'order', type: 'decimal', required: true },
  { id: 'delivery', name: 'Delivery', class: 'order', type: 'instant' },
];
const relationships = [{ id: 'supplied-by', name: 'Supplied by', source: 'order', target: 'supplier', maxTargets: 1 }];
const publication = {
  ...scope, publicationRevision: 31,
  definition: { classes, properties, relationships, rules: [] },
  shapes: [{ id: 'named-supplier-shape', shapeIri: 'urn:shapes:Order', propertyShape: 'urn:shapes:Supplier',
    graph: 'urn:shapes:trade', class: 'order', predicate: 'supplied-by', valueClass: 'supplier', minCount: 1, maxCount: 1 }],
};
const adoption = {
  ...scope, publicationRevision: 31, schemaRevision: 33,
  classes: {
    order: { relation: 'orders', properties: properties.map(p => ({ ...p, field: p.id })) },
    supplier: { relation: 'suppliers', properties: [] },
  },
};
const at = Date.parse('2026-03-04T11:00:00.123Z');

test('builds a stable nullable API from the authorized published version', async () => {
  const commands = [];
  async function run(body) {
    commands.push(body);
    if (body.op === 'ontologyGet') return publication;
    if (body.op === 'ontologySchemaGet') return adoption;
    return {
      revision: 45,
      roots: body.roots.map(root => ({ key: root.key, revision: 45, at,
        values: { delivery: encodeScalar('instant', '2026-03-04T11:00:00.123456789Z') },
        relationships: { 'supplied-by': [] } })),
    };
  }
  const schema = await publishedSchema(scope, run);
  const sdl = printSchema(schema);
  assert.equal(sdl, printSchema(await publishedSchema(scope, run)));
  assert.match(sdl, /total: Decimal\n/);
  assert.match(sdl, /supplied_hby: Entity_supplier\n/);
  const result = await graphql({
    schema, contextValue: { execute: run },
    source: `{
      _catalog { id version publicationRevision schemaRevision properties { id required } shapes {id graph minCount maxCount} }
      order(key: "p1", at: "2026-03-04T11:00:00.123Z", revision: "45") {
        _key _at _revision total delivery supplied_hby { _key }
      }
    }`,
  });
  assert.equal(result.errors, undefined);
  assert.deepEqual(JSON.parse(JSON.stringify(result.data)), {
    _catalog: {
      id: 'trade', version: 'v1', publicationRevision: '31', schemaRevision: '33',
      properties: [{ id: 'total', required: true }, { id: 'delivery', required: false }],
      shapes: [{ id: 'named-supplier-shape', graph: 'urn:shapes:trade', minCount: 1, maxCount: 1 }],
    },
    order: {
      _key: 'p1', _at: '2026-03-04T11:00:00.123Z', _revision: '45',
      delivery: '2026-03-04T11:00:00.123456789Z', total: null, supplied_hby: null,
    },
  });
  assert.deepEqual(commands.at(-1), {
    op: 'ontologyEntityRead', ...scope, revision: 45, at,
    roots: [{ classId: 'order', key: 'p1', paths: [{ id: 'supplied-by', paths: [] }] }],
  });
  const grouped = await graphql({ schema, contextValue: { execute: run }, source: `
    { first: order(key:"p1") { ...Link } second: supplier(key:"s2") { _key _revision } }
    fragment Link on Entity_order { supplier: supplied_hby { _key } }
  ` });
  assert.equal(grouped.errors, undefined);
  assert.deepEqual(commands.at(-1), {
    op: 'ontologyEntityRead', ...scope,
    roots: [{ classId: 'order', key: 'p1', paths: [{ id: 'supplied-by', paths: [] }] },
      { classId: 'supplier', key: 's2', paths: [] }],
  });
  const before = commands.length;
  const invalid = await graphql({
    schema, contextValue: { execute: run },
    source: '{ order(key:"p1", at:"2026-03-04T11:00:00.1234Z") { _key } }',
  });
  assert.match(invalid.errors[0].message, /Invalid ValidTime/);
  assert.equal(commands.length, before);
  await assert.rejects(publishedSchema(scope, () => { throw new Error('Forbidden'); }), /Forbidden/);
  await assert.rejects(publishedSchema({ ...scope, version: 'v2' }, run), /does not match/);
});

test('preserves exact scalar formats and does not accept lossy representations', () => {
  for (const [kind, value] of Object.entries({
    date: '2024-02-29', time: '02:30:00.123456789', instant: '2024-10-27T00:30:00.123456789Z',
    zone: 'Europe/Amsterdam', decimal: '0.10', bigint: '9007199254740993', bytes: 'AA8=',
  })) {
    assert.equal(scalarByType[kind].parseValue(value), value);
    assert.equal(scalarByType[kind].serialize(value), value);
  }
  for (const [kind, value] of [
    ['date', '2023-02-29'], ['time', '24:00:00'], ['instant', '2026-11-05T00:00:00+00:00'],
    ['zone', 'Europe//Amsterdam'], ['decimal', 0.1], ['bigint', 9007199254740992], ['bytes', 'AA9='],
  ]) {
    assert.throws(() => scalarByType[kind].parseValue(value));
  }
  assert.equal(Revision.parseValue('9007199254740991'), '9007199254740991');
  assert.throws(() => Revision.parseValue('9007199254740992'));
  assert.throws(() => ValidTime.parseValue('2024-10-27T00:30:00.123456789Z'));
});
