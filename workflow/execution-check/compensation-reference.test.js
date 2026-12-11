import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { fileURLToPath } from 'node:url';
import test from 'node:test';
import { compensationOrder } from './compensation-order.js';

const fixture = fileURLToPath(new URL('../fixtures/execution/compensation-lifo.bpmn', import.meta.url));

test('independent BPMN model analysis derives compensation order from forward sequence dependencies', async () => {
  const source = await readFile(fixture, 'utf8');
  assert.deepEqual(await compensationOrder(source), ['undoShip', 'undoBook']);
});
