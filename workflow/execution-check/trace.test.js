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
  const fixturePath = scenario.fixturePath ?? `${nativeFixtures.replace(/[\\/]$/, '')}/${nativeModel}.bpmn`;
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
    : model === 'multi-instance-sequential' ? 'multi-instance-sequential-unrolled'
    : model === 'multi-instance-completion-condition' ? 'multi-instance-completion-condition-unrolled'
    : (model === 'standard-loop-subprocess' || model === 'multi-instance-subprocess') ? 'standard-loop-subprocess-unrolled' : model;
  const source = sourceOverride ?? await readFile(join(fixtures, `${referenceModel}.bpmn`), 'utf8');
  const engine = new Engine(['timer', 'boundary', 'boundary-receive', 'subprocess', 'terminate-process', 'standard-loop-subprocess', 'multi-instance-subprocess'].includes(model)
    ? { source } : { source, expressions });
  const listener = new EventEmitter();
  const events = [];
  const waits = new Set();
  let callerCompleted = false;
  const callTargets = model === 'call-activity'
    ? [['Process_Reviewer', 'invokeReview']]
    : model === 'call-activity-multiple'
      ? [['Process_Reviewer', 'invokeReview'], ['Process_Archiver', 'invokeArchive']]
      : [];
  listener.on('activity.wait', ({ id }) => { waits.add(id); });
  listener.on('activity.timer', ({ id }) => { waits.add(id); });
  for (const type of monitored) {
    listener.on(type, (api) => {
      // bpmn-engine starts every executable process directly and also starts the
      // called process from invokeReview. Compare only the latter execution.
      const parent = api.content?.parent;
      if (callTargets.some(([process, activity]) => parent?.id === process &&
          !parent.executionId.includes(`_${activity}_`))) return;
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
      return !callTargets.some(([process, activity]) => parent?.id === process &&
        !parent.executionId.includes(`_${activity}_`));
    });
  }
  const referenceId = (id) => {
    if (model === 'standard-loop' && /^review/.test(id)) return 'review';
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
      if ((model === 'multi-instance-sequential' || model === 'multi-instance-completion-condition') && type === 'flow.take' && /^betweenInstances/.test(id)) return false;
      if ((model === 'standard-loop-subprocess' || model === 'multi-instance-subprocess') && type === 'flow.take' && /^betweenCycles/.test(id)) return false;
      return true;
    }).map(([type, id]) => [type, referenceId(id)]).sort(),
    work: postponed().filter(({ id }) => waits.has(id)).map(({ id, content }) => ({
      element: referenceId(id),
      inputs: Object.fromEntries((content.ioSpecification?.dataInputs ?? []).map(({ id, value }) => [id, value])),
    })).sort((a, b) => a.element.localeCompare(b.element)),
    completed: callTargets.length ? callerCompleted : engine.state === 'idle',
  });
  try {
    yield snapshot();
    let standardLoopIteration = 0;
    let sequentialMultiInstanceIteration = 0;
    let subprocessLoopIteration = 0;
    for (const action of actions) {
      const referenceNode = model === 'standard-loop'
        ? (standardLoopIteration++ === 0 ? 'reviewFirst' : 'reviewSecond')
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
    const eventTypes = scenario.model === 'standard-loop' ? new Set(['activity.wait','activity.end']) : monitored;
    if (scenario.model === 'multi-instance-sequential' || scenario.model === 'multi-instance-completion-condition') {
      const taskLifecycle = step.trace.filter(({ type, element }) =>
        (type === 'activity.wait' || type === 'activity.end') && element === 'review').map(({ type }) => type).sort();
      const expectedLifecycle = count === 0 ? ['activity.wait']
        : count < scenario.actions.length ? ['activity.end', 'activity.wait'] : ['activity.end'];
      assert.deepEqual(taskLifecycle, expectedLifecycle, `native MI lifecycle at marking ${count}`);
    }
    assert.deepEqual({
      events: step.trace.filter(({ type, element }) => eventTypes.has(type) &&
        (type !== 'activity.wait' || !timerNodes.has(element))).map(({ type, element }) => [type, element]).sort(),
      work: step.work.map(({ element, inputs }) => ({ element, inputs }))
        .sort((a, b) => a.element.localeCompare(b.element)),
      completed: step.state === 'completed' || step.state === 'terminated',
    }, { ...expected[count], events: expected[count].events.filter(([type]) => eventTypes.has(type)) }, `marking ${count}`);
    ++count;
  }
  assert.equal(count, expected.length);
}

for (const scenario of scenarios) {
  test(scenario.name, { timeout: 20000 }, async () => {
    await compareScenario(scenario);
  });
}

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
      actions: [{ node: 'approve' }, { node: 'check' }],
    };
    await compareScenario(scenario, { fixturePath: roundTripPath, referenceSource: exported.xml });
  } finally {
    await rm(directory, { recursive: true, force: true });
  }
});

test('data-free root Error End matches an independent BPMN engine failure trace', { timeout: 20000 }, async () => {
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
  let thrown;
  listener.on('activity.wait', ({ id }) => referenceTrace.push(['activity.wait', id]));
  listener.on('activity.throw', (api) => {
    referenceTrace.push(['activity.throw', api.id]);
    thrown = api.content.message;
  });
  const failed = engine.waitFor('error');
  const execution = await engine.execute({ listener });
  const approve = execution.getPostponed().find(({ id }) => id === 'approve');
  const observe = execution.getPostponed().find(({ id }) => id === 'observe');
  assert(approve && observe, 'reference engine parks both root branches');
  approve.signal();
  await failed;
  assert.equal(engine.state, 'error');
  assert.equal(String(thrown.code), 'OrderRejected');
  assert.deepEqual(referenceTrace.sort((left, right) => left.join('/').localeCompare(right.join('/'))), [
    ['activity.throw','reject'],
    ['activity.wait','approve'],
    ['activity.wait','observe'],
  ]);
});
