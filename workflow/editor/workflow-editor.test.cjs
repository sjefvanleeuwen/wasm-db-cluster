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
