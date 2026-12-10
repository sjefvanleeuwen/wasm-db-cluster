'use strict';

const assert = require('node:assert/strict');
const test = require('node:test');
const bindings = require('./workflow-bindings.js');

test('validates task, rule, stable property and declared type bindings', () => {
  const ontology = { rules: [{ id: 'eligible' }], properties: [{ id: 'amount', class: 'order', type: 'decimal' }] };
  const scope = { ontology: { catalog: 'trade', version: 'v1' }, tasks: [{ element: 'review', rule: 'eligible',
    inputs: { amount: { property: 'amount', class: 'order', type: 'decimal' } }, outputs: {} }] };
  assert.deepEqual(bindings.validate(scope, ontology, new Set(['review'])), []);
  assert.match(bindings.validate(scope, ontology, new Set(['other']))[0], /not in this BPMN document/);
  const invalid = structuredClone(scope);
  invalid.tasks[0].inputs.amount.type = 'string';
  assert.match(bindings.validate(invalid, ontology, new Set(['review'])).join(' '), /expects decimal, not string/);
  invalid.tasks[0].inputs.amount.type = 'decimal';
  invalid.tasks[0].rule = 'missing';
  assert.match(bindings.validate(invalid, ontology, new Set(['review'])).join(' '), /missing ontology rule/);
});

test('reports only published-binding compatibility changes when selecting a new version', () => {
  const current = { ontology: { catalog: 'trade', version: 'v1' }, tasks: [{ element: 'review', rule: 'eligible',
    inputs: { amount: { property: 'amount', class: 'order', type: 'decimal' } }, outputs: {} }] };
  assert.deepEqual(bindings.compare(current, { rules: [{ id: 'eligible' }],
    properties: [{ id: 'amount', class: 'order', type: 'decimal' }] }),
  ['Existing task rule and property bindings resolve with matching types in this published version.']);
  assert.deepEqual(bindings.compare(current, { rules: [], properties: [{ id: 'amount', class: 'order', type: 'string' }] }), [
    'review: rule eligible is missing.', 'review inputs.amount: type changed from decimal to string.'
  ]);
});

test('removes editor-only class annotations when creating the PR #50 wire binding', () => {
  const source = { ontology: { catalog: 'trade', version: 'v1', publicationRevision: 7 }, tasks: [{ element: 'review', rule: 'eligible',
    inputs: { amount: { property: 'amount', class: 'order', type: 'decimal' } }, outputs: {} }] };
  assert.deepEqual(bindings.raw(source), { ontology: { catalog: 'trade', version: 'v1' }, tasks: [{ element: 'review', rule: 'eligible',
    inputs: { amount: { property: 'amount', type: 'decimal' } }, outputs: {} }] });
});
