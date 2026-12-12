'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs/promises');
const http = require('node:http');
const path = require('node:path');
const test = require('node:test');
const { chromium } = require('playwright');

const routes = new Map(['editor.html', 'editor.css', 'editor.js', 'document.js', 'events.js', 'executable.js',
  'choreography.js', 'authoring.js', 'conversations.js', 'workflow-bindings.js'].map(name =>
  [`/${name}`, [name, name.endsWith('.css') ? 'text/css' : name.endsWith('.html') ? 'text/html' : 'text/javascript']]));
const server = http.createServer(async (req, res) => {
  const file = routes.get(req.url);
  if (req.method !== 'GET' || !file) { res.writeHead(404); res.end(); return; }
  res.writeHead(200, { 'content-type': file[1] });
  res.end(await fs.readFile(path.join(__dirname, file[0])));
});

test('authenticated ontology binding survives project save/reopen and publishes a pinned definition', async t => {
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  const origin = `http://127.0.0.1:${server.address().port}`;
  const browser = await chromium.launch({ executablePath: process.env.PLAYWRIGHT_CHROMIUM_EXECUTABLE }).catch(error => {
    console.error('Chromium launch failed:', process.env.PLAYWRIGHT_CHROMIUM_EXECUTABLE, error.stack);
    throw error;
  });
  const context = await browser.newContext({ acceptDownloads: true });
  t.after(async () => {
    await context.close().catch(() => {});
    await browser.close().catch(() => {});
    await new Promise(resolve => server.close(resolve));
  });
  const page = await context.newPage();
  const calls = [];
  const ontology = (version) => ({ tenant: 'A', catalog: 'trade', version, publicationRevision: version === 'v1' ? 41 : 52,
    definition: { classes: [{ id: 'order', name: 'Order' }], relationships: [],
      properties: [{ id: 'amount', class: 'order', type: version === 'v1' ? 'decimal' : 'string' }],
      rules: version === 'v1' ? [{ id: 'eligible', kind: 'subclass', child: 'order', parent: 'order' }] : [] } });
  await page.route(`${origin}/v1/execute`, async route => {
    const body = route.request().postDataJSON();
    calls.push({ path: '/v1/execute', auth: route.request().headers().authorization, body });
    await route.fulfill({ json: ontology(body.version) });
  });
  await page.route(`${origin}/v1/workflow/publish`, async route => {
    const body = route.request().postDataJSON();
    calls.push({ path: '/v1/workflow/publish', auth: route.request().headers().authorization, body });
    const tasks = body.bindings.tasks.map(task => ({ ...task,
      inputs: { amount: { property: 'amount', class: 'order', type: 'decimal' } }, outputs: task.outputs }));
    await route.fulfill({ json: { publication: { publicationRevision: 60 }, definition: { bindings: {
      ontology: { catalog: body.bindings.ontology.catalog, version: body.bindings.ontology.version,
        publicationRevision: 41 }, tasks } } } });
  });
  const failures = [];
  page.on('pageerror', error => failures.push(error.message));
  await page.goto(`${origin}/editor.html`);
  await page.locator('#workflow-publication > summary').click();
  await page.locator('#open-file').setInputFiles(path.join(__dirname, '../fixtures/approval.bpmn'));
  await page.locator('#workflow-token').fill('transient-v1-token');
  await page.locator('#workflow-tenant').fill('A');
  await page.locator('#workflow-catalog').fill('trade');
  await page.locator('#workflow-ontology-version').fill('v1');
  await page.locator('#workflow-definition').fill('approval');
  await page.locator('#workflow-version').fill('v1');
  await page.getByRole('button', { name: 'Load published ontology' }).click();
  await page.getByText(/Loaded trade@v1/).waitFor();
  assert.equal(await page.locator('#workflow-token').inputValue(), '');
  await page.locator('#workflow-task').selectOption('review');
  await page.locator('#workflow-rule').selectOption('eligible');
  await page.locator('#workflow-direction').selectOption('inputs');
  await page.locator('#workflow-mapping-name').fill('amount');
  await page.locator('#workflow-property').selectOption('amount');
  await page.getByRole('button', { name: 'Add mapping' }).click();
  await page.getByRole('button', { name: 'Apply task binding' }).click();
  await page.locator('#workflow-ontology-version').fill('v2');
  await page.locator('#workflow-token').fill('transient-v2-token');
  await page.getByRole('button', { name: 'Load published ontology' }).click();
  await page.getByText(/Version compatibility check:/).waitFor();
  assert.match(await page.locator('#workflow-compatibility').innerText(), /rule eligible is missing/);
  assert.match(await page.locator('#workflow-compatibility').innerText(), /type changed from decimal to string/);
  await page.locator('#workflow-ontology-version').fill('v1');
  await page.locator('#workflow-token').fill('transient-v1-token');
  await page.getByRole('button', { name: 'Load published ontology' }).click();
  const download = page.waitForEvent('download');
  await page.getByRole('button', { name: 'Save project package' }).click();
  const projectFile = await download;
  const project = JSON.parse(await fs.readFile(await projectFile.path(), 'utf8'));
  assert.equal(project.format, 'raftdb-workflow-project-v1');
  assert.equal(project.bindings.tasks[0].inputs.amount.class, 'order');
  assert.equal(JSON.stringify(project).includes('transient-v1-token'), false);
  await page.locator('#workflow-open-project').setInputFiles({ name: 'approval.raftdb-workflow.json', mimeType: 'application/json',
    buffer: Buffer.from(JSON.stringify(project)) });
  await page.getByText(/Project package reopened/).waitFor();
  assert.equal(await page.locator('#workflow-task').inputValue(), 'review');
  assert.match(await page.locator('#workflow-mapping-list').innerText(), /inputs.amount → amount \(decimal\)/);
  await page.locator('#workflow-token').fill('transient-v1-token');
  await page.getByRole('button', { name: 'Load published ontology' }).click();
  await page.getByText(/Loaded trade@v1/).waitFor();
  await page.locator('#workflow-token').fill('transient-publish-token');
  await page.getByRole('button', { name: 'Publish workflow version' }).click();
  await page.getByText(/Published approval@v1 at Raft revision 60/).waitFor();
  assert.equal(await page.locator('#workflow-token').inputValue(), '');
  assert.equal(calls.length, 5);
  assert.ok(calls.every(call => call.auth?.startsWith('Bearer transient-')));
  assert.deepEqual(calls[4].body.bindings, { ontology: { catalog: 'trade', version: 'v1' }, tasks: [{ element: 'review',
    rule: 'eligible', inputs: { amount: { property: 'amount', type: 'decimal' } }, outputs: {} }] });
  assert.equal(await page.evaluate(() => localStorage.length + sessionStorage.length), 0);
  assert.deepEqual(failures, []);
});

test('author and round-trip a normal-flow Compensation Intermediate Throw Event', async t => {
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  const origin = `http://127.0.0.1:${server.address().port}`;
  const browser = await chromium.launch({ executablePath: process.env.PLAYWRIGHT_CHROMIUM_EXECUTABLE }).catch(error => {
    console.error('Chromium launch failed:', process.env.PLAYWRIGHT_CHROMIUM_EXECUTABLE, error.stack);
    throw error;
  });
  const context = await browser.newContext({ acceptDownloads: true });
  t.after(async () => {
    await context.close().catch(() => {});
    await browser.close().catch(() => {});
    await new Promise(resolve => server.close(resolve));
  });
  const page = await context.newPage();
  const failures = [];
  page.on('pageerror', error => failures.push(error.message));
  await page.goto(`${origin}/editor.html`);
  await page.locator('#new-type').selectOption('process');
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  const add = async kind => {
    await page.locator('#shape-kind').selectOption(kind);
    await page.locator('#shape-scope').selectOption('Process_1');
    await page.getByRole('button', { name: 'Add element', exact: true }).click();
  };
  await add('startEvent');
  await add('compensateThrow');
  await add('endEvent');
  const panel = page.locator('details').filter({ hasText: 'Connect elements' });
  if (!(await panel.evaluate(details => details.open))) await panel.locator('summary').click();
  await page.locator('#edge-kind').selectOption('sequenceFlow');
  for (const [source, target] of [['startEvent_1', 'intermediateThrowEvent_1'],
    ['intermediateThrowEvent_1', 'endEvent_1']]) {
    for (const [side, id] of [['source', source], ['target', target]]) {
      const select = page.locator(`#edge-${side}`);
      const value = await select.locator('option').evaluateAll((choices, key) =>
        choices.find(option => option.textContent.endsWith(`(${key})`))?.value, id);
      assert.ok(value, `Diagram shape ${id} is missing`);
      await select.selectOption(value);
    }
    await page.getByRole('button', { name: 'Add connection', exact: true }).click();
  }
  const authored = page.locator('[data-bpmn-id="intermediateThrowEvent_1"]');
  await authored.waitFor();
  const markerPath = 'M -9,0 L 0,-7 V 7 Z M 0,0 L 9,-7 V 7 Z';
  const authoredMarker = authored.locator('.event-trigger');
  assert.equal(await authoredMarker.getAttribute('d'), markerPath);
  assert.equal(await authoredMarker.getAttribute('class'), 'filled-symbol event-trigger');
  const bpmnDownload = page.waitForEvent('download');
  await page.getByRole('button', { name: 'Save BPMN' }).click();
  const xml = await fs.readFile(await (await bpmnDownload).path(), 'utf8');
  const { BpmnModdle } = await import('bpmn-moddle');
  const moddle = new BpmnModdle();
  const parsed = await moddle.fromXML(xml);
  assert.deepEqual(parsed.warnings, []);
  const compensationThrow = parsed.elementsById.intermediateThrowEvent_1;
  assert.equal(compensationThrow.$type, 'bpmn:IntermediateThrowEvent');
  assert.equal(compensationThrow.eventDefinitions[0].$type, 'bpmn:CompensateEventDefinition');
  assert.equal(compensationThrow.eventDefinitions[0].activityRef, undefined);
  assert.equal(compensationThrow.eventDefinitions[0].waitForCompletion, true);
  const compensationDefinitionXml = xml.match(/<(?:[A-Za-z0-9_]+:)?compensateEventDefinition\b[^>]*\/?\s*>/)?.[0];
  assert.ok(compensationDefinitionXml);
  assert.doesNotMatch(compensationDefinitionXml, /(?:^|\s)waitForCompletion=/);
  assert.equal(compensationThrow.attachedToRef, undefined);
  assert.equal(parsed.elementsById.sequenceFlow_1.sourceRef.id, 'startEvent_1');
  assert.equal(parsed.elementsById.sequenceFlow_1.targetRef.id, 'intermediateThrowEvent_1');
  assert.equal(parsed.elementsById.sequenceFlow_2.sourceRef.id, 'intermediateThrowEvent_1');
  assert.equal(parsed.elementsById.sequenceFlow_2.targetRef.id, 'endEvent_1');
  const returned = await moddle.toXML(parsed.rootElement);
  await page.locator('#open-file').setInputFiles({
    name: 'compensation-throw-round-trip.bpmn', mimeType: 'application/xml', buffer: Buffer.from(returned.xml)
  });
  await page.locator('#document option:checked').filter({ hasText: 'compensation-throw-round-trip.bpmn' }).waitFor({ state: 'attached' });
  const reopenedMarker = page.locator('[data-bpmn-id="intermediateThrowEvent_1"] .event-trigger');
  assert.equal(await reopenedMarker.getAttribute('d'), markerPath);
  assert.equal(await reopenedMarker.getAttribute('class'), 'filled-symbol event-trigger');
  assert.deepEqual(failures, []);
});

test('author Compensation Start Events only inside Event Sub-Processes and round-trip them', async t => {
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  const origin = `http://127.0.0.1:${server.address().port}`;
  const browser = await chromium.launch({ executablePath: process.env.PLAYWRIGHT_CHROMIUM_EXECUTABLE }).catch(error => {
    console.error('Chromium launch failed:', process.env.PLAYWRIGHT_CHROMIUM_EXECUTABLE, error.stack);
    throw error;
  });
  const context = await browser.newContext({ acceptDownloads: true });
  t.after(async () => {
    await context.close().catch(() => {});
    await browser.close().catch(() => {});
    await new Promise(resolve => server.close(resolve));
  });
  const page = await context.newPage();
  const failures = [];
  page.on('pageerror', error => failures.push(error.message));
  await page.goto(`${origin}/editor.html`);
  await page.locator('#new-type').selectOption('process');
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  assert.equal(await page.locator('#shape-kind option[value="compensationStartEvent"]').count(), 0);
  const add = async (kind, scope) => {
    await page.locator('#shape-kind').selectOption(kind);
    if (scope) await page.locator('#shape-scope').selectOption(scope);
    await page.getByRole('button', { name: 'Add element', exact: true }).click();
  };
  await add('expandedSubProcess', 'Process_1');
  assert.equal(await page.locator('#shape-kind option[value="compensationStartEvent"]').count(), 0);
  await add('eventSubProcess', 'Process_1');
  assert.equal(await page.locator('#shape-kind option[value="compensationStartEvent"]').count(), 1);
  await page.locator('#shape-kind').selectOption('compensationStartEvent');
  const validScopes = await page.locator('#shape-scope option').evaluateAll(options => options.map(option => option.value));
  assert.deepEqual(validScopes.filter(value => value), ['subProcess_2']);
  // A manipulated scope value must still fail closed at the authoring boundary.
  await page.locator('#shape-scope').evaluate(select => {
    const invalid = document.createElement('option');
    invalid.value = 'subProcess_1';
    invalid.textContent = 'Ordinary subprocess';
    select.append(invalid);
    select.value = invalid.value;
  });
  await page.getByRole('button', { name: 'Add element', exact: true }).click();
  await page.getByRole('status').filter({ hasText: 'A Compensation Start Event must start an Event Sub-Process.' }).waitFor();
  assert.equal(await page.locator('[data-bpmn-id="startEvent_1"]').count(), 0);
  await page.locator('#shape-scope').selectOption('subProcess_2');
  await page.getByRole('button', { name: 'Add element', exact: true }).click();
  const addInEventSubProcess = async kind => {
    await page.locator('#shape-kind').selectOption(kind);
    await page.locator('#shape-scope').selectOption('subProcess_2');
    await page.getByRole('button', { name: 'Add element', exact: true }).click();
  };
  await addInEventSubProcess('task');
  await addInEventSubProcess('endEvent');
  const connectionPanel = page.locator('details').filter({ hasText: 'Connect elements' });
  if (!(await connectionPanel.evaluate(details => details.open))) await connectionPanel.locator('summary').click();
  await page.locator('#edge-kind').selectOption('sequenceFlow');
  for (const [source, target] of [['startEvent_1', 'task_1'], ['task_1', 'endEvent_1']]) {
    for (const [side, id] of [['source', source], ['target', target]]) {
      const select = page.locator(`#edge-${side}`);
      const value = await select.locator('option').evaluateAll((choices, key) =>
        choices.find(option => option.textContent.endsWith(`(${key})`))?.value, id);
      assert.ok(value, `Diagram shape ${id} is missing`);
      await select.selectOption(value);
    }
    await page.getByRole('button', { name: 'Add connection', exact: true }).click();
  }
  const compensationStart = page.locator('[data-bpmn-id="startEvent_1"]');
  const marker = compensationStart.locator('.event-trigger');
  const markerPath = 'M -9,0 L 0,-7 V 7 Z M 0,0 L 9,-7 V 7 Z';
  assert.equal(await marker.getAttribute('d'), markerPath);
  assert.equal(await marker.getAttribute('class'), 'symbol event-trigger');
  const bpmnDownload = page.waitForEvent('download');
  await page.getByRole('button', { name: 'Save BPMN' }).click();
  const xml = await fs.readFile(await (await bpmnDownload).path(), 'utf8');
  const { BpmnModdle } = await import('bpmn-moddle');
  const moddle = new BpmnModdle();
  const parsed = await moddle.fromXML(xml);
  assert.deepEqual(parsed.warnings, []);
  const eventSubProcess = parsed.elementsById.subProcess_2;
  assert.equal(eventSubProcess.$type, 'bpmn:SubProcess');
  assert.equal(eventSubProcess.triggeredByEvent, true);
  assert.ok(eventSubProcess.flowElements.some(element => element.id === 'startEvent_1'));
  const compensationDefinition = parsed.elementsById.startEvent_1;
  assert.equal(compensationDefinition.$type, 'bpmn:StartEvent');
  assert.equal(compensationDefinition.eventDefinitions[0].$type, 'bpmn:CompensateEventDefinition');
  assert.equal(compensationDefinition.eventDefinitions[0].activityRef, undefined);
  assert.equal(parsed.elementsById.sequenceFlow_1.sourceRef.id, 'startEvent_1');
  assert.equal(parsed.elementsById.sequenceFlow_1.targetRef.id, 'task_1');
  assert.equal(parsed.elementsById.sequenceFlow_2.sourceRef.id, 'task_1');
  assert.equal(parsed.elementsById.sequenceFlow_2.targetRef.id, 'endEvent_1');
  const returned = await moddle.toXML(parsed.rootElement);
  await page.locator('#open-file').setInputFiles({
    name: 'compensation-start-round-trip.bpmn', mimeType: 'application/xml', buffer: Buffer.from(returned.xml)
  });
  await page.locator('#document option:checked').filter({ hasText: 'compensation-start-round-trip.bpmn' }).waitFor({ state: 'attached' });
  const reopenedMarker = page.locator('[data-bpmn-id="startEvent_1"] .event-trigger');
  assert.equal(await reopenedMarker.getAttribute('d'), markerPath);
  assert.equal(await reopenedMarker.getAttribute('class'), 'symbol event-trigger');
  assert.deepEqual(failures, []);
});
