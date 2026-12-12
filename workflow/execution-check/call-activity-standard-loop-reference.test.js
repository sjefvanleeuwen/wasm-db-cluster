import assert from 'node:assert/strict';
import { EventEmitter } from 'node:events';
import { readFile } from 'node:fs/promises';
import { createRequire } from 'node:module';
import { fileURLToPath } from 'node:url';
import test from 'node:test';
import { Engine } from 'bpmn-engine';

const require = createRequire(import.meta.url);
const { BpmnModdle } = require('bpmn-moddle');
const fixture = fileURLToPath(new URL('../fixtures/execution/call-activity-standard-loop-unrolled.bpmn', import.meta.url));

test('W8.8 unrolled Call Activity reference runs its target twice before caller completion', async () => {
  const source = await readFile(fixture, 'utf8');
  const { rootElement, warnings = [] } = await new BpmnModdle().fromXML(source);
  assert.equal(rootElement.$type, 'bpmn:Definitions');
  assert.deepEqual(warnings, []);

  const engine = new Engine({ source });
  const listener = new EventEmitter();
  const events = [];
  for (const type of ['activity.wait', 'activity.end', 'flow.take']) {
    listener.on(type, (api) => events.push({ type, id: api.id, parent: api.content?.parent }));
  }

  try {
    const execution = await engine.execute({ listener });
    const isCalledProcess = (parent) => parent?.id === 'Process_Reviewer' &&
      ['invokeReviewFirst', 'invokeReviewSecond'].some((activity) =>
        parent.executionId.includes(`_${activity}_`));
    const calledReviews = () => execution.getPostponed().filter(({ id, content }) =>
      id === 'review' && isCalledProcess(content.parent));
    const completeCalledReview = () => {
      const [review] = calledReviews();
      assert.ok(review, 'the called process exposes a pending review task');
      review.signal({});
    };

    assert.equal(calledReviews().length, 1, 'only the first called process has started');
    completeCalledReview();
    assert.equal(calledReviews().length, 1, 'the next call starts after the first returns');
    assert.equal(events.some(({ type, id }) => type === 'activity.end' && id === 'callerEnd'), false);

    completeCalledReview();
    assert.equal(calledReviews().length, 0);
    assert.equal(events.filter(({ type, id }) => type === 'activity.end' && id === 'review').length, 2);
    assert.deepEqual(events.filter(({ type, id }) => type === 'activity.end' && id.startsWith('invokeReview'))
      .map(({ id }) => id).sort(), ['invokeReviewFirst', 'invokeReviewSecond']);
    assert.equal(events.filter(({ type, id }) => type === 'activity.end' && id === 'callerEnd').length, 1);
  } finally {
    if (engine.state === 'running') await engine.stop();
  }
});

