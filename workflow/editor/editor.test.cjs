'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs/promises');
const http = require('node:http');
const os = require('node:os');
const path = require('node:path');
const { before, after, test } = require('node:test');
const { chromium } = require('playwright');

const routes = new Map([
  ['/editor.html', ['editor.html', 'text/html']],
  ['/editor.js', ['editor.js', 'text/javascript']],
  ['/authoring.js', ['authoring.js', 'text/javascript']],
  ['/conversations.js', ['conversations.js', 'text/javascript']],
  ['/choreography.js', ['choreography.js', 'text/javascript']],
  ['/document.js', ['document.js', 'text/javascript']],
  ['/events.js', ['events.js', 'text/javascript']],
  ['/executable.js', ['executable.js', 'text/javascript']],
  ['/editor.css', ['editor.css', 'text/css']],
  ['/workflow-bindings.js', ['workflow-bindings.js', 'text/javascript']],
  ['/viewer.js', [require.resolve('bpmn-js/dist/bpmn-viewer.development.js'), 'text/javascript']],
  ['/modeler.js', [require.resolve('bpmn-js/dist/bpmn-modeler.development.js'), 'text/javascript']],
  ['/choreography-viewer.js', [require.resolve('chor-js/dist/chor-js-modeler.development.js'), 'text/javascript']]
]);
const server = http.createServer(async (request, response) => {
  if (request.url === '/independent-modeler') {
    response.writeHead(200, { 'Content-Type': 'text/html' });
    response.end('<!doctype html><title>Independent BPMN modeler</title><div id="viewer" style="height:600px"></div><script src="/modeler.js"></script>');
    return;
  }
  if (request.url === '/independent') {
    response.writeHead(200, { 'Content-Type': 'text/html' });
    response.end('<!doctype html><title>Independent BPMN viewer</title><div id="viewer" style="height:600px"></div><script src="/viewer.js"></script>');
    return;
  }
  if (request.url === '/independent-choreography') {
    response.writeHead(200, { 'Content-Type': 'text/html' });
    response.end('<!doctype html><title>Independent choreography modeler</title><div id="viewer" style="height:600px"></div><script src="/choreography-viewer.js"></script>');
    return;
  }
  const file = routes.get(request.url);
  if (!file) {
    response.writeHead(404);
    response.end();
    return;
  }
  const body = await fs.readFile(path.resolve(__dirname, file[0]));
  response.writeHead(200, { 'Content-Type': file[1] });
  response.end(body);
});

let browser;
let origin;
before(async () => {
  await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
  origin = `http://127.0.0.1:${server.address().port}`;
  browser = await chromium.launch({ executablePath: process.env.PLAYWRIGHT_CHROMIUM_EXECUTABLE });
});
after(async () => {
  await browser?.close();
  await new Promise(resolve => server.close(resolve));
});

async function openEditor(t, emulatedFolderPicker = false) {
  const context = await browser.newContext({ acceptDownloads: true });
  t.after(() => context.close());
  const page = await context.newPage();
  page.setDefaultTimeout(5000);
  const errors = [];
  const externalRequests = [];
  page.on('pageerror', error => errors.push(error.message));
  await page.route('**/*', route => {
    if (new URL(route.request().url()).origin === origin) return route.continue();
    externalRequests.push(route.request().url());
    return route.abort();
  });
  t.after(() => {
    assert.deepEqual(errors, []);
    assert.deepEqual(externalRequests, []);
  });
  if (emulatedFolderPicker)
    await page.addInitScript(() => { window.showDirectoryPicker = () => navigator.storage.getDirectory(); });
  await page.goto(`${origin}/editor.html`);
  return page;
}

async function download(page) {
  const event = page.waitForEvent('download');
  await page.getByRole('button', { name: 'Save BPMN' }).click();
  const file = await event;
  return fs.readFile(await file.path(), 'utf8');
}

async function independentChoreography(page, xml, taskId, modify = false) {
  return page.evaluate(async ({ xml, taskId, modify }) => {
    const modeler = new window.ChorJS({ container: '#viewer' });
    try {
      await modeler.importXML(xml);
      modeler.get('canvas').zoom('fit-viewport');
      const registry = modeler.get('elementRegistry');
      const task = registry.get(taskId);
      const model = task.businessObject;
      const bands = task.children.filter(child => child.diBand).sort((a, b) => a.y - b.y);
      const before = {
        name: model.name, initiator: model.initiatingParticipantRef.id,
        bounds: [task.x, task.y, task.width, task.height],
        bands: bands.map(band => [band.businessObject.id, band.diBand.participantBandKind,
          band.diBand.isMessageVisible ?? false, band.x, band.y, band.width, band.height]),
        messages: (model.messageFlowRef ?? []).map(flow => [flow.sourceRef.id, flow.targetRef.id, flow.messageRef?.name]),
        collapsed: task.collapsed,
        nested: task.children.filter(child => !child.diBand && child.businessObject?.$type === 'bpmn:ChoreographyTask')
          .map(child => child.businessObject.id),
        rendered: !!registry.getGraphics(task).querySelector('rect')
      };
      if (modify) {
        const modeling = modeler.get('modeling');
        modeling.swapInitiatingParticipant(bands[0]);
        modeling.updateLabel(task, 'Independent shipment edit');
      }
      const { xml: exported } = await modeler.saveXML({ format: true });
      return { ...before, exported };
    } finally {
      modeler.destroy();
    }
  }, { xml, taskId, modify });
}

async function independentCall(page, xml, taskId, relink) {
  return page.evaluate(async ({ xml, taskId, relink }) => {
    const modeler = new window.ChorJS({ container: '#viewer' });
    try {
      await modeler.importXML(xml);
      const registry = modeler.get('elementRegistry');
      const task = registry.get(taskId);
      const object = task.businessObject;
      const target = object.calledChoreographyRef;
      const readTarget = () => ({ id: object.calledChoreographyRef?.id, type: object.calledChoreographyRef?.$type,
        initiator: object.calledChoreographyRef?.initiatingParticipantRef?.id,
        mappings: (object.participantAssociations ?? []).map(item => [item.innerParticipantRef?.id, item.outerParticipantRef?.id]) });
      const first = readTarget();
      if (relink) {
        const modeling = modeler.get('modeling');
        modeling.linkCallChoreo(registry.get(relink).businessObject, target);
        for (const [i, inner] of target.participants.entries()) modeling.linkCallChoreoParticipant(object, object.participantRef[i], inner);
        modeling.updateLabel(task, 'Independent call edit');
      }
      const { xml: exported } = await modeler.saveXML({ format: true });
      return { first, second: relink ? registry.get(relink).businessObject.calledChoreographyRef?.id : null, exported, rendered: task.width > 0 };
    } finally {
      modeler.destroy();
    }
  }, { xml, taskId, relink });
}

async function inspectUnboundParallelModeler(page, xml) {
  return page.evaluate(async xml => {
    const modeler = new window.BpmnJS({ container: '#viewer' });
    let warnings, saved, elements, flows;
    try {
      ({ warnings } = await modeler.importXML(xml));
      modeler.get('canvas').zoom('fit-viewport');
      const registry = modeler.get('elementRegistry');
      const ids = ['start', 'fork', 'approve', 'check', 'join', 'end'];
      elements = ids.map(id => {
        const element = registry.get(id);
        return { id, type: element?.businessObject?.$type,
          bounds: element ? [element.x, element.y, element.width, element.height] : null };
      });
      flows = ['entry', 'approval', 'checking', 'approved', 'checked', 'finished'].map(id => {
        const edge = registry.get(id);
        return { id, source: edge?.source?.id, target: edge?.target?.id,
          waypoints: edge?.waypoints?.map(({ x, y }) => [x, y]) };
      });
      modeler.get('modeling').updateLabel(registry.get('approve'), 'Approved');
      ({ xml: saved } = await modeler.saveXML({ format: true }));
    } finally {
      modeler.destroy();
    }

    const reopenedModeler = new window.BpmnJS({ container: '#viewer' });
    try {
      const reopened = await reopenedModeler.importXML(saved);
      const reopenedRegistry = reopenedModeler.get('elementRegistry');
      return {
        warnings: warnings.map(warning => warning.message),
        reopenedWarnings: reopened.warnings.map(warning => warning.message),
        elements,
        flows,
        approvedName: reopenedRegistry.get('approve').businessObject.name,
        noProductBindings: !/<bpmn:extensionElements\b|urn:(?:raftdb|sintrilis|syntriq):/i.test(saved)
      };
    } finally {
      reopenedModeler.destroy();
    }
  }, xml);
}

async function bpmnSchemaParticipantDescriptor() {
  const descriptor = JSON.parse(await fs.readFile(require.resolve('bpmn-moddle/resources/bpmn/json/bpmn.json')));
  // Semantic.xsd declares the two ParticipantAssociation references as child elements.
  for (const property of descriptor.types.find(type => type.name === 'ParticipantAssociation').properties) delete property.isAttr;
  return descriptor;
}

test('unbound BPMN parallel execution fixture round-trips through bpmn-js modeler', async t => {
  const fixture = path.resolve(__dirname, '../fixtures/execution/parallel.bpmn');
  const xml = await fs.readFile(fixture, 'utf8');
  assert.doesNotMatch(xml, /<bpmn:extensionElements\b|urn:(?:raftdb|sintrilis|syntriq):/i);
  const page = await openEditor(t);
  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent-modeler`);
  const result = await inspectUnboundParallelModeler(independent, xml);
  assert.deepEqual(result.warnings, []);
  assert.deepEqual(result.reopenedWarnings, []);
  assert.deepEqual(result.elements, [
    { id: 'start', type: 'bpmn:StartEvent', bounds: [100, 200, 36, 36] },
    { id: 'fork', type: 'bpmn:ParallelGateway', bounds: [200, 188, 50, 50] },
    { id: 'approve', type: 'bpmn:UserTask', bounds: [300, 100, 100, 80] },
    { id: 'check', type: 'bpmn:UserTask', bounds: [300, 240, 100, 80] },
    { id: 'join', type: 'bpmn:ParallelGateway', bounds: [450, 188, 50, 50] },
    { id: 'end', type: 'bpmn:EndEvent', bounds: [550, 195, 36, 36] },
  ]);
  assert.deepEqual(result.flows.map(({ id, source, target }) => [id, source, target]), [
    ['entry', 'start', 'fork'], ['approval', 'fork', 'approve'], ['checking', 'fork', 'check'],
    ['approved', 'approve', 'join'], ['checked', 'check', 'join'], ['finished', 'join', 'end'],
  ]);
  assert.ok(result.flows.every(flow => flow.waypoints.length >= 2));
  assert.equal(result.approvedName, 'Approved');
  assert.equal(result.noProductBindings, true);
});

test('standard loop on embedded subprocess imports and round-trips through bpmn-moddle', async () => {
  const { BpmnModdle } = require('bpmn-moddle');
  const moddle = new BpmnModdle();
  const fixture = path.resolve(__dirname, '../fixtures/execution/standard-loop-subprocess.bpmn');
  const source = await fs.readFile(fixture, 'utf8');
  const imported = await moddle.fromXML(source);
  const process = imported.rootElement.rootElements.find(element => element.$type === 'bpmn:Process');
  const subprocess = process.flowElements.find(element => element.id === 'reviewCycle');
  assert.equal(subprocess.loopCharacteristics.$type, 'bpmn:StandardLoopCharacteristics');
  assert.equal(subprocess.loopCharacteristics.testBefore, true);
  assert.equal(subprocess.loopCharacteristics.loopCondition.body, '$loopCounter < 4');
  const exported = await moddle.toXML(imported.rootElement, { format: true });
  const reopened = await moddle.fromXML(exported.xml);
  const reopenedProcess = reopened.rootElement.rootElements.find(element => element.$type === 'bpmn:Process');
  const reopenedSubprocess = reopenedProcess.flowElements.find(element => element.id === 'reviewCycle');
  assert.equal(reopenedSubprocess.loopCharacteristics.testBefore, true);
  assert.equal(reopenedSubprocess.loopCharacteristics.loopCondition.body, '$loopCounter < 4');
});

test('sequential multi-instance subprocess fixture imports and round-trips through bpmn-moddle', async () => {
  const { BpmnModdle } = require('bpmn-moddle');
  const moddle = new BpmnModdle();
  const fixture = path.resolve(__dirname, '../fixtures/execution/multi-instance-sequential-subprocess.bpmn');
  const source = await fs.readFile(fixture, 'utf8');
  const imported = await moddle.fromXML(source);
  const process = imported.rootElement.rootElements.find(element => element.$type === 'bpmn:Process');
  const subprocess = process.flowElements.find(element => element.id === 'reviewCycle');
  assert.equal(subprocess.loopCharacteristics.$type, 'bpmn:MultiInstanceLoopCharacteristics');
  assert.equal(subprocess.loopCharacteristics.isSequential, true);
  assert.equal(subprocess.loopCharacteristics.loopCardinality.body, '3');
  const exported = await moddle.toXML(imported.rootElement, { format: true });
  const reopened = await moddle.fromXML(exported.xml);
  const reopenedProcess = reopened.rootElement.rootElements.find(element => element.$type === 'bpmn:Process');
  const reopenedSubprocess = reopenedProcess.flowElements.find(element => element.id === 'reviewCycle');
  assert.equal(reopenedSubprocess.loopCharacteristics.isSequential, true);
  assert.equal(reopenedSubprocess.loopCharacteristics.loopCardinality.body, '3');
});

test('sequential multi-instance execution fixture imports and round-trips through bpmn-moddle', async () => {
  const { BpmnModdle } = require('bpmn-moddle');
  const moddle = new BpmnModdle();
  const fixture = path.resolve(__dirname, '../fixtures/execution/multi-instance-sequential.bpmn');
  const source = await fs.readFile(fixture, 'utf8');
  const imported = await moddle.fromXML(source);
  const process = imported.rootElement.rootElements.find(element => element.$type === 'bpmn:Process');
  const task = process.flowElements.find(element => element.id === 'review');
  assert.equal(task.loopCharacteristics.$type, 'bpmn:MultiInstanceLoopCharacteristics');
  assert.equal(task.loopCharacteristics.isSequential, true);
  assert.equal(task.loopCharacteristics.loopCardinality.body, '3');
  const exported = await moddle.toXML(imported.rootElement, { format: true });
  const reopened = await moddle.fromXML(exported.xml);
  const reopenedProcess = reopened.rootElement.rootElements.find(element => element.$type === 'bpmn:Process');
  const reopenedTask = reopenedProcess.flowElements.find(element => element.id === 'review');
  assert.equal(reopenedTask.loopCharacteristics.isSequential, true);
  assert.equal(reopenedTask.loopCharacteristics.loopCardinality.body, '3');
});

test('sequential multi-instance completion condition imports and round-trips through bpmn-moddle', async () => {
  const { BpmnModdle } = require('bpmn-moddle');
  const moddle = new BpmnModdle();
  const fixture = path.resolve(__dirname, '../fixtures/execution/multi-instance-completion-condition.bpmn');
  const source = await fs.readFile(fixture, 'utf8');
  const imported = await moddle.fromXML(source);
  const process = imported.rootElement.rootElements.find(element => element.$type === 'bpmn:Process');
  const task = process.flowElements.find(element => element.id === 'review');
  assert.equal(task.loopCharacteristics.$type, 'bpmn:MultiInstanceLoopCharacteristics');
  assert.equal(task.loopCharacteristics.isSequential, true);
  assert.equal(task.loopCharacteristics.loopCardinality.body, '3');
  assert.equal(task.loopCharacteristics.completionCondition.body,
    '$numberOfInstances = $numberOfCompletedInstances and $numberOfActiveInstances = 0 and $numberOfCompletedInstances >= 2 and $numberOfTerminatedInstances = 0');
  const exported = await moddle.toXML(imported.rootElement, { format: true });
  const reopened = await moddle.fromXML(exported.xml);
  const reopenedProcess = reopened.rootElement.rootElements.find(element => element.$type === 'bpmn:Process');
  const reopenedTask = reopenedProcess.flowElements.find(element => element.id === 'review');
  assert.equal(reopenedTask.loopCharacteristics.completionCondition.body,
    '$numberOfInstances = $numberOfCompletedInstances and $numberOfActiveInstances = 0 and $numberOfCompletedInstances >= 2 and $numberOfTerminatedInstances = 0');
});

test('choreography task roles, messages and band bounds round-trip through chor-js', async t => {
  const fixture = path.join(__dirname, 'fixtures', 'choreography.bpmn');
  const page = await openEditor(t);
  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent-choreography`);
  const reference = await independentChoreography(independent, await fs.readFile(fixture, 'utf8'), 'QuoteTask');
  assert.equal(reference.initiator, 'Customer');
  assert.ok(reference.rendered);
  await page.locator('#open-file').setInputFiles(fixture);
  const task = page.locator('[data-bpmn-id="QuoteTask"]');
  const other = page.locator('[data-bpmn-id="ConfirmTask"]');
  await task.locator('.shape').click();
  assert.equal(await task.locator('[data-participant-band="Customer"]').getAttribute('data-initiating'), 'true');
  assert.equal(await other.locator('[data-participant-band="Customer"]').getAttribute('data-initiating'), 'false');
  assert.equal(await task.locator('[data-choreography-message="RequestFlow"] text').textContent(), 'Shipping request');
  assert.equal(await task.locator('[data-choreography-message="ReturnFlow"] text').textContent(), 'Shipping quote');
  await page.locator('select[name="choreography-initiator"]').selectOption('bottom');
  await page.getByLabel('Initiating message name', { exact: true }).fill('Carrier offer');
  await page.getByLabel('Return message name', { exact: true }).fill('Customer acceptance');
  await page.locator('select[name="choreography-loop"]').selectOption('Standard');
  await page.locator('input[name="shape-x"]').fill('118');
  await page.locator('input[name="shape-y"]').fill('112');
  await page.locator('input[name="shape-width"]').fill('187');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  assert.equal(await task.locator('[data-participant-band="Carrier"]').getAttribute('data-initiating'), 'true');
  assert.equal(await task.locator('.choreography-loop-marker').count(), 1);
  const exported = await download(page);
  assert.match(exported, /notes:audit="retain">Shipment contract<\/notes:annotation>/);
  const rawBands = await page.evaluate(xml => {
    const parsed = new DOMParser().parseFromString(xml, 'application/xml');
    const coordinates = node => ['x', 'y', 'width', 'height'].map(key => Number(node.getAttribute(key)));
    const band = id => parsed.querySelector(`[id="${id}"]`).getElementsByTagNameNS('*', 'Bounds');
    return [...band('QuoteCustomerBand'), ...band('QuoteCarrierBand')].map(coordinates);
  }, exported);
  assert.deepEqual(rawBands, [[118, 112, 187, 22], [129, 114, 165, 18], [118, 190, 187, 22]]);
  const native = await independentChoreography(independent, exported, 'QuoteTask', true);
  assert.equal(native.initiator, 'Carrier');
  assert.deepEqual(native.bounds, [118, 112, 187, 100]);
  assert.deepEqual(native.bands, [
    ['Customer', 'top_non_initiating', true, 118, 112, 187, 20],
    ['Carrier', 'bottom_initiating', true, 118, 192, 187, 20]
  ]);
  assert.deepEqual(native.messages, [['Carrier', 'Customer', 'Carrier offer'], ['Customer', 'Carrier', 'Customer acceptance']]);
  await page.locator('#open-file').setInputFiles({
    name: 'independent-shipment.bpmn', mimeType: 'application/xml', buffer: Buffer.from(native.exported)
  });
  await task.locator('.shape').click();
  assert.equal(await task.locator('[data-participant-band="Customer"]').getAttribute('data-initiating'), 'true');
  assert.equal(await page.locator('input[name="label"]').inputValue(), 'Independent shipment edit');
  assert.equal(await page.getByLabel('Initiating message name', { exact: true }).inputValue(), 'Customer acceptance');
});

test('author a standalone choreography and attach sequence flow to a task', async t => {
  const page = await openEditor(t);
  await page.locator('#new-type').selectOption('choreography');
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  const add = async kind => {
    await page.locator('#shape-kind').selectOption(kind);
    await page.getByRole('button', { name: 'Add element', exact: true }).click();
  };
  await add('startEvent');
  await add('choreographyTask');
  await add('endEvent');
  const task = page.locator('[data-bpmn-id="choreographyTask_1"]');
  await task.locator('.shape').click();
  await page.locator('select[name="choreography-bottom"]').selectOption('@new');
  await page.getByLabel('Bottom participant name', { exact: true }).fill('Broker');
  await page.getByLabel('Include return message', { exact: true }).check();
  await page.getByLabel('Return message name', { exact: true }).fill('Offer');
  await page.getByRole('checkbox', { name: 'Show return message', exact: true }).check();
  await page.getByRole('button', { name: 'Apply changes' }).click();
  assert.match(await task.textContent(), /Broker/);
  await page.getByText('Connect elements', { exact: true }).click();
  await page.locator('#edge-source').selectOption({ label: 'Start event (startEvent_1)' });
  await page.locator('#edge-target').selectOption({ label: 'Choreography task (choreographyTask_1)' });
  await page.getByRole('button', { name: 'Add connection', exact: true }).click();
  assert.equal(await page.locator('[data-bpmn-id="sequenceFlow_1"]').count(), 1);
  const xml = await download(page);
  assert.match(xml, /sourceRef="startEvent_1" targetRef="choreographyTask_1"/);
  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent-choreography`);
  const profile = await independentChoreography(independent, xml, 'choreographyTask_1');
  assert.equal(profile.initiator, 'participant_1');
  assert.deepEqual(profile.messages, [['participant_1', 'participant_3', 'Request'], ['participant_3', 'participant_1', 'Offer']]);
  await task.locator('.shape').click();
  await page.getByRole('button', { name: 'Delete element', exact: true }).click();
  const removed = await download(page);
  assert.doesNotMatch(removed, /choreographyActivityShape=|id="choreographyTask_1"|id="sequenceFlow_1"/);
  assert.match(removed, /id="participant_1"/);
});

test('import the independently authored chor-js choreography fixture', async t => {
  const page = await openEditor(t);
  const fixture = path.join(__dirname, 'fixtures', 'chor-js', 'oneTask.bpmn');
  await page.locator('#open-file').setInputFiles(fixture);
  const task = page.locator('[data-bpmn-id="ChoreographyTask_Activity"]');
  await task.locator('.shape').click();
  assert.equal(await page.getByLabel('Initiating message name', { exact: true }).inputValue(), 'M1');
  assert.equal(await page.getByLabel('Return message name', { exact: true }).inputValue(), 'M2');
  await page.getByRole('checkbox', { name: 'Show return message', exact: true }).uncheck();
  await page.getByRole('button', { name: 'Apply changes' }).click();
  assert.equal(await task.locator('[data-choreography-message="MessageFlow_12pgiio"]').count(), 0);
  const exported = await download(page);
  assert.match(exported, /BPMNLabelStyle_1/);
  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent-choreography`);
  const profile = await independentChoreography(independent, exported, 'ChoreographyTask_Activity');
  assert.deepEqual(profile.bands.map(band => band.slice(0, 3)),
    [['Participant_P1', 'top_initiating', true], ['Participant_P2', 'bottom_non_initiating', false]]);
  assert.equal(profile.messages.length, 2);
});

test('edit finite and unbounded choreography participant multiplicity', async t => {
  const page = await openEditor(t);
  await page.locator('#open-file').setInputFiles(path.join(__dirname, 'fixtures', 'choreography.bpmn'));
  await page.locator('#element').selectOption({ label: 'Quote shipment (choreographyTask)' });
  await page.locator('#choreography-fields').getByText('Participant multiplicity', { exact: true }).click();
  await page.getByLabel('Top minimum').fill('2');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByRole('status').filter({ hasText: 'Use a nonnegative minimum' }).waitFor();
  await page.getByLabel('Top maximum').fill('5');
  await page.getByLabel('Bottom maximum').fill('');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  for (const id of ['QuoteTask', 'ConfirmTask'])
    assert.equal(await page.locator(`[data-bpmn-id="${id}"] .choreography-multiplicity`).count(), 2);
  const xml = await download(page);
  assert.match(xml, /<bpmn:participant id="Customer"[^>]*>\s*<bpmn:participantMultiplicity minimum="2" maximum="5"/);
  assert.match(xml, /<bpmn:participant id="Carrier"[^>]*>\s*<bpmn:participantMultiplicity\s*\/>/);
  const { BpmnModdle } = await import('bpmn-moddle');
  const moddle = new BpmnModdle();
  const { rootElement, warnings } = await moddle.fromXML(xml);
  assert.deepEqual(warnings, []);
  const model = rootElement.rootElements.find(node => node.$type === 'bpmn:Choreography');
  const [customer, carrier] = model.participants;
  assert.equal(customer.participantMultiplicity.minimum, 2);
  assert.equal(customer.participantMultiplicity.maximum, 5);
  assert.equal(Object.hasOwn(carrier.participantMultiplicity, 'maximum'), false);
  const independent = await moddle.toXML(rootElement, { format: true });
  await page.locator('#open-file').setInputFiles({ name: 'multiplicity-roundtrip.bpmn', mimeType: 'application/xml', buffer: Buffer.from(independent.xml) });
  await page.locator('#element').selectOption({ label: 'Quote shipment (choreographyTask)' });
  assert.equal(await page.getByLabel('Bottom maximum').inputValue(), '');
  assert.equal(await page.locator('[data-bpmn-id="QuoteTask"] .choreography-multiplicity').count(), 2);
});

test('model choreography catch events and enforce relative timer visibility', async t => {
  const page = await openEditor(t);
  await page.locator('#new-type').selectOption('choreography');
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  assert.equal(await page.locator('#shape-kind option[value="messageCatch"]').count(), 0);
  for (const kind of ['timerStartEvent', 'signalStartEvent', 'conditionalStartEvent', 'choreographyTask',
    'timerCatch', 'signalCatch', 'conditionalCatch', 'choreographyTask', 'terminateEndEvent'])
    await addElement(page, kind);
  await page.locator('[data-bpmn-id="choreographyTask_2"] .shape').click();
  await page.locator('[name="choreography-top"]').selectOption('@new');
  await page.locator('[name="choreography-top-name"]').fill('Auditor');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  const timer = page.locator('[data-bpmn-id="intermediateCatchEvent_1"]');
  const setTimer = async (kind, expression) => {
    await timer.locator('.shape').click();
    await page.getByLabel('Timer kind').selectOption(kind);
    await page.getByLabel('Trigger expression').fill(expression);
    await page.getByRole('button', { name: 'Apply changes' }).click();
  };
  await setTimer('timeDuration', 'PT5M');
  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'sequenceFlow', 'choreographyTask_1', 'intermediateCatchEvent_1');
  await connect(page, 'sequenceFlow', 'intermediateCatchEvent_1', 'choreographyTask_2');
  await page.getByRole('status').filter({ hasText: 'before a relative timer' }).waitFor();
  assert.equal(await page.locator('[data-bpmn-id="sequenceFlow_2"]').count(), 0);
  await setTimer('timeDate', '2027-01-01T10:00:00Z');
  await connect(page, 'sequenceFlow', 'intermediateCatchEvent_1', 'choreographyTask_2');
  assert.equal(await page.locator('[data-bpmn-id="sequenceFlow_2"]').count(), 1);
  await setTimer('timeDuration', 'PT5M');
  await page.getByRole('status').filter({ hasText: 'before a relative timer' }).waitFor();
  const second = page.locator('[data-bpmn-id="choreographyTask_2"] .shape');
  await second.click();
  await page.locator('[name="choreography-top"]').selectOption('participant_1');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await setTimer('timeDuration', 'PT5M');
  await second.click();
  await page.locator('[name="choreography-top"]').selectOption('participant_3');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByRole('status').filter({ hasText: 'before a relative timer' }).waitFor();
  await setTimer('timeDate', '2027-01-01T10:00:00Z');
  const xml = await download(page);
  const { BpmnModdle } = await import('bpmn-moddle');
  const { rootElement, warnings } = await new BpmnModdle().fromXML(xml);
  assert.deepEqual(warnings, []);
  const choreography = rootElement.rootElements.find(node => node.$type === 'bpmn:Choreography');
  const events = choreography.flowElements.filter(node => node.eventDefinitions);
  assert.deepEqual(events.map(event => event.eventDefinitions[0].$type), ['bpmn:TimerEventDefinition', 'bpmn:SignalEventDefinition',
    'bpmn:ConditionalEventDefinition', 'bpmn:TimerEventDefinition', 'bpmn:SignalEventDefinition', 'bpmn:ConditionalEventDefinition',
    'bpmn:TerminateEventDefinition']);
  const clock = events.find(event => event.id === 'intermediateCatchEvent_1');
  assert.equal(clock.eventDefinitions[0].timeDate.body, '2027-01-01T10:00:00Z');
  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent-choreography`);
  const profile = await independentChoreography(independent, xml, 'choreographyTask_1');
  assert.match(profile.exported, /<bpmn:timeDate[^>]*>2027-01-01T10:00:00Z<\/bpmn:timeDate>/);
});

test('exchange multiple choreography starts with timer or signal alternatives', async t => {
  const page = await openEditor(t);
  await page.locator('#new-type').selectOption('choreography');
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  await addElement(page, 'choreographyMultipleStart');
  const shape = page.locator('[data-bpmn-id="startEvent_1"]');
  assert.equal(await shape.locator('.event-trigger').count(), 1);
  const type = page.locator('#multiple-start select[name="multiple-start-type"]');
  await type.waitFor();
  assert.equal(await type.inputValue(), 'timer');
  await page.getByLabel('Timer 1 kind').selectOption('timeDate');
  await page.getByLabel('Timer 1 expression').fill('2027-01-01T10:00:00Z');
  await page.getByLabel('Timer 2 kind').selectOption('timeCycle');
  await page.getByLabel('Timer 2 expression').fill('R3/PT5M');
  await page.getByRole('button', { name: 'Add alternative' }).click();
  await page.getByLabel('Timer 3 kind').selectOption('timeDuration');
  await page.getByLabel('Timer 3 expression').fill('PT10M');
  await page.getByRole('button', { name: 'Remove alternative' }).nth(1).click();
  await page.getByRole('button', { name: 'Apply changes' }).click();
  const { BpmnModdle } = await import('bpmn-moddle');
  const moddle = new BpmnModdle();
  const { rootElement, warnings } = await moddle.fromXML(await download(page));
  assert.deepEqual(warnings, []);
  const choreography = rootElement.rootElements.find(node => node.$type === 'bpmn:Choreography');
  const start = choreography.flowElements.find(node => node.id === 'startEvent_1');
  assert.equal(start.parallelMultiple, false);
  assert.deepEqual(start.eventDefinitions.map(node => node.timeDate?.body ?? node.timeDuration?.body), ['2027-01-01T10:00:00Z', 'PT10M']);
  rootElement.rootElements.unshift(moddle.create('bpmn:Signal', { id: 'QuoteReady', name: 'Quote ready' }),
    moddle.create('bpmn:Signal', { id: 'OrderReady', name: 'Order ready' }));
  const { xml: independent } = await moddle.toXML(rootElement, { format: true });
  await page.locator('#open-file').setInputFiles({ name: 'multiple-start-roundtrip.bpmn', mimeType: 'application/xml', buffer: Buffer.from(independent) });
  await shape.locator('.shape').click();
  assert.equal(await page.getByLabel('Timer 2 expression').inputValue(), 'PT10M');
  await type.selectOption('signal');
  await page.getByLabel('Signal 1 reference').fill('MissingSignal');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByRole('status').filter({ hasText: 'Enter a signal ID or QName from the bundle.' }).waitFor();
  await page.getByLabel('Signal 1 reference').fill('QuoteReady');
  await page.getByLabel('Signal 2 reference').fill('OrderReady');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  const signals = await moddle.fromXML(await download(page));
  assert.deepEqual(signals.warnings, []);
  assert.deepEqual(signals.rootElement.rootElements.find(node => node.$type === 'bpmn:Choreography')
    .flowElements[0].eventDefinitions.map(node => node.signalRef.id), ['QuoteReady', 'OrderReady']);
});

test('edit externally referenced multiple choreography start definitions', async t => {
  const page = await openEditor(t);
  await page.locator('#new-type').selectOption('choreography');
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  await addElement(page, 'choreographyMultipleStart');
  const { BpmnModdle } = await import('bpmn-moddle');
  const moddle = new BpmnModdle();
  const { rootElement, warnings } = await moddle.fromXML(await download(page));
  assert.deepEqual(warnings, []);
  const choreography = rootElement.rootElements.find(node => node.$type === 'bpmn:Choreography');
  const start = choreography.flowElements.find(node => node.$type === 'bpmn:StartEvent');
  const signalA = moddle.create('bpmn:Signal', { id: 'QuoteReady', name: 'Quote ready' });
  const signalB = moddle.create('bpmn:Signal', { id: 'OrderReady', name: 'Order ready' });
  const signalC = moddle.create('bpmn:Signal', { id: 'ContractReady', name: 'Contract ready' });
  const definitionA = moddle.create('bpmn:SignalEventDefinition', { id: 'QuoteReadyDefinition', signalRef: signalA });
  const definitionB = moddle.create('bpmn:SignalEventDefinition', { id: 'OrderReadyDefinition', signalRef: signalB });
  const definitionC = moddle.create('bpmn:SignalEventDefinition', { id: 'ContractReadyDefinition', signalRef: signalC });
  rootElement.rootElements.unshift(signalA, signalB, signalC, definitionA, definitionB, definitionC);
  start.eventDefinitions = [];
  start.eventDefinitionRef = [definitionA, definitionB, definitionC];
  const { xml: externalXml, warnings: externalWarnings } = await moddle.toXML(rootElement, { format: true });
  assert.deepEqual(externalWarnings, []);
  await page.locator('#open-file').setInputFiles({
    name: 'multiple-external-start.bpmn', mimeType: 'application/xml', buffer: Buffer.from(externalXml)
  });
  const shape = page.locator('[data-bpmn-id="startEvent_1"] .shape');
  await shape.click();
  const references = page.locator('#multiple-start-rows');
  assert.equal(await references.locator('input').count(), 3);
  assert.equal(await page.getByLabel('Signal event definition 1 reference').inputValue(), 'QuoteReadyDefinition');
  assert.equal(await page.getByLabel('Signal event definition 2 reference').inputValue(), 'OrderReadyDefinition');
  await page.getByLabel('Signal event definition 2 reference').fill('QuoteReady');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByRole('status').filter({ hasText: 'Enter a signal event definition ID or QName from the bundle.' }).waitFor();
  await page.getByLabel('Signal event definition 2 reference').fill('OrderReadyDefinition');
  await page.getByRole('button', { name: 'Remove alternative' }).nth(1).click();
  await page.getByRole('button', { name: 'Add alternative' }).click();
  await page.getByLabel('Signal event definition 3 reference').fill('OrderReadyDefinition');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  const { rootElement: edited, warnings: editedWarnings } = await moddle.fromXML(await download(page));
  assert.deepEqual(editedWarnings, []);
  const editedChoreography = edited.rootElements.find(node => node.$type === 'bpmn:Choreography');
  const editedStart = editedChoreography.flowElements.find(node => node.id === 'startEvent_1');
  assert.deepEqual(editedStart.eventDefinitionRef.map(node => node.id),
    ['QuoteReadyDefinition', 'ContractReadyDefinition', 'OrderReadyDefinition']);
  assert.deepEqual(edited.rootElements.filter(node => node.$type === 'bpmn:SignalEventDefinition')
    .map(node => [node.id, node.signalRef.id]), [['QuoteReadyDefinition', 'QuoteReady'], ['OrderReadyDefinition', 'OrderReady'],
      ['ContractReadyDefinition', 'ContractReady']]);
  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent`);
  const checked = await independent.evaluate(async xml => {
    const viewer = new window.BpmnJS({ container: '#viewer' });
    try {
      await viewer.importXML(xml);
      const { xml: serialized } = await viewer.saveXML({ format: true });
      return { serialized };
    } finally { viewer.destroy(); }
  }, await download(page));
  const { rootElement: independentRoundTrip, warnings: independentWarnings } = await moddle.fromXML(checked.serialized);
  assert.deepEqual(independentWarnings, []);
  const independentStart = independentRoundTrip.rootElements.find(node => node.$type === 'bpmn:Choreography')
    .flowElements.find(node => node.id === 'startEvent_1');
  assert.deepEqual(independentStart.eventDefinitionRef.map(node => node.id),
    ['QuoteReadyDefinition', 'ContractReadyDefinition', 'OrderReadyDefinition']);
  await page.locator('#open-file').setInputFiles({
    name: 'external-start-roundtrip.bpmn', mimeType: 'application/xml', buffer: Buffer.from(checked.serialized)
  });
  await page.locator('[data-bpmn-id="startEvent_1"] .shape').click();
  assert.equal(await page.getByLabel('Signal event definition 3 reference').inputValue(), 'OrderReadyDefinition');
});

test('edit externally referenced multiple timer choreography start definitions', async t => {
  const page = await openEditor(t);
  await page.locator('#new-type').selectOption('choreography');
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  await addElement(page, 'choreographyMultipleStart');
  await page.getByLabel('Timer 1 kind').selectOption('timeDuration');
  await page.getByLabel('Timer 1 expression').fill('PT5M');
  await page.getByLabel('Timer 2 kind').selectOption('timeDate');
  await page.getByLabel('Timer 2 expression').fill('2027-01-01T10:00:00Z');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  const { BpmnModdle } = await import('bpmn-moddle');
  const moddle = new BpmnModdle();
  const { rootElement, warnings } = await moddle.fromXML(await download(page));
  assert.deepEqual(warnings, []);
  const choreography = rootElement.rootElements.find(node => node.$type === 'bpmn:Choreography');
  const start = choreography.flowElements.find(node => node.$type === 'bpmn:StartEvent');
  const [duration, date] = start.eventDefinitions;
  duration.id = 'DurationDefinition';
  date.id = 'AbsoluteDateDefinition';
  const wrongSignal = moddle.create('bpmn:Signal', { id: 'OtherSignal' });
  const wrongKind = moddle.create('bpmn:SignalEventDefinition', { id: 'WrongKindDefinition', signalRef: wrongSignal });
  rootElement.rootElements.unshift(duration, date, wrongSignal, wrongKind);
  start.eventDefinitions = [];
  start.eventDefinitionRef = [duration, date];
  const { xml: externalXml, warnings: externalWarnings } = await moddle.toXML(rootElement, { format: true });
  assert.deepEqual(externalWarnings, []);
  await page.locator('#open-file').setInputFiles({
    name: 'multiple-external-timer-start.bpmn', mimeType: 'application/xml', buffer: Buffer.from(externalXml)
  });
  const shape = page.locator('[data-bpmn-id="startEvent_1"] .shape');
  await shape.click();
  assert.equal(await page.getByLabel('Timer event definition 1 reference').inputValue(), 'DurationDefinition');
  assert.equal(await page.getByLabel('Timer event definition 2 reference').inputValue(), 'AbsoluteDateDefinition');
  await page.getByLabel('Timer event definition 2 reference').fill('WrongKindDefinition');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByRole('status').filter({ hasText: 'Enter a timer event definition ID or QName from the bundle.' }).waitFor();
  await page.getByLabel('Timer event definition 2 reference').fill('AbsoluteDateDefinition');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  const { rootElement: edited, warnings: editedWarnings } = await moddle.fromXML(await download(page));
  assert.deepEqual(editedWarnings, []);
  const editedStart = edited.rootElements.find(node => node.$type === 'bpmn:Choreography')
    .flowElements.find(node => node.id === 'startEvent_1');
  assert.deepEqual(editedStart.eventDefinitionRef.map(node => node.id), ['DurationDefinition', 'AbsoluteDateDefinition']);
  assert.deepEqual(edited.rootElements.filter(node => node.$type === 'bpmn:TimerEventDefinition')
    .map(node => [node.id, node.timeDuration?.body, node.timeDate?.body]),
  [['DurationDefinition', 'PT5M', undefined], ['AbsoluteDateDefinition', undefined, '2027-01-01T10:00:00Z']]);
  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent`);
  const checked = await independent.evaluate(async xml => {
    const viewer = new window.BpmnJS({ container: '#viewer' });
    try {
      await viewer.importXML(xml);
      const { xml: serialized } = await viewer.saveXML({ format: true });
      return { serialized };
    } finally { viewer.destroy(); }
  }, await download(page));
  const { rootElement: independentRoundTrip, warnings: independentWarnings } = await moddle.fromXML(checked.serialized);
  assert.deepEqual(independentWarnings, []);
  const independentStart = independentRoundTrip.rootElements.find(node => node.$type === 'bpmn:Choreography')
    .flowElements.find(node => node.id === 'startEvent_1');
  assert.deepEqual(independentStart.eventDefinitionRef.map(node => node.id), ['DurationDefinition', 'AbsoluteDateDefinition']);
  await page.locator('#open-file').setInputFiles({
    name: 'external-timer-start-roundtrip.bpmn', mimeType: 'application/xml', buffer: Buffer.from(checked.serialized)
  });
  await page.locator('[data-bpmn-id="startEvent_1"] .shape').click();
  assert.equal(await page.getByLabel('Timer event definition 2 reference').inputValue(), 'AbsoluteDateDefinition');
});

test('edit mixed inline and referenced multiple choreography start definitions', async t => {
  const page = await openEditor(t);
  await page.locator('#new-type').selectOption('choreography');
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  await addElement(page, 'choreographyMultipleStart');
  const { BpmnModdle } = await import('bpmn-moddle');
  const moddle = new BpmnModdle();
  const { rootElement, warnings } = await moddle.fromXML(await download(page));
  assert.deepEqual(warnings, []);
  const choreography = rootElement.rootElements.find(node => node.$type === 'bpmn:Choreography');
  const start = choreography.flowElements.find(node => node.$type === 'bpmn:StartEvent');
  const quote = moddle.create('bpmn:Signal', { id: 'QuoteReady' });
  const order = moddle.create('bpmn:Signal', { id: 'OrderReady' });
  const contract = moddle.create('bpmn:Signal', { id: 'ContractReady' });
  const inline = moddle.create('bpmn:SignalEventDefinition', { id: 'InlineQuote', signalRef: quote });
  const sharedOrder = moddle.create('bpmn:SignalEventDefinition', { id: 'SharedOrder', signalRef: order });
  const sharedContract = moddle.create('bpmn:SignalEventDefinition', { id: 'SharedContract', signalRef: contract });
  rootElement.rootElements.unshift(quote, order, contract, sharedOrder, sharedContract);
  start.eventDefinitions = [inline];
  start.eventDefinitionRef = [sharedOrder];
  const { xml: mixedXml, warnings: mixedWarnings } = await moddle.toXML(rootElement, { format: true });
  assert.deepEqual(mixedWarnings, []);
  const scopedMixedXml = mixedXml.replace(/<bpmn:signalEventDefinition\b[^>]*\bid="InlineQuote"[^>]*>/, tag =>
    tag.replace(/\bsignalRef="[^"]*"/, 'signalRef="local:QuoteReady"')
      .replace(/\/?\>$/, ending => ` xmlns:local="${rootElement.targetNamespace}"${ending}`));
  assert.notEqual(scopedMixedXml, mixedXml, 'inline signal definition declares its own QName prefix');
  await page.locator('#open-file').setInputFiles({
    name: 'mixed-multiple-start.bpmn', mimeType: 'application/xml', buffer: Buffer.from(scopedMixedXml)
  });
  const shape = page.locator('[data-bpmn-id="startEvent_1"] .shape');
  await shape.click();
  const rows = page.locator('#multiple-start-rows .choreography-member');
  assert.equal(await rows.count(), 2);
  assert.equal(await page.getByLabel('Alternative 1 storage').inputValue(), 'inline');
  assert.equal(await page.getByLabel('Alternative 2 storage').inputValue(), 'reference');
  assert.equal(await page.getByLabel('Signal 1 reference').inputValue(), 'local:QuoteReady');
  assert.equal(await page.getByLabel('Signal event definition 2 reference').inputValue(), 'SharedOrder');

  await page.getByLabel('Alternative 1 storage').selectOption('reference');
  await page.getByLabel('Signal event definition 1 reference').fill('InlineQuote');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByRole('status').filter({
    hasText: 'Enter a signal event definition ID or QName from the bundle.'
  }).waitFor();
  await page.getByLabel('Alternative 1 storage').selectOption('inline');
  await page.getByLabel('Signal 1 reference').fill('local:QuoteReady');

  await page.getByLabel('Signal event definition 2 reference').fill('OrderReady');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByRole('status').filter({
    hasText: 'Enter a signal event definition ID or QName from the bundle.'
  }).waitFor();

  assert.equal(await page.getByLabel('Signal 1 reference').inputValue(), 'local:QuoteReady');
  await page.getByLabel('Signal event definition 2 reference').fill('SharedContract');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  const editedXml = await download(page);
  const inlineTag = editedXml.match(/<bpmn:signalEventDefinition\b[^>]*id="InlineQuote"[^>]*>/)?.[0];
  assert.ok(inlineTag?.includes('signalRef="local:QuoteReady"'));
  assert.ok(inlineTag?.includes(`xmlns:local="${rootElement.targetNamespace}"`));
  // bpmn-moddle does not resolve a QName whose prefix is declared only on the inline
  // definition, so its independent round trip uses the equivalent local ID spelling.
  const interoperableXml = editedXml.replace('signalRef="local:QuoteReady"', 'signalRef="QuoteReady"');
  const { rootElement: edited, warnings: editedWarnings } = await moddle.fromXML(interoperableXml);
  assert.deepEqual(editedWarnings, []);
  const editedStart = edited.rootElements.find(node => node.$type === 'bpmn:Choreography')
    .flowElements.find(node => node.$type === 'bpmn:StartEvent');
  assert.deepEqual(editedStart.eventDefinitions.map(node => [node.id, node.signalRef.id]),
    [['InlineQuote', 'QuoteReady']]);
  assert.deepEqual(editedStart.eventDefinitionRef.map(node => node.id), ['SharedContract']);
  assert.deepEqual(edited.rootElements.filter(node => node.$type === 'bpmn:SignalEventDefinition')
    .map(node => [node.id, node.signalRef.id]),
  [['SharedOrder', 'OrderReady'], ['SharedContract', 'ContractReady']]);

  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent`);
  const checked = await independent.evaluate(async xml => {
    const viewer = new window.BpmnJS({ container: '#viewer' });
    try {
      await viewer.importXML(xml);
      const { xml: serialized } = await viewer.saveXML({ format: true });
      return { serialized };
    } finally { viewer.destroy(); }
  }, interoperableXml);
  const { rootElement: roundTrip, warnings: roundTripWarnings } = await moddle.fromXML(checked.serialized);
  assert.deepEqual(roundTripWarnings, []);
  const roundTripStart = roundTrip.rootElements.find(node => node.$type === 'bpmn:Choreography')
    .flowElements.find(node => node.$type === 'bpmn:StartEvent');
  assert.deepEqual(roundTripStart.eventDefinitions.map(node => node.signalRef.id), ['QuoteReady']);
  assert.deepEqual(roundTripStart.eventDefinitionRef.map(node => node.id), ['SharedContract']);

  await page.locator('#open-file').setInputFiles({
    name: 'mixed-multiple-start-roundtrip.bpmn', mimeType: 'application/xml', buffer: Buffer.from(checked.serialized)
  });
  await page.locator('[data-bpmn-id="startEvent_1"] .shape').click();
  assert.equal(await page.getByLabel('Signal 1 reference').inputValue(), 'QuoteReady');
  assert.equal(await page.getByLabel('Signal event definition 2 reference').inputValue(), 'SharedContract');
  await page.getByLabel('Alternative 2 storage').selectOption('inline');
  await page.getByLabel('Signal 2 reference').fill('OrderReady');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  const { rootElement: switched, warnings: switchedWarnings } = await moddle.fromXML(await download(page));
  assert.deepEqual(switchedWarnings, []);
  const switchedStart = switched.rootElements.find(node => node.$type === 'bpmn:Choreography')
    .flowElements.find(node => node.$type === 'bpmn:StartEvent');
  assert.deepEqual(switchedStart.eventDefinitionRef ?? [], []);
  assert.deepEqual(switchedStart.eventDefinitions.map(node => node.signalRef.id), ['QuoteReady', 'OrderReady']);
  assert.deepEqual(switched.rootElements.filter(node => node.$type === 'bpmn:SignalEventDefinition')
    .map(node => [node.id, node.signalRef.id]),
  [['SharedOrder', 'OrderReady'], ['SharedContract', 'ContractReady']]);
});

test('edit imported multiple choreography start definitions in reference-local namespace scope', async t => {
  const page = await openEditor(t);
  await page.locator('#new-type').selectOption('choreography');
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  await addElement(page, 'choreographyMultipleStart');
  const { BpmnModdle } = await import('bpmn-moddle');
  const moddle = new BpmnModdle();
  const { rootElement } = await moddle.fromXML(await download(page));
  const choreography = rootElement.rootElements.find(node => node.$type === 'bpmn:Choreography');
  const start = choreography.flowElements.find(node => node.$type === 'bpmn:StartEvent');
  const external = moddle.create('bpmn:Definitions', { id: 'ExternalDefinitions', targetNamespace: 'urn:raftdb:external' });
  const signals = ['A', 'B', 'C'].map(suffix =>
    moddle.create('bpmn:Signal', { id: `ExternalSignal${suffix}`, name: `External signal ${suffix}` }));
  const definitions = signals.map((signal, index) =>
    moddle.create('bpmn:SignalEventDefinition', { id: `ExternalSignalDefinition${String.fromCharCode(65 + index)}`, signalRef: signal }));
  const wrongKind = moddle.create('bpmn:TimerEventDefinition', { id: 'WrongTimerDefinition' });
  external.rootElements = [...signals, ...definitions, wrongKind];
  const { xml: externalXml, warnings: externalWarnings } = await moddle.toXML(external, { format: true });
  assert.deepEqual(externalWarnings, []);
  rootElement.imports = [moddle.create('bpmn:Import', {
    namespace: 'urn:raftdb:external', location: 'foreign.bpmn', importType: 'http://www.omg.org/spec/BPMN/20100524/MODEL'
  })];
  start.eventDefinitions = [];
  start.eventDefinitionRef = definitions.slice(0, 2);
  const { xml: rawRootXml } = await moddle.toXML(rootElement, { format: true });
  let rootXml = rawRootXml;
  for (const id of ['ExternalSignalDefinitionA', 'ExternalSignalDefinitionB']) {
    const plain = `<bpmn:eventDefinitionRef>${id}</bpmn:eventDefinitionRef>`;
    assert.ok(rootXml.includes(plain), `serialized reference for ${id}`);
    rootXml = rootXml.replace(plain,
      `<bpmn:eventDefinitionRef xmlns:defs="urn:raftdb:external">defs:${id}</bpmn:eventDefinitionRef>`);
  }
  const fixture = await fs.mkdtemp(path.join(require('node:os').tmpdir(), 'raftdb-multiple-start-import-'));
  t.after(() => fs.rm(fixture, { recursive: true, force: true }));
  await fs.writeFile(path.join(fixture, 'root.bpmn'), rootXml);
  await fs.writeFile(path.join(fixture, 'foreign.bpmn'), externalXml);
  await page.locator('#open-folder').setInputFiles(fixture);
  const documents = page.locator('#document');
  await documents.selectOption({ label: 'root.bpmn' });
  const shape = page.locator('[data-bpmn-id="startEvent_1"] .shape');
  await shape.click();
  assert.equal(await page.getByLabel('Signal event definition 1 reference').inputValue(), 'defs:ExternalSignalDefinitionA');
  assert.equal(await page.getByLabel('Signal event definition 2 reference').inputValue(), 'defs:ExternalSignalDefinitionB');
  await page.getByLabel('Signal event definition 2 reference').fill('defs:WrongTimerDefinition');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByRole('status').filter({ hasText: 'Enter a signal event definition ID or QName from the bundle.' }).waitFor();
  await page.getByLabel('Signal event definition 2 reference').fill('defs:ExternalSignalDefinitionC');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  const savedRoot = await download(page);
  const refs = await page.evaluate(xml => {
    const parsed = new DOMParser().parseFromString(xml, 'application/xml');
    return [...parsed.getElementsByTagNameNS('http://www.omg.org/spec/BPMN/20100524/MODEL', 'eventDefinitionRef')]
      .map(node => [node.textContent.trim(), node.lookupNamespaceURI('defs')]);
  }, savedRoot);
  assert.deepEqual(refs, [['defs:ExternalSignalDefinitionA', 'urn:raftdb:external'],
    ['defs:ExternalSignalDefinitionC', 'urn:raftdb:external']]);
  await documents.selectOption({ label: 'foreign.bpmn' });
  const unchangedForeign = await moddle.fromXML(await download(page));
  const unchangedDefinitions = unchangedForeign.rootElement.rootElements
    .filter(node => node.$type === 'bpmn:SignalEventDefinition')
    .map(node => [node.id, node.signalRef.id]);
  assert.deepEqual(unchangedDefinitions, [['ExternalSignalDefinitionA', 'ExternalSignalA'],
    ['ExternalSignalDefinitionB', 'ExternalSignalB'], ['ExternalSignalDefinitionC', 'ExternalSignalC']]);
  await documents.selectOption({ label: 'root.bpmn' });
  await page.locator('[data-bpmn-id="startEvent_1"] .shape').click();
  assert.equal(await page.getByLabel('Signal event definition 2 reference').inputValue(), 'defs:ExternalSignalDefinitionC');
});

test('model choreography event-based gateway branches with shared roles', async t => {
  const page = await openEditor(t);
  await page.locator('#new-type').selectOption('choreography');
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  for (const kind of ['choreographyTask', 'eventBasedGateway', 'choreographyTask', 'choreographyTask', 'choreographyTask', 'timerCatch', 'conditionalCatch'])
    await addElement(page, kind);
  await page.locator('[data-bpmn-id="intermediateCatchEvent_1"] .shape').click();
  await page.getByLabel('Timer kind').selectOption('timeDuration');
  await page.getByLabel('Trigger expression').fill('PT5M');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  const third = page.locator('[data-bpmn-id="choreographyTask_3"] .shape');
  const participants = async ({ top, bottom, topName, bottomName }) => {
    await third.click();
    if (top) await page.locator('[name="choreography-top"]').selectOption(top);
    if (bottom) await page.locator('[name="choreography-bottom"]').selectOption(bottom);
    if (topName) await page.locator('[name="choreography-top-name"]').fill(topName);
    if (bottomName) await page.locator('[name="choreography-bottom-name"]').fill(bottomName);
    await page.getByRole('button', { name: 'Apply changes' }).click();
  };
  await participants({ top: '@new', bottom: '@new', topName: 'Inspector', bottomName: 'Broker' });
  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'sequenceFlow', 'choreographyTask_1', 'eventBasedGateway_1');
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'choreographyTask_2');
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'choreographyTask_3');
  await page.getByRole('status').filter({ hasText: 'must share a sender or a receiver' }).waitFor();
  await participants({ top: 'participant_1' });
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'choreographyTask_3');
  assert.ok(await page.locator('[data-bpmn-id="sequenceFlow_3"]').count());
  await participants({ top: 'participant_3' });
  await page.getByRole('status').filter({ hasText: 'must share a sender or a receiver' }).waitFor();
  await participants({ top: 'participant_3', bottom: 'participant_2' });
  assert.equal(await page.locator('[data-bpmn-id="choreographyTask_3"] [data-participant-band="participant_3"]').count(), 1);
  await participants({ top: 'participant_1', bottom: 'participant_4' });
  const beforeUnsupportedConditional = await page.locator('[data-bpmn-id^="sequenceFlow_"]').count();
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'intermediateCatchEvent_2');
  await page.getByRole('status').filter({ hasText: 'another gateway, a timer catch or a signal catch' }).waitFor();
  assert.equal(await page.locator('[data-bpmn-id^="sequenceFlow_"]').count(), beforeUnsupportedConditional);
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'intermediateCatchEvent_1');
  await page.getByRole('status').filter({ hasText: 'its branch participants must take part' }).waitFor();
  await participants({ bottom: 'participant_2' });
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'intermediateCatchEvent_1');
  assert.ok(await page.locator('[data-bpmn-id="sequenceFlow_4"]').count());
  const beforeExtraCatchInput = await page.locator('[data-bpmn-id^="sequenceFlow_"]').count();
  await connect(page, 'sequenceFlow', 'choreographyTask_4', 'intermediateCatchEvent_1');
  await page.getByRole('status').filter({ hasText: 'event-based gateway target cannot have other incoming sequence flows' }).waitFor();
  assert.equal(await page.locator('[data-bpmn-id^="sequenceFlow_"]').count(), beforeExtraCatchInput,
    'an Event-Based Gateway alternative cannot be activated by another sequence flow');
  const xml = await download(page);
  const { BpmnModdle } = await import('bpmn-moddle');
  const { rootElement, warnings } = await new BpmnModdle().fromXML(xml);
  assert.deepEqual(warnings, []);
  const model = rootElement.rootElements.find(node => node.$type === 'bpmn:Choreography');
  const gateway = model.flowElements.find(node => node.$type === 'bpmn:EventBasedGateway');
  assert.deepEqual(model.flowElements.filter(flow => flow.sourceRef === gateway).map(flow => flow.targetRef.id),
    ['choreographyTask_2', 'choreographyTask_3', 'intermediateCatchEvent_1']);
  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent-choreography`);
  const profile = await independentChoreography(independent, xml, 'choreographyTask_2');
  assert.match(profile.exported, /<bpmn:eventBasedGateway id="eventBasedGateway_1"/);
});


test('retain timer branch participants across a choreography gateway chain', async t => {
  const page = await openEditor(t);
  await page.locator('#new-type').selectOption('choreography');
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  for (const kind of ['choreographyTask', 'eventBasedGateway', 'exclusiveGateway',
    'choreographyTask', 'choreographyTask', 'timerCatch', 'signalCatch', 'signalCatch']) await addElement(page, kind);

  const setTask = async (id, top, bottom, names = {}) => {
    await page.locator(`[data-bpmn-id="${id}"] .shape`).click();
    await page.locator('[name="choreography-top"]').selectOption(top);
    await page.locator('[name="choreography-bottom"]').selectOption(bottom);
    if (names.top) await page.locator('[name="choreography-top-name"]').fill(names.top);
    if (names.bottom) await page.locator('[name="choreography-bottom-name"]').fill(names.bottom);
    await page.getByRole('button', { name: 'Apply changes' }).click();
  };
  await setTask('choreographyTask_1', '@new', '@new', { top: 'Supplier', bottom: 'Buyer' });
  await setTask('choreographyTask_2', 'participant_1', 'participant_2');
  await setTask('choreographyTask_3', 'participant_1', '@new', { bottom: 'Carrier' });

  const timer = page.locator('[data-bpmn-id="intermediateCatchEvent_1"] .shape');
  await timer.click();
  await page.getByLabel('Timer kind').selectOption('timeDuration');
  await page.getByLabel('Trigger expression').fill('PT5M');
  await page.getByRole('button', { name: 'Apply changes' }).click();

  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'intermediateCatchEvent_2');
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'intermediateCatchEvent_3');
  await connect(page, 'sequenceFlow', 'exclusiveGateway_1', 'choreographyTask_2');
  await connect(page, 'sequenceFlow', 'exclusiveGateway_1', 'choreographyTask_3');
  await connect(page, 'sequenceFlow', 'exclusiveGateway_1', 'intermediateCatchEvent_1');

  const { BpmnModdle } = await import('bpmn-moddle');
  const moddle = new BpmnModdle();
  const readModel = async () => {
    const { rootElement, warnings } = await moddle.fromXML(await download(page));
    assert.deepEqual(warnings, []);
    return rootElement.rootElements.find(node => node.$type === 'bpmn:Choreography');
  };
  const actorsModel = await readModel();
  const taskTwoActors = actorsModel.flowElements.find(node => node.id === 'choreographyTask_2').participantRef.map(node => node.id);
  const taskThreeActors = actorsModel.flowElements.find(node => node.id === 'choreographyTask_3').participantRef.map(node => node.id);
  const carrier = taskThreeActors.find(id => !taskTwoActors.includes(id));
  assert.ok(carrier, 'the second exchange introduces the third participant');

  await addElement(page, 'expandedSubChoreography');
  const sub = page.locator('[data-bpmn-id="subChoreography_1"]');
  await sub.locator('.shape').click();
  await page.getByRole('button', { name: 'Add participant band' }).click();
  const members = page.locator('#subchoreography-members .choreography-member');
  await members.nth(0).locator('select').selectOption('participant_1');
  await members.nth(1).locator('select').selectOption('participant_2');
  await members.nth(2).locator('select').selectOption(carrier);
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await addElement(page, 'choreographyTask', 'subChoreography_1');
  const inner = page.locator('[data-bpmn-id="choreographyTask_4"] .shape');
  await inner.click();
  await page.locator('[name="choreography-top"]').selectOption(taskTwoActors[0]);
  await page.locator('[name="choreography-bottom"]').selectOption(taskTwoActors[1]);
  await page.getByRole('button', { name: 'Apply changes' }).click();

  const beforeConnections = await readModel();
  assert.deepEqual(beforeConnections.flowElements.find(node => node.id === 'subChoreography_1')
    .participantRef.map(participant => participant.id), [...taskTwoActors, carrier]);
  assert.deepEqual(beforeConnections.flowElements.find(node => node.id === 'choreographyTask_2')
    .participantRef.map(participant => participant.id), taskTwoActors);
  assert.deepEqual(beforeConnections.flowElements.find(node => node.id === 'choreographyTask_3')
    .participantRef.map(participant => participant.id), [taskTwoActors[0], carrier]);

  await connect(page, 'sequenceFlow', 'subChoreography_1', 'eventBasedGateway_1');
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'exclusiveGateway_1');

  const wiredModel = await readModel();
  assert.deepEqual(wiredModel.flowElements.filter(node => node.$type === 'bpmn:SequenceFlow')
    .map(flow => [flow.sourceRef.id, flow.targetRef.id]),
  [['eventBasedGateway_1', 'intermediateCatchEvent_2'], ['eventBasedGateway_1', 'intermediateCatchEvent_3'],
    ['exclusiveGateway_1', 'choreographyTask_2'], ['exclusiveGateway_1', 'choreographyTask_3'],
    ['exclusiveGateway_1', 'intermediateCatchEvent_1'], ['subChoreography_1', 'eventBasedGateway_1'],
    ['eventBasedGateway_1', 'exclusiveGateway_1']],
    `Timer branch status: ${await page.getByRole('status').textContent()}`);
  assert.deepEqual(wiredModel.flowElements.find(node => node.id === 'choreographyTask_2')
    .participantRef.map(participant => participant.id), taskTwoActors);
  assert.deepEqual(wiredModel.flowElements.find(node => node.id === 'choreographyTask_3')
    .participantRef.map(participant => participant.id), [taskTwoActors[0], carrier]);
  assert.ok(wiredModel.flowElements.find(node => node.id === 'intermediateCatchEvent_1')
    .eventDefinitions.some(definition => definition.$type === 'bpmn:TimerEventDefinition'));
  const readSub = async () => (await readModel()).flowElements.find(node => node.id === 'subChoreography_1');
  assert.deepEqual((await readSub()).participantRef.map(participant => participant.id), [...taskTwoActors, carrier]);

  await sub.locator('.shape').click();
  await members.nth(2).getByRole('button', { name: 'Remove band' }).click();
  await page.getByRole('button', { name: 'Apply changes' }).click();
  const removalStatus = (await page.getByRole('status').textContent())?.trim() ?? '';
  assert.match(removalStatus, /its branch participants must take part in the preceding activity/i);
  assert.deepEqual((await readSub()).participantRef.map(participant => participant.id), [...taskTwoActors, carrier]);
});

test('trace choreography event gateway roles and catches through gateway-only chains', async t => {
  const page = await openEditor(t);
  await page.locator('#new-type').selectOption('choreography');
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  for (const kind of ['choreographyTask', 'eventBasedGateway', 'exclusiveGateway',
    'choreographyTask', 'choreographyTask', 'choreographyTask', 'choreographyTask', 'timerCatch', 'conditionalCatch', 'signalCatch']) await addElement(page, kind);

  const task3 = page.locator('[data-bpmn-id="choreographyTask_3"] .shape');
  await task3.click();
  await page.locator('[name="choreography-top"]').selectOption('@new');
  await page.locator('[name="choreography-bottom"]').selectOption('@new');
  await page.locator('[name="choreography-top-name"]').fill('Auditor');
  await page.locator('[name="choreography-bottom-name"]').fill('Broker');
  await page.getByRole('button', { name: 'Apply changes' }).click();

  const timer = page.locator('[data-bpmn-id="intermediateCatchEvent_1"] .shape');
  await timer.click();
  await page.getByLabel('Timer kind').selectOption('timeDuration');
  await page.getByLabel('Trigger expression').fill('PT5M');
  await page.getByRole('button', { name: 'Apply changes' }).click();

  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'sequenceFlow', 'choreographyTask_1', 'eventBasedGateway_1');
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'exclusiveGateway_1');
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'intermediateCatchEvent_3');
  await connect(page, 'sequenceFlow', 'exclusiveGateway_1', 'choreographyTask_2');
  await connect(page, 'sequenceFlow', 'exclusiveGateway_1', 'choreographyTask_3');
  await page.getByRole('status').filter({ hasText: 'must share a sender or a receiver' }).waitFor();
  assert.equal(await page.locator('[data-bpmn-id^="sequenceFlow_"]').count(), 4);

  await task3.click();
  await page.locator('[name="choreography-top"]').selectOption('participant_1');
  await page.locator('[name="choreography-bottom"]').selectOption('participant_2');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await connect(page, 'sequenceFlow', 'exclusiveGateway_1', 'choreographyTask_3');
  await connect(page, 'sequenceFlow', 'exclusiveGateway_1', 'intermediateCatchEvent_1');

  await task3.click();
  await page.locator('[name="choreography-bottom"]').selectOption('participant_3');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByRole('status').filter({ hasText: 'its branch participants must take part' }).waitFor();
  await page.locator('[name="choreography-bottom"]').selectOption('participant_2');
  await page.getByRole('button', { name: 'Apply changes' }).click();

  const beforeUnsupportedConditional = await page.locator('[data-bpmn-id^="sequenceFlow_"]').count();
  await connect(page, 'sequenceFlow', 'exclusiveGateway_1', 'intermediateCatchEvent_2');
  await page.getByRole('status').filter({ hasText: 'another gateway, a timer catch or a signal catch' }).waitFor();
  assert.equal(await page.locator('[data-bpmn-id^="sequenceFlow_"]').count(), beforeUnsupportedConditional,
    '§11.7.2 permits only Timer and Signal Intermediate Events in a choreography Event-Based Gateway');

  const beforeExtraGatewayInput = await page.locator('[data-bpmn-id^="sequenceFlow_"]').count();
  await connect(page, 'sequenceFlow', 'choreographyTask_4', 'exclusiveGateway_1');
  await page.getByRole('status').filter({ hasText: 'event-based gateway target cannot have other incoming sequence flows' }).waitFor();
  assert.equal(await page.locator('[data-bpmn-id^="sequenceFlow_"]').count(), beforeExtraGatewayInput,
    'the Event-Based Gateway direct target remains exclusive even when it begins a gateway-only chain');

  const { BpmnModdle } = await import('bpmn-moddle');
  const xml = await download(page);
  const { rootElement, warnings } = await new BpmnModdle().fromXML(xml);
  assert.deepEqual(warnings, []);
  const model = rootElement.rootElements.find(node => node.$type === 'bpmn:Choreography');
  assert.deepEqual(model.flowElements.filter(flow => flow.$type === 'bpmn:SequenceFlow')
    .map(flow => [flow.sourceRef.id, flow.targetRef.id]),
  [['choreographyTask_1', 'eventBasedGateway_1'], ['eventBasedGateway_1', 'exclusiveGateway_1'],
    ['eventBasedGateway_1', 'intermediateCatchEvent_3'],
    ['exclusiveGateway_1', 'choreographyTask_2'], ['exclusiveGateway_1', 'choreographyTask_3'],
    ['exclusiveGateway_1', 'intermediateCatchEvent_1']]);

  const invalidXml = xml.replace('</bpmn:choreography>',
    '<bpmn:intermediateCatchEvent id="unsupportedErrorCatch"><bpmn:errorEventDefinition id="unsupportedErrorDefinition"/></bpmn:intermediateCatchEvent>' +
    '<bpmn:sequenceFlow id="importedUnsupportedCatch" sourceRef="exclusiveGateway_1" targetRef="unsupportedErrorCatch"/></bpmn:choreography>');
  assert.notEqual(invalidXml, xml, 'fixture contains an imported unsupported Error catch behind the gateway chain');
  await page.locator('#open-file').setInputFiles({
    name: 'unsupported-gateway-catch.bpmn', mimeType: 'application/xml', buffer: Buffer.from(invalidXml)
  });
  await page.locator('[data-bpmn-id="choreographyTask_4"] .shape').click();
  await page.locator('[name="label"]').fill('Unrelated activity remains editable');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  const afterUnrelatedEdit = await new BpmnModdle().fromXML(await download(page));
  const editedModel = afterUnrelatedEdit.rootElement.rootElements.find(node => node.$type === 'bpmn:Choreography');
  assert.equal(editedModel.flowElements.find(node => node.id === 'choreographyTask_4').name,
    'Unrelated activity remains editable');
  const preservedError = editedModel.flowElements.find(node => node.id === 'unsupportedErrorCatch');
  assert.equal(preservedError.$type, 'bpmn:IntermediateCatchEvent');
  assert.deepEqual(preservedError.eventDefinitions.map(definition => definition.$type),
    ['bpmn:ErrorEventDefinition']);
  const preservedFlow = editedModel.flowElements.find(node => node.id === 'importedUnsupportedCatch');
  assert.equal(preservedFlow.sourceRef.id, 'exclusiveGateway_1');
  assert.equal(preservedFlow.targetRef.id, 'unsupportedErrorCatch');
});

test('preserve choreography participation across parallel forks, joins and gateway chains', async t => {
  const page = await openEditor(t);
  await page.locator('#new-type').selectOption('choreography');
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  for (const kind of ['choreographyTask', 'exclusiveGateway', 'parallelGateway', 'choreographyTask',
    'exclusiveGateway', 'choreographyTask', 'parallelGateway', 'choreographyTask']) await addElement(page, kind);
  const participants = async (task, { top, bottom, bottomName, initiator }) => {
    await page.locator(`[data-bpmn-id="choreographyTask_${task}"] .shape`).click();
    if (top) await page.locator('[name="choreography-top"]').selectOption(top);
    if (bottom) await page.locator('[name="choreography-bottom"]').selectOption(bottom);
    if (bottomName) await page.locator('[name="choreography-bottom-name"]').fill(bottomName);
    if (initiator) await page.locator('[name="choreography-initiator"]').selectOption(initiator);
    await page.getByRole('button', { name: 'Apply changes' }).click();
  };
  const reject = () => page.getByRole('status').filter({ hasText: 'must participate in every preceding choreography activity' }).waitFor();
  await participants(2, { bottom: '@new', bottomName: 'Broker' });
  await participants(3, { top: 'participant_3' });
  await participants(4, { top: 'participant_3', bottom: 'participant_1' });
  await page.getByText('Connect elements', { exact: true }).click();
  const flow = (source, target) => connect(page, 'sequenceFlow', source, target);
  await flow('choreographyTask_1', 'exclusiveGateway_1');
  await flow('exclusiveGateway_1', 'parallelGateway_1');
  await flow('parallelGateway_1', 'choreographyTask_2');
  await flow('parallelGateway_1', 'exclusiveGateway_2');
  await flow('exclusiveGateway_2', 'choreographyTask_3');
  await flow('exclusiveGateway_2', 'choreographyTask_4');
  await reject();
  await participants(3, { initiator: 'bottom' });
  await flow('exclusiveGateway_2', 'choreographyTask_3');
  await flow('choreographyTask_2', 'parallelGateway_2');
  await flow('choreographyTask_3', 'parallelGateway_2');
  await flow('parallelGateway_2', 'choreographyTask_4');
  assert.equal(await page.locator('[data-bpmn-id="sequenceFlow_8"]').count(), 1);
  await addElement(page, 'endEvent');
  await flow('exclusiveGateway_1', 'endEvent_1');
  await flow('exclusiveGateway_2', 'endEvent_1');
  await participants(4, { initiator: 'bottom' });
  await reject();
  await participants(1, { bottom: '@new', bottomName: 'Auditor' });
  await reject();

  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent-choreography`);
  const xml = await download(page).catch(async error => {
    throw new Error(`${error.message}; export status: ${await page.getByRole('status').textContent()}`);
  });
  const exchanged = await independent.evaluate(async xml => {
    const modeler = new window.ChorJS({ container: '#viewer' });
    try {
      await modeler.importXML(xml);
      const registry = modeler.get('elementRegistry');
      const fork = registry.get('parallelGateway_1'), join = registry.get('parallelGateway_2');
      const connections = [...fork.outgoing, ...join.incoming].map(flow => [flow.source.id, flow.target.id]);
      const actors = ['choreographyTask_2', 'choreographyTask_3', 'choreographyTask_4'].map(id =>
        registry.get(id).businessObject.initiatingParticipantRef.id);
      modeler.get('modeling').updateLabel(join, 'Synchronize reservations');
      return { connections, actors, ...(await modeler.saveXML({ format: true })) };
    } finally {
      modeler.destroy();
    }
  }, xml);
  assert.deepEqual(exchanged.connections, [['parallelGateway_1', 'choreographyTask_2'], ['parallelGateway_1', 'exclusiveGateway_2'],
    ['choreographyTask_2', 'parallelGateway_2'], ['choreographyTask_3', 'parallelGateway_2']]);
  assert.deepEqual(exchanged.actors, ['participant_1', 'participant_2', 'participant_3']);
  await page.locator('#open-file').setInputFiles({ name: 'parallel-roundtrip.bpmn', mimeType: 'application/xml', buffer: Buffer.from(exchanged.xml) });
  await page.getByText('Synchronize reservations', { exact: true }).waitFor();
  assert.equal(await page.locator('[data-bpmn-id="sequenceFlow_8"]').count(), 1);
});

test('exchange choreography inclusive gateways with common initiators and conditional flow', async t => {
  const page = await openEditor(t);
  await page.locator('#new-type').selectOption('choreography');
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  for (const kind of ['choreographyTask', 'inclusiveGateway', 'choreographyTask', 'exclusiveGateway',
    'choreographyTask', 'inclusiveGateway', 'choreographyTask']) await addElement(page, kind);
  const apply = () => page.getByRole('button', { name: 'Apply changes' }).click();
  const third = page.locator('[data-bpmn-id="choreographyTask_3"] .shape');
  await third.click();
  await page.locator('[name="choreography-top"]').selectOption('participant_2');
  await page.locator('[name="choreography-bottom"]').selectOption('participant_1');
  await apply();
  await page.getByText('Connect elements', { exact: true }).click();
  const flow = (source, target) => connect(page, 'sequenceFlow', source, target);
  await flow('choreographyTask_1', 'inclusiveGateway_1');
  await flow('inclusiveGateway_1', 'choreographyTask_2');
  await page.locator('[name="sequence-kind"]').selectOption('conditional');
  await page.locator('[name="condition"]').fill('$capacity > 0');
  await apply();
  await flow('inclusiveGateway_1', 'exclusiveGateway_1');
  await page.locator('[name="sequence-kind"]').selectOption('default');
  await apply();
  await flow('exclusiveGateway_1', 'choreographyTask_3');
  await page.getByRole('status').filter({ hasText: 'inclusive split must have the same initiating participant' }).waitFor();
  await third.click();
  await page.locator('[name="choreography-top"]').selectOption('participant_1');
  await page.locator('[name="choreography-bottom"]').selectOption('participant_2');
  await apply();
  await flow('exclusiveGateway_1', 'choreographyTask_3');
  await flow('choreographyTask_2', 'inclusiveGateway_2');
  await flow('choreographyTask_3', 'inclusiveGateway_2');
  await page.locator('[data-bpmn-id="choreographyTask_4"] .shape').click();
  await page.locator('[name="choreography-bottom"]').selectOption('@new');
  await page.locator('[name="choreography-bottom-name"]').fill('Broker');
  await apply();
  await flow('inclusiveGateway_2', 'choreographyTask_4');
  assert.equal(await page.locator('[data-bpmn-id="sequenceFlow_7"]').count(), 1);
  await page.locator('[data-bpmn-id="choreographyTask_4"] .shape').click();
  await page.locator('[name="choreography-initiator"]').selectOption('bottom');
  await apply();
  await page.getByRole('status').filter({ hasText: 'initiator after an inclusive gateway must participate in every preceding' }).waitFor();
  await flow('choreographyTask_2', 'exclusiveGateway_1');

  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent-choreography`);
  const checked = await independent.evaluate(async xml => {
    const modeler = new window.ChorJS({ container: '#viewer' });
    try {
      await modeler.importXML(xml);
      const registry = modeler.get('elementRegistry');
      const split = registry.get('inclusiveGateway_1'), join = registry.get('inclusiveGateway_2');
      const branches = split.outgoing.map(edge => [edge.target.id, edge.businessObject.conditionExpression?.body ?? '',
        split.businessObject.default === edge.businessObject]);
      const incoming = join.incoming.map(edge => edge.source.id);
      modeler.get('modeling').updateLabel(split, 'Select booking routes');
      return { branches, incoming, ...(await modeler.saveXML({ format: true })) };
    } finally {
      modeler.destroy();
    }
  }, await download(page));
  assert.deepEqual(checked.branches, [['choreographyTask_2', '$capacity > 0', false], ['exclusiveGateway_1', '', true]]);
  assert.deepEqual(checked.incoming, ['choreographyTask_2', 'choreographyTask_3']);
  await page.locator('#open-file').setInputFiles({ name: 'inclusive-roundtrip.bpmn', mimeType: 'application/xml', buffer: Buffer.from(checked.xml) });
  await page.getByText('Select booking routes', { exact: true }).waitFor();
  await page.locator('[data-bpmn-id="choreographyTask_3"] .shape').click();
  await page.locator('[name="choreography-initiator"]').selectOption('bottom');
  await apply();
  await page.getByRole('status').filter({ hasText: 'inclusive split must have the same initiating participant' }).waitFor();
});

test('enforce inclusive split roles and all branch senders across gateway chains', async t => {
  const page = await openEditor(t);
  const fixture = path.join(__dirname, 'fixtures', 'choreography-inclusive-split-roles.bpmn');
  const valid = await fs.readFile(fixture, 'utf8');
  await page.locator('#open-file').setInputFiles({ name: 'inclusive-split-roles.bpmn', mimeType: 'application/xml', buffer: Buffer.from(valid) });
  const exported = await download(page).catch(async error => {
    throw new Error(`The valid inclusive split fixture could not export: ${error.message}; ${JSON.stringify(await page.getByRole('status').allTextContents())}`);
  });
  assert.match(exported, /calledChoreographyRef="Reusable"/);
  assert.match(exported, /id="FollowUp"/);

  const roleMismatch = valid
    .replace('id="Reserve" initiatingParticipantRef="Broker"', 'id="Reserve" initiatingParticipantRef="Carrier"')
    .replace('id="CallReserve" calledChoreographyRef="Reusable" initiatingParticipantRef="Broker"',
      'id="CallReserve" calledChoreographyRef="Reusable" initiatingParticipantRef="Carrier"')
    .replace('id="ReserveMessage" sourceRef="Broker" targetRef="Carrier"',
      'id="ReserveMessage" sourceRef="Carrier" targetRef="Broker"')
    .replace('id="ReserveReply" sourceRef="Carrier" targetRef="Broker"',
      'id="ReserveReply" sourceRef="Broker" targetRef="Carrier"')
    .replace('id="ReserveAlternate" initiatingParticipantRef="Broker"',
      'id="ReserveAlternate" initiatingParticipantRef="Carrier"')
    .replace('id="AlternateMessage" sourceRef="Broker" targetRef="Carrier"',
      'id="AlternateMessage" sourceRef="Carrier" targetRef="Broker"')
    .replace('id="AlternateReply" sourceRef="Carrier" targetRef="Broker"',
      'id="AlternateReply" sourceRef="Broker" targetRef="Carrier"')
    .replace('<bpmn:innerParticipantRef>InnerBroker</bpmn:innerParticipantRef>\n        <bpmn:outerParticipantRef>Broker</bpmn:outerParticipantRef>',
      '<bpmn:innerParticipantRef>InnerBroker</bpmn:innerParticipantRef>\n        <bpmn:outerParticipantRef>Carrier</bpmn:outerParticipantRef>')
    .replace('<bpmn:innerParticipantRef>InnerCarrier</bpmn:innerParticipantRef>\n        <bpmn:outerParticipantRef>Carrier</bpmn:outerParticipantRef>',
      '<bpmn:innerParticipantRef>InnerCarrier</bpmn:innerParticipantRef>\n        <bpmn:outerParticipantRef>Broker</bpmn:outerParticipantRef>');
  assert.notEqual(roleMismatch, valid);
  await page.locator('#open-file').setInputFiles({ name: 'role-mismatch.bpmn', mimeType: 'application/xml', buffer: Buffer.from(roleMismatch) });
  const rejectedRole = page.waitForEvent('download', { timeout: 1000 }).then(() => false, () => true);
  await page.getByRole('button', { name: 'Save BPMN' }).click();
  assert.equal(await rejectedRole, true, 'An inclusive split cannot be enforced by an initiator outside the common prior sender/receiver roles');
  await page.getByRole('status').filter({ hasText: 'Every initiator after an inclusive split must be the common sender or receiver of the preceding activities' }).waitFor();

  const offerStart = valid.indexOf('<bpmn:subChoreography id="Offer"');
  const offerEnd = valid.indexOf('</bpmn:subChoreography>', offerStart);
  const carrierRef = '<bpmn:participantRef>Carrier</bpmn:participantRef>';
  const carrierInOffer = valid.indexOf(carrierRef, offerStart);
  assert.ok(offerStart >= 0 && carrierInOffer >= 0 && carrierInOffer < offerEnd);
  const missingSender = valid.slice(0, carrierInOffer) + valid.slice(carrierInOffer + carrierRef.length);
  await page.locator('#open-file').setInputFiles({ name: 'missing-prior-sender.bpmn', mimeType: 'application/xml', buffer: Buffer.from(missingSender) });
  const rejectedSender = page.waitForEvent('download', { timeout: 1000 }).then(() => false, () => true);
  await page.getByRole('button', { name: 'Save BPMN' }).click();
  assert.equal(await rejectedSender, true, 'Every later branch sender must be a participant in each prior activity');
  await page.getByRole('status').filter({ hasText: 'Every sender after an inclusive split must participate in each preceding choreography activity' }).waitFor();

  const loopbackMissingSender = valid
    .replace(/<bpmn:choreographyTask id="FollowUp" initiatingParticipantRef="Carrier">([\s\S]*?)<\/bpmn:choreographyTask>/,
      (_, body) => `<bpmn:choreographyTask id="FollowUp" initiatingParticipantRef="Broker">${body
        .replace('<bpmn:participantRef>Carrier</bpmn:participantRef>', '<bpmn:participantRef>Broker</bpmn:participantRef>')
        .replace('<bpmn:participantRef>Broker</bpmn:participantRef>', '<bpmn:participantRef>Seller</bpmn:participantRef>')}</bpmn:choreographyTask>`)
    .replace('id="FollowMessage" sourceRef="Carrier" targetRef="Broker"', 'id="FollowMessage" sourceRef="Broker" targetRef="Seller"')
    .replace('id="FollowReply" sourceRef="Broker" targetRef="Carrier"', 'id="FollowReply" sourceRef="Seller" targetRef="Broker"')
    .replace('id="Finish" sourceRef="Join" targetRef="Confirm"', 'id="Finish" sourceRef="Join" targetRef="Reserve"');
  assert.notEqual(loopbackMissingSender, valid);
  await page.locator('#open-file').setInputFiles({ name: 'loopback-missing-sender.bpmn', mimeType: 'application/xml', buffer: Buffer.from(loopbackMissingSender) });
  const rejectedLoopbackSender = page.waitForEvent('download', { timeout: 1000 }).then(() => false, () => true);
  await page.getByRole('button', { name: 'Save BPMN' }).click();
  assert.equal(await rejectedLoopbackSender, true, 'A post-join loopback cannot hide a sender that occurs before reconvergence');
  await page.getByRole('status').filter({ hasText: 'Every sender after an inclusive split must participate in each preceding choreography activity' }).waitFor();

  const responseRemoval = valid
    .replace(/<bpmn:choreographyTask id="FollowUp" initiatingParticipantRef="Carrier">([\s\S]*?)<\/bpmn:choreographyTask>/,
      (_, body) => `<bpmn:choreographyTask id="FollowUp" initiatingParticipantRef="Broker">${body
        .replace('<bpmn:participantRef>Carrier</bpmn:participantRef>', '<bpmn:participantRef>Broker</bpmn:participantRef>')
        .replace('<bpmn:participantRef>Broker</bpmn:participantRef>', '<bpmn:participantRef>Seller</bpmn:participantRef>')}</bpmn:choreographyTask>`)
    .replace('id="FollowMessage" sourceRef="Carrier" targetRef="Broker"', 'id="FollowMessage" sourceRef="Broker" targetRef="Seller"')
    .replace('id="FollowReply" sourceRef="Broker" targetRef="Carrier"', 'id="FollowReply" sourceRef="Seller" targetRef="Broker"');
  await page.locator('#open-file').setInputFiles({ name: 'response-removal.bpmn', mimeType: 'application/xml', buffer: Buffer.from(responseRemoval) });
  const followUp = page.locator('[data-bpmn-id="FollowUp"]');
  await followUp.locator('.shape').click();
  await page.locator('[name="choreography-reply-present"]').uncheck();
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByRole('status').filter({ hasText: 'Edited response-removal.bpmn.' }).waitFor();
  const responseRemovedXml = await download(page);
  const followUpXml = responseRemovedXml.match(/<bpmn:choreographyTask\b[^>]*id="FollowUp"[\s\S]*?<\/bpmn:choreographyTask>/)?.[0] ?? '';
  assert.match(followUpXml, /FollowMessage/);
  assert.doesNotMatch(followUpXml, /FollowReply/);

  const unresolvedCall = valid.replace(/\s*<bpmn:participantAssociation>\s*<bpmn:innerParticipantRef>InnerCarrier<\/bpmn:innerParticipantRef>\s*<bpmn:outerParticipantRef>Carrier<\/bpmn:outerParticipantRef>\s*<\/bpmn:participantAssociation>/, '');
  assert.notEqual(unresolvedCall, valid);
  await page.locator('#open-file').setInputFiles({ name: 'unresolved-call-sender.bpmn', mimeType: 'application/xml', buffer: Buffer.from(unresolvedCall) });
  const rejectedCall = page.waitForEvent('download', { timeout: 1000 }).then(() => false, () => true);
  await page.getByRole('button', { name: 'Save BPMN' }).click();
  assert.equal(await rejectedCall, true, 'A call branch with an unmapped sender cannot prove inclusive split enforcement');
  await page.getByRole('status').filter({ hasText: 'The senders after an inclusive split must resolve to participants of every preceding choreography activity' }).waitFor();
});

test('preserve imported call roles in inclusive split connection and mapping edits', async t => {
  const fixture = path.join(__dirname, 'fixtures', 'choreography-inclusive-split-import');
  const temporary = await fs.mkdtemp(path.join(os.tmpdir(), 'inclusive-split-import-'));
  t.after(() => fs.rm(temporary, { recursive: true, force: true }));
  const booking = (await fs.readFile(path.join(fixture, 'booking.bpmn'), 'utf8'))
    .replace(/(<bpmn:participantAssociation id="MapBroker">[\s\S]*?<bpmn:outerParticipantRef>)Broker/, '$1Carrier')
    .replace(/(<bpmn:participantAssociation id="MapCarrier">[\s\S]*?<bpmn:outerParticipantRef>)Carrier/, '$1Broker');
  await fs.writeFile(path.join(temporary, 'booking.bpmn'), booking);
  await fs.copyFile(path.join(fixture, 'library.bpmn'), path.join(temporary, 'library.bpmn'));

  const page = await openEditor(t);
  await page.locator('#open-folder').setInputFiles(temporary);
  await page.locator('#document').selectOption('booking.bpmn');
  const call = page.locator('[data-bpmn-id="CallReserve"]');
  assert.equal(await call.count(), 1, JSON.stringify(await page.getByRole('status').allTextContents()));
  await call.locator('.shape').click();
  const brokerMapping = page.getByLabel('Caller participant for Broker');
  const carrierMapping = page.getByLabel('Caller participant for Carrier');
  assert.equal(await brokerMapping.inputValue(), '1');
  assert.equal(await carrierMapping.inputValue(), '0');
  await brokerMapping.selectOption('0');
  await carrierMapping.selectOption('1');
  assert.equal((await carrierMapping.locator('option:checked').textContent()).trim(), 'Carrier');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  const mappingStatus = await page.getByRole('status').allTextContents();
  assert.ok(mappingStatus.some(message => message.includes('Edited booking.bpmn.')), JSON.stringify(mappingStatus));
  assert.match(await download(page), /<bpmn:outerParticipantRef>Carrier<\/bpmn:outerParticipantRef>/);

  await addElement(page, 'choreographyTask');
  const direct = page.locator('[data-bpmn-id="choreographyTask_1"]');
  await direct.locator('.shape').click();
  await page.locator('[name="choreography-top"]').selectOption('Broker');
  await page.locator('[name="choreography-bottom"]').selectOption('Carrier');
  await page.locator('[name="choreography-initiator"]').selectOption('top');
  await page.locator('[name="choreography-request"]').fill('Direct reservation confirmation');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await connect(page, 'sequenceFlow', 'Choose', 'choreographyTask_1');
  const exported = await download(page);
  assert.match(exported, /sourceRef="Choose" targetRef="choreographyTask_1"/);
});

test('check conditional inclusive gateway participants against upstream message visibility', async t => {
  const page = await openEditor(t);
  const fixture = path.join(__dirname, 'fixtures', 'choreography-inclusive-visibility.bpmn');
  const visible = await fs.readFile(fixture, 'utf8');
  const hidden = visible.replace('<bpmn:messageFlowRef>PlanBrokerMessage</bpmn:messageFlowRef>', '');
  assert.notEqual(hidden, visible);

  await page.locator('#open-file').setInputFiles({ name: 'inclusive-visible.bpmn', mimeType: 'application/xml', buffer: Buffer.from(visible) });
  const review = page.locator('[data-bpmn-id="Review"]');
  await review.locator('.shape').click();
  await page.locator('[name="choreography-request"]').fill('Visible booking facts');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByRole('status').filter({ hasText: 'Edited inclusive-visible.bpmn.' }).waitFor();
  const exported = await download(page);
  assert.match(exported, /Visible booking facts/);
  const { BpmnModdle } = require('bpmn-moddle');
  const moddle = new BpmnModdle();
  const independent = await moddle.fromXML(exported);
  assert.deepEqual(independent.warnings, []);
  const { xml: roundTrip } = await moddle.toXML(independent.rootElement, { format: true });
  assert.match(roundTrip, /conditionExpression/);
  assert.match(roundTrip, /PlanBrokerMessage/);

  await page.locator('#open-file').setInputFiles({ name: 'inclusive-hidden.bpmn', mimeType: 'application/xml', buffer: Buffer.from(hidden) });
  await review.locator('.shape').click();
  await page.locator('[name="choreography-request"]').fill('Must not be applied');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByRole('status').filter({ hasText: 'Edited inclusive-hidden.bpmn.' }).waitFor();
  const downloaded = page.waitForEvent('download', { timeout: 1000 }).then(() => true, () => false);
  await page.getByRole('button', { name: 'Save BPMN' }).click();
  assert.equal(await downloaded, false, 'An invisible conditional inclusive gateway must not be exported');
  await page.getByRole('status').filter({ hasText: 'Every participant affected by a conditional inclusive gateway must send or receive an upstream choreography message' }).waitFor();
  await page.locator('[data-bpmn-id="Choose"] .shape').click();
  await review.locator('.shape').click();
  assert.equal(await page.locator('[name="choreography-request"]').inputValue(), 'Must not be applied',
    'Incremental editing stays available; export remains blocked until visibility is repaired');
  assert.equal(await page.locator('[data-bpmn-id="UseReserved"]').count(), 1);
  assert.equal(await page.locator('[data-bpmn-id="Standard"]').count(), 1);

  const looped = hidden.replace(
    '<bpmn:sequenceFlow id="EscalateJoin" sourceRef="Escalate" targetRef="Join"/>',
    '<bpmn:sequenceFlow id="EscalateJoin" sourceRef="Escalate" targetRef="Choose"/>');
  const loopedGatewayDirection = '<bpmn:inclusiveGateway id="Choose" default="Standard" gatewayDirection="Diverging"/>';
  assert.ok(looped.includes(loopedGatewayDirection));
  const mixedLoopback = looped.replace(loopedGatewayDirection,
    '<bpmn:inclusiveGateway id="Choose" default="Standard" gatewayDirection="Mixed"/>');
  const finishFlow = '<bpmn:sequenceFlow id="Finish" sourceRef="Join" targetRef="Confirm"/>';
  assert.ok(mixedLoopback.includes(finishFlow));
  const loopbackWithValidJoin = mixedLoopback.replace(finishFlow,
    '<bpmn:sequenceFlow id="Finish" sourceRef="Confirm" targetRef="Join"/>');
  const finishEdge = '<bpmndi:BPMNEdge id="FinishEdge" bpmnElement="Finish"><di:waypoint x="670" y="170"/><di:waypoint x="740" y="195"/></bpmndi:BPMNEdge>';
  assert.ok(loopbackWithValidJoin.includes(finishEdge));
  const loopbackWithDiagram = loopbackWithValidJoin.replace(finishEdge,
    '<bpmndi:BPMNEdge id="FinishEdge" bpmnElement="Finish"><di:waypoint x="740" y="195"/><di:waypoint x="670" y="170"/></bpmndi:BPMNEdge>');
  assert.notEqual(looped, hidden);
  assert.notEqual(loopbackWithDiagram, hidden);
  await page.locator('#open-file').setInputFiles({ name: 'inclusive-loopback.bpmn', mimeType: 'application/xml', buffer: Buffer.from(loopbackWithDiagram) });
  const loopbackDownload = page.waitForEvent('download', { timeout: 1000 }).then(() => true, () => false);
  await page.getByRole('button', { name: 'Save BPMN' }).click();
  assert.equal(await loopbackDownload, false, 'A branch message reached by looping back cannot make gateway data visible on its first evaluation');
  const loopbackStatus = await page.getByRole('status').allTextContents();
  assert.ok(loopbackStatus.some(status => status.includes('Every participant affected by a conditional inclusive gateway must send or receive an upstream choreography message')),
    `Unexpected loopback export status: ${loopbackStatus.join(' | ')}`);
});

test('resolve called choreography exchanges when checking inclusive gateway visibility', async t => {
  const fixtures = path.join(__dirname, 'fixtures', 'choreography-inclusive-call-visibility');
  const booking = await fs.readFile(path.join(fixtures, 'booking.bpmn'), 'utf8');
  const library = await fs.readFile(path.join(fixtures, 'library.bpmn'), 'utf8');
  const mapping = `<bpmn:participantAssociation id="VisibilityMapCarrier">
        <bpmn:innerParticipantRef>library:InnerCarrier</bpmn:innerParticipantRef>
        <bpmn:outerParticipantRef>Broker</bpmn:outerParticipantRef>
      </bpmn:participantAssociation>`;
  assert.ok(booking.includes(mapping), 'The imported call fixture maps both message endpoints');
  const unresolved = booking.replace(mapping, '');
  assert.notEqual(unresolved, booking);
  const visibleRelay = `<bpmn:subChoreography id="VisibilityRelay" initiatingParticipantRef="Sender">
      <bpmn:participantRef>Sender</bpmn:participantRef><bpmn:participantRef>Broker</bpmn:participantRef><bpmn:participantRef>Carrier</bpmn:participantRef>
      <bpmn:choreographyTask id="VisibilityRelayExchange" initiatingParticipantRef="Sender">
        <bpmn:participantRef>Sender</bpmn:participantRef><bpmn:participantRef>Broker</bpmn:participantRef>
        <bpmn:messageFlowRef>PlanMessage</bpmn:messageFlowRef>
      </bpmn:choreographyTask>
    </bpmn:subChoreography>`;
  const coveringRelay = `<bpmn:subChoreography id="VisibilityRelay" initiatingParticipantRef="Carrier">
      <bpmn:participantRef>Sender</bpmn:participantRef><bpmn:participantRef>Broker</bpmn:participantRef><bpmn:participantRef>Carrier</bpmn:participantRef>
      <bpmn:choreographyTask id="VisibilityRelayExchange" initiatingParticipantRef="Carrier">
        <bpmn:participantRef>Carrier</bpmn:participantRef><bpmn:participantRef>Broker</bpmn:participantRef>
        <bpmn:messageFlowRef>PrecedingMessage</bpmn:messageFlowRef>
      </bpmn:choreographyTask>
    </bpmn:subChoreography>`;
  assert.ok(unresolved.includes(visibleRelay), 'The fail-closed fixture keeps an activity between the call and gateway');
  const unresolvedWithVisibleRoles = unresolved.replace(visibleRelay, coveringRelay);
  const makeBundle = async xml => {
    const directory = await fs.mkdtemp(path.join(os.tmpdir(), 'inclusive-call-visibility-'));
    t.after(() => fs.rm(directory, { recursive: true, force: true }));
    await fs.writeFile(path.join(directory, 'booking.bpmn'), xml);
    await fs.writeFile(path.join(directory, 'library.bpmn'), library);
    return directory;
  };
  const importBundle = async (page, directory) => {
    await page.locator('#open-folder').setInputFiles(directory);
    await page.locator('#document').selectOption('booking.bpmn');
  };
  const visibleDirectory = await makeBundle(booking);
  const visiblePage = await openEditor(t);
  await importBundle(visiblePage, visibleDirectory);
  const exported = await download(visiblePage);
  assert.match(exported, /calledChoreographyRef="library:Reusable"/);
  assert.match(exported, /VisibilityMapCarrier/);

  const hiddenDirectory = await makeBundle(unresolvedWithVisibleRoles);
  const hiddenPage = await openEditor(t);
  await importBundle(hiddenPage, hiddenDirectory);
  const downloadStarted = hiddenPage.waitForEvent('download', { timeout: 1000 }).then(() => true, () => false);
  await hiddenPage.getByRole('button', { name: 'Save BPMN' }).click();
  assert.equal(await downloadStarted, false, 'An unresolved called exchange cannot silently skip visibility validation');
  await hiddenPage.waitForTimeout(100);
  const visibilityStatus = (await hiddenPage.getByRole('status').allTextContents()).join(' | ');
  assert.ok(visibilityStatus.includes('Cannot prove inclusive gateway data visibility because a called choreography target or participant mapping is unresolved'),
    `Unexpected fail-closed visibility status: ${visibilityStatus}`);
});

test('check normal-flow conditional event data visibility against prior choreography messages', async t => {
  const page = await openEditor(t);
  const fixtures = path.join(__dirname, 'fixtures');
  const visible = await fs.readFile(path.join(fixtures, 'choreography-conditional-event-visibility.bpmn'), 'utf8');
  const hidden = await fs.readFile(path.join(fixtures, 'choreography-conditional-event-hidden.bpmn'), 'utf8');
  const loop = await fs.readFile(path.join(fixtures, 'choreography-conditional-event-loop.bpmn'), 'utf8');

  await page.locator('#open-file').setInputFiles({ name: 'conditional-visible.bpmn', mimeType: 'application/xml', buffer: Buffer.from(visible) });
  const exported = await download(page);
  assert.match(exported, /WaitForUpdate/);
  assert.match(exported, /BrokerFacts/);
  const { BpmnModdle } = require('bpmn-moddle');
  const parsed = await new BpmnModdle().fromXML(exported);
  assert.deepEqual(parsed.warnings, []);

  await page.locator('#open-file').setInputFiles({ name: 'conditional-hidden.bpmn', mimeType: 'application/xml', buffer: Buffer.from(hidden) });
  const downloaded = page.waitForEvent('download', { timeout: 1000 }).then(() => true, () => false);
  await page.getByRole('button', { name: 'Save BPMN' }).click();
  assert.equal(await downloaded, false, 'A conditional event must not export when a participant has not received the condition data');
  await page.getByRole('status').filter({ hasText: 'Every participant in a normal-flow conditional choreography event must receive an upstream choreography message' }).waitFor();

  await page.locator('#open-file').setInputFiles({ name: 'conditional-loop.bpmn', mimeType: 'application/xml', buffer: Buffer.from(loop) });
  const loopExport = await download(page);
  assert.match(loopExport, /LoopBack/);
  assert.match(loopExport, /WaitForUpdate/);

  const temp = await fs.mkdtemp(path.join(require('node:os').tmpdir(), 'raftdb-conditional-import-'));
  t.after(() => fs.rm(temp, { recursive: true, force: true }));
  const imported = hidden
    .replace(/<bpmn:definitions\b([^>]*)>/, '<bpmn:definitions$1><bpmn:import namespace="urn:raftdb:external-conditions" location="conditions.bpmn" importType="http://www.omg.org/spec/BPMN/20100524/MODEL"/>')
    .replace(/<bpmn:conditionalEventDefinition>[\s\S]*?<\/bpmn:conditionalEventDefinition>/,
      '<bpmn:eventDefinitionRef xmlns:cond="urn:raftdb:external-conditions">cond:ExternalConditional</bpmn:eventDefinitionRef>');
  assert.notEqual(imported, hidden);
  await fs.writeFile(path.join(temp, 'root.bpmn'), imported);
  await fs.writeFile(path.join(temp, 'conditions.bpmn'),
    '<?xml version="1.0"?><bpmn:definitions xmlns:bpmn="http://www.omg.org/spec/BPMN/20100524/MODEL" targetNamespace="urn:raftdb:external-conditions"><bpmn:conditionalEventDefinition id="ExternalConditional"/></bpmn:definitions>');
  await page.locator('#open-folder').setInputFiles(temp);
  const importedDownload = page.waitForEvent('download', { timeout: 1000 }).then(() => true, () => false);
  await page.getByRole('button', { name: 'Save BPMN' }).click();
  assert.equal(await importedDownload, false, 'An imported Conditional EventDefinition must not bypass visibility validation');
  await page.getByRole('status').filter({ hasText: 'Every participant in a normal-flow conditional choreography event must receive an upstream choreography message' }).waitFor();
});

test('inherit parent choreography message visibility into nested inclusive gateways', async t => {
  const page = await openEditor(t);
  const fixture = path.join(__dirname, 'fixtures', 'choreography-inclusive-nested-visibility.bpmn');
  const visible = await fs.readFile(fixture, 'utf8');
  const hidden = visible.replace('<bpmn:messageFlowRef>StartBrokerMessage</bpmn:messageFlowRef>', '');
  assert.notEqual(hidden, visible);

  await page.locator('#open-file').setInputFiles({ name: 'nested-visible.bpmn', mimeType: 'application/xml', buffer: Buffer.from(visible) });
  const exported = await download(page);
  assert.match(exported, /InnerChoose/);
  assert.match(exported, /StartBrokerMessage/);

  await page.locator('#open-file').setInputFiles({ name: 'nested-hidden.bpmn', mimeType: 'application/xml', buffer: Buffer.from(hidden) });
  const downloaded = page.waitForEvent('download', { timeout: 1000 }).then(() => true, () => false);
  await page.getByRole('button', { name: 'Save BPMN' }).click();
  assert.equal(await downloaded, false, 'A nested conditional gateway must reject a broker visible only in its enclosing choreography');
  await page.getByRole('status').filter({ hasText: 'Every participant affected by a conditional inclusive gateway must send or receive an upstream choreography message' }).waitFor();
});

test('exchange a complex choreography gateway and its threshold and default flow', async t => {
  const page = await openEditor(t);
  await page.locator('#new-type').selectOption('choreography');
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  for (const kind of ['choreographyTask', 'choreographyTask', 'choreographyTask', 'complexGateway',
    'choreographyTask', 'endEvent']) await addElement(page, kind);
  const apply = () => page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByText('Connect elements', { exact: true }).click();
  const flow = (source, target) => connect(page, 'sequenceFlow', source, target);
  await flow('choreographyTask_1', 'complexGateway_1');
  await flow('choreographyTask_2', 'complexGateway_1');
  await flow('choreographyTask_3', 'complexGateway_1');
  const activation = '$sequenceFlow_1 + $sequenceFlow_2 + $sequenceFlow_3 >= 2';
  const condition = '$waitingForStart = true()';
  const gateway = page.locator('[data-bpmn-id="complexGateway_1"]');
  await gateway.locator('polygon.shape').click();
  assert.equal(await gateway.locator('path.symbol').count(), 1);
  await page.locator('[name="complex-activation"]').fill(activation);
  await page.locator('[name="gateway-direction"]').selectOption('Mixed');
  await apply();
  await flow('complexGateway_1', 'choreographyTask_4');
  await page.locator('[name="sequence-kind"]').selectOption('conditional');
  await page.locator('[name="condition"]').fill(condition);
  await apply();
  await flow('complexGateway_1', 'endEvent_1');
  await page.locator('[name="sequence-kind"]').selectOption('default');
  await apply();

  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent-choreography`);
  const checked = await independent.evaluate(async xml => {
    const modeler = new window.ChorJS({ container: '#viewer' });
    try {
      await modeler.importXML(xml);
      const registry = modeler.get('elementRegistry');
      const threshold = registry.get('complexGateway_1');
      const gateway = threshold.businessObject;
      const model = {
        type: gateway.$type,
        direction: gateway.gatewayDirection,
        activation: gateway.activationCondition.body,
        incoming: threshold.incoming.map(edge => edge.id),
        outgoing: threshold.outgoing.map(edge => [edge.target.id,
          edge.businessObject.conditionExpression?.body ?? '', gateway.default === edge.businessObject])
      };
      modeler.get('modeling').updateLabel(threshold, 'Assess available quotes');
      return { model, ...(await modeler.saveXML({ format: true })) };
    } finally {
      modeler.destroy();
    }
  }, await download(page));
  assert.deepEqual(checked.model, {
    type: 'bpmn:ComplexGateway',
    direction: 'Mixed',
    activation,
    incoming: ['sequenceFlow_1', 'sequenceFlow_2', 'sequenceFlow_3'],
    outgoing: [['choreographyTask_4', condition, false], ['endEvent_1', '', true]]
  });
  await page.locator('#open-file').setInputFiles({
    name: 'complex-roundtrip.bpmn', mimeType: 'application/xml', buffer: Buffer.from(checked.xml)
  });
  await page.getByText('Assess available quotes', { exact: true }).waitFor();
  await gateway.locator('polygon.shape').click();
  assert.equal(await page.locator('[name="complex-activation"]').inputValue(), activation);
  assert.equal(await page.locator('[name="gateway-direction"]').inputValue(), 'Mixed');
  assert.match(await download(page), /default="sequenceFlow_5"/);
});

test('model named choreography links and verify the equivalent activity sequence', async t => {
  const page = await openEditor(t);
  await page.locator('#new-type').selectOption('choreography');
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  for (const kind of ['choreographyTask', 'linkThrow', 'linkCatch', 'choreographyTask', 'linkThrow', 'linkCatch']) await addElement(page, kind);
  const after = page.locator('[data-bpmn-id="choreographyTask_2"] .shape');
  await after.click();
  await page.locator('[name="choreography-top"]').selectOption('@new');
  await page.locator('[name="choreography-top-name"]').fill('Independent reviewer');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'sequenceFlow', 'choreographyTask_1', 'intermediateThrowEvent_1');
  await connect(page, 'sequenceFlow', 'intermediateThrowEvent_1', 'choreographyTask_2');
  await page.getByRole('status').filter({ hasText: 'flows enter a throw link' }).waitFor();
  await connect(page, 'sequenceFlow', 'choreographyTask_1', 'intermediateCatchEvent_1');
  await page.getByRole('status').filter({ hasText: 'flows enter a throw link' }).waitFor();
  await connect(page, 'sequenceFlow', 'intermediateCatchEvent_1', 'choreographyTask_2');
  await page.getByRole('status').filter({ hasText: 'before the throw link' }).waitFor();
  await after.click();
  await page.locator('[name="choreography-top"]').selectOption('participant_1');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await connect(page, 'sequenceFlow', 'intermediateCatchEvent_1', 'choreographyTask_2');
  assert.ok(await page.locator('[data-bpmn-id="sequenceFlow_2"]').count());
  await page.locator('[data-bpmn-id="intermediateCatchEvent_2"] .shape').click();
  assert.equal(await page.getByLabel('Link name').inputValue(), 'Link 2');
  await page.getByLabel('Link name').fill('Link');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByRole('status').filter({ hasText: 'Use one catch link with this name' }).waitFor();
  const { BpmnModdle } = await import('bpmn-moddle');
  const moddle = new BpmnModdle();
  const parse = async () => {
    const { rootElement, warnings } = await moddle.fromXML(await download(page));
    assert.deepEqual(warnings, []);
    const model = rootElement.rootElements.find(node => node.$type === 'bpmn:Choreography');
    return { rootElement, definitions: new Map(model.flowElements.flatMap(node => node.eventDefinitions ? [[node.id, node.eventDefinitions[0]]] : [])) };
  };
  const { rootElement, definitions: pair } = await parse();
  const catcher = pair.get('intermediateCatchEvent_1');
  assert.deepEqual(catcher.source.map(node => node.id), ['linkEventDefinition_1', 'linkEventDefinition_3']);
  assert.equal(pair.get('intermediateThrowEvent_2').target, catcher);
  catcher.name = 'Resume shipment';
  for (const definition of catcher.source) definition.name = catcher.name;
  const { xml: independent } = await moddle.toXML(rootElement, { format: true });
  await page.locator('#open-file').setInputFiles({ name: 'links-roundtrip.bpmn', mimeType: 'application/xml', buffer: Buffer.from(independent) });
  await page.locator('[data-bpmn-id="intermediateThrowEvent_2"] .shape').click();
  assert.equal(await page.getByLabel('Link name').inputValue(), 'Resume shipment');
  await page.getByRole('button', { name: 'Delete element' }).click();
  const { definitions: retained } = await parse();
  assert.deepEqual(retained.get('intermediateCatchEvent_1').source.map(node => node.id), ['linkEventDefinition_1']);
});

test('enforce choreography boundary timer participants across a gateway predecessor path', async t => {
  const page = await openEditor(t);
  await page.locator('#new-type').selectOption('choreography');
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  for (const kind of ['choreographyTask', 'exclusiveGateway', 'choreographyTask', 'choreographyTask'])
    await addElement(page, kind);

  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'sequenceFlow', 'choreographyTask_1', 'exclusiveGateway_1');
  await connect(page, 'sequenceFlow', 'exclusiveGateway_1', 'choreographyTask_2');
  await connect(page, 'sequenceFlow', 'exclusiveGateway_1', 'choreographyTask_3');
  await addElement(page, 'boundaryTimer', 'choreographyTask_2');
  await page.getByLabel('Timer kind').selectOption('timeDuration');
  await page.getByLabel('Trigger expression').fill('PT10M');
  await page.getByRole('button', { name: 'Apply changes' }).click();

  const { BpmnModdle } = await import('bpmn-moddle');
  const moddle = new BpmnModdle();
  const readModel = async () => {
    const { rootElement, warnings } = await moddle.fromXML(await download(page));
    assert.deepEqual(warnings, []);
    return rootElement.rootElements.find(node => node.$type === 'bpmn:Choreography');
  };
  const before = await readModel();
  const originalParticipants = before.flowElements.find(node => node.id === 'choreographyTask_2')
    .participantRef.map(participant => participant.id);
  assert.deepEqual(before.flowElements.filter(node => node.$type === 'bpmn:SequenceFlow')
    .map(flow => [flow.sourceRef.id, flow.targetRef.id]),
  [['choreographyTask_1', 'exclusiveGateway_1'], ['exclusiveGateway_1', 'choreographyTask_2'],
    ['exclusiveGateway_1', 'choreographyTask_3']]);

  await page.locator('[data-bpmn-id="choreographyTask_2"] .shape').click();
  await page.locator('[name="choreography-top"]').selectOption('@new');
  await page.locator('[name="choreography-top-name"]').fill('Auditor');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByRole('status').filter({
    hasText: 'All participants of an activity with a boundary timer must participate in the preceding choreography activity'
  }).waitFor();

  const after = await readModel();
  assert.deepEqual(after.flowElements.find(node => node.id === 'choreographyTask_2')
    .participantRef.map(participant => participant.id), originalParticipants,
    'a participant edit rejected across a gateway must preserve the timed activity');
  assert.equal(after.flowElements.find(node => node.id === 'boundaryEvent_1').attachedToRef.id, 'choreographyTask_2');
});

test('reject incompatible timed-activity gateway connections without changing the model', async t => {
  const page = await openEditor(t);
  await page.locator('#new-type').selectOption('choreography');
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  for (const kind of ['choreographyTask', 'exclusiveGateway', 'choreographyTask', 'choreographyTask'])
    await addElement(page, kind);

  const timed = page.locator('[data-bpmn-id="choreographyTask_2"] .shape');
  await timed.click();
  await page.locator('[name="choreography-top"]').selectOption('@new');
  await page.locator('[name="choreography-top-name"]').fill('Auditor');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await addElement(page, 'boundaryTimer', 'choreographyTask_2');
  await page.getByLabel('Timer kind').selectOption('timeDuration');
  await page.getByLabel('Trigger expression').fill('PT10M');
  await page.getByRole('button', { name: 'Apply changes' }).click();

  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'sequenceFlow', 'choreographyTask_1', 'exclusiveGateway_1');
  await connect(page, 'sequenceFlow', 'exclusiveGateway_1', 'choreographyTask_3');
  const beforeRejectedConnection = await page.locator('[data-bpmn-id^="sequenceFlow_"]').count();
  await connect(page, 'sequenceFlow', 'exclusiveGateway_1', 'choreographyTask_2');
  await page.getByRole('status').filter({
    hasText: 'All participants of an activity with a boundary timer must participate in the preceding choreography activity'
  }).waitFor();
  assert.equal(await page.locator('[data-bpmn-id^="sequenceFlow_"]').count(), beforeRejectedConnection,
    'an incompatible gateway path must be rolled back');

  await timed.click();
  await page.locator('[name="choreography-top"]').selectOption('participant_1');
  await page.locator('[name="choreography-bottom"]').selectOption('participant_2');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await connect(page, 'sequenceFlow', 'exclusiveGateway_1', 'choreographyTask_2');
  assert.equal(await page.locator('[data-bpmn-id^="sequenceFlow_"]').count(), beforeRejectedConnection + 1,
    'the compatible gateway path must be accepted');

  const { BpmnModdle } = await import('bpmn-moddle');
  const { rootElement, warnings } = await new BpmnModdle().fromXML(await download(page));
  assert.deepEqual(warnings, []);
  const choreography = rootElement.rootElements.find(node => node.$type === 'bpmn:Choreography');
  const taskParticipants = choreography.flowElements.find(node => node.id === 'choreographyTask_1')
    .participantRef.map(participant => participant.id);
  assert.deepEqual(choreography.flowElements.find(node => node.id === 'choreographyTask_2')
    .participantRef.map(participant => participant.id), taskParticipants);
  assert.deepEqual(choreography.flowElements.filter(node => node.$type === 'bpmn:SequenceFlow')
    .map(flow => [flow.sourceRef.id, flow.targetRef.id]),
  [['choreographyTask_1', 'exclusiveGateway_1'], ['exclusiveGateway_1', 'choreographyTask_3'],
    ['exclusiveGateway_1', 'choreographyTask_2']]);
});

test('attach choreography boundary events to the activity frame or a receiving band', async t => {
  const page = await openEditor(t);
  await page.locator('#new-type').selectOption('choreography');
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  await addElement(page, 'choreographyTask');
  await addElement(page, 'choreographyTask');
  const preceding = page.locator('[data-bpmn-id="choreographyTask_1"]');
  const next = page.locator('[data-bpmn-id="choreographyTask_2"]');
  await next.locator('.shape').click();
  await page.locator('[name="choreography-bottom"]').selectOption('@new');
  await page.locator('[name="choreography-bottom-name"]').fill('Auditor');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'sequenceFlow', 'choreographyTask_1', 'choreographyTask_2');
  await addElement(page, 'boundaryTimer', 'choreographyTask_2');
  await page.getByRole('status').filter({ hasText: 'All participants of an activity with a boundary timer' }).waitFor();
  await next.locator('.shape').click();
  await page.locator('[name="choreography-bottom"]').selectOption('participant_2');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await addElement(page, 'boundaryTimer', 'choreographyTask_2');
  await page.getByLabel('Timer kind').selectOption('timeDuration');
  await page.getByLabel('Trigger expression').fill('PT10M');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await addElement(page, 'boundaryMessageNonInterrupting', 'choreographyTask_1#participant_2');
  await addElement(page, 'boundarySignal', 'choreographyTask_1');
  const message = page.locator('[data-bpmn-id="boundaryEvent_2"] .shape');
  const signal = page.locator('[data-bpmn-id="boundaryEvent_3"] .shape');
  const frame = preceding.locator('.choreography-outline');
  const numeric = async (element, names) => Promise.all(names.map(async name => Number(await element.getAttribute(name))));
  const [x, y, width, height] = await numeric(frame, ['x', 'y', 'width', 'height']);
  assert.equal((await numeric(message, ['cy']))[0], y + height);
  const [sx, sy] = await numeric(signal, ['cx', 'cy']);
  assert.equal(sx, x + width);
  assert.ok(sy > y + 24 && sy < y + height - 24);
  assert.match(await message.getAttribute('class'), /non-interrupting/);
  await preceding.locator('.shape').click();
  await page.locator('[name="shape-y"]').fill(String(y + 40));
  await page.getByRole('button', { name: 'Apply changes' }).click();
  assert.equal((await numeric(message, ['cy']))[0], y + height + 40);
  assert.equal((await numeric(signal, ['cy']))[0], sy + 40);
  const xml = await download(page);
  const { BpmnModdle } = await import('bpmn-moddle');
  const moddle = new BpmnModdle();
  const { rootElement, warnings } = await moddle.fromXML(xml);
  assert.deepEqual(warnings, []);
  const choreography = rootElement.rootElements.find(node => node.$type === 'bpmn:Choreography');
  const boundaries = choreography.flowElements.filter(node => node.$type === 'bpmn:BoundaryEvent');
  assert.deepEqual(boundaries.map(node => [node.attachedToRef.id, node.eventDefinitions[0].$type]), [
    ['choreographyTask_2', 'bpmn:TimerEventDefinition'], ['choreographyTask_1', 'bpmn:MessageEventDefinition'],
    ['choreographyTask_1', 'bpmn:SignalEventDefinition']]);
  assert.equal(boundaries[1].cancelActivity, false);
  const { xml: independent } = await moddle.toXML(rootElement, { format: true });
  await page.locator('#open-file').setInputFiles({ name: 'boundary-roundtrip.bpmn', mimeType: 'application/xml', buffer: Buffer.from(independent) });
  await message.waitFor();
  assert.equal((await numeric(message, ['cy']))[0], y + height + 40);

  await addElement(page, 'boundaryCancel', 'choreographyTask_1#participant_1');
  const cancel = page.locator('[data-bpmn-id="boundaryEvent_4"] .shape');
  assert.equal((await numeric(cancel, ['cy']))[0], y + 40);
  assert.doesNotMatch(await cancel.getAttribute('class'), /non-interrupting/);
  await addElement(page, 'expandedSubChoreography');
  await page.getByRole('button', { name: 'Add participant band' }).click();
  await page.getByRole('button', { name: 'Apply changes' }).click();
  const middleBand = page.locator('[data-bpmn-id="subChoreography_1"] [data-participant-band="participant_2"] rect');
  const [middleY, middleHeight] = await numeric(middleBand, ['y', 'height']);
  await addElement(page, 'boundaryCompensation', 'subChoreography_1#participant_2');
  const compensate = page.locator('[data-bpmn-id="boundaryEvent_5"] .shape');
  assert.equal((await numeric(compensate, ['cy']))[0], middleY + middleHeight / 2);
  await connect(page, 'sequenceFlow', 'boundaryEvent_5', 'choreographyTask_2');
  await page.getByRole('status').filter({ hasText: 'Use an association for a choreography compensation handler.' }).waitFor();
  await connect(page, 'association', 'boundaryEvent_5', 'choreographyTask_2');
  const saved = await moddle.fromXML(await download(page));
  assert.deepEqual(saved.warnings, []);
  const model = saved.rootElement.rootElements.find(node => node.$type === 'bpmn:Choreography');
  const cancellation = model.flowElements.find(node => node.id === 'boundaryEvent_4');
  const compensation = model.flowElements.find(node => node.id === 'boundaryEvent_5');
  assert.equal(cancellation.eventDefinitions[0].$type, 'bpmn:CancelEventDefinition');
  assert.equal(compensation.eventDefinitions[0].$type, 'bpmn:CompensateEventDefinition');
  assert.equal(Object.hasOwn(compensation, 'cancelActivity'), false);
  assert.ok(model.artifacts.some(item => item.sourceRef === compensation && item.targetRef.id === 'choreographyTask_2'));
});

test('create reusable choreography tasks and exchange linked calls with chor-js', async t => {
  const page = await openEditor(t);
  await page.locator('#new-type').selectOption('choreography');
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  await page.locator('#shape-kind').selectOption('callChoreography');
  await page.getByRole('button', { name: 'Add element', exact: true }).click();
  const first = page.locator('[data-bpmn-id="callChoreography_1"]');
  await first.locator('.shape').click();
  await page.getByLabel('Choreography definition').selectOption('@new');
  await page.getByLabel('Reusable task name').fill('Request inspection');
  await page.getByLabel('Initiating message', { exact: true }).fill('Inspection request');
  await page.getByLabel('Return message', { exact: true }).fill('Inspection report');
  await page.getByRole('checkbox', { name: 'Show return message', exact: true }).check();
  await page.getByRole('button', { name: 'Apply changes' }).click();
  assert.equal(await first.locator('.choreography-border.call').count(), 1);
  assert.deepEqual(await first.locator('[data-choreography-message] text').allTextContents(),
    ['Inspection request', 'Inspection report']);
  await page.getByRole('button', { name: 'Add element', exact: true }).click();
  await page.locator('[data-bpmn-id="callChoreography_2"] .shape').click();
  assert.ok(await page.getByLabel('Choreography definition').locator('option', { hasText: 'Request inspection' }).count());
  await addElement(page, 'choreographyTask');
  const exchangeTask = page.locator('[data-bpmn-id="choreographyTask_1"]');
  await exchangeTask.locator('.shape').click();
  await page.locator('[name="choreography-top"]').selectOption('@new');
  await page.locator('[name="choreography-top-name"]').fill('Auditor');
  await page.locator('[name="choreography-bottom"]').selectOption('participant_2');
  await page.locator('[name="choreography-initiator"]').selectOption('top');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  const { BpmnModdle: VerifyModdle } = await import('bpmn-moddle');
  const verifyModdle = new VerifyModdle({ bpmn: await bpmnSchemaParticipantDescriptor() });
  const { rootElement: beforeGateway } = await verifyModdle.fromXML(await download(page));
  const rootChoreography = beforeGateway.rootElements.find(node => node.$type === 'bpmn:Choreography');
  const auditor = rootChoreography.participants.find(node => node.name === 'Auditor');
  await addElement(page, 'eventBasedGateway');
  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'callChoreography_1');
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'choreographyTask_1');
  const exported = await download(page);
  assert.match(exported, /<bpmn:globalChoreographyTask[^>]*name="Request inspection"/);
  assert.match(exported, /<bpmn:innerParticipantRef>participant_3<\/bpmn:innerParticipantRef>/);
  assert.match(exported, /<bpmn:outerParticipantRef>participant_1<\/bpmn:outerParticipantRef>/);
  const { BpmnModdle } = await import('bpmn-moddle');
  const moddle = new BpmnModdle({ bpmn: await bpmnSchemaParticipantDescriptor() });
  const { rootElement, warnings } = await moddle.fromXML(exported);
  assert.deepEqual(warnings, []);
  const definition = rootElement.rootElements.find(node => node.$type === 'bpmn:Choreography');
  const call = definition.flowElements.find(node => node.id === 'callChoreography_1');
  assert.deepEqual(call.participantAssociations.map(pair => [pair.innerParticipantRef.id, pair.outerParticipantRef.id]),
    [['participant_3', 'participant_1'], ['participant_4', 'participant_2']]);
  assert.ok(definition.flowElements.some(flow => flow.$type === 'bpmn:SequenceFlow' &&
    flow.sourceRef.id === 'eventBasedGateway_1' && flow.targetRef.id === 'callChoreography_1'));
  const exchange = definition.flowElements.find(node => node.id === 'choreographyTask_1');
  assert.equal(exchange.messageFlowRef[0].sourceRef.id, auditor.id);
  assert.equal(exchange.messageFlowRef[0].targetRef.id, 'participant_2');

  await exchangeTask.locator('.shape').click();
  await page.locator('[name="choreography-top"]').selectOption(auditor.id);
  await page.locator('[name="choreography-bottom"]').selectOption('@new');
  await page.locator('[name="choreography-bottom-name"]').fill('Inspector');
  await page.locator('[name="choreography-initiator"]').selectOption('top');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByRole('status').filter({
    hasText: 'must share a sender or a receiver'
  }).waitFor();
  const afterRejectedEdit = await verifyModdle.fromXML(await download(page));
  assert.deepEqual(afterRejectedEdit.warnings, []);
  const unchanged = afterRejectedEdit.rootElement.rootElements.find(node => node.$type === 'bpmn:Choreography')
    .flowElements.find(node => node.id === 'choreographyTask_1');
  assert.equal(unchanged.initiatingParticipantRef.id, auditor.id);
  assert.deepEqual(unchanged.participantRef.map(node => node.id), [auditor.id, 'participant_2']);

  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent-choreography`);
  const profile = await independentCall(independent, exported, 'callChoreography_1', 'callChoreography_2');
  assert.equal(profile.first.type, 'bpmn:GlobalChoreographyTask');
  assert.equal(profile.first.initiator, 'participant_3');
  assert.equal(profile.second, profile.first.id);
  assert.ok(profile.rendered);
  assert.match(profile.exported, /innerParticipantRef="participant_3"[^>]*outerParticipantRef="participant_1"|outerParticipantRef="participant_1"[^>]*innerParticipantRef="participant_3"/);
  await page.locator('#open-file').setInputFiles({ name: 'independent-calls.bpmn', mimeType: 'application/xml', buffer: Buffer.from(profile.exported) });
  await page.locator('#element').selectOption({ label: 'Independent call edit (callChoreography)' });
  assert.equal(await page.getByLabel('Choreography definition').inputValue(), 'globalChoreographyTask_1');
  assert.equal(await page.getByLabel('Caller participant for Participant 1').inputValue(), '0');
  await page.getByLabel('Edit reusable task definition').check();
  await page.getByLabel('Reusable task name').fill('Request revised inspection');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  const revised = await download(page);
  assert.match(revised, /<bpmn:globalChoreographyTask[^>]*name="Request revised inspection"/);
  assert.equal([...revised.matchAll(/calledChoreographyRef="globalChoreographyTask_1"/g)].length, 2);
});

test('edit imported choreography call mappings and preserve QName and band geometry', async t => {
  const page = await openEditor(t);
  await page.locator('#open-folder').setInputFiles(path.join(__dirname, 'fixtures', 'choreography-calls'));
  await page.locator('#document').selectOption('booking.bpmn');
  const shape = page.locator('[data-bpmn-id="CallReserve"]');
  await shape.locator('.shape').click();
  assert.equal(await page.getByLabel('Choreography definition').inputValue(), 'library:Reservation');
  assert.equal(await page.getByLabel('Caller participant for Buyer').inputValue(), '0');
  assert.equal(await page.getByLabel('Caller participant for Provider').inputValue(), '1');
  assert.deepEqual(await shape.locator('[data-choreography-message] text').allTextContents(), ['Booking request', 'Booking confirmed']);
  const mappings = page.locator('#call-choreography-mappings select');
  await mappings.nth(1).selectOption('0');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByText('Each called participant must map to a distinct caller participant.').waitFor();
  const rows = page.locator('#subchoreography-members .choreography-member');
  await rows.nth(1).getByRole('radio').check();
  await mappings.nth(0).selectOption('1');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  const xml = await download(page);
  assert.match(xml, /calledChoreographyRef="library:Reservation" initiatingParticipantRef="Courier"/);
  assert.match(xml, /<bpmn:innerParticipantRef>library:Buyer<\/bpmn:innerParticipantRef>\s*<bpmn:outerParticipantRef>Courier<\/bpmn:outerParticipantRef>/);
  assert.match(xml, /Retain participant contract/);
  assert.match(xml, /x="158" y="186" width="76" height="18"/);
  await addElement(page, 'choreographyTask');
  const task = page.locator('[data-bpmn-id="choreographyTask_1"]');
  await task.locator('.shape').click();
  await page.locator('[name="choreography-top"]').selectOption('@new');
  await page.locator('[name="choreography-top-name"]').fill('Auditor');
  await page.locator('[name="choreography-bottom"]').selectOption('Sender');
  await page.locator('[name="choreography-initiator"]').selectOption('top');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  const { BpmnModdle: GatewayModdle } = await import('bpmn-moddle');
  const gatewayModdle = new GatewayModdle({ bpmn: await bpmnSchemaParticipantDescriptor() });
  const taskModel = await gatewayModdle.fromXML(await download(page));
  const caller = taskModel.rootElement.rootElements.find(node => node.$type === 'bpmn:Choreography');
  const auditor = caller.participants.find(node => node.name === 'Auditor');
  await addElement(page, 'eventBasedGateway');
  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'CallReserve');
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'choreographyTask_1');
  const gatewayXml = await download(page);
  const gatewayModel = await gatewayModdle.fromXML(gatewayXml);
  assert.deepEqual(gatewayModel.warnings.map(warning => warning.message).sort(), [
    'unresolved reference <library:Buyer>',
    'unresolved reference <library:Provider>',
    'unresolved reference <library:Reservation>'
  ]);
  const gatewayCaller = gatewayModel.rootElement.rootElements.find(node => node.$type === 'bpmn:Choreography');
  const exchangeTask = gatewayCaller.flowElements.find(node => node.id === 'choreographyTask_1');
  assert.equal(exchangeTask.messageFlowRef[0].sourceRef.id, auditor.id);
  assert.equal(exchangeTask.messageFlowRef[0].targetRef.id, 'Sender');

  await shape.locator('.shape').click();
  await page.getByLabel('Choreography definition').selectOption('library:Tracking');
  await page.getByLabel('Caller participant for Requester').selectOption('0');
  await page.getByLabel('Caller participant for Tracker').selectOption('1');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByRole('status').filter({
    hasText: 'must share a sender or a receiver'
  }).waitFor();
  const afterRejectedCallEdit = await download(page);
  assert.match(afterRejectedCallEdit, /calledChoreographyRef="library:Reservation"/);
  assert.match(afterRejectedCallEdit, /<bpmn:innerParticipantRef>library:Buyer<\/bpmn:innerParticipantRef>\s*<bpmn:outerParticipantRef>Courier<\/bpmn:outerParticipantRef>/);
  assert.match(afterRejectedCallEdit, /<bpmn:innerParticipantRef>library:Provider<\/bpmn:innerParticipantRef>\s*<bpmn:outerParticipantRef>Sender<\/bpmn:outerParticipantRef>/);

  await task.locator('.shape').click();
  await page.locator('[name="choreography-top"]').selectOption(auditor.id);
  await page.locator('[name="choreography-bottom"]').selectOption('@new');
  await page.locator('[name="choreography-bottom-name"]').fill('Inspector');
  await page.locator('[name="choreography-initiator"]').selectOption('top');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByRole('status').filter({
    hasText: 'must share a sender or a receiver'
  }).waitFor();
  const afterRejectedEdit = await gatewayModdle.fromXML(await download(page));
  const unchanged = afterRejectedEdit.rootElement.rootElements.find(node => node.$type === 'bpmn:Choreography')
    .flowElements.find(node => node.id === 'choreographyTask_1');
  assert.equal(unchanged.initiatingParticipantRef.id, auditor.id);
  assert.deepEqual(unchanged.participantRef.map(node => node.id), [auditor.id, 'Sender']);

  await shape.locator('.shape').click();
  await page.getByLabel('Choreography definition').selectOption('library:Tracking');
  await page.getByLabel('Caller participant for Requester').selectOption('1');
  await page.getByLabel('Caller participant for Tracker').selectOption('0');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  assert.equal(await shape.locator('.choreography-marker').count(), 1);
  assert.equal(await shape.locator('[data-choreography-message]').count(), 0);
  assert.match(await download(page), /calledChoreographyRef="library:Tracking"/);
});

test('expand a local called choreography and exchange its scoped diagram', async t => {
  const page = await openEditor(t);
  await page.locator('#open-file').setInputFiles(path.join(__dirname, 'fixtures', 'expanded-call.bpmn'));
  const selectCall = name => page.locator('#element').selectOption({ label: `${name} (callChoreography)` });
  const toggle = page.getByLabel('Expand called choreography');
  const apply = () => page.getByRole('button', { name: 'Apply changes' }).click();
  const call = page.locator('[data-bpmn-id="Reserve"]');
  const projected = page.locator('[data-bpmn-id="CheckStock"]');
  await selectCall('Reserve stock');
  assert.equal(await projected.count(), 0);
  assert.equal(await call.locator('.choreography-marker').count(), 1);
  await toggle.check();
  await apply();
  assert.equal(await projected.locator('[data-participant-band]').count(), 2);
  assert.equal(await call.locator('.choreography-marker').count(), 0);
  const before = Number(await projected.locator('.choreography-outline').getAttribute('x'));
  await page.locator('[name="shape-x"]').fill('100');
  await apply();
  assert.equal(Number(await projected.locator('.choreography-outline').getAttribute('x')), before + 40);
  const independentPage = await page.context().newPage();
  await independentPage.goto(`${origin}/independent-choreography`);
  const visual = await independentChoreography(independentPage, await download(page), 'Reserve');
  assert.equal(visual.collapsed, false);
  await selectCall('Reserve stock again');
  await toggle.check();
  await apply();
  await page.getByRole('status').filter({ hasText: 'only once in the same BPMN diagram' }).waitFor();
  await selectCall('Reserve stock');
  await toggle.uncheck();
  await apply();
  assert.equal(await projected.count(), 0);
  const xml = await download(page);
  const { BpmnModdle } = await import('bpmn-moddle');
  const moddle = new BpmnModdle({ bpmn: await bpmnSchemaParticipantDescriptor() });
  const { rootElement, warnings } = await moddle.fromXML(xml);
  assert.deepEqual(warnings, []);
  const [caller, standalone] = rootElement.diagrams.map(diagram => diagram.plane);
  const firstView = caller.planeElement.find(shape => shape.bpmnElement?.id === 'CheckStock');
  assert.equal(firstView.bounds.x, before + 40);
  assert.equal(standalone.planeElement.find(shape => shape.id === 'CheckStockShape').bounds.x, 160);
  const copiedBand = caller.planeElement.find(shape => shape.bpmnElement?.id === 'Buyer');
  assert.equal(copiedBand.choreographyActivityShape.id, firstView.id);
  assert.equal(copiedBand.label.bounds.width, 70);
  assert.equal(caller.planeElement.find(edge => edge.bpmnElement?.id === 'CheckFirst').waypoint.length, 2);

  const { xml: independent } = await moddle.toXML(rootElement, { format: true });
  await page.locator('#open-file').setInputFiles({ name: 'expanded-call-roundtrip.bpmn', mimeType: 'application/xml', buffer: Buffer.from(independent) });
  await selectCall('Reserve stock');
  await toggle.check();
  await apply();
  assert.equal(await projected.locator('[data-participant-band]').count(), 2);
  assert.equal(Number(await projected.locator('.choreography-outline').getAttribute('x')), before + 40);
  await page.getByRole('button', { name: 'Delete element' }).click();
  await selectCall('Reserve stock again');
  await page.getByRole('button', { name: 'Delete element' }).click();
  const remaining = await moddle.fromXML(await download(page));
  assert.deepEqual(remaining.warnings, []);
  assert.equal(remaining.rootElement.diagrams[0].plane.planeElement?.length ?? 0, 0);
  assert.ok(remaining.rootElement.diagrams[1].plane.planeElement.some(shape => shape.bpmnElement?.id === 'CheckStock'));
});

test('exchange a combined choreography, pools, and mapped message route', async t => {
  const page = await openEditor(t);
  await page.locator('#new-type').selectOption('collaboration');
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  await page.getByText('Choreography in collaboration', { exact: true }).click();
  await page.getByRole('button', { name: 'Include choreography' }).click();
  for (const name of ['Sender pool', 'Carrier pool']) {
    await addElement(page, 'participant');
    await page.locator('[name="label"]').fill(name);
    await page.getByRole('button', { name: 'Apply changes' }).click();
  }
  await addElement(page, 'choreographyTask', 'choreography_1');
  const task = page.locator('[data-bpmn-id="choreographyTask_1"]');
  assert.equal(await task.locator('.choreography-participant-label').count(), 2);
  assert.equal(await task.locator('[data-choreography-message]').count(), 1);
  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'messageFlow', 'participant_1', 'participant_2');
  await connect(page, 'messageFlow', 'participant_2', 'participant_1');
  const mapping = async (inner, outer) => {
    await page.locator('#choreography-mapping-inner').selectOption(inner);
    await page.locator('#choreography-mapping-outer').selectOption(outer);
    await page.getByRole('button', { name: 'Apply mapping' }).click();
  };
  await mapping('participant_3', 'participant_1');
  await mapping('participant_4', 'participant_2');
  assert.equal(await task.locator('.choreography-participant-label').count(), 0);
  await page.locator('#choreography-mapping-kind').selectOption('message');
  await mapping('messageFlow_1', 'messageFlow_3');
  await page.getByRole('status').filter({ hasText: 'The message direction must match the mapped pools.' }).waitFor();
  await mapping('messageFlow_1', 'messageFlow_2');
  assert.equal(await task.locator('[data-choreography-message]').count(), 0);
  const edge = page.locator('[data-bpmn-id="messageFlow_2"] .edge');
  assert.equal(await edge.evaluate(line => line.points.numberOfItems), 4);
  const before = await edge.getAttribute('points');
  await task.locator('.shape').click();
  await page.locator('[name="shape-x"]').fill('210');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  assert.notEqual(await edge.getAttribute('points'), before);
  const xml = await download(page);
  const { BpmnModdle } = await import('bpmn-moddle');
  const moddle = new BpmnModdle({ bpmn: await bpmnSchemaParticipantDescriptor() });
  const { rootElement, warnings } = await moddle.fromXML(xml);
  assert.deepEqual(warnings, []);
  const collaboration = rootElement.rootElements.find(node => node.$type === 'bpmn:Collaboration');
  assert.equal(collaboration.choreographyRef[0].id, 'choreography_1');
  assert.deepEqual(collaboration.participantAssociations.map(pair => [pair.innerParticipantRef.id, pair.outerParticipantRef.id]),
    [['participant_3', 'participant_1'], ['participant_4', 'participant_2']]);
  assert.deepEqual(collaboration.messageFlowAssociations.map(pair => [pair.innerMessageFlowRef.id, pair.outerMessageFlowRef.id]),
    [['messageFlow_1', 'messageFlow_2']]);
  const { plane } = rootElement.diagrams[0];
  assert.ok(plane.planeElement.some(element => element.bpmnElement?.id === 'choreographyTask_1'));
  assert.equal(plane.planeElement.find(element => element.bpmnElement?.id === 'messageFlow_2').waypoint.length, 4);
  const independent = await moddle.toXML(rootElement, { format: true });
  await page.locator('#open-file').setInputFiles({ name: 'combined-roundtrip.bpmn', mimeType: 'application/xml', buffer: Buffer.from(independent.xml) });
  await task.locator('.shape').waitFor();
  assert.equal(await task.locator('.choreography-participant-label').count(), 0);
  assert.equal(await edge.evaluate(line => line.points.numberOfItems), 4);

  await page.locator('#open-file').setInputFiles(path.join(__dirname, 'fixtures', 'combined-choreography.bpmn'));
  await page.locator('#diagram').selectOption({ label: 'Another collaboration' });
  await page.locator('#collaboration-choreography-choice').selectOption('Delivery');
  await page.getByRole('button', { name: 'Include choreography' }).click();
  const copied = page.locator('[data-bpmn-id="AskDelivery"]');
  assert.equal(await copied.locator('[data-participant-band]').count(), 2);
  assert.equal(await copied.locator('[data-choreography-message]').count(), 1);
  const copy = await download(page);
  const parsedCopy = await moddle.fromXML(copy);
  assert.deepEqual(parsedCopy.warnings, []);
  const allDi = parsedCopy.rootElement.diagrams.flatMap(diagram => [diagram.plane, ...diagram.plane.planeElement]);
  assert.equal(new Set(allDi.map(node => node.id)).size, allDi.length);
  const attachedPlane = allDi.find(node => node.id === 'OtherPlane');
  const copiedBand = attachedPlane.planeElement.find(node => node.bpmnElement?.id === 'SenderRole');
  assert.deepEqual([copiedBand.label.bounds.x, copiedBand.label.bounds.y, copiedBand.label.bounds.width, copiedBand.label.bounds.height],
    [229, 122, 122, 18]);
  assert.notEqual(copiedBand.label.id, 'StandaloneBandLabel');
  assert.equal(copiedBand.choreographyActivityShape.bpmnElement.id, 'AskDelivery');
});

test('author expanded and collapsed sub-choreography with scoped participants and nested tasks', async t => {
  const page = await openEditor(t);
  await page.locator('#new-type').selectOption('choreography');
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  const add = async (kind, scope) => {
    await page.locator('#shape-kind').selectOption(kind);
    if (scope) await page.locator('#shape-scope').selectOption(scope);
    await page.getByRole('button', { name: 'Add element', exact: true }).click();
  };
  await add('expandedSubChoreography');
  const expanded = page.locator('[data-bpmn-id="subChoreography_1"]');
  await expanded.locator('.shape').click();
  await page.getByRole('button', { name: 'Add participant band' }).click();
  const rows = page.locator('#subchoreography-members .choreography-member');
  await rows.nth(2).locator('input[type="text"]').fill('Broker');
  await rows.nth(1).locator('input[type="radio"]').check();
  await page.getByRole('button', { name: 'Apply changes' }).click();
  assert.equal(await expanded.locator('[data-participant-band]').count(), 3);
  assert.equal(await expanded.locator('[data-participant-band="participant_2"]').getAttribute('data-initiating'), 'true');
  await add('choreographyTask', 'subChoreography_1');
  await add('choreographyTask', 'subChoreography_1');
  const next = page.locator('[data-bpmn-id="choreographyTask_2"]');
  await next.locator('.shape').click();
  await page.locator('select[name="choreography-bottom"]').selectOption('participant_3');
  await page.locator('select[name="choreography-initiator"]').selectOption('bottom');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByText('Connect elements', { exact: true }).click();
  const connect = async () => {
    await page.locator('#edge-source').selectOption({ label: 'Choreography task (choreographyTask_1)' });
    await page.locator('#edge-target').selectOption({ label: 'Choreography task (choreographyTask_2)' });
    await page.getByRole('button', { name: 'Add connection', exact: true }).click();
  };
  await connect();
  assert.match(await page.getByRole('status').textContent(), /next initiator must participate/);
  await next.locator('.shape').click();
  await page.locator('select[name="choreography-initiator"]').selectOption('top');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await connect();
  assert.equal(await page.locator('[data-bpmn-id="sequenceFlow_1"]').count(), 1);
  await add('collapsedSubChoreography', 'Choreography_1');
  const collapsed = page.locator('[data-bpmn-id="subChoreography_2"]');
  assert.equal(await collapsed.locator('.choreography-marker').count(), 1);
  await collapsed.locator('.shape').click();
  await page.getByLabel('Expand in this diagram').check();
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await add('choreographyTask', 'subChoreography_2');
  assert.equal(await page.locator('[data-bpmn-id="choreographyTask_3"]').count(), 1);
  await page.locator('#element').selectOption({ label: 'Collapsed sub-choreography (subChoreography)' });
  await page.getByLabel('Expand in this diagram').uncheck();
  await page.getByRole('button', { name: 'Apply changes' }).click();
  assert.equal(await page.locator('[data-bpmn-id="choreographyTask_3"]').count(), 0);
  const xml = await download(page);
  assert.match(xml, /bpmnElement="subChoreography_2"/);
  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent-choreography`);
  const reference = await independentChoreography(independent, xml, 'subChoreography_1');
  assert.equal(reference.collapsed, false);
  assert.deepEqual(reference.bands.map(band => band.slice(0, 2)),
    [['participant_1', 'top_non_initiating'], ['participant_2', 'middle_initiating'], ['participant_3', 'bottom_non_initiating']]);
  assert.deepEqual(reference.nested, ['choreographyTask_1', 'choreographyTask_2']);
  const collapsedView = await independentChoreography(independent, reference.exported, 'subChoreography_2');
  assert.equal(collapsedView.collapsed, true);
  await page.locator('#open-file').setInputFiles({
    name: 'independent-sub-choreography.bpmn', mimeType: 'application/xml', buffer: Buffer.from(reference.exported)
  });
  await page.locator('#element').selectOption({ label: 'Collapsed sub-choreography (subChoreography)' });
  assert.equal(await page.locator('[data-bpmn-id="choreographyTask_3"]').count(), 0);
  await page.getByLabel('Expand in this diagram').check();
  await page.getByRole('button', { name: 'Apply changes' }).click();
  assert.equal(await page.locator('[data-bpmn-id="choreographyTask_3"]').count(), 1);
  await page.getByRole('button', { name: 'Delete element', exact: true }).click();
  const removed = await download(page);
  assert.doesNotMatch(removed, /id="subChoreography_2"|id="choreographyTask_3"/);
  assert.match(removed, /id="subChoreography_1"/);
  assert.match(removed, /id="choreographyTask_1"/);
  const bands = await page.evaluate(xml => {
    const model = new DOMParser().parseFromString(xml, 'application/xml');
    return [...model.querySelectorAll('[choreographyActivityShape]')].every(band =>
      model.querySelector(`[id="${band.getAttribute('choreographyActivityShape')}"]`));
  }, removed);
  assert.ok(bands);
});

async function clickFlow(page, id) {
  const coordinates = await page.locator(`[data-bpmn-id="${id}"] .edge-hit`).evaluate(line => {
    const first = line.points.getItem(0);
    const second = line.points.getItem(1);
    const center = new DOMPoint((first.x + second.x) / 2, (first.y + second.y) / 2);
    const { x, y } = center.matrixTransform(line.getScreenCTM());
    return { x, y };
  });
  await page.mouse.click(coordinates.x, coordinates.y);
}

const startId = '_93c466ab-b271-4376-a427-f4c353d55ce8';
const routeId = '_e16564d7-0c4c-413e-95f6-f668a3f851fb';

async function inspectIndependent(page, xml) {
  return page.evaluate(async ({ xml, startId, routeId }) => {
    const viewer = new window.BpmnJS({ container: '#viewer' });
    try {
      const { warnings } = await viewer.importXML(xml);
      viewer.get('canvas').zoom('fit-viewport');
      const registry = viewer.get('elementRegistry');
      const start = registry.get(startId);
      const edge = registry.get(routeId);
      const label = registry.get(`${startId}_label`);
      const diLabel = viewer.getDefinitions().diagrams[0].plane.planeElement.find(
        element => element.bpmnElement?.id === startId)?.label?.bounds;
      const renderedLabel = registry.getGraphics(label).querySelector('text').textContent;
      const { xml: exported } = await viewer.saveXML({ format: true });
      return {
        warnings: warnings.map(warning => warning.message),
        label: start.businessObject.name, renderedLabel,
        bounds: [start.x, start.y, start.width, start.height],
        labelBounds: diLabel ? [diLabel.x, diLabel.y, diLabel.width, diLabel.height] : null,
        waypoints: edge.waypoints.map(({ x, y }) => [x, y]),
        sequence: [edge.source.id, edge.target.id],
        startOutline: !!registry.getGraphics(start).querySelector('circle'),
        visibleWatermark: !!document.querySelector('.bjs-powered-by')?.getClientRects().length,
        exported
      };
    } finally {
      viewer.destroy();
    }
  }, { xml, startId, routeId });
}

test('MIWG A.1.0 labels, bounds, and a route round-trip between two Chromium renderers', async t => {
  const fixture = path.join(__dirname, 'fixtures', 'A.1.0.bpmn');
  const page = await openEditor(t);
  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent`);
  const original = await inspectIndependent(independent, await fs.readFile(fixture, 'utf8'));
  assert.deepEqual(original.warnings, ['unsupported document encoding <ISO-8859-1>, falling back to UTF-8']);
  assert.equal(original.renderedLabel, 'Start Event');
  assert.deepEqual(original.bounds, [186, 336, 30, 30]);
  assert.deepEqual(original.waypoints, [[216, 351], [234, 351], [258, 351]]);
  assert.ok(original.startOutline);
  assert.ok(original.visibleWatermark);

  await page.locator('#open-file').setInputFiles(fixture);
  const start = page.locator(`[data-bpmn-id="${startId}"]`);
  await start.locator('.shape').click();
  assert.equal(await start.locator('.label').textContent(), 'Start Event');
  const label = page.locator('input[name="label"]');
  assert.equal(await label.inputValue(), 'Start Event');
  assert.equal(await page.locator('[name="label-x"]').inputValue(), '153.67766754457273');
  assert.equal(await page.locator('[name="label-width"]').inputValue(), '94.93333333333335');
  await label.fill('Accept request & notify');
  await page.locator('[name="shape-x"]').fill('190');
  await page.locator('[name="label-y"]').fill('382');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  assert.equal(await start.locator('.shape').getAttribute('cx'), '205');
  assert.equal(await start.locator('.label').textContent(), 'Accept request & notify');

  const route = page.locator(`[data-bpmn-id="${routeId}"]`);
  await clickFlow(page, routeId);
  assert.equal(await page.getByLabel('Point 1 X').inputValue(), '220');
  await page.getByLabel('Point 2 Y').fill('365');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  assert.equal(await route.locator('.edge').getAttribute('points'), '220,351 234,365 258,351');
  await route.locator('.waypoint-handle').hover();
  const handle = await route.locator('.waypoint-handle').boundingBox();
  const handleX = handle.x + handle.width / 2;
  const handleY = handle.y + handle.height / 2;
  await page.mouse.move(handleX, handleY);
  await page.mouse.down();
  await page.mouse.move(handleX + 15, handleY + 9, { steps: 3 });
  await page.mouse.up();
  const bend = [Number(await page.getByLabel('Point 2 X').inputValue()), Number(await page.getByLabel('Point 2 Y').inputValue())];
  assert.ok(bend[0] > 234 && bend[1] > 365);

  const edited = await download(page);
  assert.match(edited, /Accept request &amp; notify/);
  const result = await inspectIndependent(independent, edited);
  assert.deepEqual(result.warnings, []);
  assert.equal(result.label, 'Accept request & notify');
  assert.equal(result.renderedLabel, 'Accept request & notify');
  assert.deepEqual(result.bounds, [190, 336, 30, 30]);
  assert.deepEqual(result.labelBounds, [153.67766754457273, 382, 94.93333333333335, 12.804751171875008]);
  assert.deepEqual(result.waypoints, [[220, 351], bend, [258, 351]]);
  assert.deepEqual(result.sequence, original.sequence);

  await page.locator('#open-file').setInputFiles({
    name: 'independent-export.bpmn', mimeType: 'application/xml', buffer: Buffer.from(result.exported)
  });
  await page.locator('#document option:checked').filter({ hasText: 'independent-export.bpmn' }).waitFor({ state: 'attached' });
  assert.equal(await start.locator('.label').textContent(), 'Accept request & notify');
  assert.equal(await route.locator('.edge').getAttribute('points'), `220,351 ${bend.join(',')} 258,351`);
});

test('author Call Activities for generic and specialized imported global tasks and Process targets', async t => {
  const page = await openEditor(t, true);
  const fixtures = path.resolve(__dirname, '../fixtures/call-target');
  await page.locator('#open-folder').setInputFiles(fixtures);
  await page.getByRole('status').filter({ hasText: 'caller.bpmn' }).waitFor();
  assert.equal(await page.locator('#document').inputValue(), 'caller.bpmn');

  await addElement(page, 'callActivity', 'caller');
  await page.locator('[name="called-element"]').fill('review:missingTask');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByRole('status').filter({ hasText: 'process or global task ID or QName from the bundle' }).waitFor();
  await page.locator('[name="called-element"]').fill('review:reviewTask');
  await page.getByRole('button', { name: 'Apply changes' }).click();

  const importedCalls = [
    ['callActivity_2', 'review:manualTask'],
    ['callActivity_3', 'review:businessRuleTask'],
    ['callActivity_4', 'review:scriptTask'],
    ['callActivity_5', 'review:reviewProcess'],
    ['callActivity_6', 'review:genericTask']
  ];
  for (const [id, target] of importedCalls) {
    await addElement(page, 'callActivity', 'caller');
    await page.locator('[name="called-element"]').fill(target);
    await page.getByRole('button', { name: 'Apply changes' }).click();
    assert.ok(await page.locator(`[data-bpmn-id="${id}"]`).count(), `missing call activity ${id}`);
  }

  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'sequenceFlow', 'start', 'callActivity_1');
  await connect(page, 'sequenceFlow', 'callActivity_1', 'callActivity_2');
  await connect(page, 'sequenceFlow', 'callActivity_2', 'callActivity_3');
  await connect(page, 'sequenceFlow', 'callActivity_3', 'callActivity_4');
  await connect(page, 'sequenceFlow', 'callActivity_4', 'callActivity_5');
  await connect(page, 'sequenceFlow', 'callActivity_5', 'callActivity_6');
  await connect(page, 'sequenceFlow', 'callActivity_6', 'end');
  await page.getByRole('button', { name: 'Export folder' }).click();
  await page.getByRole('status').filter({ hasText: 'Exported 2 BPMN documents.' }).waitFor();

  const exported = await page.evaluate(async () => {
    const root = await navigator.storage.getDirectory();
    const library = await root.getDirectoryHandle('library');
    const read = async (directory, name) => (await (await directory.getFileHandle(name)).getFile()).text();
    return {
      caller: await read(root, 'caller.bpmn'),
      library: await read(library, 'tasks.bpmn')
    };
  });
  assert.match(exported.caller, /calledElement="review:reviewTask"/);
  assert.match(exported.caller, /calledElement="review:manualTask"/);
  assert.match(exported.caller, /calledElement="review:businessRuleTask"/);
  assert.match(exported.caller, /calledElement="review:scriptTask"/);
  assert.match(exported.caller, /calledElement="review:reviewProcess"/);
  assert.match(exported.caller, /calledElement="review:genericTask"/);
  assert.match(exported.caller, /location="library\/tasks.bpmn"/);
  assert.equal(exported.library, await fs.readFile(path.join(fixtures, 'library', 'tasks.bpmn'), 'utf8'));

  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent`);
  const evidence = await independent.evaluate(async xml => {
    const viewer = new window.BpmnJS({ container: '#viewer' });
    try {
      const { warnings } = await viewer.importXML(xml);
      const process = viewer.getDefinitions().rootElements.find(element => element.$type === 'bpmn:Process');
      const calls = process.flowElements.filter(element => element.$type === 'bpmn:CallActivity')
        .map(element => [element.id, element.calledElement]);
      const reopened = await viewer.saveXML();
      return { warnings: warnings.map(warning => warning.message), calls, xml: reopened.xml };
    } finally { viewer.destroy(); }
  }, exported.caller);
  assert.deepEqual(evidence.calls, [
    ['callActivity_1', 'review:reviewTask'],
    ['callActivity_2', 'review:manualTask'],
    ['callActivity_3', 'review:businessRuleTask'],
    ['callActivity_4', 'review:scriptTask'],
    ['callActivity_5', 'review:reviewProcess'],
    ['callActivity_6', 'review:genericTask']
  ]);
  assert.match(evidence.xml, /calledElement="review:reviewTask"/);
  assert.match(evidence.xml, /calledElement="review:manualTask"/);
  assert.match(evidence.xml, /calledElement="review:businessRuleTask"/);
  assert.match(evidence.xml, /calledElement="review:scriptTask"/);
  assert.match(evidence.xml, /calledElement="review:reviewProcess"/);
  assert.match(evidence.xml, /calledElement="review:genericTask"/);
  assert.equal(evidence.warnings.some(warning => /reviewTask|manualTask|businessRuleTask|scriptTask|reviewProcess|genericTask/.test(warning)), false);
  await independent.close();
});

test('reject ambiguous imported Call Activity QNames without partially editing the activity', async t => {
  const page = await openEditor(t, true);
  const fixture = path.join(__dirname, 'fixtures', 'ambiguous-call-target');
  await page.locator('#open-folder').setInputFiles(fixture);
  await page.getByRole('status').filter({ hasText: 'caller.bpmn' }).waitFor();
  await addElement(page, 'callActivity', 'caller');
  await page.locator('[name="called-element"]').fill('review:uniqueTask');
  await page.locator('[name="label"]').fill('Original call');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByRole('status').filter({ hasText: 'Edited caller.bpmn.' }).waitFor();

  await page.locator('[data-bpmn-id="callActivity_1"]').press('Enter');
  await page.locator('[name="called-element"]').fill('review:duplicateTask');
  await page.locator('[name="label"]').fill('Should not be applied');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByRole('status').filter({ hasText: 'process or global task ID or QName from the bundle' }).waitFor();

  await page.getByRole('button', { name: 'Export folder' }).click();
  await page.getByRole('status').filter({ hasText: 'Exported 3 BPMN documents.' }).waitFor();
  const caller = await page.evaluate(async () => {
    const root = await navigator.storage.getDirectory();
    return (await (await root.getFileHandle('caller.bpmn')).getFile()).text();
  });
  assert.match(caller, /calledElement="review:uniqueTask"/);
  assert.match(caller, /name="Original call"/);
  assert.doesNotMatch(caller, /duplicateTask|Should not be applied/);
});

test('importing and exporting a folder preserves local BPMN imports, notation, and opaque XML', async t => {
  const page = await openEditor(t, true);
  const fixtures = path.resolve(__dirname, '../fixtures/document');
  await page.locator('#open-folder').setInputFiles(fixtures);
  await page.getByRole('status').filter({ hasText: 'order.bpmn' }).waitFor();
  const selector = page.locator('#document');
  assert.equal(await selector.inputValue(), 'order.bpmn');
  const call = page.locator('[data-bpmn-id="reviewOrder"]');
  await call.locator('.shape').click();
  assert.equal(await call.locator('.shape').getAttribute('class'), 'shape call-activity');
  await page.locator('[name="called-element"]').fill('review:missingReview');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByRole('status').filter({ hasText: 'process or global task ID or QName from the bundle' }).waitFor();
  await page.locator('[name="called-element"]').fill('review:reviewRequest');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.locator('[name="label"]').fill('Review from folder');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await clickFlow(page, 'release');
  await page.getByRole('button', { name: 'Add bend' }).click();
  await page.getByLabel('Point 2 Y').fill('100');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.evaluate(() => {
    const prototype = FileSystemFileHandle.prototype;
    const createWritable = prototype.createWritable;
    prototype.createWritable = function (...args) {
      if (this.name === 'review.bpmn') {
        prototype.createWritable = createWritable;
        throw new DOMException('Test destination write failure', 'QuotaExceededError');
      }
      return createWritable.apply(this, args);
    };
  });
  await page.getByRole('button', { name: 'Export folder' }).click();
  await page.getByRole('status').filter({ hasText: 'Test destination write failure' }).waitFor();
  const leftovers = await page.evaluate(async () => {
    const root = await navigator.storage.getDirectory();
    const names = [];
    for await (const name of root.keys()) names.push(name);
    return names;
  });
  assert.deepEqual(leftovers, []);
  await page.getByRole('button', { name: 'Export folder' }).click();
  await page.getByRole('status').filter({ hasText: 'Exported 4 BPMN documents.' }).waitFor();
  const exported = await page.evaluate(async () => {
    const root = await navigator.storage.getDirectory();
    const library = await root.getDirectoryHandle('library');
    const read = async (directory, name) => (await (await directory.getFileHandle(name)).getFile()).text();
    return {
      order: await read(root, 'order.bpmn'),
      imported: await read(library, 'review.bpmn'),
      required: await read(root, 'required-extension.bpmn')
    };
  });
  assert.match(exported.order, /calledElement="review:reviewRequest"/);
  assert.match(exported.order, /location="library\/review.bpmn"/);
  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent`);
  const sourceOrder = await fs.readFile(path.join(fixtures, 'order.bpmn'), 'utf8');
  const callInterchange = await independent.evaluate(async ({ source, output }) => {
    const inspect = async xml => {
      const viewer = new window.BpmnJS({ container: '#viewer' });
      try {
        const { warnings } = await viewer.importXML(xml);
        const process = viewer.getDefinitions().rootElements.find(element => element.$type === 'bpmn:Process');
        const activity = process.flowElements.find(element => element.id === 'reviewOrder');
        const reopened = await viewer.saveXML();
        return { warnings: warnings.map(warning => warning.message), calledElement: activity.calledElement, xml: reopened.xml };
      } finally { viewer.destroy(); }
    };
    return { baseline: await inspect(source), imported: await inspect(output) };
  }, { source: sourceOrder, output: exported.order });
  assert.deepEqual(callInterchange.imported.warnings, callInterchange.baseline.warnings);
  assert.equal(callInterchange.imported.warnings.some(warning => /calledElement|reviewRequest/i.test(warning)), false);
  assert.equal(callInterchange.imported.calledElement, 'review:reviewRequest');
  assert.match(callInterchange.imported.xml, /calledElement="review:reviewRequest"/);
  await independent.close();
  assert.match(exported.order, /notes:audience="operators"/);
  assert.match(exported.order, /bpmnElement="local:reviewOrder"/);
  assert.match(exported.order, /<di:waypoint x="255" y="100"\/>/);
  assert.match(exported.order, /name="Review from folder"/);
  assert.equal(exported.imported, await fs.readFile(path.join(fixtures, 'library', 'review.bpmn'), 'utf8'));
  assert.equal(exported.required, await fs.readFile(path.join(fixtures, 'required-extension.bpmn'), 'utf8'));
  await page.getByRole('button', { name: 'Export folder' }).click();
  await page.getByRole('status').filter({ hasText: 'Choose an empty export folder' }).waitFor();
  await selector.selectOption('library/review.bpmn');
  await page.getByRole('status').filter({ hasText: 'no supported diagram elements' }).waitFor();
  await selector.selectOption('order.bpmn');
  assert.equal(await call.locator('.label').textContent(), 'Review from folder');
});

async function addElement(page, type, scope) {
  await page.locator('#shape-kind').selectOption(type);
  if (scope) await page.locator('#shape-scope').selectOption(scope);
  await page.getByRole('button', { name: 'Add element', exact: true }).click();
}

async function connect(page, type, source, target) {
  const panel = page.locator('details').filter({ hasText: 'Connect elements' });
  if (!(await panel.evaluate(details => details.open))) await panel.locator('summary').click();
  await page.locator('#edge-kind').selectOption(type);
  for (const [side, id] of [['source', source], ['target', target]]) {
    const select = page.locator(`#edge-${side}`);
    const value = await select.locator('option').evaluateAll((choices, key) =>
      choices.find(option => option.textContent.endsWith(`(${key})`))?.value, id);
    assert.ok(value, `Diagram shape ${id} is missing`);
    await select.selectOption(value);
  }
  await page.getByRole('button', { name: 'Add connection', exact: true }).click();
}

test('author a collaboration, enforce flow constraints and exchange it with an independent BPMN tool', async t => {
  const page = await openEditor(t);
  await page.locator('#new-type').selectOption('collaboration');
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  for (const name of ['Buyer', 'Supplier']) {
    await addElement(page, 'participant');
    await page.locator('[name="label"]').fill(name);
    await page.locator('[name="process"]').selectOption('?new');
    await page.getByRole('button', { name: 'Apply changes' }).click();
  }
  await addElement(page, 'participant');
  await page.locator('[name="label"]').fill('Carrier');
  await page.getByRole('button', { name: 'Apply changes' }).click();

  await addElement(page, 'startEvent', 'Process_1');
  await addElement(page, 'userTask', 'Process_1');
  await page.locator('[name="label"]').fill('Send purchase order');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await addElement(page, 'endEvent', 'Process_1');
  await addElement(page, 'serviceTask', 'Process_2');
  await page.locator('[name="label"]').fill('Accept order');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  const authoredEndOutline = await page.locator('[data-bpmn-id="endEvent_1"] .shape').evaluate(shape => ({
    type: shape.tagName.toLowerCase(), strokeWidth: getComputedStyle(shape).strokeWidth, fill: getComputedStyle(shape).fill
  }));
  await addElement(page, 'parallelGateway', 'Process_2');
  await addElement(page, 'task', 'Process_2');
  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'sequenceFlow', 'startEvent_1', 'userTask_1');
  await connect(page, 'sequenceFlow', 'userTask_1', 'endEvent_1');
  await connect(page, 'sequenceFlow', 'task_1', 'parallelGateway_1');
  await connect(page, 'sequenceFlow', 'userTask_1', 'serviceTask_1');
  await page.getByRole('status').filter({ hasText: 'within one process' }).waitFor();
  await connect(page, 'sequenceFlow', 'endEvent_1', 'userTask_1');
  await page.getByRole('status').filter({ hasText: 'cannot leave an end event' }).waitFor();
  await connect(page, 'messageFlow', 'participant_1', 'userTask_1');
  await page.getByRole('status').filter({ hasText: 'must join separate pools' }).waitFor();
  await connect(page, 'messageFlow', 'userTask_1', 'serviceTask_1');
  await page.locator('[name="label"]').fill('Purchase order');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await connect(page, 'messageFlow', 'participant_2', 'participant_3');
  assert.equal(await page.locator('.message-flow').count(), 2);
  assert.ok(await page.locator('[data-bpmn-id="parallelGateway_1"] .symbol').count());

  await page.locator('[data-bpmn-id="task_1"] .shape').click();
  await page.getByRole('button', { name: 'Delete element' }).click();
  assert.equal(await page.locator('[data-bpmn-id="task_1"],[data-bpmn-id="sequenceFlow_3"]').count(), 0);
  await addElement(page, 'serviceTask', 'Process_2');
  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'sequenceFlow', 'parallelGateway_1', 'serviceTask_1');
  await connect(page, 'sequenceFlow', 'parallelGateway_1', 'serviceTask_2');

  const xml = await download(page);
  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent`);
  const verified = await independent.evaluate(async xml => {
    const viewer = new window.BpmnJS({ container: '#viewer' });
    try {
      const { warnings } = await viewer.importXML(xml);
      const definitions = viewer.getDefinitions();
      const collaboration = definitions.rootElements.find(element => element.$type === 'bpmn:Collaboration');
      const registry = viewer.get('elementRegistry');
      const flow = registry.get('messageFlow_1');
      const endEvent = registry.get('endEvent_1');
      const endGraphic = registry.getGraphics(endEvent);
      const endCircle = endGraphic.querySelector('circle');
      return {
        warnings: warnings.map(warning => warning.message),
        endEvent: {
          type: endEvent.businessObject.$type,
          eventDefinitions: endEvent.businessObject.eventDefinitions?.length ?? 0,
          circleCount: endGraphic.querySelectorAll('circle').length,
          strokeWidth: endCircle ? getComputedStyle(endCircle).strokeWidth : null,
          fill: endCircle ? getComputedStyle(endCircle).fill : null
        },
        pools: collaboration.participants.map(participant => [participant.name, participant.processRef?.id ?? null]),
        sequenceFlows: definitions.rootElements.filter(element => element.$type === 'bpmn:Process').map(process =>
          process.flowElements.filter(element => element.$type === 'bpmn:SequenceFlow')
            .map(element => [element.sourceRef.id, element.targetRef.id])),
        messageFlows: collaboration.messageFlows.map(element => [element.sourceRef.id, element.targetRef.id, element.name ?? null]),
        marker: registry.getGraphics(flow).querySelector('path').getAttribute('style'),
        gatewayRendered: !!registry.getGraphics('parallelGateway_1').querySelector('polygon'),
        exported: (await viewer.saveXML()).xml
      };
    } finally { viewer.destroy(); }
  }, xml);
  assert.deepEqual(verified.warnings, []);
  assert.equal(authoredEndOutline.type, 'ellipse');
  assert.equal(authoredEndOutline.strokeWidth, '4px');
  assert.equal(verified.endEvent.type, 'bpmn:EndEvent');
  assert.equal(verified.endEvent.eventDefinitions, 0);
  assert.equal(verified.endEvent.circleCount, 1);
  assert.equal(verified.endEvent.strokeWidth, authoredEndOutline.strokeWidth);
  assert.equal(verified.endEvent.fill, authoredEndOutline.fill);
  assert.deepEqual(verified.pools, [['Buyer', 'Process_1'], ['Supplier', 'Process_2'], ['Carrier', null]]);
  assert.deepEqual(verified.sequenceFlows, [
    [['startEvent_1', 'userTask_1'], ['userTask_1', 'endEvent_1']],
    [['parallelGateway_1', 'serviceTask_1'], ['parallelGateway_1', 'serviceTask_2']]
  ]);
  assert.deepEqual(verified.messageFlows, [['userTask_1', 'serviceTask_1', 'Purchase order'], ['participant_2', 'participant_3', null]]);
  assert.match(verified.marker, /stroke-dasharray/);
  assert.ok(verified.gatewayRendered);
  await page.locator('#open-file').setInputFiles({
    name: 'independent-collaboration.bpmn', mimeType: 'application/xml', buffer: Buffer.from(verified.exported)
  });
  await page.locator('#document option:checked').filter({ hasText: 'independent-collaboration.bpmn' }).waitFor({ state: 'attached' });
  assert.equal(await page.locator('.pool').count(), 3);
  assert.equal(await page.locator('.message-flow').count(), 2);
  assert.equal(await page.locator('[data-bpmn-id="messageFlow_1"] .label').textContent(), 'Purchase order');
});

test('exchange nested subprocess diagrams, call targets and text associations', async t => {
  const page = await openEditor(t);
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  await addElement(page, 'expandedSubProcess', 'Process_1');
  await addElement(page, 'startEvent', 'subProcess_1');
  await addElement(page, 'serviceTask', 'subProcess_1');
  await addElement(page, 'endEvent', 'subProcess_1');
  await addElement(page, 'collapsedSubProcess', 'Process_1');
  await addElement(page, 'exclusiveGateway', 'Process_1');
  await page.locator('[name="exclusive-marker"]').check();
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await addElement(page, 'callActivity', 'Process_1');
  await page.locator('[name="called-element"]').fill('missing');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByRole('status').filter({ hasText: 'ID or QName from the bundle' }).waitFor();
  await page.locator('[name="called-element"]').fill('Process_1');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await addElement(page, 'textAnnotation', 'Process_1');
  await page.locator('[name="annotation"]').fill('Verify the order\nKeep the review record');
  await page.getByRole('button', { name: 'Apply changes' }).click();

  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'sequenceFlow', 'startEvent_1', 'serviceTask_1');
  await connect(page, 'sequenceFlow', 'serviceTask_1', 'endEvent_1');
  await connect(page, 'sequenceFlow', 'serviceTask_1', 'callActivity_1');
  await page.getByRole('status').filter({ hasText: 'within one process or subprocess' }).waitFor();
  await connect(page, 'sequenceFlow', 'callActivity_1', 'serviceTask_1');
  await page.getByRole('status').filter({ hasText: 'within one process or subprocess' }).waitFor();
  await connect(page, 'sequenceFlow', 'serviceTask_1', 'startEvent_1');
  await page.getByRole('status').filter({ hasText: 'cannot leave an end event or enter a start or boundary event' }).waitFor();
  await connect(page, 'sequenceFlow', 'endEvent_1', 'serviceTask_1');
  await page.getByRole('status').filter({ hasText: 'cannot leave an end event or enter a start or boundary event' }).waitFor();
  await connect(page, 'association', 'textAnnotation_1', 'callActivity_1');
  await page.locator('[name="association-direction"]').selectOption('Both');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  assert.equal(await page.locator('.association.two-way').count(), 1);
  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'sequenceFlow', 'subProcess_2', 'exclusiveGateway_1');
  await connect(page, 'sequenceFlow', 'exclusiveGateway_1', 'callActivity_1');
  await connect(page, 'sequenceFlow', 'exclusiveGateway_1', 'subProcess_1');
  await page.locator('#diagram').selectOption({ label: 'Collapsed subprocess' });
  await addElement(page, 'startEvent', 'subProcess_2');
  await addElement(page, 'task', 'subProcess_2');
  await addElement(page, 'endEvent', 'subProcess_2');
  await connect(page, 'sequenceFlow', 'startEvent_2', 'task_1');
  await connect(page, 'sequenceFlow', 'task_1', 'endEvent_2');
  assert.equal(await page.locator('[data-bpmn-id="task_1"], [data-bpmn-id="startEvent_2"], [data-bpmn-id="endEvent_2"]').count(), 3);
  await page.locator('#diagram').selectOption('0');
  assert.equal(await page.locator('[data-bpmn-id="task_1"]').count(), 0);
  await page.locator('[data-bpmn-id="subProcess_2"]').press('Enter');
  await page.locator('[name="subprocess-expanded"]').check();
  await page.getByRole('button', { name: 'Apply changes' }).click();
  assert.equal(await page.locator('[data-bpmn-id="task_1"]').count(), 1);
  const expandedXml = await download(page);
  const expandedIndependent = await page.context().newPage();
  await expandedIndependent.goto(`${origin}/independent`);
  const expandedEvidence = await expandedIndependent.evaluate(async xml => {
    const viewer = new window.BpmnJS({ container: '#viewer' });
    try {
      const { warnings } = await viewer.importXML(xml);
      const definitions = viewer.getDefinitions();
      const subprocess = definitions.rootElements[0].flowElements.find(element => element.id === 'subProcess_2');
      const shape = definitions.diagrams[0].plane.planeElement.find(element => element.bpmnElement === subprocess);
      return {
        warnings: warnings.map(warning => warning.message),
        expanded: shape.isExpanded,
        dimensions: [shape.bounds.width, shape.bounds.height],
        parentPlaneChildren: ['startEvent_2', 'task_1', 'endEvent_2'].map(id =>
          definitions.diagrams[0].plane.planeElement.some(element => element.bpmnElement.id === id)),
        nestedPlaneChildren: ['startEvent_2', 'task_1', 'endEvent_2'].map(id =>
          definitions.diagrams[1].plane.planeElement.some(element => element.bpmnElement.id === id)),
        innerFlows: definitions.diagrams[0].plane.planeElement.filter(element => element.$type === 'bpmndi:BPMNEdge')
          .map(element => [element.bpmnElement.sourceRef.id, element.bpmnElement.targetRef.id])
          .filter(([source, target]) => ['startEvent_2', 'task_1', 'endEvent_2'].includes(source) &&
            ['startEvent_2', 'task_1', 'endEvent_2'].includes(target))
      };
    } finally { viewer.destroy(); }
  }, expandedXml);
  assert.deepEqual(expandedEvidence.warnings, []);
  assert.equal(expandedEvidence.expanded, true);
  assert.ok(expandedEvidence.dimensions[0] >= 440 && expandedEvidence.dimensions[1] >= 184);
  assert.deepEqual(expandedEvidence.parentPlaneChildren, [true, true, true]);
  assert.deepEqual(expandedEvidence.nestedPlaneChildren, [false, false, false]);
  assert.deepEqual(expandedEvidence.innerFlows, [['startEvent_2', 'task_1'], ['task_1', 'endEvent_2']]);
  await page.locator('[data-bpmn-id="subProcess_2"]').press('Enter');
  await page.locator('[name="subprocess-expanded"]').uncheck();
  await page.getByRole('button', { name: 'Apply changes' }).click();
  assert.equal(await page.locator('[data-bpmn-id="task_1"], [data-bpmn-id="startEvent_2"], [data-bpmn-id="endEvent_2"]').count(), 0);
  await page.locator('#diagram').selectOption('1');
  assert.equal(await page.locator('[data-bpmn-id="task_1"], [data-bpmn-id="startEvent_2"], [data-bpmn-id="endEvent_2"]').count(), 3);
  await page.locator('#diagram').selectOption('0');

  const xml = await download(page);
  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent`);
  const evidence = await independent.evaluate(async xml => {
    const viewer = new window.BpmnJS({ container: '#viewer' });
    try {
      const { warnings } = await viewer.importXML(xml);
      const definitions = viewer.getDefinitions();
      const process = definitions.rootElements[0];
      const expanded = process.flowElements.find(element => element.id === 'subProcess_1');
      const collapsed = process.flowElements.find(element => element.id === 'subProcess_2');
      const activity = process.flowElements.find(element => element.$type === 'bpmn:CallActivity');
      const annotation = process.artifacts.find(element => element.$type === 'bpmn:TextAnnotation');
      const association = process.artifacts.find(element => element.$type === 'bpmn:Association');
      const shapes = definitions.diagrams[0].plane.planeElement;
      return {
        warnings: warnings.map(warning => warning.message),
        children: [expanded.flowElements.map(element => element.id), collapsed.flowElements.map(element => element.id)],
        expandedValues: [expanded, collapsed].map(element => shapes.find(shape => shape.bpmnElement === element).isExpanded ?? false),
        gatewayMarker: shapes.find(shape => shape.bpmnElement.id === 'exclusiveGateway_1').isMarkerVisible,
        calledElement: activity.calledElement,
        annotation: annotation.text,
        association: [association.sourceRef.id, association.targetRef.id, association.associationDirection],
        collapsedPlane: definitions.diagrams[1].plane.bpmnElement.id,
        exported: (await viewer.saveXML()).xml
      };
    } finally { viewer.destroy(); }
  }, xml);
  assert.deepEqual(evidence.warnings, []);
  assert.deepEqual(evidence.expandedValues, [true, false]);
  assert.equal(evidence.gatewayMarker, true);
  assert.deepEqual(evidence.children, [
    ['startEvent_1', 'serviceTask_1', 'endEvent_1', 'sequenceFlow_1', 'sequenceFlow_2'],
    ['startEvent_2', 'task_1', 'endEvent_2', 'sequenceFlow_6', 'sequenceFlow_7']
  ]);
  assert.equal(evidence.calledElement, 'Process_1');
  assert.equal(evidence.annotation, 'Verify the order\nKeep the review record');
  assert.deepEqual(evidence.association, ['textAnnotation_1', 'callActivity_1', 'Both']);
  assert.equal(evidence.collapsedPlane, 'subProcess_2');

  await page.locator('#open-file').setInputFiles({
    name: 'compound-export.bpmn', mimeType: 'application/xml', buffer: Buffer.from(evidence.exported)
  });
  await page.locator('#document option:checked').filter({ hasText: 'compound-export.bpmn' }).waitFor({ state: 'attached' });
  assert.equal(await page.locator('.subprocess').count(), 1);
  assert.equal(await page.locator('.association.two-way').count(), 1);
  await page.locator('#diagram').selectOption('1');
  assert.equal(await page.locator('[data-bpmn-id="task_1"] .label').textContent(), 'Task');
});

test('expand a nested collapsed subprocess within expanded ancestor bounds', async t => {
  const page = await openEditor(t);
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  await addElement(page, 'expandedSubProcess', 'Process_1');
  await addElement(page, 'collapsedSubProcess', 'subProcess_1');
  await page.locator('#diagram').selectOption({ label: 'Collapsed subprocess' });
  await addElement(page, 'task', 'subProcess_2');
  await page.locator('#diagram').selectOption('0');
  await page.locator('[data-bpmn-id="task_1"]').waitFor({ state: 'detached' });
  await page.locator('[data-bpmn-id="subProcess_2"]').press('Enter');
  await page.locator('[name="subprocess-expanded"]').check();
  await page.getByRole('button', { name: 'Apply changes' }).click();
  assert.equal(await page.locator('[data-bpmn-id="task_1"]').count(), 1);
  const expandedXml = await download(page);
  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent`);
  const evidence = await independent.evaluate(async xml => {
    const viewer = new window.BpmnJS({ container: '#viewer' });
    try {
      const { warnings } = await viewer.importXML(xml);
      const definitions = viewer.getDefinitions();
      const process = definitions.rootElements[0];
      const outer = process.flowElements.find(element => element.id === 'subProcess_1');
      const inner = outer.flowElements.find(element => element.id === 'subProcess_2');
      const plane = definitions.diagrams[0].plane.planeElement;
      const shape = model => plane.find(element => element.bpmnElement === model);
      const outerBounds = shape(outer).bounds;
      const innerBounds = shape(inner).bounds;
      return {
        warnings: warnings.map(warning => warning.message),
        expanded: [shape(outer).isExpanded, shape(inner).isExpanded],
        contained: innerBounds.x >= outerBounds.x && innerBounds.y >= outerBounds.y &&
          innerBounds.x + innerBounds.width <= outerBounds.x + outerBounds.width &&
          innerBounds.y + innerBounds.height <= outerBounds.y + outerBounds.height,
        taskOnParent: plane.some(element => element.bpmnElement.id === 'task_1'),
        taskOnChild: definitions.diagrams[1].plane.planeElement.some(element => element.bpmnElement.id === 'task_1')
      };
    } finally { viewer.destroy(); }
  }, expandedXml);
  assert.deepEqual(evidence.warnings, []);
  assert.deepEqual(evidence.expanded, [true, true]);
  assert.equal(evidence.contained, true);
  assert.deepEqual([evidence.taskOnParent, evidence.taskOnChild], [true, false]);

  await page.locator('[data-bpmn-id="subProcess_2"]').press('Enter');
  await page.locator('[name="subprocess-expanded"]').uncheck();
  await page.getByRole('button', { name: 'Apply changes' }).click();
  assert.equal(await page.locator('[data-bpmn-id="task_1"]').count(), 0);
  await page.locator('#diagram').selectOption('1');
  assert.equal(await page.locator('[data-bpmn-id="task_1"]').count(), 1);
});

test('exchange nested lane membership and sequence flows crossing lanes', async t => {
  const page = await openEditor(t);
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  for (const [scope, label] of [['Process_1', 'Operations'], ['lane_1', 'Intake'], ['lane_1', 'Review']]) {
    await addElement(page, 'lane', scope);
    await page.locator('[name="label"]').fill(label);
    await page.getByRole('button', { name: 'Apply changes' }).click();
  }
  await addElement(page, 'startEvent', 'lane_2');
  await addElement(page, 'userTask', 'lane_3');
  await addElement(page, 'endEvent', 'lane_3');
  await addElement(page, 'task', 'lane_3');
  await page.getByRole('button', { name: 'Delete element' }).click();
  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'sequenceFlow', 'startEvent_1', 'userTask_1');
  await connect(page, 'sequenceFlow', 'userTask_1', 'endEvent_1');
  await page.locator('[data-bpmn-id="userTask_1"]').press('Enter');
  const membership = page.locator('[name="lane-membership"]');
  assert.equal(await membership.inputValue(), 'lane_3');
  await membership.selectOption(['lane_2']);
  await page.getByRole('button', { name: 'Apply changes' }).click();
  assert.equal(await membership.inputValue(), 'lane_2');
  const laneShape = page.locator('[data-bpmn-id="lane_2"] .shape');
  const taskShape = page.locator('[data-bpmn-id="userTask_1"] .shape');
  const laneTop = Number(await laneShape.getAttribute('y'));
  const laneBottom = laneTop + Number(await laneShape.getAttribute('height'));
  const taskTop = Number(await taskShape.getAttribute('y'));
  assert.ok(taskTop >= laneTop && taskTop + Number(await taskShape.getAttribute('height')) <= laneBottom);
  assert.equal(await page.locator('.lane').count(), 3);
  const xml = await download(page);
  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent`);
  const evidence = await independent.evaluate(async xml => {
    const viewer = new window.BpmnJS({ container: '#viewer' });
    try {
      const { warnings } = await viewer.importXML(xml);
      const { rootElements, diagrams } = viewer.getDefinitions();
      const process = rootElements[0];
      const laneSet = process.laneSets[0];
      const lane = laneSet.lanes[0];
      return {
        warnings: warnings.map(warning => warning.message),
        lane: [laneSet.id, lane.name, lane.childLaneSet.id],
        children: lane.childLaneSet.lanes.map(member => [member.name, member.flowNodeRef.map(node => node.id)]),
        orientations: diagrams[0].plane.planeElement.filter(element => element.bpmnElement.$type === 'bpmn:Lane')
          .map(element => element.isHorizontal),
        flows: process.flowElements.filter(element => element.$type === 'bpmn:SequenceFlow')
          .map(element => [element.sourceRef.id, element.targetRef.id]),
        exported: (await viewer.saveXML()).xml
      };
    } finally { viewer.destroy(); }
  }, xml);
  assert.deepEqual(evidence.warnings, []);
  assert.deepEqual(evidence.lane, ['laneSet_1', 'Operations', 'childLaneSet_1']);
  assert.deepEqual(evidence.children, [['Intake', ['startEvent_1', 'userTask_1']], ['Review', ['endEvent_1']]]);
  assert.deepEqual(evidence.orientations, [true, true, true]);
  assert.deepEqual(evidence.flows, [['startEvent_1', 'userTask_1'], ['userTask_1', 'endEvent_1']]);
  await page.locator('#open-file').setInputFiles({
    name: 'lane-export.bpmn', mimeType: 'application/xml', buffer: Buffer.from(evidence.exported)
  });
  await page.locator('#document option:checked').filter({ hasText: 'lane-export.bpmn' }).waitFor({ state: 'attached' });
  assert.equal(await page.locator('.lane').count(), 3);
  assert.equal(await page.locator('[data-bpmn-id="lane_2"] .label').textContent(), 'Intake');
});

test('reject ambiguous imported data store QNames without partially editing the reference', async t => {
  const page = await openEditor(t, true);
  const fixture = path.join(__dirname, 'fixtures', 'ambiguous-store');
  await page.locator('#open-folder').setInputFiles(fixture);
  await page.locator('#document').selectOption('process.bpmn');
  await page.locator('[data-bpmn-id="Reference_AmbiguousLedger"]').press('Enter');
  const store = page.locator('[name="store"]');
  assert.equal(await store.inputValue(), 'ledger:SharedLedger');
  const choices = await store.locator('option').allTextContents();
  assert.deepEqual(choices, ['Unlinked data store', 'Create a data store', 'ledger:SharedLedger']);
  assert.ok(!choices.some(value => value.includes('Ledger A') || value.includes('Ledger B')));
  await page.locator('[name="label"]').fill('Should not be applied');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByRole('status').filter({ hasText: 'explicitly imported BPMN document' }).waitFor();
  const xml = await download(page);
  assert.match(xml, /dataStoreRef="ledger:SharedLedger"/);
  assert.match(xml, /name="Ledger reference"/);
  assert.doesNotMatch(xml, /name="Should not be applied"/);
});

test('resolve and preserve imported data store and item definition QNames through folder editing', async t => {
  const page = await openEditor(t, true);
  const fixture = path.join(__dirname, 'fixtures', 'imported-store');
  await page.locator('#open-folder').setInputFiles(fixture);
  await page.locator('#document').selectOption('process.bpmn');
  const reference = page.locator('[data-bpmn-id="Reference_Ledger"]');
  await reference.press('Enter');
  const store = page.locator('[name="store"]');
  assert.equal(await store.inputValue(), 'ledger:SharedLedger');
  assert.ok((await store.locator('option').allTextContents()).includes('Shared ledger (ledger:SharedLedger)'));
  assert.equal(await page.locator('[name="schema-type"]').inputValue(), 'ledger:LedgerRecord');

  await store.evaluate(element => { element.add(new Option('Unknown store', 'missing:UnknownStore')); element.value = 'missing:UnknownStore'; });
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByRole('status').filter({ hasText: 'explicitly imported BPMN document' }).waitFor();
  await store.selectOption('ledger:SharedLedger');
  await page.locator('[name="label"]').fill('Shared ledger reference');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByRole('status').filter({ hasText: 'Edited process.bpmn.' }).waitFor();

  await page.getByRole('button', { name: 'Export folder' }).click();
  await page.getByRole('status').filter({ hasText: 'Exported 2 BPMN documents.' }).waitFor();
  const exported = await page.evaluate(async () => {
    const root = await navigator.storage.getDirectory();
    const read = async (directory, name) => (await (await directory.getFileHandle(name)).getFile()).text();
    return { process: await read(root, 'process.bpmn'), ledger: await read(await root.getDirectoryHandle('library'), 'ledger.bpmn') };
  });
  assert.match(exported.process, /dataStoreRef="ledger:SharedLedger"/);
  assert.match(exported.process, /itemSubjectRef="ledger:LedgerItem"/);
  assert.match(exported.process, /name="Shared ledger reference"/);
  assert.match(exported.ledger, /<bpmn:dataStore[^>]*id="SharedLedger"[^>]*name="Shared ledger"/);
  assert.match(exported.ledger, /<bpmn:itemDefinition[^>]*id="LedgerItem"[^>]*structureRef="ledger:LedgerRecord"/);

  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent`);
  const evidence = await independent.evaluate(async xml => {
    const viewer = new window.BpmnJS({ container: '#viewer' });
    try {
      const { warnings } = await viewer.importXML(xml);
      const element = viewer.get('elementRegistry').get('Reference_Ledger');
      const result = await viewer.saveXML();
      return {
        warnings: warnings.map(warning => warning.message),
        type: element.businessObject.$type,
        bounds: [element.x, element.y, element.width, element.height],
        exportedShape: /bpmnElement="Reference_Ledger"/.test(result.xml),
        exportedBounds: /x="220" y="90" width="62" height="54"/.test(result.xml)
      };
    } finally { viewer.destroy(); }
  }, exported.process);
  assert.equal(evidence.type, 'bpmn:DataStoreReference');
  assert.deepEqual(evidence.bounds, [220, 90, 62, 54]);
  assert.equal(evidence.exportedShape, true);
  assert.equal(evidence.exportedBounds, true);

  const reopened = await page.context().newPage();
  await reopened.goto(`${origin}/editor.html`);
  await reopened.locator('#open-file').setInputFiles({
    name: 'process.bpmn', mimeType: 'application/xml', buffer: Buffer.from(exported.process)
  });
  await reopened.locator('[data-bpmn-id="Reference_Ledger"]').waitFor();
  await reopened.locator('[data-bpmn-id="Reference_Ledger"]').press('Enter');
  assert.equal(await reopened.locator('[name="store"]').inputValue(), 'ledger:SharedLedger');
  assert.equal(await reopened.locator('[name="label"]').inputValue(), 'Shared ledger reference');
});

test('exchange data associations with explicit activity input and output structures', async t => {
  const page = await openEditor(t);
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  await addElement(page, 'dataObjectReference', 'Process_1');
  await page.locator('[name="label"]').fill('Purchase order');
  await page.locator('[name="object-name"]').fill('Order document');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await addElement(page, 'userTask', 'Process_1');
  await addElement(page, 'dataStoreReference', 'Process_1');
  await page.locator('[name="label"]').fill('Order ledger');
  await page.locator('[name="store"]').selectOption('?new');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'dataInputAssociation', 'userTask_1', 'dataObjectReference_1');
  await page.getByRole('status').filter({ hasText: 'joins an activity and a data object or store' }).waitFor();
  await connect(page, 'dataInputAssociation', 'dataObjectReference_1', 'userTask_1');
  await connect(page, 'dataOutputAssociation', 'userTask_1', 'dataStoreReference_1');
  assert.equal(await page.locator('.data-association').count(), 2);
  const xml = await download(page);
  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent`);
  const evidence = await independent.evaluate(async xml => {
    const viewer = new window.BpmnJS({ container: '#viewer' });
    try {
      const { warnings } = await viewer.importXML(xml);
      const { rootElements } = viewer.getDefinitions();
      const { flowElements } = rootElements.find(element => element.$type === 'bpmn:Process');
      const object = flowElements.find(element => element.$type === 'bpmn:DataObjectReference');
      const store = flowElements.find(element => element.$type === 'bpmn:DataStoreReference');
      const task = flowElements.find(element => element.$type === 'bpmn:UserTask');
      const input = task.dataInputAssociations[0];
      const output = task.dataOutputAssociations[0];
      return {
        warnings: warnings.map(warning => warning.message),
        object: [object.id, object.name, object.dataObjectRef.id, object.dataObjectRef.name],
        store: [store.id, store.dataStoreRef.id, store.dataStoreRef.name],
        input: [input.sourceRef[0].id, input.targetRef.id, task.ioSpecification.inputSets[0].dataInputRefs[0].id],
        output: [output.sourceRef[0].id, output.targetRef.id, task.ioSpecification.outputSets[0].dataOutputRefs[0].id],
        rendered: !!viewer.get('elementRegistry').getGraphics(input.id).querySelector('path'),
        exported: (await viewer.saveXML()).xml
      };
    } finally { viewer.destroy(); }
  }, xml);
  assert.deepEqual(evidence.warnings, []);
  assert.deepEqual(evidence.object, ['dataObjectReference_1', 'Purchase order', 'dataObject_1', 'Order document']);
  assert.deepEqual(evidence.store, ['dataStoreReference_1', 'dataStore_2', 'Order ledger']);
  assert.deepEqual(evidence.input, ['dataObjectReference_1', 'dataInput_1', 'dataInput_1']);
  assert.deepEqual(evidence.output, ['dataOutput_1', 'dataStoreReference_1', 'dataOutput_1']);
  assert.ok(evidence.rendered);
  await page.locator('#open-file').setInputFiles({
    name: 'data-export.bpmn', mimeType: 'application/xml', buffer: Buffer.from(evidence.exported)
  });
  await page.locator('#document option:checked').filter({ hasText: 'data-export.bpmn' }).waitFor({ state: 'attached' });
  assert.equal(await page.locator('.data-association').count(), 2);
  await page.locator('[data-bpmn-id="dataObjectReference_1"]').press('Enter');
  await page.getByRole('button', { name: 'Delete element' }).click();
  assert.equal(await page.locator('.data-association').count(), 1);
});

test('exchange multiple data object references to one declaration', async t => {
  const page = await openEditor(t);
  const fixture = `<?xml version="1.0" encoding="UTF-8"?>
<bpmn:definitions xmlns:bpmn="http://www.omg.org/spec/BPMN/20100524/MODEL"
  xmlns:bpmndi="http://www.omg.org/spec/BPMN/20100524/DI"
  xmlns:dc="http://www.omg.org/spec/DD/20100524/DC"
  id="Definitions_SharedData" targetNamespace="urn:raftdb:w8:shared-data">
  <bpmn:process id="Process_SharedData" isExecutable="false">
    <bpmn:dataObject id="Data_Order" name="Order document" />
    <bpmn:dataObjectReference id="Reference_Intake" name="Intake copy" dataObjectRef="Data_Order" />
    <bpmn:dataObjectReference id="Reference_Archive" name="Archive copy" dataObjectRef="Data_Order" />
  </bpmn:process>
  <bpmndi:BPMNDiagram id="Diagram_SharedData">
    <bpmndi:BPMNPlane id="Plane_SharedData" bpmnElement="Process_SharedData">
      <bpmndi:BPMNShape id="DI_Intake" bpmnElement="Reference_Intake">
        <dc:Bounds x="120" y="100" width="36" height="50" />
      </bpmndi:BPMNShape>
      <bpmndi:BPMNShape id="DI_Archive" bpmnElement="Reference_Archive">
        <dc:Bounds x="240" y="100" width="36" height="50" />
      </bpmndi:BPMNShape>
    </bpmndi:BPMNPlane>
  </bpmndi:BPMNDiagram>
</bpmn:definitions>`;
  await page.locator('#open-file').setInputFiles({
    name: 'shared-data-object.bpmn', mimeType: 'application/xml', buffer: Buffer.from(fixture)
  });
  await page.locator('.data-object').nth(1).waitFor();
  assert.equal(await page.locator('.data-object').count(), 2);

  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent`);
  const inspect = async xml => independent.evaluate(async xml => {
    const viewer = new window.BpmnJS({ container: '#viewer' });
    try {
      const { warnings } = await viewer.importXML(xml);
      const process = viewer.getDefinitions().rootElements.find(element => element.$type === 'bpmn:Process');
      const declaration = process.flowElements.find(element => element.$type === 'bpmn:DataObject');
      const references = process.flowElements
        .filter(element => element.$type === 'bpmn:DataObjectReference')
        .map(reference => [reference.id, reference.name, reference.dataObjectRef.id]);
      const drawings = viewer.getDefinitions().diagrams[0].plane.planeElement
        .filter(element => element.bpmnElement.$type === 'bpmn:DataObjectReference')
        .map(element => [element.bpmnElement.id, element.bounds.x]);
      return { warnings: warnings.map(warning => warning.message), declaration: [declaration.id, declaration.name], references, drawings,
        exported: (await viewer.saveXML()).xml };
    } finally { viewer.destroy(); }
  }, xml);

  const first = await inspect(await download(page));
  assert.deepEqual(first.warnings, []);
  assert.deepEqual(first.declaration, ['Data_Order', 'Order document']);
  assert.deepEqual(first.references, [
    ['Reference_Intake', 'Intake copy', 'Data_Order'],
    ['Reference_Archive', 'Archive copy', 'Data_Order']
  ]);
  assert.deepEqual(first.drawings, [['Reference_Intake', 120], ['Reference_Archive', 240]]);

  await page.locator('#open-file').setInputFiles({
    name: 'shared-data-independent-export.bpmn', mimeType: 'application/xml', buffer: Buffer.from(first.exported)
  });
  await page.locator('.data-object').nth(1).waitFor();
  assert.equal(await page.locator('.data-object').count(), 2);
  const reopened = await inspect(await download(page));
  assert.deepEqual(reopened.warnings, []);
  assert.deepEqual(reopened.declaration, first.declaration);
  assert.deepEqual(reopened.references, first.references);
  assert.deepEqual(reopened.drawings, first.drawings);
});

test('validate process event gateway catch-definition combinations per BPMN 2.0.2', async t => {
  const page = await openEditor(t);
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  for (const kind of ['eventBasedGateway', 'timerCatch', 'signalCatch', 'timerCatch', 'timerCatch',
    'messageCatch', 'receiveTask', 'exclusiveGateway']) await addElement(page, kind, 'Process_1');

  const { BpmnModdle } = await import('bpmn-moddle');
  const moddle = new BpmnModdle();
  const addDefinition = async (xml, eventId, type) => {
    const serialized = await page.evaluate(({ source, id, definition }) => {
      const modelNs = 'http://www.omg.org/spec/BPMN/20100524/MODEL';
      const document = new DOMParser().parseFromString(source, 'application/xml');
      const event = [...document.getElementsByTagNameNS(modelNs, 'intermediateCatchEvent')]
        .find(node => node.getAttribute('id') === id);
      if (!event) throw new Error(`Missing intermediate catch event ${id}`);
      const definitionName = definition[0].toLowerCase() + definition.slice(1);
      event.append(document.createElementNS(modelNs, `${event.prefix || 'bpmn'}:${definitionName}`));
      return new XMLSerializer().serializeToString(document);
    }, { source: xml, id: eventId, definition: type });
    const reopened = await moddle.fromXML(serialized);
    assert.deepEqual(reopened.warnings, []);
    const process = reopened.rootElement.rootElements.find(node => node.$type === 'bpmn:Process');
    assert.equal(process.flowElements.find(node => node.id === eventId).eventDefinitions.length, 2);
    return serialized;
  };
  const eventGatewayProfile = xml => page.evaluate(async sourceXml => {
    const sourceFile = new File([sourceXml], 'profile.bpmn', { type: 'application/xml' });
    const parsed = await BpmnEditorDocument.parse('profile.bpmn', sourceFile);
    const target = parsed.index.get('intermediateCatchEvent_1');
    const gateway = parsed.index.get('eventBasedGateway_1');
    const definitions = Array.from(target.children)
      .filter(node => node.namespaceURI === BpmnEditorDocument.MODEL && node.localName.endsWith('EventDefinition'))
      .map(node => node.localName);
    const siblings = Array.from(parsed.index.values())
      .filter(node => node.localName === 'sequenceFlow' &&
        BpmnEditorDocument.resolve(parsed, node, node.getAttribute('sourceRef')) === gateway)
      .map(node => BpmnEditorDocument.resolve(parsed, node, node.getAttribute('targetRef')));
    return {
      targetType: target.localName,
      definitions,
      siblings: siblings.map(node => node?.getAttribute('id') ?? ''),
      accepted: BpmnEditorEvents.isEventGatewayTarget(parsed, target, siblings, new Map())
    };
  }, xml);
  const openXml = async (xml, name) => {
    await page.locator('#open-file').setInputFiles({
      name, mimeType: 'application/xml', buffer: Buffer.from(xml)
    });
    // The file input starts an asynchronous bpmn-moddle parse. Wait for setDocuments()
    // to publish this file before querying rendered shapes or editing its flows.
    await page.locator(`#document option[value="${name}"]`).waitFor({ state: 'attached' });
  };
  const gatewayOutgoingCount = xml => page.evaluate(sourceXml => {
    const modelNs = 'http://www.omg.org/spec/BPMN/20100524/MODEL';
    const document = new DOMParser().parseFromString(sourceXml, 'application/xml');
    return [...document.getElementsByTagNameNS(modelNs, 'sequenceFlow')]
      .filter(flow => flow.getAttribute('sourceRef') === 'eventBasedGateway_1').length;
  }, xml);
  const stripGatewayFlows = (xml, targets = null) => page.evaluate(({ sourceXml, targetIds }) => {
    const modelNs = 'http://www.omg.org/spec/BPMN/20100524/MODEL';
    const diNs = 'http://www.omg.org/spec/BPMN/20100524/DI';
    const document = new DOMParser().parseFromString(sourceXml, 'application/xml');
    const gatewayId = 'eventBasedGateway_1';
    const flows = [...document.getElementsByTagNameNS(modelNs, 'sequenceFlow')]
      .filter(flow => flow.getAttribute('sourceRef') === gatewayId &&
        (!targetIds || targetIds.includes(flow.getAttribute('targetRef'))));
    for (const flow of flows) {
      const id = flow.getAttribute('id');
      const targetId = flow.getAttribute('targetRef');
      const source = [...document.getElementsByTagNameNS(modelNs, '*')]
        .find(node => node.getAttribute('id') === gatewayId);
      const target = [...document.getElementsByTagNameNS(modelNs, '*')]
        .find(node => node.getAttribute('id') === targetId);
      for (const [node, localName] of [[source, 'outgoing'], [target, 'incoming']]) {
        for (const reference of [...(node?.children ?? [])]) {
          if (reference.localName === localName && reference.textContent.trim() === id) reference.remove();
        }
      }
      for (const edge of [...document.getElementsByTagNameNS(diNs, 'BPMNEdge')]) {
        if (edge.getAttribute('bpmnElement') === id) edge.remove();
      }
      flow.remove();
    }
    return new XMLSerializer().serializeToString(document);
  }, { sourceXml: xml, targetIds: targets });
  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'intermediateCatchEvent_1');
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'intermediateCatchEvent_2');
  await connect(page, 'sequenceFlow', 'intermediateCatchEvent_1', 'exclusiveGateway_1');
  await connect(page, 'sequenceFlow', 'intermediateCatchEvent_2', 'exclusiveGateway_1');
  const base = await stripGatewayFlows(await download(page));
  const validMultiple = await addDefinition(base, 'intermediateCatchEvent_1', 'SignalEventDefinition');
  await openXml(validMultiple, 'valid-multiple-catch.bpmn');
  const multipleProfile = await eventGatewayProfile(validMultiple);
  assert.deepEqual(multipleProfile, { targetType: 'intermediateCatchEvent',
    definitions: ['timerEventDefinition', 'signalEventDefinition'], siblings: [], accepted: true });
  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'intermediateCatchEvent_1');
  const firstGatewayStatus = await page.getByRole('status').textContent();
  assert.ok(firstGatewayStatus.startsWith('valid-multiple-catch.bpmn · ') && firstGatewayStatus.endsWith(' diagram elements'),
    `Expected a connected BPMN branch; received: ${firstGatewayStatus}`);

  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'receiveTask_1');
  const oneBranch = await stripGatewayFlows(await download(page), ['receiveTask_1']);
  const messageMultiple = await addDefinition(oneBranch, 'intermediateCatchEvent_3', 'MessageEventDefinition');
  const messageModel = await moddle.fromXML(messageMultiple);
  const messageProcess = messageModel.rootElement.rootElements.find(node => node.$type === 'bpmn:Process');
  const messageCatch = messageProcess.flowElements.find(node => node.id === 'intermediateCatchEvent_3');
  assert.equal(await gatewayOutgoingCount(messageMultiple), 1);
  assert.deepEqual(messageCatch.eventDefinitions.map(definition => definition.$type).sort(),
    ['bpmn:MessageEventDefinition', 'bpmn:TimerEventDefinition']);
  await openXml(messageMultiple, 'message-multiple-catch.bpmn');
  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'intermediateCatchEvent_3');
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'receiveTask_1');
  assert.equal(await gatewayOutgoingCount(await download(page)), 3);
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'intermediateCatchEvent_5');
  const messageReceiveStatus = await page.getByRole('status').textContent();
  assert.ok(messageReceiveStatus.includes('Connect the event-based gateway to a receive task or compatible intermediate catch event.'),
    `Expected BPMN §10.6.6 to reject a Message Intermediate Event plus Receive Task; received: ${messageReceiveStatus}`);

  await connect(page, 'sequenceFlow', 'exclusiveGateway_1', 'intermediateCatchEvent_1');
  await page.getByRole('status').filter({ hasText: 'cannot have other incoming sequence flows' }).waitFor();

  const invalidMultiple = await addDefinition(base, 'intermediateCatchEvent_3', 'ErrorEventDefinition');
  await openXml(invalidMultiple, 'invalid-multiple-catch.bpmn');
  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'intermediateCatchEvent_3');
  await page.getByRole('status').filter({ hasText: 'to a receive task or compatible intermediate catch event' }).waitFor();
});

test('resolve imported event gateway catch definitions from the loaded BPMN bundle', async t => {
  const page = await openEditor(t);
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  for (const kind of ['eventBasedGateway', 'timerCatch', 'signalCatch', 'timerCatch',
    'receiveTask', 'exclusiveGateway']) await addElement(page, kind, 'Process_1');
  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'intermediateCatchEvent_1');
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'intermediateCatchEvent_2');
  await connect(page, 'sequenceFlow', 'intermediateCatchEvent_1', 'exclusiveGateway_1');
  await connect(page, 'sequenceFlow', 'intermediateCatchEvent_2', 'exclusiveGateway_1');
  const source = await page.evaluate(sourceXml => {
    const modelNs = 'http://www.omg.org/spec/BPMN/20100524/MODEL';
    const diNs = 'http://www.omg.org/spec/BPMN/20100524/DI';
    const xml = new DOMParser().parseFromString(sourceXml, 'application/xml');
    const gatewayId = 'eventBasedGateway_1';
    const flows = [...xml.getElementsByTagNameNS(modelNs, 'sequenceFlow')]
      .filter(flow => flow.getAttribute('sourceRef') === gatewayId);
    for (const flow of flows) {
      const flowId = flow.getAttribute('id');
      const targetId = flow.getAttribute('targetRef');
      const gateway = [...xml.getElementsByTagNameNS(modelNs, '*')]
        .find(node => node.getAttribute('id') === gatewayId);
      const target = [...xml.getElementsByTagNameNS(modelNs, '*')]
        .find(node => node.getAttribute('id') === targetId);
      for (const [node, localName] of [[gateway, 'outgoing'], [target, 'incoming']]) {
        for (const ref of [...(node?.children ?? [])]) {
          if (ref.localName === localName && ref.textContent.trim() === flowId) ref.remove();
        }
      }
      for (const edge of [...xml.getElementsByTagNameNS(diNs, 'BPMNEdge')]) {
        if (edge.getAttribute('bpmnElement') === flowId) edge.remove();
      }
      flow.remove();
    }
    return new XMLSerializer().serializeToString(xml);
  }, await download(page));
  const processXml = await page.evaluate(sourceXml => {
    const modelNs = 'http://www.omg.org/spec/BPMN/20100524/MODEL';
    const foreignNs = 'urn:raftdb:event-gateway-definitions';
    const xml = new DOMParser().parseFromString(sourceXml, 'application/xml');
    const definitions = xml.documentElement;
    const imported = xml.createElementNS(modelNs, 'bpmn:import');
    imported.setAttribute('namespace', foreignNs);
    imported.setAttribute('location', 'definitions.bpmn');
    imported.setAttribute('importType', modelNs);
    definitions.insertBefore(imported, definitions.firstElementChild);
    for (const [eventId, definitionId] of [
      ['intermediateCatchEvent_1', 'ExternalSignalDefinition'],
      ['intermediateCatchEvent_3', 'ExternalMessageDefinition']
    ]) {
      const event = [...xml.getElementsByTagNameNS(modelNs, 'intermediateCatchEvent')]
        .find(node => node.getAttribute('id') === eventId);
      if (!event) throw new Error('Missing fixture catch event ' + eventId);
      for (const child of [...event.children]) {
        if (child.namespaceURI === modelNs && child.localName.endsWith('EventDefinition')) child.remove();
      }
      const reference = xml.createElementNS(modelNs, 'bpmn:eventDefinitionRef');
      reference.setAttributeNS('http://www.w3.org/2000/xmlns/', 'xmlns:defs', foreignNs);
      reference.textContent = 'defs:' + definitionId;
      event.append(reference);
    }
    return new XMLSerializer().serializeToString(xml);
  }, source);
  const fixture = await fs.mkdtemp(path.join(require('node:os').tmpdir(), 'raftdb-event-gateway-'));
  t.after(() => fs.rm(fixture, { recursive: true, force: true }));
  await fs.writeFile(path.join(fixture, 'process.bpmn'), processXml);
  await fs.writeFile(path.join(fixture, 'definitions.bpmn'), `<?xml version="1.0" encoding="UTF-8"?>
<bpmn:definitions xmlns:bpmn="http://www.omg.org/spec/BPMN/20100524/MODEL"
  id="ImportedEventDefinitions" targetNamespace="urn:raftdb:event-gateway-definitions">
  <bpmn:signal id="ExternalSignal"/>
  <bpmn:message id="ExternalMessage"/>
  <bpmn:signalEventDefinition id="ExternalSignalDefinition" signalRef="ExternalSignal"/>
  <bpmn:messageEventDefinition id="ExternalMessageDefinition" messageRef="ExternalMessage"/>
</bpmn:definitions>`);
  await page.locator('#open-folder').setInputFiles(fixture);
  await page.locator('#document option[value="process.bpmn"]').waitFor({ state: 'attached' });
  await page.locator('#document').selectOption('process.bpmn');
  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'intermediateCatchEvent_1');
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'intermediateCatchEvent_3');
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'receiveTask_1');
  await page.getByRole('status').filter({ hasText: 'to a receive task or compatible intermediate catch event' }).waitFor();
  await connect(page, 'sequenceFlow', 'exclusiveGateway_1', 'intermediateCatchEvent_1');
  await page.getByRole('status').filter({ hasText: 'cannot have other incoming sequence flows' }).waitFor();
});

test('require two event gateway branches before BPMN export while allowing incremental authoring', async t => {
  const page = await openEditor(t);
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  await addElement(page, 'eventBasedGateway', 'Process_1');
  await addElement(page, 'timerCatch', 'Process_1');
  await addElement(page, 'signalCatch', 'Process_1');

  let downloads = 0;
  page.on('download', () => { downloads += 1; });
  const save = () => page.getByRole('button', { name: 'Save BPMN' }).click();
  const diagnostic = 'Event-based gateways need at least two outgoing sequence flows before BPMN export or publication.';
  await save();
  await page.getByRole('status').filter({ hasText: diagnostic }).waitFor();
  assert.equal(downloads, 0);

  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'intermediateCatchEvent_1');
  assert.equal(await page.locator('[data-bpmn-id="sequenceFlow_1"]').count(), 1);
  await save();
  await page.getByRole('status').filter({ hasText: diagnostic }).waitFor();
  assert.equal(downloads, 0);

  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'intermediateCatchEvent_2');
  const xml = await download(page);
  const { BpmnModdle } = await import('bpmn-moddle');
  const { rootElement, warnings } = await new BpmnModdle().fromXML(xml);
  assert.deepEqual(warnings, []);
  const process = rootElement.rootElements.find(node => node.$type === 'bpmn:Process');
  const gateway = process.flowElements.find(node => node.id === 'eventBasedGateway_1');
  assert.equal(process.flowElements.filter(node => node.$type === 'bpmn:SequenceFlow' && node.sourceRef === gateway).length, 2);
  
  const references = await page.evaluate(async sourceXml => {
    const modelNs = 'http://www.omg.org/spec/BPMN/20100524/MODEL';
    const xmlnsNs = 'http://www.w3.org/2000/xmlns/';
    const noIdXml = new DOMParser().parseFromString(sourceXml, 'application/xml');
    noIdXml.getElementsByTagNameNS(modelNs, 'eventBasedGateway')[0].removeAttribute('id');
    const noIdDocument = await BpmnEditorDocument.parse('anonymous-gateway.bpmn',
      new File([new XMLSerializer().serializeToString(noIdXml)], 'anonymous-gateway.bpmn', { type: 'application/xml' }));
    let noIdRejected = false;
    try {
      BpmnEditorAuthoring.verifyGatewayExport(noIdDocument);
    } catch (error) {
      noIdRejected = /at least two outgoing sequence flows/.test(error.message);
    }

    const qualifiedXml = new DOMParser().parseFromString(sourceXml, 'application/xml');
    const root = qualifiedXml.documentElement;
    root.setAttributeNS(xmlnsNs, 'xmlns:tns', root.getAttribute('targetNamespace'));
    const gatewayId = 'eventBasedGateway_1';
    for (const flow of qualifiedXml.getElementsByTagNameNS(modelNs, 'sequenceFlow')) {
      flow.removeAttribute('id');
      flow.setAttribute('sourceRef', 'tns:' + gatewayId);
      flow.setAttribute('targetRef', 'tns:' + flow.getAttribute('targetRef'));
    }
    const qualifiedDocument = await BpmnEditorDocument.parse('qualified-gateway.bpmn',
      new File([new XMLSerializer().serializeToString(qualifiedXml)], 'qualified-gateway.bpmn', { type: 'application/xml' }));
    BpmnEditorAuthoring.verifyGatewayExport(qualifiedDocument);
    return { noIdRejected, qualifiedAccepted: true };
  }, xml);
  assert.deepEqual(references, { noIdRejected: true, qualifiedAccepted: true });
});


test('validate declared gateway directions at BPMN export while keeping unspecified direction flexible', async t => {
  const page = await openEditor(t);
  const cases = [
    { direction: 'Unspecified', incoming: 0, outgoing: 0, accepted: false },
    { direction: 'Unspecified', incoming: 1, outgoing: 0, accepted: false },
    { direction: 'Unspecified', incoming: 0, outgoing: 1, accepted: false },
    { direction: 'Unspecified', incoming: 1, outgoing: 1, accepted: false },
    { direction: 'Unspecified', incoming: 2, outgoing: 1, accepted: true },
    { direction: 'Unspecified', incoming: 1, outgoing: 2, accepted: true },
    { direction: 'Unspecified', incoming: 2, outgoing: 2, accepted: true },
    { direction: 'Converging', incoming: 2, outgoing: 0, accepted: true },
    { direction: 'Converging', incoming: 2, outgoing: 1, accepted: true },
    { direction: 'Converging', incoming: 1, outgoing: 2, accepted: false },
    { direction: 'Converging', incoming: 2, outgoing: 2, accepted: false },
    { direction: 'Diverging', incoming: 0, outgoing: 2, accepted: true },
    { direction: 'Diverging', incoming: 1, outgoing: 2, accepted: true },
    { direction: 'Diverging', incoming: 2, outgoing: 2, accepted: false },
    { direction: 'Diverging', incoming: 1, outgoing: 1, accepted: false },
    { direction: 'Mixed', incoming: 2, outgoing: 2, accepted: true },
    { direction: 'Mixed', incoming: 3, outgoing: 2, accepted: true },
    { direction: 'Mixed', incoming: 1, outgoing: 2, accepted: false },
    { direction: 'Mixed', incoming: 2, outgoing: 1, accepted: false }
  ];
  const evidence = await page.evaluate(async rows => {
    const build = ({ direction, incoming, outgoing }) => {
      const directionAttribute = direction === 'Unspecified' ? '' : ` gatewayDirection="${direction}"`;
      const sources = Array.from({ length: incoming }, (_, index) => `<bpmn:task id="source_${index}"/>`).join('');
      const targets = Array.from({ length: outgoing }, (_, index) => `<bpmn:task id="target_${index}"/>`).join('');
      const incomingFlows = Array.from({ length: incoming }, (_, index) =>
        `<bpmn:sequenceFlow id="in_${index}" sourceRef="source_${index}" targetRef="gateway"/>`).join('');
      const outgoingFlows = Array.from({ length: outgoing }, (_, index) =>
        `<bpmn:sequenceFlow id="out_${index}" sourceRef="gateway" targetRef="target_${index}"/>`).join('');
      return `<bpmn:definitions xmlns:bpmn="http://www.omg.org/spec/BPMN/20100524/MODEL" targetNamespace="urn:gateway-direction">
        <bpmn:process id="Process">${sources}<bpmn:exclusiveGateway id="gateway"${directionAttribute}/>${targets}${incomingFlows}${outgoingFlows}</bpmn:process>
      </bpmn:definitions>`;
    };
    const results = [];
    let invalidXml = '';
    for (let index = 0; index < rows.length; index += 1) {
      const row = rows[index];
      const xml = build(row);
      if (row.direction === 'Converging' && row.incoming === 2 && row.outgoing === 2) invalidXml = xml;
      const parsed = await BpmnEditorDocument.parse(`direction-${index}.bpmn`,
        new File([xml], `direction-${index}.bpmn`, { type: 'application/xml' }));
      try {
        BpmnEditorAuthoring.verifyGatewayExport(parsed);
        results.push({ accepted: true, message: '' });
      } catch (error) {
        results.push({ accepted: false, message: error.message });
      }
    }
    return { results, invalidXml };
  }, cases);
  assert.deepEqual(evidence.results.map(result => result.accepted), cases.map(row => row.accepted));
  assert.match(evidence.results[0].message, /Gateways need at least two incoming or two outgoing/);
  assert.match(evidence.results[10].message, /Converging gateways need at least two incoming and no more than one outgoing/);
  assert.match(evidence.results[13].message, /Diverging gateways need at least two outgoing and no more than one incoming/);
  assert.match(evidence.results[17].message, /Mixed gateways need at least two incoming and two outgoing/);

  let downloads = 0;
  page.on('download', () => { downloads += 1; });
  await page.locator('#open-file').setInputFiles({
    name: 'invalid-converging-gateway.bpmn', mimeType: 'application/xml', buffer: Buffer.from(evidence.invalidXml)
  });
  await page.locator('#document option[value="invalid-converging-gateway.bpmn"]').waitFor({ state: 'attached' });
  await page.getByRole('button', { name: 'Save BPMN' }).click();
  await page.getByRole('status').filter({
    hasText: 'Converging gateways need at least two incoming and no more than one outgoing sequence flow before BPMN export or publication.'
  }).waitFor();
  assert.equal(downloads, 0);
});


test('validate exclusive and inclusive gateway defaults reference an outgoing flow', async t => {
  const page = await openEditor(t);
  const cases = [
    { type: 'exclusiveGateway', reference: 'defaultFlow', accepted: true },
    { type: 'inclusiveGateway', reference: 'defaultFlow', accepted: true },
    { type: 'exclusiveGateway', reference: 'tns:defaultFlow', accepted: true },
    { type: 'exclusiveGateway', reference: 'foreignFlow', accepted: false },
    { type: 'inclusiveGateway', reference: 'missingFlow', accepted: false },
    { type: 'exclusiveGateway', reference: 'target_1', accepted: false },
    { type: 'exclusiveGateway', reference: '', accepted: false }
  ];
  const evidence = await page.evaluate(async rows => {
    const build = ({ type, reference }) => `<bpmn:definitions
      xmlns:bpmn="http://www.omg.org/spec/BPMN/20100524/MODEL"
      xmlns:tns="urn:default-flow" targetNamespace="urn:default-flow">
      <bpmn:process id="Process">
        <bpmn:task id="other"/>
        <bpmn:task id="target_1"/>
        <bpmn:task id="target_2"/>
        <bpmn:task id="target_3"/>
        <bpmn:${type} id="gateway" default="${reference}"/>
        <bpmn:sequenceFlow id="defaultFlow" sourceRef="gateway" targetRef="target_1"/>
        <bpmn:sequenceFlow id="otherFlow" sourceRef="gateway" targetRef="target_2"/>
        <bpmn:sequenceFlow id="foreignFlow" sourceRef="other" targetRef="target_3"/>
      </bpmn:process>
    </bpmn:definitions>`;
    const results = [];
    for (let index = 0; index < rows.length; index += 1) {
      const row = rows[index];
      const xml = build(row);
      const document = await BpmnEditorDocument.parse(`default-${index}.bpmn`,
        new File([xml], `default-${index}.bpmn`, { type: 'application/xml' }));
      try {
        BpmnEditorAuthoring.verifyGatewayExport(document);
        results.push({ accepted: true, message: '', xml });
      } catch (error) {
        results.push({ accepted: false, message: error.message, xml });
      }
    }
    return results;
  }, cases);
  assert.deepEqual(evidence.map(result => result.accepted), cases.map(row => row.accepted));
  assert.match(evidence[3].message, /Gateway default must reference one of its outgoing sequence flows/);
  assert.match(evidence[4].message, /Gateway default must reference one of its outgoing sequence flows/);
  assert.match(evidence[5].message, /Gateway default must reference one of its outgoing sequence flows/);
  assert.match(evidence[6].message, /Gateway default must reference one of its outgoing sequence flows/);

  const { BpmnModdle } = await import('bpmn-moddle');
  const valid = evidence[0].xml;
  const parsed = await new BpmnModdle().fromXML(valid);
  assert.deepEqual(parsed.warnings, []);
  const process = parsed.rootElement.rootElements.find(node => node.$type === 'bpmn:Process');
  const gateway = process.flowElements.find(node => node.id === 'gateway');
  assert.equal(gateway.default.id, 'defaultFlow');
  const serialized = await new BpmnModdle().toXML(parsed.rootElement, { format: true });
  const reopened = await new BpmnModdle().fromXML(serialized.xml);
  assert.deepEqual(reopened.warnings, []);
  assert.equal(reopened.rootElement.rootElements.find(node => node.$type === 'bpmn:Process')
    .flowElements.find(node => node.id === 'gateway').default.id, 'defaultFlow');

  let downloads = 0;
  page.on('download', () => { downloads += 1; });
  for (const [index, label] of [[3, 'foreign'], [6, 'empty']]) {
    const name = `invalid-gateway-default-${label}.bpmn`;
    await page.locator('#open-file').setInputFiles({
      name, mimeType: 'application/xml', buffer: Buffer.from(evidence[index].xml)
    });
    await page.locator(`#document option[value="${name}"]`).waitFor({ state: 'attached' });
    await page.getByRole('button', { name: 'Save BPMN' }).click();
    await page.getByRole('status').filter({
      hasText: 'Gateway default must reference one of its outgoing sequence flows before BPMN export or publication.'
    }).waitFor();
    assert.equal(downloads, 0);
  }
});


test('exchange analytic flow conditions, loop markers and event-based gateway settings', async t => {
  const page = await openEditor(t);
  const apply = () => page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  await addElement(page, 'exclusiveGateway', 'Process_1');
  await page.locator('[name="gateway-direction"]').selectOption('Diverging');
  await apply();
  await addElement(page, 'inclusiveGateway', 'Process_1');
  await addElement(page, 'sendTask', 'Process_1');
  await page.locator('[name="loop-kind"]').selectOption('standard');
  await page.locator('[name="loop-condition"]').fill('$remaining > 0');
  await page.locator('[name="task-implementation"]').fill('##WebService');
  await page.getByText('Documentation', { exact: true }).click();
  await page.locator('[name="documentation"]').fill('Send confirmation through the order service.');
  await apply();
  await addElement(page, 'receiveTask', 'Process_1');
  await page.locator('[name="loop-kind"]').selectOption('sequential');
  await page.locator('[name="loop-cardinality"]').fill('$count');
  await page.locator('[name="loop-completion"]').fill('$finished = true()');
  await apply();
  await addElement(page, 'receiveTask', 'Process_1');
  await page.locator('[name="loop-kind"]').selectOption('parallel');
  await page.locator('[name="loop-cardinality"]').fill('3');
  await apply();
  await addElement(page, 'receiveTask', 'Process_1');
  await addElement(page, 'eventBasedGateway', 'Process_1');
  await page.locator('[name="event-gateway-type"]').selectOption('Parallel');
  await apply();
  await page.getByRole('status').filter({ hasText: 'must instantiate the process' }).waitFor();
  await page.locator('[name="gateway-instantiation"]').check();
  await apply();
  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'sequenceFlow', 'exclusiveGateway_1', 'sendTask_1');
  await page.locator('[name="sequence-kind"]').selectOption('conditional');
  const expression = '$approved and $stock > 0';
  await page.locator('[name="condition"]').fill(expression);
  await apply();
  await connect(page, 'sequenceFlow', 'exclusiveGateway_1', 'receiveTask_1');
  await page.locator('[name="sequence-kind"]').selectOption('default');
  await apply();
  await page.locator('[data-bpmn-id="exclusiveGateway_1"]').press('Enter');
  await page.locator('[name="gateway-direction"]').selectOption('Converging');
  await apply();
  await page.getByRole('status').filter({ hasText: 'converging gateway cannot have multiple outgoing' }).waitFor();
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'sendTask_1');
  await page.getByRole('status').filter({ hasText: 'to a receive task' }).waitFor();
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'receiveTask_2');
  await page.locator('[name="sequence-kind"]').selectOption('conditional');
  await page.locator('[name="condition"]').fill('true()');
  await apply();
  await page.getByRole('status').filter({
    hasText: 'Event-based gateway outgoing sequence flows cannot have conditions.'
  }).waitFor();
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'receiveTask_3');
  await connect(page, 'sequenceFlow', 'inclusiveGateway_1', 'exclusiveGateway_1');
  await connect(page, 'sequenceFlow', 'inclusiveGateway_1', 'sendTask_1');
  const rejectedGatewayCondition = await page.evaluate(xml => {
    const modelNs = 'http://www.omg.org/spec/BPMN/20100524/MODEL';
    const document = new DOMParser().parseFromString(xml, 'application/xml');
    const gatewayFlows = [...document.getElementsByTagNameNS(modelNs, 'sequenceFlow')]
      .filter(flow => flow.getAttribute('sourceRef') === 'eventBasedGateway_1');
    return gatewayFlows.map(flow => flow.getElementsByTagNameNS(modelNs, 'conditionExpression').length > 0);
  }, await download(page).catch(async error => {
    throw new Error(`${error.message}; export status: ${await page.getByRole('status').textContent()}`);
  }));
  assert.deepEqual(rejectedGatewayCondition, [false, false]);
  await addElement(page, 'boundaryTimer', 'receiveTask_2');
  await page.getByRole('status').filter({ hasText: 'cannot have an attached boundary event' }).waitFor();
  await connect(page, 'sequenceFlow', 'inclusiveGateway_1', 'receiveTask_2');
  await page.getByRole('status').filter({ hasText: 'cannot have other incoming' }).waitFor();
  await connect(page, 'sequenceFlow', 'inclusiveGateway_1', 'eventBasedGateway_1');
  await page.getByRole('status').filter({ hasText: 'cannot have an incoming' }).waitFor();
  assert.equal(await page.locator('.loop-marker.standard').count(), 1);
  assert.equal(await page.locator('.loop-marker.parallel').count(), 1);
  assert.equal(await page.locator('.loop-marker.sequential').count(), 1);
  assert.equal(await page.locator('.flow-marker.default').count(), 1);
  assert.equal(await page.locator('[data-bpmn-id="inclusiveGateway_1"] .symbol').count(), 1);
  assert.equal(await page.locator('[data-bpmn-id^="sequenceFlow_"]').count(), 6);

  const xml = await download(page).catch(async error => {
    throw new Error(`${error.message}; export status: ${await page.getByRole('status').textContent()}`);
  });
  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent`);
  const evidence = await independent.evaluate(async xml => {
    const viewer = new window.BpmnJS({ container: '#viewer' });
    try {
      const { warnings } = await viewer.importXML(xml);
      const registry = viewer.get('elementRegistry');
      const activity = id => registry.get(id).businessObject;
      const eventGateway = activity('eventBasedGateway_1');
      const send = activity('sendTask_1');
      const receive = activity('receiveTask_1');
      const parallel = activity('receiveTask_2');
      const condition = activity('sequenceFlow_1').conditionExpression;
      return {
        warnings: warnings.map(warning => warning.message),
        gateway: [eventGateway.eventGatewayType, eventGateway.instantiate],
        flow: [activity('exclusiveGateway_1').default.id, condition.$type, condition.body],
        activities: [send.$type, send.loopCharacteristics.$type, send.documentation[0].text,
          receive.$type, receive.loopCharacteristics.$type, receive.loopCharacteristics.isSequential,
          parallel.$type, parallel.loopCharacteristics.$type, parallel.loopCharacteristics.isSequential],
        authoredDetails: [activity('exclusiveGateway_1').gatewayDirection, send.implementation, send.loopCharacteristics.loopCondition.body,
          receive.loopCharacteristics.loopCardinality.body, receive.loopCharacteristics.completionCondition.body,
          parallel.loopCharacteristics.loopCardinality.body],
        notation: ['sendTask_1', 'inclusiveGateway_1', 'eventBasedGateway_1', 'receiveTask_2'].map(id =>
          registry.getGraphics(id).querySelectorAll('path, circle').length),
        exported: (await viewer.saveXML()).xml
      };
    } finally { viewer.destroy(); }
  }, xml);
  assert.deepEqual(evidence.warnings, []);
  assert.deepEqual(evidence.gateway, ['Parallel', true]);
  assert.deepEqual(evidence.flow, ['sequenceFlow_2', 'bpmn:FormalExpression', expression]);
  assert.deepEqual(evidence.activities, ['bpmn:SendTask', 'bpmn:StandardLoopCharacteristics',
    'Send confirmation through the order service.', 'bpmn:ReceiveTask', 'bpmn:MultiInstanceLoopCharacteristics', true,
    'bpmn:ReceiveTask', 'bpmn:MultiInstanceLoopCharacteristics', false]);
  assert.deepEqual(evidence.authoredDetails, ['Diverging', '##WebService', '$remaining > 0', '$count', '$finished = true()', '3']);
  assert.ok(evidence.notation.every(count => count > 0));
  await page.locator('#open-file').setInputFiles({
    name: 'analytic-export.bpmn', mimeType: 'application/xml', buffer: Buffer.from(evidence.exported)
  });
  await page.locator('#document option:checked').filter({ hasText: 'analytic-export.bpmn' }).waitFor({ state: 'attached' });
  assert.equal(await page.locator('.flow-marker.default').count(), 1);
  assert.equal(await page.locator('.loop-marker').count(), 3);
  assert.equal(await page.locator('.loop-marker.parallel').count(), 1);
});

test('exchange analytic event definitions and non-interrupting boundary attachments', async t => {
  const page = await openEditor(t);
  const apply = () => page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  await addElement(page, 'messageStartEvent', 'Process_1');
  await addElement(page, 'userTask', 'Process_1');
  await addElement(page, 'boundaryTimerNonInterrupting', 'userTask_1');
  await page.locator('[name="trigger-timer-kind"]').selectOption('timeDuration');
  await page.locator('[name="trigger-expression"]').fill('PT15M');
  await apply();
  const boundary = page.locator('[data-bpmn-id="boundaryEvent_1"] .shape');
  assert.match(await boundary.getAttribute('class'), /non-interrupting/);
  const originalX = Number(await boundary.getAttribute('cx'));
  await page.locator('[data-bpmn-id="userTask_1"]').press('Enter');
  const hostX = page.locator('[name="shape-x"]');
  await hostX.fill(String(Number(await hostX.inputValue()) + 27));
  await apply();
  assert.equal(Number(await boundary.getAttribute('cx')), originalX + 27);
  await addElement(page, 'signalCatch', 'Process_1');
  await addElement(page, 'conditionalCatch', 'Process_1');
  const condition = '$reviewed = true()';
  await page.locator('[name="trigger-expression"]').fill(condition);
  await apply();
  await addElement(page, 'linkThrow', 'Process_1');
  await page.locator('[name="trigger-link"]').fill('Retry section');
  await apply();
  await addElement(page, 'linkCatch', 'Process_1');
  await page.locator('[name="trigger-link"]').fill('Retry section');
  await apply();
  await addElement(page, 'terminateEndEvent', 'Process_1');

  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'sequenceFlow', 'startEvent_1', 'userTask_1');
  await connect(page, 'sequenceFlow', 'startEvent_1', 'boundaryEvent_1');
  await page.getByRole('status').filter({ hasText: 'cannot leave an end event or enter a start or boundary event' }).waitFor();
  await connect(page, 'sequenceFlow', 'boundaryEvent_1', 'intermediateCatchEvent_1');
  await connect(page, 'sequenceFlow', 'intermediateCatchEvent_1', 'endEvent_1');
  assert.ok(await page.locator('.event-trigger').count() >= 7);

  const xml = await download(page);
  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent`);
  const evidence = await independent.evaluate(async xml => {
    const viewer = new window.BpmnJS({ container: '#viewer' });
    try {
      const { warnings } = await viewer.importXML(xml);
      const registry = viewer.get('elementRegistry');
      const event = id => registry.get(id).businessObject;
      const definition = id => event(id).eventDefinitions[0];
      return {
        warnings: warnings.map(warning => warning.message),
        boundary: [event('boundaryEvent_1').attachedToRef.id, event('boundaryEvent_1').cancelActivity,
          definition('boundaryEvent_1').$type, definition('boundaryEvent_1').timeDuration.body],
        flow: [event('sequenceFlow_2').sourceRef.id, event('sequenceFlow_2').targetRef.id],
        links: [definition('intermediateThrowEvent_1').name, definition('intermediateCatchEvent_3').name],
        condition: definition('intermediateCatchEvent_2').condition.body,
        definitions: ['startEvent_1', 'intermediateCatchEvent_1', 'endEvent_1'].map(id => definition(id).$type),
        outlines: registry.getGraphics('boundaryEvent_1').querySelectorAll('circle').length,
        exported: (await viewer.saveXML()).xml
      };
    } finally { viewer.destroy(); }
  }, xml);
  assert.deepEqual(evidence.warnings, []);
  assert.deepEqual(evidence.boundary, ['userTask_1', false, 'bpmn:TimerEventDefinition', 'PT15M']);
  assert.deepEqual(evidence.flow, ['boundaryEvent_1', 'intermediateCatchEvent_1']);
  assert.deepEqual(evidence.links, ['Retry section', 'Retry section']);
  assert.equal(evidence.condition, condition);
  assert.deepEqual(evidence.definitions, ['bpmn:MessageEventDefinition', 'bpmn:SignalEventDefinition', 'bpmn:TerminateEventDefinition']);
  assert.ok(evidence.outlines >= 2);
  await page.locator('#open-file').setInputFiles({
    name: 'event-export.bpmn', mimeType: 'application/xml', buffer: Buffer.from(evidence.exported)
  });
  await page.locator('#document option:checked').filter({ hasText: 'event-export.bpmn' }).waitFor({ state: 'attached' });
  assert.equal(await boundary.count(), 1);
  await page.locator('[data-bpmn-id="userTask_1"]').press('Enter');
  await page.getByRole('button', { name: 'Delete element' }).click();
  assert.equal(await boundary.count(), 0);
  assert.equal(await page.locator('[data-bpmn-id="sequenceFlow_2"]').count(), 0);
});

test('exchange group categories and named messages connecting analytic event endpoints', async t => {
  const page = await openEditor(t);
  const apply = () => page.getByRole('button', { name: 'Apply changes' }).click();
  await page.locator('#new-type').selectOption('collaboration');
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  for (const name of ['Sender', 'Receiver']) {
    await addElement(page, 'participant');
    await page.locator('[name="label"]').fill(name);
    await page.locator('[name="process"]').selectOption('?new');
    await apply();
  }
  await addElement(page, 'messageEndEvent', 'Process_1');
  await addElement(page, 'messageStartEvent', 'Process_2');
  await addElement(page, 'group', 'Collaboration_1');
  await page.locator('[name="label"]').fill('Order exchange');
  await apply();
  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'messageFlow', 'startEvent_1', 'endEvent_1');
  await page.getByRole('status').filter({ hasText: 'compatible message events' }).waitFor();
  await connect(page, 'messageFlow', 'endEvent_1', 'startEvent_1');
  await page.locator('[name="message"]').selectOption('?new');
  await page.locator('[name="message-name"]').fill('Purchase order');
  await apply();
  for (const id of ['startEvent_1', 'endEvent_1']) {
    await page.locator(`[data-bpmn-id="${id}"]`).press('Enter');
    await page.locator('[name="trigger-reference"]').fill('message_1');
    await apply();
  }
  await addElement(page, 'dataObjectReference', 'Process_1');
  await addElement(page, 'dataObjectReference', 'Process_2');
  await connect(page, 'dataInputAssociation', 'dataObjectReference_2', 'startEvent_1');
  await page.getByRole('status').filter({ hasText: 'compatible message event' }).waitFor();
  await connect(page, 'dataInputAssociation', 'dataObjectReference_1', 'endEvent_1');
  await connect(page, 'dataOutputAssociation', 'startEvent_1', 'dataObjectReference_2');
  assert.equal(await page.locator('.data-association').count(), 2);
  assert.equal(await page.locator('.group-shape').count(), 1);
  assert.equal(await page.locator('.message-flow').count(), 1);
  const xml = await download(page);
  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent`);
  const evidence = await independent.evaluate(async xml => {
    const viewer = new window.BpmnJS({ container: '#viewer' });
    try {
      const { warnings } = await viewer.importXML(xml);
      const root = viewer.getDefinitions().rootElements;
      const collaboration = root.find(element => element.$type === 'bpmn:Collaboration');
      const group = collaboration.artifacts.find(element => element.$type === 'bpmn:Group');
      const flow = collaboration.messageFlows[0];
      const input = flow.sourceRef.dataInputAssociations[0];
      const output = flow.targetRef.dataOutputAssociations[0];
      return {
        warnings: warnings.map(warning => warning.message),
        category: [group.categoryValueRef.id, group.categoryValueRef.value],
        flow: [flow.sourceRef.id, flow.targetRef.id, flow.messageRef.id, flow.messageRef.name],
        triggers: [flow.sourceRef, flow.targetRef].map(event => event.eventDefinitions[0].messageRef.id),
        input: [input.sourceRef[0].id, input.targetRef.id, flow.sourceRef.inputSet.dataInputRefs[0].id],
        output: [output.sourceRef[0].id, output.targetRef.id, flow.targetRef.outputSet.dataOutputRefs[0].id],
        rendered: !!viewer.get('elementRegistry').getGraphics(group.id).querySelector('rect'),
        exported: (await viewer.saveXML()).xml
      };
    } finally { viewer.destroy(); }
  }, xml);
  assert.deepEqual(evidence.warnings, []);
  assert.deepEqual(evidence.category, ['categoryValue_1', 'Order exchange']);
  assert.deepEqual(evidence.flow, ['endEvent_1', 'startEvent_1', 'message_1', 'Purchase order']);
  assert.deepEqual(evidence.triggers, ['message_1', 'message_1']);
  assert.deepEqual(evidence.input, ['dataObjectReference_1', 'dataInput_1', 'dataInput_1']);
  assert.deepEqual(evidence.output, ['dataOutput_1', 'dataObjectReference_2', 'dataOutput_1']);
  assert.ok(evidence.rendered);
  await page.locator('#open-file').setInputFiles({
    name: 'messages-export.bpmn', mimeType: 'application/xml', buffer: Buffer.from(evidence.exported)
  });
  await page.locator('#document option:checked').filter({ hasText: 'messages-export.bpmn' }).waitFor({ state: 'attached' });
  assert.equal(await page.locator('[data-bpmn-id="group_1"] .label').textContent(), 'Order exchange');
  assert.equal(await page.locator('.message-flow').count(), 1);
  assert.equal(await page.locator('.data-association').count(), 2);
});

test('edit and exchange the MIWG A.3.0 boundary exception-flow reference', async t => {
  const page = await openEditor(t);
  const file = path.join(__dirname, 'fixtures', 'A.3.0.bpmn');
  await page.locator('#open-file').setInputFiles(file);
  const id = '_428dcbf5-8e5e-48e0-9c0c-d93003fa8c82';
  const boundary = page.locator(`[data-bpmn-id="${id}"]`);
  await boundary.press('Enter');
  assert.equal(await boundary.locator('.shape.non-interrupting').count(), 1);
  await page.locator('[name="label"]').fill('Review new instructions');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await addElement(page, 'parallelGateway', 'WFP-6-');
  assert.equal(await page.locator('[data-bpmn-id="parallelGateway_1"] .symbol').count(), 1);
  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'sequenceFlow', '_65f5459f-44ae-436d-a089-a91d6d78075b', 'parallelGateway_1');
  await connect(page, 'sequenceFlow', '_2d2d0d29-896f-49f9-8109-77a7304309c5', 'parallelGateway_1');
  const xml = await download(page);
  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent`);
  const result = await independent.evaluate(async ({ xml, id }) => {
    const viewer = new window.BpmnJS({ container: '#viewer' });
    try {
      const { warnings } = await viewer.importXML(xml);
      const registry = viewer.get('elementRegistry');
      const boundary = registry.get(id).businessObject;
      const path = registry.get('_fe023d13-58bc-4f08-b60a-ebe4489f4190');
      return {
        warnings: warnings.map(warning => warning.message),
        boundary: [boundary.name, boundary.attachedToRef.id, boundary.cancelActivity, boundary.eventDefinitions[0].$type],
        route: [path.source.id, path.target.id],
        gatewayMarker: !!registry.getGraphics('parallelGateway_1').querySelector('polygon'),
        exported: (await viewer.saveXML()).xml
      };
    } finally { viewer.destroy(); }
  }, { xml, id });
  assert.deepEqual(result.warnings, []);
  assert.deepEqual(result.boundary, ['Review new instructions', '_1ae31d1b-2559-4f78-a3ec-47986a49db48', false, 'bpmn:MessageEventDefinition']);
  assert.deepEqual(result.route, [id, '_72204cd7-709c-4656-9554-3ae29b3844ce']);
  assert.ok(result.gatewayMarker);
  await page.locator('#open-file').setInputFiles({
    name: 'boundary-reference-export.bpmn', mimeType: 'application/xml', buffer: Buffer.from(result.exported)
  });
  await page.locator('#document option:checked').filter({ hasText: 'boundary-reference-export.bpmn' }).waitFor({ state: 'attached' });
  assert.equal(await boundary.locator('.label').textContent(), 'Review new instructions');
  assert.equal(await boundary.locator('.shape.non-interrupting').count(), 1);
});

test('exchange local XML Schema and WSDL 2.0 references with an editable XPath assignment', async t => {
  const page = await openEditor(t, true);
  const fixture = path.join(__dirname, 'fixtures', 'typed-service');
  await page.locator('#open-folder').setInputFiles(fixture);
  await page.locator('#document option:checked').filter({ hasText: 'order.bpmn' }).waitFor({ state: 'attached' });
  assert.match(await page.getByRole('status').textContent(), /order\.bpmn · \d+ diagram elements/);
  await page.locator('[data-bpmn-id="Task_Order"]').press('Enter');
  const apply = () => page.getByRole('button', { name: 'Apply changes' }).click();
  const operation = page.locator('[name="service-operation"]');
  assert.equal(await operation.inputValue(), 'Operation_Check');
  assert.equal(await page.locator('#service-binding').textContent(), 'services/order.wsdl · OrderOperations / checkOrder');
  await operation.fill('Operation_NotDefined');
  await apply();
  await page.getByRole('status').filter({ hasText: 'resolved in an imported WSDL' }).waitFor();
  await operation.fill('Operation_Expedite');
  await apply();
  assert.equal(await page.locator('#service-binding').textContent(), 'services/order.wsdl · OrderOperations / expediteOrder');
  await page.locator('[data-bpmn-id="Reference_Order"]').press('Enter');
  const schema = page.locator('[name="schema-type"]');
  assert.equal(await schema.inputValue(), 'order:OrderType');
  await schema.fill('order:NoSuchOrder');
  await apply();
  await page.getByRole('status').filter({ hasText: 'declared XML Schema' }).waitFor();
  await schema.fill('order:ExpressOrderType');
  await apply();
  await page.locator('[data-bpmn-id="Mapping_Order"]').press('Enter');
  const from = page.locator('[name="xpath-from"]');
  const to = page.locator('[name="xpath-to"]');
  assert.equal(await from.inputValue(), 'order:orderId/text()');
  await to.fill('');
  await apply();
  await page.getByRole('status').filter({ hasText: 'needs both From and To' }).waitFor();
  await from.fill('order:priority/text()');
  await to.fill('order:priority');
  await page.getByRole('button', { name: 'Add assignment', exact: true }).click();
  await page.locator('[name="xpath-from-2"]').fill('order:orderId/text()');
  await page.locator('[name="xpath-to-2"]').fill('order:orderId');
  await page.locator('[name="xpath-transformation"]').fill('./order:ExpressOrder');
  await apply();

  await page.getByRole('button', { name: 'Export folder' }).click();
  await page.getByRole('status').filter({ hasText: 'Exported 3 bundle files.' }).waitFor();
  const bundle = await page.evaluate(async () => {
    const root = await navigator.storage.getDirectory();
    const bytes = async (directory, name) => (await (await directory.getFileHandle(name)).getFile()).text();
    return {
      xml: await bytes(root, 'order.bpmn'),
      schema: await bytes(await root.getDirectoryHandle('types'), 'order.xsd'),
      service: await bytes(await root.getDirectoryHandle('services'), 'order.wsdl')
    };
  });
  assert.equal(bundle.schema, await fs.readFile(path.join(fixture, 'types', 'order.xsd'), 'utf8'));
  assert.equal(bundle.service, await fs.readFile(path.join(fixture, 'services', 'order.wsdl'), 'utf8'));

  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent`);
  const evidence = await independent.evaluate(async xml => {
    const viewer = new window.BpmnJS({ container: '#viewer' });
    try {
      const { warnings } = await viewer.importXML(xml);
      const registry = viewer.get('elementRegistry');
      const task = registry.get('Task_Order').businessObject;
      const data = registry.get('Reference_Order').businessObject.dataObjectRef;
      const [mapping] = task.dataInputAssociations;
      return {
        warnings: warnings.map(warning => warning.message),
        imports: viewer.getDefinitions().imports.map(item => [item.importType, item.location]),
        operation: [task.operationRef.id, task.operationRef.implementationRef, task.operationRef.$parent.implementationRef],
        item: [data.itemSubjectRef.id, data.itemSubjectRef.structureRef],
        endpoints: [mapping.sourceRef[0].id, mapping.targetRef.id],
        assignments: mapping.assignment.map(assignment => [assignment.from.body, assignment.to.body,
          assignment.from.language, assignment.to.language]),
        transformation: [mapping.transformation.body, mapping.transformation.language],
        exported: (await viewer.saveXML()).xml
      };
    } finally { viewer.destroy(); }
  }, bundle.xml);
  assert.deepEqual(evidence.warnings, []);
  assert.deepEqual(evidence.imports, [
    ['http://www.w3.org/2001/XMLSchema', 'types/order.xsd'], ['http://www.w3.org/TR/wsdl20/', 'services/order.wsdl']
  ]);
  assert.deepEqual(evidence.operation, ['Operation_Expedite', 'svc:expediteOrder', 'svc:OrderOperations']);
  assert.deepEqual(evidence.item, ['itemDefinition_1', 'order:ExpressOrderType']);
  assert.deepEqual(evidence.endpoints, ['Reference_Order', 'Input_Order']);
  const xpath = 'http://www.w3.org/1999/XPath';
  assert.deepEqual(evidence.assignments, [
    ['order:priority/text()', 'order:priority', xpath, xpath], ['order:orderId/text()', 'order:orderId', xpath, xpath]
  ]);
  assert.deepEqual(evidence.transformation, ['./order:ExpressOrder', xpath]);
  await page.locator('#open-file').setInputFiles({
    name: 'typed-export.bpmn', mimeType: 'application/xml', buffer: Buffer.from(evidence.exported)
  });
  await page.locator('#document option:checked').filter({ hasText: 'typed-export.bpmn' }).waitFor({ state: 'attached' });
  assert.match(await page.getByRole('status').textContent(), /Missing local imports:/);
  assert.match(await page.getByRole('status').textContent(), /Task_Order WSDL operation/);
  await page.locator('[data-bpmn-id="Mapping_Order"]').press('Enter');
  assert.equal(await to.inputValue(), 'order:priority');
  await page.getByRole('button', { name: 'Remove assignment 1' }).click();
  await apply();
  assert.equal(await to.inputValue(), 'order:orderId');
});

test('exchange collaboration conversations, grouped messages and nested participant links', async t => {
  const page = await openEditor(t);
  const apply = () => page.getByRole('button', { name: 'Apply changes' }).click();
  await page.locator('#new-type').selectOption('collaboration');
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  for (const name of ['Designer', 'Supplier']) {
    await addElement(page, 'participant');
    await page.locator('[name="label"]').fill(name);
    await page.locator('[name="process"]').selectOption('?new');
    await apply();
  }
  await addElement(page, 'sendTask', 'Process_1');
  await addElement(page, 'receiveTask', 'Process_2');
  await addElement(page, 'conversation', 'Collaboration_1');
  await page.getByRole('status').filter({ hasText: 'Conversation needs at least two participants' }).waitFor();
  await page.locator('[name="label"]').fill('Design exchange');
  await apply();
  await addElement(page, 'subConversation', 'Collaboration_1');
  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'messageFlow', 'sendTask_1', 'receiveTask_1');
  await page.locator('[name="label"]').fill('Design feedback');
  await page.locator('[name="message"]').selectOption('?new');
  await page.locator('[name="message-name"]').fill('Design feedback payload');
  await apply();
  await connect(page, 'conversationLink', 'participant_1', 'participant_2');
  await page.getByRole('status').filter({ hasText: 'link' }).filter({ hasText: 'connect a conversation' }).waitFor();
  await connect(page, 'conversationLink', 'sendTask_1', 'conversation_1');
  await connect(page, 'conversationLink', 'conversation_1', 'participant_2');
  await page.locator('[data-bpmn-id="conversation_1"]').press('Enter');
  await page.locator('[name="conversation-messages"]').selectOption('messageFlow_1');
  await apply();
  await page.locator('[name="correlation-name"]').fill('Design identifier');
  await page.locator('[name="correlation-xpath"]').fill('designId/text()');
  await page.getByRole('button', { name: 'Add correlation key' }).click();
  assert.match(await page.locator('#correlation-keys').textContent(), /Design identifier/);
  await connect(page, 'conversationLink', 'participant_1', 'subConversation_1');
  await connect(page, 'conversationLink', 'participant_2', 'subConversation_1');
  await addElement(page, 'conversation', 'subConversation_1');
  await connect(page, 'conversationLink', 'participant_1', 'conversation_2');
  await connect(page, 'conversationLink', 'participant_2', 'conversation_2');
  assert.equal(await page.locator('.conversation-link-center').count(), 6);
  assert.equal(await page.locator('.conversation-marker').count(), 1);
  const xml = await download(page);
  const { BpmnModdle } = await import('bpmn-moddle');
  const original = await new BpmnModdle().fromXML(xml);
  assert.equal(original.warnings.length, 1);
  assert.match(original.warnings[0].message, /unknown type <bpmn:MessageFlowRef>/);
  const descriptor = await bpmnSchemaParticipantDescriptor();
  const messageReference = descriptor.types.find(type => type.name === 'ConversationNode').properties
    .find(property => property.name === 'messageFlowRefs');
  // Semantic.xsd spells the XML child of tConversationNode in the singular.
  messageReference.name = 'messageFlowRef';
  const messagePath = descriptor.types.find(type => type.name === 'CorrelationPropertyRetrievalExpression').properties
    .find(property => property.name === 'messagePath');
  // The concrete expression still uses the property tag in Semantic.xsd.
  messagePath.xml = { serialize: 'property' };
  const moddle = new BpmnModdle({ bpmn: descriptor });
  const { rootElement: definitions, warnings } = await moddle.fromXML(xml);
  const collaboration = definitions.rootElements.find(element => element.$type === 'bpmn:Collaboration');
  const [atomic, compound] = collaboration.conversations;
  assert.deepEqual(warnings, []);
  assert.deepEqual([atomic.name, ...atomic.participantRef.map(party => party.id), ...atomic.messageFlowRef.map(flow => flow.id)],
    ['Design exchange', 'participant_1', 'participant_2', 'messageFlow_1']);
  const [key] = atomic.correlationKeys;
  const [retrieval] = key.correlationPropertyRef[0].correlationPropertyRetrievalExpression;
  assert.deepEqual([key.name, retrieval.messageRef.id, retrieval.messagePath.body, retrieval.messagePath.language],
    ['Design identifier', 'message_1', 'designId/text()', 'http://www.w3.org/1999/XPath']);
  assert.deepEqual(compound.conversationNodes.map(node => [node.id, ...node.participantRef.map(party => party.id)]),
    [['conversation_2', 'participant_1', 'participant_2']]);
  assert.deepEqual(collaboration.conversationLinks.map(link => [link.sourceRef.id, link.targetRef.id]), [
    ['sendTask_1', 'conversation_1'], ['conversation_1', 'participant_2'],
    ['participant_1', 'subConversation_1'], ['participant_2', 'subConversation_1'],
    ['participant_1', 'conversation_2'], ['participant_2', 'conversation_2']
  ]);
  assert.deepEqual(definitions.diagrams[0].plane.planeElement
    .filter(drawing => drawing.bpmnElement.$type === 'bpmn:ConversationLink').map(drawing => drawing.waypoint.length), Array(6).fill(2));
  definitions.rootElements.push(moddle.create('bpmn:GlobalConversation', {
    id: 'Reusable_1',
    name: 'Reusable exchange',
    participants: [
      moddle.create('bpmn:Participant', { id: 'Role_Design', name: 'Design role' }),
      moddle.create('bpmn:Participant', { id: 'Role_Supply', name: 'Supply role' })
    ]
  }));
  const { xml: exported } = await moddle.toXML(definitions, { format: true });
  await page.locator('#open-file').setInputFiles({
    name: 'conversation-export.bpmn', mimeType: 'application/xml', buffer: Buffer.from(exported)
  });
  await page.locator('#document option:checked').filter({ hasText: 'conversation-export.bpmn' }).waitFor({ state: 'attached' });
  assert.equal(await page.locator('.conversation-link-center').count(), 6);
  await addElement(page, 'callConversation', 'Collaboration_1');
  await page.locator('[name="called-collaboration"]').fill('Reusable_1');
  await apply();
  assert.match(await page.getByRole('status').textContent(), /Edited conversation-export\.bpmn/);
  assert.equal(await page.locator('[data-bpmn-id="callConversation_1"] .conversation-marker').count(), 0);
  await connect(page, 'conversationLink', 'participant_1', 'callConversation_1');
  await connect(page, 'conversationLink', 'participant_2', 'callConversation_1');
  await page.locator('[data-bpmn-id="callConversation_1"]').press('Enter');
  await page.locator('[name="inner-participant"]').selectOption('Role_Design');
  await page.locator('[name="outer-participant"]').selectOption('participant_1');
  await page.getByRole('button', { name: 'Add participant mapping' }).click();
  assert.match(await page.locator('#participant-mappings').textContent(), /Design role → Designer/);
  assert.equal(await page.locator('[data-bpmn-id="conversationLink_7"] .label').textContent(), 'Design role');
  await page.locator('[data-bpmn-id="conversationLink_1"]').press('Enter');
  await page.getByRole('button', { name: 'Delete element' }).click();
  const edited = await download(page);
  assert.match(edited, /calledCollaborationRef="Reusable_1"/);
  const { rootElement: rewritten, warnings: remaining } = await moddle.fromXML(edited);
  const [rewrittenAtomic, , call] = rewritten.rootElements.find(element => element.$type === 'bpmn:Collaboration').conversations;
  assert.deepEqual(remaining, []);
  assert.equal(call.calledCollaborationRef.id, 'Reusable_1');
  assert.deepEqual(call.participantAssociations.map(pair => [pair.innerParticipantRef.id, pair.outerParticipantRef.id]),
    [['Role_Design', 'participant_1']]);
  assert.deepEqual(rewrittenAtomic.participantRef.map(party => party.id), ['participant_2']);
  assert.deepEqual(rewrittenAtomic.messageFlowRef ?? [], []);
  await page.locator('#new-type').selectOption('globalConversation');
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  await page.locator('#document option:checked').filter({ hasText: 'globalConversation.bpmn' }).waitFor({ state: 'attached' });
  assert.deepEqual(await page.locator('#shape-kind option').allTextContents(), ['Pool']);
  await addElement(page, 'participant');
  assert.equal(await page.locator('[name="process"]').isVisible(), false);
});

test('create reusable BPMN service, message and item bindings from a local WSDL 2.0 operation', async t => {
  const page = await openEditor(t);
  const fixture = path.join(__dirname, 'fixtures', 'typed-service');
  await page.locator('#open-folder').setInputFiles(fixture);
  await page.locator('#document option:checked').filter({ hasText: 'order.bpmn' }).waitFor({ state: 'attached' });
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  await page.locator('#document option:checked').filter({ hasText: 'process.bpmn' }).waitFor({ state: 'attached' });
  await addElement(page, 'serviceTask', 'Process_1');
  const binding = page.locator('[name="wsdl-operation"]');
  for (let attempt = 0; attempt < 2; attempt += 1) {
    await binding.selectOption({ label: 'OrderOperations / amendOrder · services/order.wsdl' });
    await page.getByRole('button', { name: 'Apply changes' }).click();
    assert.equal(await page.locator('#service-binding').textContent(), 'services/order.wsdl · OrderOperations / amendOrder');
  }
  const xml = await download(page);
  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent`);
  const output = await independent.evaluate(async xml => {
    const viewer = new window.BpmnJS({ container: '#viewer' });
    try {
      const { warnings } = await viewer.importXML(xml);
      const model = viewer.getDefinitions();
      const task = viewer.get('elementRegistry').get('serviceTask_1').businessObject;
      const operation = task.operationRef;
      return {
        warnings: warnings.map(warning => warning.message),
        imports: model.imports.map(source => [source.importType, source.location]),
        interface: [operation.$parent.implementationRef, operation.$parent.operations.length],
        messaging: [operation.inMessageRef, operation.outMessageRef].map(message => message.itemRef.structureRef),
        binding: [operation.implementationRef, operation.name],
        ports: [task.ioSpecification.dataInputs, task.ioSpecification.dataOutputs]
          .map(ports => ports.map(port => [port.name, port.itemSubjectRef.structureRef])),
        sets: [task.ioSpecification.inputSets[0].dataInputRefs[0].id, task.ioSpecification.outputSets[0].dataOutputRefs[0].id]
      };
    } finally { viewer.destroy(); }
  }, xml);
  assert.deepEqual(output.warnings, []);
  assert.deepEqual(output.imports, [
    ['http://www.w3.org/TR/wsdl20/', 'services/order.wsdl'], ['http://www.w3.org/2001/XMLSchema', 'types/order.xsd']
  ]);
  assert.deepEqual(output.interface, ['wsdl1:OrderOperations', 1]);
  assert.deepEqual(output.messaging, ['types1:Order', 'types1:ExpressOrder']);
  assert.deepEqual(output.binding, ['wsdl1:amendOrder', 'amendOrder']);
  assert.deepEqual(output.ports, [[['amendOrder input', 'types1:Order']], [['amendOrder output', 'types1:ExpressOrder']]]);
  assert.deepEqual(output.sets, ['dataInput_1', 'dataOutput_1']);
});

test('author and exchange process transaction cancellation', async t => {
  const page = await openEditor(t);
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  await addElement(page, 'startEvent', 'Process_1');
  await addElement(page, 'transaction', 'Process_1');
  await addElement(page, 'task', 'Process_1');
  await addElement(page, 'expandedSubProcess', 'Process_1');
  await addElement(page, 'endEvent', 'Process_1');
  await addElement(page, 'endEvent', 'Process_1');
  await addElement(page, 'startEvent', 'transaction_1');

  const attachmentOptions = () => page.locator('#shape-scope option').evaluateAll(options =>
    options.map(option => option.value).filter(Boolean));
  await page.locator('#shape-kind').selectOption('cancelEndEvent');
  assert.deepEqual(await attachmentOptions(), ['transaction_1']);
  await addElement(page, 'cancelEndEvent', 'transaction_1');
  await page.locator('#shape-kind').selectOption('boundaryCancel');
  assert.deepEqual(await attachmentOptions(), ['transaction_1']);
  await addElement(page, 'boundaryCancel', 'transaction_1');
  const rollback = page.locator('[data-bpmn-id="boundaryEvent_1"]');
  const abort = page.locator('[data-bpmn-id="endEvent_3"]');
  assert.equal(await rollback.locator('path.symbol.event-trigger').count(), 1);
  assert.equal(await rollback.locator('ellipse.non-interrupting').count(), 0);
  assert.equal(await abort.locator('path.filled-symbol.event-trigger').count(), 1);

  await page.getByText('Connect elements', { exact: true }).click();
  const flow = (source, target) => connect(page, 'sequenceFlow', source, target);
  await flow('transaction_1', 'boundaryEvent_1');
  await page.getByRole('status').filter({ hasText: 'cannot leave an end event or enter a start or boundary event' }).waitFor();
  await flow('endEvent_3', 'endEvent_1');
  await page.getByRole('status').filter({ hasText: 'cannot leave an end event or enter a start or boundary event' }).waitFor();
  await flow('boundaryEvent_1', 'endEvent_3');
  await page.getByRole('status').filter({ hasText: 'Sequence flows must stay within one process or subprocess' }).waitFor();
  await flow('startEvent_1', 'transaction_1');
  await flow('transaction_1', 'endEvent_1');
  await flow('startEvent_2', 'endEvent_3');
  await flow('boundaryEvent_1', 'task_1');
  await flow('task_1', 'endEvent_2');

  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent-choreography`);
  const choreographyXml = await fs.readFile(path.join(__dirname, 'fixtures', 'chor-js', 'oneTask.bpmn'), 'utf8');
  const exchange = await independent.evaluate(async ({ processXml, choreographyXml }) => {
    const parser = new DOMParser();
    const process = parser.parseFromString(processXml, 'application/xml');
    const choreography = parser.parseFromString(choreographyXml, 'application/xml');
    const diagram = process.getElementsByTagNameNS('http://www.omg.org/spec/BPMN/20100524/DI', 'BPMNDiagram')[0];
    for (const element of choreography.documentElement.children) {
      const imported = process.importNode(element, true);
      if (imported.localName === 'BPMNDiagram') process.documentElement.append(imported);
      else process.documentElement.insertBefore(imported, diagram);
    }
    const modeler = new window.ChorJS({ container: '#viewer' });
    try {
      await modeler.importXML(new XMLSerializer().serializeToString(process), 'Choreography');
      const independentTask = modeler.get('elementRegistry').get('ChoreographyTask_Activity');
      modeler.get('modeling').updateLabel(independentTask, 'Reviewed choreography');
      return { diagram: diagram.getAttribute('id'), ...(await modeler.saveXML({ format: true })) };
    } finally {
      modeler.destroy();
    }
  }, { processXml: await download(page), choreographyXml });
  assert.match(exchange.xml, /name="Reviewed choreography"/);
  await independent.goto(`${origin}/independent`);
  const checked = await independent.evaluate(async ({ xml, diagram }) => {
    const viewer = new window.BpmnJS({ container: '#viewer' });
    try {
      await viewer.importXML(xml, diagram);
      const registry = viewer.get('elementRegistry');
      const transaction = registry.get('transaction_1');
      const cancellation = registry.get('endEvent_3');
      const boundary = registry.get('boundaryEvent_1');
      return {
        transaction: transaction.businessObject.$type,
        cancellation: [cancellation.parent.id, cancellation.businessObject.eventDefinitions[0].$type,
          cancellation.incoming.map(edge => edge.source.id), cancellation.outgoing.length],
        boundary: [boundary.host.id, boundary.businessObject.attachedToRef.id, boundary.businessObject.eventDefinitions[0].$type,
          boundary.businessObject.cancelActivity, boundary.incoming.length, boundary.outgoing.map(edge => edge.target.id)],
        normal: transaction.outgoing.map(edge => edge.target.id),
        boundaryOnOutline: boundary.y + boundary.height / 2 === transaction.y + transaction.height
      };
    } finally {
      viewer.destroy();
    }
  }, exchange);
  assert.deepEqual(checked, {
    transaction: 'bpmn:Transaction',
    cancellation: ['transaction_1', 'bpmn:CancelEventDefinition', ['startEvent_2'], 0],
    boundary: ['transaction_1', 'transaction_1', 'bpmn:CancelEventDefinition', true, 0, ['task_1']],
    normal: ['endEvent_1'],
    boundaryOnOutline: true
  });
  await page.locator('#open-file').setInputFiles({
    name: 'transaction-and-choreography.bpmn', mimeType: 'application/xml', buffer: Buffer.from(exchange.xml)
  });
  await rollback.locator('path.event-trigger').waitFor();
  await abort.locator('path.event-trigger').waitFor();
  await page.locator('#open-file').setInputFiles(path.join(__dirname, 'fixtures', 'transaction-cancellation.bpmn'));
  await page.locator('[data-bpmn-id="Rollback"] path.event-trigger').waitFor();
  assert.match(await download(page), /<bpmn:eventDefinitionRef>CancelBookingDefinition<\/bpmn:eventDefinitionRef>/);
});

test('author and exchange a process compensation handler', async t => {
  const page = await openEditor(t);
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  await addElement(page, 'transaction', 'Process_1');
  await addElement(page, 'startEvent', 'transaction_1');
  await addElement(page, 'serviceTask', 'transaction_1');
  await addElement(page, 'serviceTask', 'transaction_1');
  await addElement(page, 'endEvent', 'transaction_1');
  await addElement(page, 'boundaryCompensation', 'serviceTask_1');

  const apply = () => page.getByRole('button', { name: 'Apply changes' }).click();
  const compensated = page.locator('[name="compensation"]');
  const reserve = page.locator('[data-bpmn-id="serviceTask_1"] .shape');
  const handler = page.locator('[data-bpmn-id="serviceTask_2"]');
  const boundary = page.locator('[data-bpmn-id="boundaryEvent_1"]');
  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'sequenceFlow', 'startEvent_1', 'serviceTask_1');
  await connect(page, 'sequenceFlow', 'serviceTask_1', 'endEvent_1');
  await reserve.click();
  await compensated.check();
  await apply();
  const outsideNormal = page.getByRole('status').filter({ hasText: 'Keep a compensation activity outside normal sequence flow' });
  await outsideNormal.waitFor();
  await connect(page, 'association', 'boundaryEvent_1', 'serviceTask_2');
  await page.getByRole('status').filter({ hasText: 'Choose a marked compensation activity' }).waitFor();
  await handler.locator('.shape').click();
  await compensated.check();
  await page.locator('[name="loop-kind"]').selectOption('standard');
  await apply();
  assert.equal(await handler.locator('.compensation-marker').count(), 1);
  assert.equal(await handler.locator('.loop-marker.standard').count(), 1);
  assert.equal(await boundary.locator('.event-trigger').count(), 1);
  assert.equal(await boundary.locator('ellipse.non-interrupting').count(), 0);

  await connect(page, 'association', 'serviceTask_2', 'boundaryEvent_1');
  await page.getByRole('status').filter({ hasText: 'Start the compensation association at the boundary event' }).waitFor();
  await connect(page, 'sequenceFlow', 'boundaryEvent_1', 'endEvent_1');
  await page.getByRole('status').filter({ hasText: 'Use an association from a Compensation Boundary event' }).waitFor();
  await connect(page, 'sequenceFlow', 'serviceTask_2', 'endEvent_1');
  await outsideNormal.waitFor();
  await connect(page, 'association', 'boundaryEvent_1', 'serviceTask_2');
  assert.equal(await page.locator('[name="association-direction"]').inputValue(), 'One');
  await handler.locator('.shape').click();
  await compensated.uncheck();
  await apply();
  await page.getByRole('status').filter({ hasText: 'Remove the compensation association before clearing' }).waitFor();

  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent`);
  const checked = await independent.evaluate(async xml => {
    const viewer = new window.BpmnJS({ container: '#viewer' });
    try {
      await viewer.importXML(xml);
      const registry = viewer.get('elementRegistry');
      const catchEvent = registry.get('boundaryEvent_1');
      const handler = registry.get('serviceTask_2');
      const association = registry.get('association_1');
      return {
        attachment: [catchEvent.host.id, catchEvent.businessObject.eventDefinitions[0].$type],
        handler: [handler.businessObject.isForCompensation, handler.businessObject.loopCharacteristics.$type,
          handler.incoming.map(edge => edge.id), handler.outgoing.length],
        link: [association.source.id, association.target.id, association.businessObject.associationDirection],
        ...(await viewer.saveXML({ format: true }))
      };
    } finally {
      viewer.destroy();
    }
  }, await download(page));
  assert.deepEqual(checked.attachment, ['serviceTask_1', 'bpmn:CompensateEventDefinition']);
  assert.deepEqual(checked.handler, [true, 'bpmn:StandardLoopCharacteristics', ['association_1'], 0]);
  assert.deepEqual(checked.link, ['boundaryEvent_1', 'serviceTask_2', 'One']);
  await page.locator('#open-file').setInputFiles({
    name: 'compensation-exchange.bpmn', mimeType: 'application/xml', buffer: Buffer.from(checked.xml)
  });
  await handler.locator('.compensation-marker').waitFor();
  await handler.locator('.shape').click();
  assert.equal(await compensated.isChecked(), true);
  await page.locator('#open-file').setInputFiles(path.join(__dirname, 'fixtures', 'transaction-compensation.bpmn'));
  await page.locator('[data-bpmn-id="Compensation"] path.event-trigger').waitFor();
  await page.locator('[data-bpmn-id="ReleaseRoom"] .compensation-marker').waitFor();
  assert.match(await download(page), /<bpmn:eventDefinitionRef>UndoDefinition<\/bpmn:eventDefinitionRef>/);
});

test('exchange additional process tasks, complex branching and specialized subprocesses', async t => {
  const page = await openEditor(t);
  const apply = () => page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  await addElement(page, 'manualTask', 'Process_1');
  await addElement(page, 'complexGateway', 'Process_1');
  await page.locator('[name="complex-activation"]').fill('$approvedCount >= 2');
  await apply();
  await addElement(page, 'eventSubProcess', 'Process_1');
  await addElement(page, 'startEvent', 'subProcess_1');
  await page.getByRole('status').filter({ hasText: 'needs one start event with a trigger' }).waitFor();
  await addElement(page, 'signalStartEvent', 'subProcess_1');
  await addElement(page, 'userTask', 'subProcess_1');
  await addElement(page, 'messageStartEvent', 'subProcess_1');
  await page.getByRole('status').filter({ hasText: 'needs one start event with a trigger' }).waitFor();
  await addElement(page, 'adHocSubProcess', 'Process_1');
  await page.locator('[name="ad-hoc-ordering"]').selectOption('Sequential');
  await page.locator('[name="ad-hoc-completion"]').fill('$reviewed = true()');
  await apply();
  await addElement(page, 'endEvent', 'adHocSubProcess_1');
  await page.getByRole('status').filter({ hasText: 'cannot contain start or end events' }).waitFor();
  await addElement(page, 'businessRuleTask', 'adHocSubProcess_1');
  await addElement(page, 'scriptTask', 'adHocSubProcess_1');
  await page.locator('[name="script-format"]').fill('application/javascript');
  await page.locator('[name="script-body"]').fill('orderStatus = "reviewed";');
  await apply();
  await addElement(page, 'transaction', 'Process_1');
  await page.locator('[name="transaction-method"]').fill('##Store');
  await apply();
  await addElement(page, 'serviceTask', 'transaction_1');

  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'sequenceFlow', 'manualTask_1', 'subProcess_1');
  await page.getByRole('status').filter({ hasText: 'cannot have incoming or outgoing sequence flows' }).waitFor();
  await connect(page, 'sequenceFlow', 'startEvent_1', 'userTask_1');
  await connect(page, 'sequenceFlow', 'complexGateway_1', 'transaction_1');
  await page.locator('[name="sequence-kind"]').selectOption('conditional');
  await page.locator('[name="condition"]').fill('$hasCapacity = true()');
  await apply();
  await connect(page, 'sequenceFlow', 'manualTask_1', 'complexGateway_1');
  await connect(page, 'sequenceFlow', 'adHocSubProcess_1', 'complexGateway_1');
  assert.equal(await page.locator('.event-subprocess').count(), 1);
  assert.equal(await page.locator('.transaction-outline').count(), 1);
  assert.equal(await page.locator('.ad-hoc-marker').count(), 1);
  const xml = await download(page);

  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent`);
  const output = await independent.evaluate(async xml => {
    const viewer = new window.BpmnJS({ container: '#viewer' });
    try {
      const { warnings } = await viewer.importXML(xml);
      const registry = viewer.get('elementRegistry');
      const model = id => registry.get(id).businessObject;
      const script = model('scriptTask_1');
      const adHoc = model('adHocSubProcess_1');
      const event = model('subProcess_1');
      const transaction = model('transaction_1');
      return {
        warnings: warnings.map(warning => warning.message),
        script: [script.$type, script.scriptFormat, script.script],
        kinds: [model('manualTask_1').$type, model('businessRuleTask_1').$type],
        scopes: [event, adHoc, transaction].map(parent => parent.flowElements.map(element => element.id)),
        event: [event.triggeredByEvent, model('startEvent_1').eventDefinitions[0].$type],
        adHoc: [adHoc.ordering, adHoc.completionCondition.body],
        transaction: transaction.method,
        gateway: [model('complexGateway_1').activationCondition.body, model('sequenceFlow_2').conditionExpression.body],
        expanded: viewer.getDefinitions().diagrams[0].plane.planeElement.filter(drawing =>
          ['subProcess_1', 'adHocSubProcess_1', 'transaction_1'].includes(drawing.bpmnElement.id)).map(drawing => drawing.isExpanded),
        exported: (await viewer.saveXML()).xml
      };
    } finally { viewer.destroy(); }
  }, xml);
  assert.deepEqual(output.warnings, []);
  assert.deepEqual(output.script, ['bpmn:ScriptTask', 'application/javascript', 'orderStatus = "reviewed";']);
  assert.deepEqual(output.kinds, ['bpmn:ManualTask', 'bpmn:BusinessRuleTask']);
  assert.deepEqual(output.scopes, [['startEvent_1', 'userTask_1', 'sequenceFlow_1'], ['businessRuleTask_1', 'scriptTask_1'], ['serviceTask_1']]);
  assert.deepEqual(output.event, [true, 'bpmn:SignalEventDefinition']);
  assert.deepEqual(output.adHoc, ['Sequential', '$reviewed = true()']);
  assert.equal(output.transaction, '##Store');
  assert.deepEqual(output.gateway, ['$approvedCount >= 2', '$hasCapacity = true()']);
  assert.deepEqual(output.expanded, [true, true, true]);
  await page.locator('#open-file').setInputFiles({
    name: 'extra-process-export.bpmn', mimeType: 'application/xml', buffer: Buffer.from(output.exported)
  });
  await page.locator('#document option:checked').filter({ hasText: 'extra-process-export.bpmn' }).waitFor({ state: 'attached' });
  assert.equal(await page.locator('.transaction-outline').count(), 1);
  assert.equal(await page.locator('.event-subprocess').count(), 1);
  assert.equal(await page.locator('.ad-hoc-marker').count(), 1);
});

test('author and exchange every Analytic event palette variant', async t => {
  const page = await openEditor(t);
  const variants = [
    ['messageStartEvent', 'StartEvent', 'Message'],
    ['timerStartEvent', 'StartEvent', 'Timer'],
    ['signalStartEvent', 'StartEvent', 'Signal'],
    ['conditionalStartEvent', 'StartEvent', 'Conditional'],
    ['messageEndEvent', 'EndEvent', 'Message'],
    ['signalEndEvent', 'EndEvent', 'Signal'],
    ['terminateEndEvent', 'EndEvent', 'Terminate'],
    ['errorEndEvent', 'EndEvent', 'Error'],
    ['escalationEndEvent', 'EndEvent', 'Escalation'],
    ['messageCatch', 'IntermediateCatchEvent', 'Message'],
    ['messageThrow', 'IntermediateThrowEvent', 'Message'],
    ['timerCatch', 'IntermediateCatchEvent', 'Timer'],
    ['signalCatch', 'IntermediateCatchEvent', 'Signal'],
    ['signalThrow', 'IntermediateThrowEvent', 'Signal'],
    ['escalationThrow', 'IntermediateThrowEvent', 'Escalation'],
    ['conditionalCatch', 'IntermediateCatchEvent', 'Conditional'],
    ['linkCatch', 'IntermediateCatchEvent', 'Link'],
    ['linkThrow', 'IntermediateThrowEvent', 'Link'],
    ['boundaryMessage', 'BoundaryEvent', 'Message', true],
    ['boundaryMessageNonInterrupting', 'BoundaryEvent', 'Message', false],
    ['boundaryTimer', 'BoundaryEvent', 'Timer', true],
    ['boundaryTimerNonInterrupting', 'BoundaryEvent', 'Timer', false],
    ['boundarySignal', 'BoundaryEvent', 'Signal', true],
    ['boundarySignalNonInterrupting', 'BoundaryEvent', 'Signal', false],
    ['boundaryConditional', 'BoundaryEvent', 'Conditional', true],
    ['boundaryConditionalNonInterrupting', 'BoundaryEvent', 'Conditional', false],
    ['boundaryError', 'BoundaryEvent', 'Error', true],
    ['boundaryEscalationNonInterrupting', 'BoundaryEvent', 'Escalation', false]
  ];
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  await page.locator('#document option:checked').filter({ hasText: 'process.bpmn' }).waitFor({ state: 'attached' });
  const authored = await page.evaluate(cases => {
    const palette = document.getElementById('shape-kind');
    const scope = document.getElementById('shape-scope');
    const form = document.getElementById('shape-maker');
    const props = document.getElementById('properties');
    function add(type, context) {
      palette.value = type;
      palette.dispatchEvent(new Event('change'));
      scope.value = context;
      form.requestSubmit();
      const selected = document.querySelector('#drawing .selected');
      if (!selected) throw new Error(`Could not add ${type}: ${document.getElementById('status').textContent}`);
      return selected.dataset.bpmnId;
    }

    return cases.map(([variant, kind, trigger]) => {
      const attached = kind === 'BoundaryEvent' ? add('task', 'Process_1') : null;
      const id = add(variant, attached ?? 'Process_1');
      if (trigger === 'Timer') {
        props.elements.namedItem('trigger-timer-kind').value = 'timeDuration';
        props.elements.namedItem('trigger-expression').value = 'PT5M';
        props.requestSubmit();
      } else if (trigger === 'Conditional') {
        props.elements.namedItem('trigger-expression').value = 'true()';
        props.requestSubmit();
      }
      const element = document.querySelector(`#drawing [data-bpmn-id="${id}"]`);
      return { id, attached, marker: element.querySelector('.event-trigger') !== null };
    });
  }, variants);
  assert.equal(new Set(authored.map(element => element.id)).size, variants.length);
  assert.ok(authored.every(element => element.marker));
  const xml = await download(page);
  const { BpmnModdle } = await import('bpmn-moddle');
  const independent = new BpmnModdle();
  const { rootElement: model, elementsById, warnings } = await independent.fromXML(xml);
  assert.deepEqual(warnings, []);
  for (const [index, [variant, kind, trigger, interrupting]] of variants.entries()) {
    const { id, attached } = authored[index];
    const event = elementsById[id];
    const definition = event.eventDefinitions[0];
    assert.equal(event.$type, `bpmn:${kind}`, variant);
    assert.equal(definition.$type, `bpmn:${trigger}EventDefinition`, variant);
    if (attached) {
      assert.equal(event.attachedToRef.id, attached, variant);
      assert.equal(event.cancelActivity ?? true, interrupting, variant);
    }
    if (trigger === 'Timer') assert.equal(definition.timeDuration.body, 'PT5M', variant);
    if (trigger === 'Conditional') assert.equal(definition.condition.body, 'true()', variant);
  }
  const { xml: returned } = await independent.toXML(model);
  await page.locator('#open-file').setInputFiles({
    name: 'analytic-palette-export.bpmn', mimeType: 'application/xml', buffer: Buffer.from(returned)
  });
  await page.locator('#document option:checked').filter({ hasText: 'analytic-palette-export.bpmn' }).waitFor({ state: 'attached' });
  for (const { id } of authored) assert.ok(await page.locator(`[data-bpmn-id="${id}"] .event-trigger`).count());
});

test('exchange edited and authored vertical lanes with independent modeling evidence', async t => {
  const page = await openEditor(t);
  const fixture = path.join(__dirname, 'fixtures', 'A.4.1.bpmn');
  const laneId = 'sid-4F568BD0-1CB0-4F1C-8729-9DD775B5B37D';
  await page.locator('#open-file').setInputFiles(fixture);
  await page.locator(`[data-bpmn-id="${laneId}"]`).press('Enter');
  const orientation = page.locator('[name="orientation"]');
  assert.equal(await orientation.inputValue(), 'false');
  await page.locator('[name="label"]').fill('Vertical intake lane');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  const edited = await download(page);
  const { BpmnModdle } = await import('bpmn-moddle');
  const independent = new BpmnModdle();
  const original = await independent.fromXML(await fs.readFile(fixture, 'utf8'));
  const exchanged = await independent.fromXML(edited);
  assert.deepEqual(exchanged.warnings.map(warning => warning.message), original.warnings.map(warning => warning.message));
  const lanePerspective = parsed => {
    const lane = parsed.elementsById[laneId];
    const drawing = parsed.rootElement.diagrams[0].plane.planeElement.find(shape => shape.bpmnElement === lane);
    const { x, y, width, height } = drawing.bounds;
    return { name: lane.name, horizontal: drawing.isHorizontal, bounds: [x, y, width, height],
      members: lane.flowNodeRef.map(node => node.id) };
  };
  assert.deepEqual(lanePerspective(exchanged), { ...lanePerspective(original), name: 'Vertical intake lane' });
  const { xml: returned } = await independent.toXML(exchanged.rootElement);
  await page.locator('#open-file').setInputFiles({
    name: 'vertical-export.bpmn', mimeType: 'application/xml', buffer: Buffer.from(returned)
  });
  await page.locator('#document option:checked').filter({ hasText: 'vertical-export.bpmn' }).waitFor({ state: 'attached' });
  await page.locator(`[data-bpmn-id="${laneId}"]`).press('Enter');
  assert.equal(await orientation.inputValue(), 'false');
  assert.equal(await page.locator('[name="label"]').inputValue(), 'Vertical intake lane');

  await page.locator('#new-type').selectOption('collaboration');
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  await page.locator('#document option:checked').filter({ hasText: 'collaboration.bpmn' }).waitFor({ state: 'attached' });
  await addElement(page, 'participant');
  await orientation.selectOption('false');
  await page.locator('[name="process"]').selectOption('?new');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await addElement(page, 'lane', 'Process_1');
  assert.equal(await orientation.inputValue(), 'false');
  const authored = await independent.fromXML(await download(page));
  assert.deepEqual(authored.warnings, []);
  const shapes = authored.rootElement.diagrams[0].plane.planeElement;
  assert.deepEqual(shapes.map(drawing => [drawing.bpmnElement.id, drawing.isHorizontal]),
    [['participant_1', false], ['lane_1', false]]);
});

test('compare task subtype markers with independent bpmn-js rendering', async t => {
  const page = await openEditor(t);
  await page.locator('#new-type').selectOption('process');
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  await page.locator('#document option:checked').filter({ hasText: 'process.bpmn' }).waitFor({ state: 'attached' });
  await addElement(page, 'startEvent', 'Process_1');
  await addElement(page, 'userTask', 'Process_1');
  await addElement(page, 'serviceTask', 'Process_1');
  await addElement(page, 'task', 'Process_1');
  await addElement(page, 'endEvent', 'Process_1');
  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'sequenceFlow', 'startEvent_1', 'userTask_1');
  await connect(page, 'sequenceFlow', 'userTask_1', 'serviceTask_1');
  await connect(page, 'sequenceFlow', 'serviceTask_1', 'task_1');
  await connect(page, 'sequenceFlow', 'task_1', 'endEvent_1');

  const ids = ['userTask_1', 'serviceTask_1', 'task_1'];
  const authored = await page.evaluate(ids => ids.map(id => {
    const element = document.querySelector(`[data-bpmn-id="${id}"]`);
    const marker = element.querySelector('path.symbol');
    return { id, markers: element.querySelectorAll('.symbol').length, markerPath: marker?.getAttribute('d') ?? null };
  }), ids);
  assert.deepEqual(authored.map(({ id, markers }) => ({ id, markers })), [
    { id: 'userTask_1', markers: 1 },
    { id: 'serviceTask_1', markers: 1 },
    { id: 'task_1', markers: 0 }
  ]);
  assert.ok(authored[0].markerPath?.startsWith('M 7,5 a 3,3'), 'User Task has the person marker path');
  assert.ok(authored[1].markerPath?.startsWith('M 6,0 l 2,0'), 'Service Task has the gear marker path');
  assert.equal(authored[2].markerPath, null, 'ordinary Task has no subtype marker');

  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent`);
  const verified = await independent.evaluate(async ({ xml, ids }) => {
    const modeler = new window.BpmnJS({ container: '#viewer' });
    try {
      const { warnings } = await modeler.importXML(xml);
      const registry = modeler.get('elementRegistry');
      const tasks = ids.map(id => {
        const element = registry.get(id);
        const graphic = registry.getGraphics(element);
        const visual = graphic.querySelector('.djs-visual') ?? graphic;
        return {
          id,
          type: element.businessObject.$type,
          paths: visual.querySelectorAll('path').length,
          circles: visual.querySelectorAll('circle').length,
          rectangles: visual.querySelectorAll('rect').length
        };
      });
      const { xml: exported } = await modeler.saveXML({ format: true });
      return { warnings: warnings.map(warning => warning.message), tasks, exported };
    } finally { modeler.destroy(); }
  }, { xml: await download(page), ids });
  assert.deepEqual(verified.warnings, []);
  assert.deepEqual(verified.tasks, [
    { id: 'userTask_1', type: 'bpmn:UserTask', paths: 3, circles: 0, rectangles: 1 },
    { id: 'serviceTask_1', type: 'bpmn:ServiceTask', paths: 2, circles: 2, rectangles: 1 },
    { id: 'task_1', type: 'bpmn:Task', paths: 0, circles: 0, rectangles: 1 }
  ]);

  await page.locator('#open-file').setInputFiles({
    name: 'independent-task-markers.bpmn', mimeType: 'application/xml', buffer: Buffer.from(verified.exported)
  });
  await page.locator('#document option:checked').filter({ hasText: 'independent-task-markers.bpmn' }).waitFor({ state: 'attached' });
  assert.deepEqual(await page.evaluate(ids => ids.map(id => {
    const element = document.querySelector(`[data-bpmn-id="${id}"]`);
    const marker = element.querySelector('path.symbol');
    return { id, markers: element.querySelectorAll('.symbol').length, markerPath: marker?.getAttribute('d') ?? null };
  }), ids), authored);
});


test('validate role alternatives across reconverging event gateway layers without path explosion', { timeout: 10000 }, async t => {
  const page = await openEditor(t);
  const elapsed = await page.evaluate(async () => {
    const model = 'http://www.omg.org/spec/BPMN/20100524/MODEL';
    const depth = 20;
    const elements = [
      '<bpmn:participant id="senderA" name="Sender A"/>',
      '<bpmn:participant id="senderC" name="Sender C"/>',
      '<bpmn:participant id="receiver" name="Receiver"/>',
      '<bpmn:choreographyTask id="previous" initiatingParticipantRef="senderA">',
      '<bpmn:participantRef>senderA</bpmn:participantRef><bpmn:participantRef>receiver</bpmn:participantRef>',
      '<bpmn:messageFlowRef>previousMessage</bpmn:messageFlowRef></bpmn:choreographyTask>',
      '<bpmn:eventBasedGateway id="eventGateway" eventGatewayType="Exclusive"/>',
      '<bpmn:choreographyTask id="branchA" initiatingParticipantRef="senderA">',
      '<bpmn:participantRef>senderA</bpmn:participantRef><bpmn:participantRef>receiver</bpmn:participantRef>',
      '<bpmn:messageFlowRef>messageA</bpmn:messageFlowRef></bpmn:choreographyTask>',
      '<bpmn:choreographyTask id="branchC" initiatingParticipantRef="senderC">',
      '<bpmn:participantRef>senderC</bpmn:participantRef><bpmn:participantRef>receiver</bpmn:participantRef>',
      '<bpmn:messageFlowRef>messageC</bpmn:messageFlowRef></bpmn:choreographyTask>'
    ];
    const flow = [];
    let sequence = 0;
    const connect = (source, target) => flow.push(
      `<bpmn:sequenceFlow id="flow${sequence++}" sourceRef="${source}" targetRef="${target}"/>`);
    const gateway = (layer, index) => `gateway${layer}_${index}`;
    for (let layer = 0; layer < depth; layer++)
      for (let index = 0; index < 2; index++)
        elements.push(`<bpmn:exclusiveGateway id="${gateway(layer,index)}"/>`);
    connect('previous', 'eventGateway');
    connect('eventGateway', gateway(0,0));
    connect('eventGateway', gateway(0,1));
    for (let layer = 0; layer < depth - 1; layer++)
      for (let from = 0; from < 2; from++)
        for (let to = 0; to < 2; to++) connect(gateway(layer,from), gateway(layer+1,to));
    for (let from = 0; from < 2; from++) {
      connect(gateway(depth-1,from), 'branchA');
      connect(gateway(depth-1,from), 'branchC');
    }
    const xml = `<?xml version="1.0" encoding="UTF-8"?>
      <bpmn:definitions xmlns:bpmn="${model}" id="gatewayStress" targetNamespace="urn:gateway-stress">
       <bpmn:choreography id="stressChoreography" isClosed="false">
        ${elements.join('')}
        ${flow.join('')}
        <bpmn:messageFlow id="previousMessage" sourceRef="senderA" targetRef="receiver"/>
        <bpmn:messageFlow id="messageA" sourceRef="senderA" targetRef="receiver"/>
        <bpmn:messageFlow id="messageC" sourceRef="senderC" targetRef="receiver"/>
       </bpmn:choreography>
      </bpmn:definitions>`;
    const document = await BpmnEditorDocument.parse('gateway-stress.bpmn', new Blob([xml]));
    const begin = performance.now();
    BpmnEditorChoreography.verifySequence(document, document.index.get('previous'),
      document.index.get('eventGateway'));
    return performance.now() - begin;
  });
  assert.ok(elapsed < 1500,
    `20 reconverging gateway layers should validate without enumerating every path (took ${elapsed.toFixed(1)} ms)`);
});

test('enforce event gateway roles through gateway-only chains and exchange with chor-js', async t => {
  const page = await openEditor(t);
  await page.locator('#new-type').selectOption('choreography');
  await page.getByRole('button', { name: 'Create BPMN' }).click();
  for (const kind of ['choreographyTask', 'eventBasedGateway', 'exclusiveGateway',
    'choreographyTask', 'choreographyTask', 'choreographyTask', 'signalCatch', 'signalCatch']) await addElement(page, kind);

  const setTask = async (id, top, bottom, names = {}, initiating) => {
    await page.locator(`[data-bpmn-id="${id}"] .shape`).click();
    await page.locator('[name="choreography-top"]').selectOption(top);
    await page.locator('[name="choreography-bottom"]').selectOption(bottom);
    if (names.top) await page.locator('[name="choreography-top-name"]').fill(names.top);
    if (names.bottom) await page.locator('[name="choreography-bottom-name"]').fill(names.bottom);
    if (initiating) await page.locator('[name="choreography-initiator"]').selectOption(initiating);
    await page.getByRole('button', { name: 'Apply changes' }).click();
  };
  await setTask('choreographyTask_2', '@new', '@new', { top: 'Seller', bottom: 'Buyer' });
  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'intermediateCatchEvent_1');
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'intermediateCatchEvent_2');
  const { BpmnModdle } = await import('bpmn-moddle');
  const moddle = new BpmnModdle();
  const participant = async name => {
    await page.locator('[data-bpmn-id="choreographyTask_2"] .shape').click();
    const id = await page.locator('[name="choreography-top"] option').evaluateAll((options, expected) =>
      options.find(option => option.textContent.trim() === expected)?.value, name);
    await page.getByRole('button', { name: 'Apply changes' }).click();
    assert.ok(id, `Could not find choreography participant ${name}`);
    return { id };
  };
  const seller = await participant('Seller');
  const buyer = await participant('Buyer');
  await setTask('choreographyTask_3', seller.id, '@new', { bottom: 'Auditor' });
  const auditor = await participant('Auditor');
  await setTask('choreographyTask_4', seller.id, '@new', { bottom: 'Inspector' });
  const inspector = await participant('Inspector');
  await setTask('choreographyTask_3', inspector.id, buyer.id, {}, 'top');
  await setTask('choreographyTask_4', seller.id, buyer.id, {}, 'top');

  await addElement(page, 'expandedSubChoreography');
  const sub = page.locator('[data-bpmn-id="subChoreography_1"]');
  await sub.locator('.shape').click();
  await page.getByRole('button', { name: 'Add participant band' }).click();
  const members = page.locator('#subchoreography-members .choreography-member');
  await members.nth(0).locator('select').selectOption(seller.id);
  await members.nth(1).locator('select').selectOption(inspector.id);
  await members.nth(2).locator('select').selectOption(buyer.id);
  await members.nth(0).locator('input[type="radio"]').check();
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await addElement(page, 'choreographyTask', 'subChoreography_1');
  const inner = page.locator('[data-bpmn-id="choreographyTask_5"]');
  await inner.locator('.shape').click();
  await page.locator('[name="choreography-top"]').selectOption(seller.id);
  await page.locator('[name="choreography-bottom"]').selectOption(buyer.id);
  await page.locator('[name="choreography-initiator"]').selectOption('top');
  await page.getByRole('button', { name: 'Apply changes' }).click();

  await page.getByText('Connect elements', { exact: true }).click();
  await connect(page, 'sequenceFlow', 'choreographyTask_1', 'eventBasedGateway_1');
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'choreographyTask_2');
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'exclusiveGateway_1');
  await connect(page, 'sequenceFlow', 'exclusiveGateway_1', 'choreographyTask_3');
  await connect(page, 'sequenceFlow', 'exclusiveGateway_1', 'choreographyTask_4');
  await connect(page, 'sequenceFlow', 'eventBasedGateway_1', 'subChoreography_1');

  const validXml = await download(page).catch(async error => {
    throw new Error(`${error.message}; export status: ${await page.getByRole('status').textContent()}`);
  });
  const { rootElement: valid, warnings: validWarnings } = await moddle.fromXML(validXml);
  assert.deepEqual(validWarnings, []);
  const choreography = valid.rootElements.find(node => node.$type === 'bpmn:Choreography');
  const task = choreography.flowElements.find(node => node.id === 'choreographyTask_2');
  const nested = choreography.flowElements.find(node => node.id === 'choreographyTask_3');
  const flows = choreography.flowElements.filter(node => node.$type === 'bpmn:SequenceFlow')
    .map(flow => [flow.sourceRef.id, flow.targetRef.id]);
  assert.ok(flows.some(([source, target]) => source === 'eventBasedGateway_1' && target === 'exclusiveGateway_1'));
  assert.ok(flows.some(([source, target]) => source === 'exclusiveGateway_1' && target === 'choreographyTask_3'));
  assert.equal(task.initiatingParticipantRef.id, seller.id);
  assert.deepEqual(task.participantRef.map(node => node.id), [seller.id, buyer.id]);
  assert.equal(nested.initiatingParticipantRef.id, inspector.id);
  const nestedSub = choreography.flowElements.find(node => node.id === 'subChoreography_1');
  const firstSubTask = nestedSub.flowElements.find(node => node.$type === 'bpmn:ChoreographyTask');
  assert.equal(firstSubTask.messageFlowRef[0].sourceRef.id, seller.id);
  assert.equal(firstSubTask.messageFlowRef[0].targetRef.id, buyer.id);

  await inner.locator('.shape').click();
  await page.locator('[name="choreography-top"]').selectOption(inspector.id);
  await page.locator('[name="choreography-bottom"]').selectOption(seller.id);
  await page.locator('[name="choreography-initiator"]').selectOption('top');
  await page.getByRole('button', { name: 'Apply changes' }).click();
  await page.getByRole('status').filter({
    hasText: 'must share a sender or a receiver'
  }).waitFor();
  const afterRejectedInnerEdit = await moddle.fromXML(await download(page));
  assert.deepEqual(afterRejectedInnerEdit.warnings, []);
  const retainedSub = afterRejectedInnerEdit.rootElement.rootElements.find(node => node.$type === 'bpmn:Choreography')
    .flowElements.find(node => node.id === 'subChoreography_1');
  const retainedFirst = retainedSub.flowElements.find(node => node.$type === 'bpmn:ChoreographyTask');
  assert.equal(retainedFirst.messageFlowRef[0].sourceRef.id, seller.id);
  assert.equal(retainedFirst.messageFlowRef[0].targetRef.id, buyer.id);

  await setTask('choreographyTask_3', '@new', '@new', { top: 'Proposed sender', bottom: 'Proposed receiver' }, 'top');
  await page.getByRole('status').filter({
    hasText: 'must share a sender or a receiver'
  }).waitFor();
  const afterNewParticipants = await moddle.fromXML(await download(page));
  assert.deepEqual(afterNewParticipants.warnings, []);
  const unchangedAfterNew = afterNewParticipants.rootElement.rootElements.find(node => node.$type === 'bpmn:Choreography')
    .flowElements.find(node => node.id === 'choreographyTask_3');
  assert.equal(unchangedAfterNew.initiatingParticipantRef.id, inspector.id);
  assert.deepEqual(unchangedAfterNew.participantRef.map(node => node.id), [inspector.id, buyer.id]);

  await setTask('choreographyTask_3', auditor.id, inspector.id, {}, 'top');
  await page.getByRole('status').filter({
    hasText: 'must share a sender or a receiver'
  }).waitFor();
  const afterRejectedEdit = await moddle.fromXML(await download(page));
  assert.deepEqual(afterRejectedEdit.warnings, []);
  const unchanged = afterRejectedEdit.rootElement.rootElements.find(node => node.$type === 'bpmn:Choreography')
    .flowElements.find(node => node.id === 'choreographyTask_3');
  assert.equal(unchanged.initiatingParticipantRef.id, inspector.id);
  assert.deepEqual(unchanged.participantRef.map(node => node.id), [inspector.id, buyer.id]);

  const independent = await page.context().newPage();
  await independent.goto(`${origin}/independent-choreography`);
  const exchanged = await independentChoreography(independent, validXml, 'choreographyTask_2');
  const { rootElement: reopened, warnings: reopenedWarnings } = await moddle.fromXML(exchanged.exported);
  assert.deepEqual(reopenedWarnings, []);
  const reopenedChoreography = reopened.rootElements.find(node => node.$type === 'bpmn:Choreography');
  assert.deepEqual(reopenedChoreography.flowElements.filter(node => node.$type === 'bpmn:SequenceFlow')
    .map(flow => [flow.sourceRef.id, flow.targetRef.id]), flows);
  await page.locator('#open-file').setInputFiles({
    name: 'event-gateway-chain-roundtrip.bpmn', mimeType: 'application/xml', buffer: Buffer.from(exchanged.exported)
  });
  assert.equal(await page.locator('[data-bpmn-id="exclusiveGateway_1"]').count(), 1);
  assert.equal(await page.locator('[data-bpmn-id="choreographyTask_4"]').count(), 1);
});
