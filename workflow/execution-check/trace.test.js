import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { EventEmitter, once } from 'node:events';
import { mkdtemp, readFile, rm, writeFile } from 'node:fs/promises';
import { createRequire } from 'node:module';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { createInterface } from 'node:readline';
import test from 'node:test';
import { fileURLToPath } from 'node:url';
import { Engine } from 'bpmn-engine';
import { compensationOrder } from './compensation-order.js';

const require = createRequire(import.meta.url);
const { BpmnModdle } = require('bpmn-moddle');
const fixtures = fileURLToPath(new URL('../fixtures/execution/', import.meta.url));
const executable = JSON.parse(process.env.WORKFLOW_EXECUTE_COMMAND ?? '["workflow_bpmn_execute"]');
const nativeFixtures = process.env.WORKFLOW_NATIVE_FIXTURES ?? fixtures;
const monitored = new Set(['activity.wait', 'activity.end', 'activity.timer', 'activity.timeout', 'flow.take']);

const scenarios = [
  ...[91, 50, 49].map((score) => ({
    name: `exclusive score ${score}`,
    model: 'routing',
    inputs: { amount: 125.5 },
    actions: [{ node: 'review', output: { reviewScore: score } }],
  })),
  { name: 'typed scalar data preserves exact decimal, integer, dateTime and task mappings', model: 'typed-scalar-data',
    inputs: {
      price: '12345678901234567890.123400',
      count: '-922337203685477580812345',
      createdAt: '2026-12-11T08:30:45.123456789Z',
      enabled: true, name: 'proposal', rate: 1.25,
    },
    actions: [{ node: 'review', output: {
      amountOutput: '9007199254740993.0000000001',
      countOutput: '92233720368547758081234567890',
      dateOutput: '2031-02-28T15:04:05.123456789+01:30',
      enabledOutput: false, nameOutput: 'approved', rateOutput: 2.5,
    } }],
  },
  { name: 'standard post-test loop repeats until its data condition becomes false', model: 'standard-loop',
    actions: [
      { node: 'review', output: { continueValue: true } },
      { node: 'review', output: { continueValue: false } },
    ] },
  { name: 'sequential multi-instance task executes its literal cardinality in order', model: 'multi-instance-sequential',
    actions: [1, 2, 3].map((iterationResult) => ({ node: 'review', output: { iterationResult } })) },
  { name: 'sequential multi-instance completion condition stops after two committed tasks', model: 'multi-instance-completion-condition',
    actions: [1, 2].map((iterationResult) => ({ node: 'review', output: { iterationResult } })) },
  { name: 'standard loop repeats an embedded subprocess three times in order', model: 'standard-loop-subprocess',
    actions: [1, 2, 3].map(() => ({ node: 'review' })) },
  { name: 'sequential multi-instance subprocess starts one nested work item at a time', model: 'multi-instance-subprocess',
    actions: [1, 2, 3].map((decision) => ({ node: 'review', output: { decision } })) },
  ...[['approve', 'check'], ['check', 'approve']].map((order) => ({
    name: `parallel ${order.join(' then ')}`,
    model: 'parallel',
    inputs: { orderTotal: 125.5 },
    actions: order.map((node) => ({ node })),
  })),
  ...[[true, true], [true, false], [false, true], [false, false]].map(([needLegal, needFinance]) => ({
    name: `inclusive legal=${needLegal}, finance=${needFinance}`,
    model: 'inclusive',
    inputs: { needLegal, needFinance },
    actions: [needLegal && { node: 'legal' }, needFinance && { node: 'finance' }].filter(Boolean),
  })),
  ...[['ready', 'readySignal'], ['cancel', 'cancelRequest']].map(([node, trigger]) => ({
    name: `event-based gateway, ${trigger} wins`,
    model: 'event-based',
    actions: [{ node, trigger }],
  })),
  { name: 'duration timer wins the event race', model: 'timer', actions: [{ node: 'deadline', fire: 5250 }] },
  { name: 'signal withdraws the duration timer', model: 'timer', actions: [{ node: 'reply', trigger: 'replySignal' }] },
  { name: 'Signal Throw Event broadcasts to all active catches and resolves an event gateway race',
    model: 'signal-throw', actions: [{ node: 'emit' }] },
  { name: 'non-interrupting escalation throw runs its local boundary and preserves the task',
    model: 'escalation-boundary-noninterrupt', actions: [{ node: 'raise' }, { node: 'review' }] },
  { name: 'interrupting escalation throw cancels its task and runs the boundary path',
    model: 'escalation-boundary-interrupt', actions: [{ node: 'raise' }] },
  { name: 'unhandled escalation throw continues on its normal sequence flow',
    model: 'escalation-unhandled', actions: [{ node: 'raise' }] },
  { name: 'non-interrupting reminder and normal task completion', model: 'boundary',
    actions: [{ node: 'reminder', fire: 2000 }, { node: 'review' }, { node: 'reminderTask' }] },
  { name: 'interrupting deadline preserves an already-started reminder', model: 'boundary',
    actions: [{ node: 'reminder', fire: 2000 }, { node: 'deadline', fire: 5000 }, { node: 'reminderTask' }] },
  { name: 'interrupting message withdraws task and timers', model: 'boundary',
    actions: [{ node: 'cancel', trigger: 'cancellation' }] },
  { name: 'normal task completion withdraws all boundary waits', model: 'boundary', actions: [{ node: 'review' }] },
  { name: 'receive task message withdraws its boundary timer', model: 'boundary-receive',
    actions: [{ node: 'inbox', trigger: 'shipmentResponse' }] },
  { name: 'interrupting timer withdraws a receive task', model: 'boundary-receive',
    actions: [{ node: 'deadline', fire: 2000 }] },
  { name: 'embedded join waits for the nested event race', model: 'subprocess',
    actions: [{ node: 'human' }, { node: 'reply', trigger: 'replySignal' }] },
  { name: 'embedded join waits for the human task', model: 'subprocess',
    actions: [{ node: 'reply', trigger: 'replySignal' }, { node: 'human' }] },
  { name: 'interrupting embedded boundary preserves its started observation branch', model: 'subprocess',
    actions: [{ node: 'observe', fire: 2000 }, { node: 'deadline', fire: 5000 }, { node: 'observer' }] },
  { name: 'local Call Activity executes its called process and returns', model: 'call-activity',
    actions: [{ node: 'review' }] },
  { name: 'two distinct local Call Activities run in sequence across checkpoint restore', model: 'call-activity-multiple',
    actions: [{ node: 'review' }, { node: 'archive' }] },
  { name: 'local Call Activity loop has the same lifecycle as two sequential calls', model: 'call-activity-standard-loop',
    actions: [{ node: 'review' }, { node: 'review' }] },
  { name: 'terminate process withdraws its embedded race and parked join', model: 'terminate-process',
    actions: [{ node: 'stage' }, { node: 'abort' }] },
  { name: 'terminate embedded review preserves the parent join and observer', model: 'terminate-subprocess',
    actions: ['stage', 'prepare', 'abortReview', 'report', 'observe'].map((node) => ({ node })) },
  ...[92, 54].map((score) => ({
    name: `nested data routes the checked score ${score} and supplies the report`,
    model: 'subprocess-data',
    inputs: { orderAmount: 125.5, decision: 'pending' },
    actions: [
      { node: 'stage', output: { stagedOutput: 84 } },
      { node: 'inspect', output: { checkedOutput: score } },
      { node: 'publish', output: { decisionOutput: 'approved' } },
      { node: 'report' },
    ],
  })),
];

// bpmn-engine delegates formal expressions to callers. This resolver covers the
// fixture expressions and passes through the literal duration. The engines share neither an XPath implementation
// nor token routing and data mapping code.
const expressions = {
  resolveExpression(expression, { environment }) {
    const data = environment.variables.data;
    if (typeof expression === 'number') return expression;
    const text = typeof expression === 'string' ? expression : expression?.body;
    if (typeof text !== 'string') throw new Error(`unrecognized fixture expression ${JSON.stringify(expression)}`);
    if (/^\d+$/.test(text.trim())) return Number(text.trim());
    switch (text.trim()) {
      case '$calculatedScore >= 90': return data.score >= 90;
      case '$score >= 50': return data.score >= 50;
      case '$needLegal': return data.needLegal;
      case '$needFinance': return data.needFinance;
      case '$checkedScore >= 90': return data.checkedScore >= 90;
      case 'PT5S': return expression;
      case 'PT1H': return expression;
      case 'Process_Reviewer': return expression;
      case 'Process_Archiver': return expression;
      case 'Notice': return expression;
      default: throw new Error(`unrecognized fixture expression ${expression}`);
    }
  },
};

function variableArguments(values = {}) {
  return Object.entries(values).map(([name, value]) => `${name}=${typeof value === 'string' ? 's:' + value : value}`);
}

async function* native(scenario) {
  const { model, inputs, actions } = scenario;
  const nativeModel = model === 'multi-instance-subprocess' ? 'multi-instance-sequential-subprocess'
    : model === 'multi-instance-completion-condition' ? 'multi-instance-completion-condition' : model;
  const [command, ...prefix] = executable;
  const fixturePath = scenario.fixturePath ?? `${nativeFixtures.replace(/[\/]$/, '')}/${nativeModel}.bpmn`;
  const child = spawn(command, [...prefix, fixturePath, 'reference-v1', ...variableArguments(inputs)], {
    stdio: ['pipe', 'pipe', 'pipe'],
    signal: AbortSignal.timeout(15000),
  });
  let errors = '';
  child.stderr.setEncoding('utf8').on('data', (data) => { errors += data; });
  const closed = once(child, 'close');
  closed.catch(() => {});
  const reader = createInterface({ input: child.stdout });
  try {
    const lines = reader[Symbol.asyncIterator]();
    const next = async () => {
      const line = await lines.next();
      assert(!line.done, `native trace ended unexpectedly\n${errors}`);
      const step = JSON.parse(line.value);
      assert(!step.error, step.error);
      return step;
    };
    let step = await next();
    yield step;
    for (const action of actions) {
      const work = step.work.find(({ element }) => element === action.node);
      assert(work, `no native pending work for ${action.node}`);
      if (action.fire) assert.equal(work.due, action.fire);
      const command = action.fire ? `fire ${work.activation} ${action.fire}`
        : action.trigger ? `trigger ${work.activation} ${action.trigger}`
        : [`complete ${work.activation}`, ...variableArguments(action.output)].join(' ');
      child.stdin.write(command + '\n');
      step = await next();
      yield step;
    }
  } finally {
    reader.close();
    child.stdin.end();
    const [exit] = await closed;
    assert.equal(exit, 0, errors);
  }
}

async function* reference({ model, inputs, actions }, sourceOverride) {
  const referenceModel = model === 'standard-loop' ? 'standard-loop-unrolled'
    : model === 'call-activity-standard-loop' ? 'call-activity-standard-loop-unrolled'
    : model === 'multi-instance-sequential' ? 'multi-instance-sequential-unrolled'
    : model === 'multi-instance-completion-condition' ? 'multi-instance-completion-condition-unrolled'
    : (model === 'standard-loop-subprocess' || model === 'multi-instance-subprocess') ? 'standard-loop-subprocess-unrolled' : model;
  let source = sourceOverride ?? await readFile(join(fixtures, `${referenceModel}.bpmn`), 'utf8');
  if (model === 'typed-scalar-data') {
    // bpmn-engine's moddle serializer rejects ItemDefinition as an activity.
    // Compare the same process and IO associations with the metadata erased;
    // native tests validate the typed profile, and bpmn-moddle separately
    // verifies that the metadata survives import/export/reopen.
    source = source.replace(/<(?:(?:bpmn):)?itemDefinition\b[^>]*\/>/g, '')
      .replace(/\s+itemSubjectRef="[^"]*"/g, '');
  }
  if (model === 'signal-throw') {
    // bpmn-engine 26.0.6 ignores BPMN eventDefinitionRef. Differential execution
    // uses the equivalent inline signal definition; native tests execute the
    // shared-reference source and bpmn-moddle verifies that source's interchange.
    source = source
      .replaceAll('<bpmn:eventDefinitionRef>SignalDefinition_Notice</bpmn:eventDefinitionRef>',
        '<bpmn:signalEventDefinition signalRef="notice" />')
      .replace(/<bpmn:signalEventDefinition(?=[^>]*\bid="SignalDefinition_Notice")[^>]*\/>/, '');
  }
  if (model === 'event-based') {
    // bpmn-engine 26.0.6 ignores BPMN eventDefinitionRef. Differential execution
    // uses the equivalent inline Message Event Definition; native tests execute
    // the shared-reference source and bpmn-moddle verifies interchange.
    source = source
      .replace('<bpmn:eventDefinitionRef>MessageDefinition_Cancel</bpmn:eventDefinitionRef>',
        '<bpmn:messageEventDefinition messageRef="cancelRequest" />')
      .replace(/<bpmn:messageEventDefinition(?=[^>]*\bid="MessageDefinition_Cancel")[^>]*\/>/, '');
  }
  const engine = new Engine(['timer', 'boundary', 'boundary-receive', 'subprocess', 'terminate-process', 'standard-loop-subprocess', 'multi-instance-subprocess'].includes(model)
    ? { source } : { source, expressions });
  const listener = new EventEmitter();
  const events = [];
  const waits = new Set();
  let callerCompleted = false;
  const callTargets = model === 'call-activity-standard-loop'
    ? [['Process_Reviewer', 'invokeReviewFirst'], ['Process_Reviewer', 'invokeReviewSecond']]
    : model === 'call-activity'
    ? [['Process_Reviewer', 'invokeReview']]
    : model === 'call-activity-multiple'
      ? [['Process_Reviewer', 'invokeReview'], ['Process_Archiver', 'invokeArchive']]
      : [];
  listener.on('activity.wait', ({ id }) => { waits.add(id); });
  listener.on('activity.timer', ({ id }) => { waits.add(id); });
  const referenceEvents = model.startsWith('escalation-boundary-')
    ? new Set([...monitored,'activity.catch']) : monitored;
  const isDirectCalledProcess = (parent) => {
    const processTargets = callTargets.filter(([process]) => process === parent?.id);
    return processTargets.length > 0 && !processTargets.some(([, activity]) =>
      parent.executionId.includes(`_${activity}_`));
  };
  for (const type of referenceEvents) {
    listener.on(type, (api) => {
      // bpmn-engine starts every executable process directly and also starts
      // called process instances. Compare only the called executions.
      const parent = api.content?.parent;
      if (isDirectCalledProcess(parent)) return;
      if (type === 'activity.end' && api.id === 'callerEnd') callerCompleted = true;
      events.push([type, api.id]);
    });
  }
  const execution = await engine.execute({ listener, variables: { data: { ...inputs } } });
  engine.environment.variables.data ??= { ...inputs };
  function postponed() {
    const seen = new Set();
    function walk(items) {
      return items.flatMap((pending) => {
        const { executionId } = pending.content;
        if (seen.has(executionId)) return [];
        seen.add(executionId);
        return pending.owner.isSubProcess ? [pending, ...walk(pending.getPostponed())] : [pending];
      });
    }
    return walk(execution.getPostponed()).filter((pending) => {
      const parent = pending.content.parent;
      return !isDirectCalledProcess(parent);
    });
  }
  const referenceId = (id) => {
    if (model === 'standard-loop' && /^review/.test(id)) return 'review';
    if (model === 'call-activity-standard-loop' && /^invokeReview(?:First|Second)$/.test(id)) return 'invokeReview';
    if ((model === 'multi-instance-sequential' || model === 'multi-instance-completion-condition') && /^review/.test(id)) return 'review';
    if (model === 'standard-loop-subprocess' || model === 'multi-instance-subprocess') {
      if (/^reviewCycle[123]$/.test(id)) return 'reviewCycle';
      if (/^review[123]$/.test(id)) return 'review';
      if (/^cycleStart[123]$/.test(id)) return 'cycleStart';
      if (/^cycleEnd[123]$/.test(id)) return 'cycleEnd';
      if (/^reviewInside[123]$/.test(id)) return 'reviewInside';
      if (/^finishInside[123]$/.test(id)) return 'finishInside';
    }
    return id;
  };
  const snapshot = () => ({
    events: events.splice(0).filter(([type, id]) => {
      if (model === 'call-activity-standard-loop' && type === 'flow.take' && id === 'firstCallToSecond') return false;
      if ((model === 'multi-instance-sequential' || model === 'multi-instance-completion-condition') && type === 'flow.take' && /^betweenInstances/.test(id)) return false;
      if ((model === 'standard-loop-subprocess' || model === 'multi-instance-subprocess') && type === 'flow.take' && /^betweenCycles/.test(id)) return false;
      return true;
    }).map(([type, id]) => [type, referenceId(id)]).sort(),
    work: postponed().filter(({ id }) => waits.has(id)).map(({ id, content }) => ({
      element: referenceId(id),
      inputs: Object.fromEntries((content.ioSpecification?.dataInputs ?? []).map(({ id, value }) => [id, value])),
    })).sort((a, b) => a.element.localeCompare(b.element)),
    completed: callTargets.length ? callerCompleted : engine.state === 'idle'
  });
  try {
    yield snapshot();
    let standardLoopIteration = 0;
    let sequentialMultiInstanceIteration = 0;
    let subprocessLoopIteration = 0;
    for (const action of actions) {
      const referenceNode = model === 'standard-loop'
        ? (standardLoopIteration++ === 0 ? 'reviewFirst' : 'reviewSecond')
        : model === 'call-activity-standard-loop' ? 'review'
         : (model === 'multi-instance-sequential' || model === 'multi-instance-completion-condition')
          ? (model === 'multi-instance-completion-condition' ? ['reviewFirst', 'reviewSecond'] : ['reviewFirst', 'reviewSecond', 'reviewThird'])[sequentialMultiInstanceIteration++]
          : (model === 'standard-loop-subprocess' || model === 'multi-instance-subprocess')
            ? ['review1', 'review2', 'review3'][subprocessLoopIteration++]
            : action.node;
      const pending = postponed().find(({ id }) => id === referenceNode);
      assert(pending, `no reference pending work for ${referenceNode}`);
      const dataOutputs = model === 'multi-instance-subprocess' ? []
        : Object.entries(action.output ?? {}).map(([id, value]) => ({ id, value }));
      if (model === 'timer') {
        const [timer] = engine.environment.timers.executing;
        assert(timer && Math.abs(timer.delay - 5250) < 250, 'reference schedules the fixture duration');
        if (action.fire) timer.callback(...timer.args);
        else pending.signal({ id: action.trigger });
        assert.equal(engine.environment.timers.executing.length, 0, 'reference removes the timer when the race resolves');
      } else if (action.fire) {
        const timer = engine.environment.timers.executing.find(({ owner }) => owner.id === action.node);
        assert(timer && Math.abs(timer.delay - action.fire) < 250, 'reference schedules the boundary duration');
        timer.callback(...timer.args);
      } else if (action.trigger) pending.signal({ id: action.trigger });
      else pending.signal(dataOutputs.length ? { ioSpecification: { dataOutputs } } : {});
      yield snapshot();
    }
  } finally {
    if (engine.state === 'running') await engine.stop();
  }
}

async function compareScenario(scenario, { fixturePath, referenceSource } = {}) {
  const expected = [];
  for await (const step of reference(scenario, referenceSource)) expected.push(step);
  let count = 0;
  for await (const step of native({ ...scenario, ...(fixturePath ? { fixturePath } : {}) })) {
    const timerNodes = new Set(step.work.filter(({ due }) => due !== undefined).map(({ element }) => element));
    const eventTypes = scenario.model === 'standard-loop' ? new Set(['activity.wait','activity.end'])
      : scenario.model.startsWith('escalation-boundary-') ? new Set([...monitored,'activity.catch']) : monitored;
    // bpmn-engine fires the non-interrupting escalation catch and handler but
    // removes the boundary subscription instead of rearming it. RaftDB's native
    // acceptance separately asserts rearming; compare only shared reference semantics here.
    const normalizeBoundaryRearm = scenario.model === 'escalation-boundary-noninterrupt';
    const isSharedEvent = ([type, element]) => eventTypes.has(type) &&
      !(normalizeBoundaryRearm && type === 'activity.wait' && element === 'escalationBoundary');
    if (scenario.model === 'multi-instance-sequential' || scenario.model === 'multi-instance-completion-condition') {
      const taskLifecycle = step.trace.filter(({ type, element }) =>
        (type === 'activity.wait' || type === 'activity.end') && element === 'review').map(({ type }) => type).sort();
      const expectedLifecycle = count === 0 ? ['activity.wait']
        : count < scenario.actions.length ? ['activity.end', 'activity.wait'] : ['activity.end'];
      assert.deepEqual(taskLifecycle, expectedLifecycle, `native MI lifecycle at marking ${count}`);
    }
    const actual = {
      events: step.trace.filter(({ type, element }) => isSharedEvent([type, element]) &&
        (type !== 'activity.wait' || !timerNodes.has(element))).map(({ type, element }) => [type, element]).sort(),
      work: step.work.filter(({ element }) => !(normalizeBoundaryRearm && element === 'escalationBoundary'))
        .map(({ element, inputs }) => ({ element, inputs }))
        .sort((a, b) => a.element.localeCompare(b.element)),
      completed: step.state === 'completed' || step.state === 'terminated'
    };
    const expectedStep = {
      ...expected[count],
      events: expected[count].events.filter(isSharedEvent),
      work: expected[count].work.filter(({ element }) => !(normalizeBoundaryRearm && element === 'escalationBoundary'))
    };
    assert.deepEqual(actual, expectedStep, `marking ${count}`);
    ++count;
  }
  assert.equal(count, expected.length);
}

for (const scenario of scenarios) {
  test(scenario.name, { timeout: 20000 }, async () => {
    await compareScenario(scenario);
  });
}

test('W8.8 native compensation trace follows the independent OMG sequence-dependency order',
  { timeout: 20000 }, async () => {
    const fixture = join(fixtures, 'compensation-lifo.bpmn');
    const source = await readFile(fixture, 'utf8');
    const expectedHandlers = await compensationOrder(source);
    const scenario = { model: 'compensation-lifo', actions: [
      { node: 'book' }, { node: 'ship' }, ...expectedHandlers.map((node) => ({ node })),
    ] };
    const steps = [];
    for await (const step of native(scenario)) steps.push(step);
    const dispatched = steps.slice(2, 2 + expectedHandlers.length).map((step) =>
      step.work.map(({ element }) => element));
    assert.deepEqual(dispatched, [['undoShip'], ['undoBook']]);
    assert.equal(steps.at(-1).state, 'completed');
  });

test('W8.8 typed BPMN scalars survive bpmn-moddle round-trip with the same independent execution trace',
  { timeout: 20000 }, async () => {
    const fixture = join(fixtures, 'typed-scalar-data.bpmn');
    const source = await readFile(fixture, 'utf8');
    const moddle = new BpmnModdle();
    const imported = await moddle.fromXML(source);
    assert.deepEqual(imported.warnings, []);
    const exported = await moddle.toXML(imported.rootElement, { format: true });
    assert.deepEqual(exported.warnings, []);
    assert.match(exported.xml, /structureRef="[^"]*decimal"/);
    assert.match(exported.xml, /structureRef="[^"]*integer"/);
    assert.match(exported.xml, /structureRef="[^"]*dateTime"/);
    assert.match(exported.xml, /itemSubjectRef="[^"]*ItemDef_decimal"/);
    const reopened = await moddle.fromXML(exported.xml);
    assert.deepEqual(reopened.warnings, []);
    const directory = await mkdtemp(join(tmpdir(), 'raftdb-w8-typed-data-'));
    try {
      const roundTripPath = join(directory, 'typed-scalar-data.bpmn');
      await writeFile(roundTripPath, exported.xml, 'utf8');
      const scenario = scenarios.find(({ model }) => model === 'typed-scalar-data');
      await compareScenario(scenario, { fixturePath: roundTripPath, referenceSource: exported.xml });
    } finally {
      await rm(directory, { recursive: true, force: true });
    }
  });

test('W8.8 shared Signal Event Definition references survive interchange and keep the independent trace',
  { timeout: 20000 }, async () => {
    const fixture = join(fixtures, 'signal-throw.bpmn');
    const source = await readFile(fixture, 'utf8');
    const moddle = new BpmnModdle();
    const imported = await moddle.fromXML(source);
    assert.deepEqual(imported.warnings, []);
    const exported = await moddle.toXML(imported.rootElement, { format: true });
    assert.deepEqual(exported.warnings, []);
    assert.match(exported.xml, /signalEventDefinition[^>]*id="SignalDefinition_Notice"/);
    assert.match(exported.xml, /signalRef="notice"/);
    assert.equal((exported.xml.match(/eventDefinitionRef>SignalDefinition_Notice</g) ?? []).length, 4);
    const reopened = await moddle.fromXML(exported.xml);
    assert.deepEqual(reopened.warnings, []);
    const directory = await mkdtemp(join(tmpdir(), 'raftdb-w8-shared-signal-'));
    try {
      const roundTripPath = join(directory, 'signal-throw.bpmn');
      await writeFile(roundTripPath, exported.xml, 'utf8');
      const scenario = scenarios.find(({ model }) => model === 'signal-throw');
      await compareScenario(scenario, { fixturePath: roundTripPath, referenceSource: exported.xml });
    } finally {
      await rm(directory, { recursive: true, force: true });
    }
  });

test('W8.8 shared Message Event Definition references survive interchange and keep the independent trace',
  { timeout: 20000 }, async () => {
    const fixture = join(fixtures, 'event-based.bpmn');
    const source = await readFile(fixture, 'utf8');
    const moddle = new BpmnModdle();
    const imported = await moddle.fromXML(source);
    assert.deepEqual(imported.warnings, []);
    const exported = await moddle.toXML(imported.rootElement, { format: true });
    assert.deepEqual(exported.warnings, []);
    assert.match(exported.xml, /messageEventDefinition[^>]*id="MessageDefinition_Cancel"/);
    assert.match(exported.xml, /messageRef="cancelRequest"/);
    assert.equal((exported.xml.match(/eventDefinitionRef>MessageDefinition_Cancel</g) ?? []).length, 1);
    const reopened = await moddle.fromXML(exported.xml);
    assert.deepEqual(reopened.warnings, []);
    const directory = await mkdtemp(join(tmpdir(), 'raftdb-w8-shared-message-'));
    try {
      const roundTripPath = join(directory, 'event-based.bpmn');
      await writeFile(roundTripPath, exported.xml, 'utf8');
      const scenariosAfterRoundTrip = scenarios.filter(({ model }) => model === 'event-based');
      assert.equal(scenariosAfterRoundTrip.length, 2);
      for (const scenario of scenariosAfterRoundTrip) {
        await compareScenario(scenario, { fixturePath: roundTripPath, referenceSource: exported.xml });
      }
    } finally {
      await rm(directory, { recursive: true, force: true });
    }
  });

test('W8.8 escalation declarations survive bpmn-moddle interchange and retain the independent trace',
  { timeout: 20000 }, async () => {
    const fixture = join(fixtures, 'escalation-boundary-noninterrupt.bpmn');
    const source = await readFile(fixture, 'utf8');
    const moddle = new BpmnModdle();
    const imported = await moddle.fromXML(source);
    assert.deepEqual(imported.warnings, []);
    const exported = await moddle.toXML(imported.rootElement, { format: true });
    assert.deepEqual(exported.warnings, []);
    assert.match(exported.xml, /escalationCode="review_required"/);
    assert.match(exported.xml, /escalationRef="[^"]*Escalation_Notice"/);
    const reopened = await moddle.fromXML(exported.xml);
    assert.deepEqual(reopened.warnings, []);
    const directory = await mkdtemp(join(tmpdir(), 'raftdb-w8-escalation-'));
    try {
      const roundTripPath = join(directory, 'escalation-boundary-noninterrupt.bpmn');
      await writeFile(roundTripPath, exported.xml, 'utf8');
      const scenario = scenarios.find(({ model }) => model === 'escalation-boundary-noninterrupt');
      await compareScenario(scenario, { fixturePath: roundTripPath, referenceSource: exported.xml });
    } finally {
      await rm(directory, { recursive: true, force: true });
    }
  });

test('W8.11 unbound BPMN survives independent round-trip and keeps its execution trace', { timeout: 20000 }, async () => {
  const fixture = join(fixtures, 'parallel.bpmn');
  const source = await readFile(fixture, 'utf8');
  const portable = source;
  assert.match(portable, /targetNamespace="urn:example:plain-bpmn"/);
  assert.doesNotMatch(portable, /<bpmn:extensionElements\b|urn:(?:raftdb|sintrilis|syntriq):/i,
    'the release fixture has no product-specific extension or binding');

  const moddle = new BpmnModdle();
  const imported = await moddle.fromXML(portable);
  assert.deepEqual(imported.warnings, []);
  const exported = await moddle.toXML(imported.rootElement, { format: true });
  assert.deepEqual(exported.warnings, []);
  const reopened = await moddle.fromXML(exported.xml);
  assert.deepEqual(reopened.warnings, []);
  assert.doesNotMatch(exported.xml, /<bpmn:extensionElements\b|urn:(?:raftdb|sintrilis|syntriq):/i);

  const directory = await mkdtemp(join(tmpdir(), 'raftdb-w8-unbound-bpmn-'));
  try {
    const roundTripPath = join(directory, 'parallel.bpmn');
    await writeFile(roundTripPath, exported.xml, 'utf8');
    const scenario = {
      name: 'independent round-trip parallel BPMN',
      model: 'parallel',
      inputs: { orderTotal: 125.5 },
      actions: [{ node: 'approve' }, { node: 'check' }],
    };
    await compareScenario(scenario, { fixturePath: roundTripPath, referenceSource: exported.xml });
  } finally {
    await rm(directory, { recursive: true, force: true });
  }
});
test('data-free root Error End matches an independent BPMN engine throw trace', { timeout: 20000 }, async () => {
  const scenario = { model: 'error-end-root', actions: [{ node: 'approve' }] };
  const nativeSteps = [];
  for await (const step of native(scenario)) nativeSteps.push(step);
  const terminal = nativeSteps.at(-1);
  assert.equal(terminal.state, 'failed');
  assert.equal(terminal.errorCode, 'OrderRejected');
  assert.deepEqual(terminal.trace.filter(({ type }) => type === 'activity.throw')
    .map(({ element }) => element), ['reject']);

  const source = await readFile(join(fixtures, 'error-end-root.bpmn'), 'utf8');
  const moddle = new BpmnModdle();
  const imported = await moddle.fromXML(source);
  assert.deepEqual(imported.warnings, []);
  const engine = new Engine({ source });
  const listener = new EventEmitter();
  const referenceTrace = [];
  listener.on('activity.wait', ({ id }) => referenceTrace.push(['activity.wait', id]));
  const thrown = new Promise((resolve) => listener.once('activity.throw', resolve));
  listener.on('activity.throw', (api) => referenceTrace.push(['activity.throw', api.id]));
  const execution = await engine.execute({ listener });
  const approve = execution.getPostponed().find(({ id }) => id === 'approve');
  const observe = execution.getPostponed().find(({ id }) => id === 'observe');
  assert(approve && observe, 'reference engine parks both root branches');
  approve.signal();
  const thrownApi = await thrown;
  assert.equal(String(thrownApi.content.message.code), 'OrderRejected');
  assert.deepEqual(referenceTrace.sort((left, right) => left.join('/').localeCompare(right.join('/'))), [
    ['activity.throw','reject'],
    ['activity.wait','approve'],
    ['activity.wait','observe'],
  ]);
});
