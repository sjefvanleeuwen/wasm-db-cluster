'use strict';

const BpmnEditorEvents = (() => {
  const { MODEL, XSI, attribute, child, children, create, resolve } = BpmnEditorDocument;
  const types = {
    messageStartEvent: ['Message start event', 'startEvent', 'message'],
    timerStartEvent: ['Timer start event', 'startEvent', 'timer'],
    signalStartEvent: ['Signal start event', 'startEvent', 'signal'],
    conditionalStartEvent: ['Conditional start event', 'startEvent', 'conditional'],
    messageEndEvent: ['Message end event', 'endEvent', 'message'],
    signalEndEvent: ['Signal end event', 'endEvent', 'signal'],
    terminateEndEvent: ['Terminate end event', 'endEvent', 'terminate'],
    errorEndEvent: ['Error end event', 'endEvent', 'error'],
    escalationEndEvent: ['Escalation end event', 'endEvent', 'escalation'],
    messageCatch: ['Catch message event', 'intermediateCatchEvent', 'message'],
    messageThrow: ['Throw message event', 'intermediateThrowEvent', 'message'],
    timerCatch: ['Catch timer event', 'intermediateCatchEvent', 'timer'],
    signalCatch: ['Catch signal event', 'intermediateCatchEvent', 'signal'],
    signalThrow: ['Throw signal event', 'intermediateThrowEvent', 'signal'],
    escalationThrow: ['Throw escalation event', 'intermediateThrowEvent', 'escalation'],
    conditionalCatch: ['Catch conditional event', 'intermediateCatchEvent', 'conditional'],
    linkCatch: ['Catch link event', 'intermediateCatchEvent', 'link'],
    linkThrow: ['Throw link event', 'intermediateThrowEvent', 'link'],
    boundaryMessage: ['Boundary message event', 'boundaryEvent', 'message'],
    boundaryMessageNonInterrupting: ['Non-interrupting boundary message', 'boundaryEvent', 'message', true],
    boundaryTimer: ['Boundary timer event', 'boundaryEvent', 'timer'],
    boundaryTimerNonInterrupting: ['Non-interrupting boundary timer', 'boundaryEvent', 'timer', true],
    boundarySignal: ['Boundary signal event', 'boundaryEvent', 'signal'],
    boundarySignalNonInterrupting: ['Non-interrupting boundary signal', 'boundaryEvent', 'signal', true],
    boundaryConditional: ['Boundary conditional event', 'boundaryEvent', 'conditional'],
    boundaryConditionalNonInterrupting: ['Non-interrupting boundary conditional', 'boundaryEvent', 'conditional', true],
    boundaryError: ['Boundary error event', 'boundaryEvent', 'error'],
    boundaryEscalationNonInterrupting: ['Non-interrupting boundary escalation', 'boundaryEvent', 'escalation', true],
    boundaryCancel: ['Boundary cancel event', 'boundaryEvent', 'cancel'],
    boundaryCompensation: ['Boundary compensation event', 'boundaryEvent', 'compensate']
  };
  const semanticTypes = new Set(['startEvent', 'endEvent', 'intermediateCatchEvent', 'intermediateThrowEvent', 'boundaryEvent']);
  const triggers = new Set(Object.values(types).map(([, , trigger]) => trigger));
  const timerKinds = ['timeDate', 'timeDuration', 'timeCycle'];
  const declarationTypes = new Set(['message', 'signal', 'error', 'escalation']);

  function isEvent(node) {
    return node?.namespaceURI === MODEL && semanticTypes.has(node.localName);
  }

  function descriptor(document, model) {
    if (!isEvent(model)) return null;
    const inline = Array.from(model.children).filter(node => node.namespaceURI === MODEL && node.localName.endsWith('EventDefinition'));
    const refs = children(model, MODEL, 'eventDefinitionRef');
    const count = inline.length + refs.length;
    const definition = inline[0] ?? (refs.length ? resolve(document, refs[0], refs[0].textContent) : null);
    const trigger = definition?.localName.replace(/EventDefinition$/, '') ?? '';
    return {
      trigger,
      definition,
      known: count === 0 || count === 1 && triggers.has(trigger),
      throwing: ['endEvent', 'intermediateThrowEvent'].includes(model.localName),
      boundary: model.localName === 'boundaryEvent',
      nonInterrupting: model.localName === 'boundaryEvent' ? trigger !== 'compensate' && ['false', '0'].includes(attribute(model, 'cancelActivity'))
        : model.localName === 'startEvent' && ['false', '0'].includes(attribute(model, 'isInterrupting'))
    };
  }

  function writeExpression(definition, key, value) {
    let node = child(definition, MODEL, key);
    if (!node) {
      node = definition.appendChild(create(definition, MODEL, 'bpmn', key));
      const prefix = node.lookupPrefix(MODEL) || 'bpmn';
      if (!node.lookupPrefix(MODEL)) node.setAttributeNS('http://www.w3.org/2000/xmlns/', 'xmlns:bpmn', MODEL);
      node.setAttributeNS(XSI, 'xsi:type', `${prefix}:tFormalExpression`);
    }
    if (node.textContent !== value) node.textContent = value;
  }

  function createDefinition(model, trigger) {
    const definition = model.appendChild(create(model, MODEL, 'bpmn', `${trigger}EventDefinition`));
    if (trigger === 'conditional') writeExpression(definition, 'condition', '');
    if (trigger === 'link') definition.setAttribute('name', 'Link');
  }

  function editorProperties(document, model) {
    const event = descriptor(document, model);
    if (event?.definition?.parentElement !== model) return {};
    const { trigger, definition } = event;
    const expressionType = trigger === 'timer'
      ? timerKinds.find(kind => child(definition, MODEL, kind)) ?? '' : trigger === 'conditional' ? 'condition' : '';
    return {
      expressionType,
      expression: child(definition, MODEL, expressionType)?.textContent ?? '',
      linkName: trigger === 'link' ? attribute(definition, 'name') : '',
      ref: declarationTypes.has(trigger) ? attribute(definition, `${trigger}Ref`) : '',
      definition, trigger
    };
  }

  function verifyProperties(document, documents, properties, value) {
    if (properties.trigger === 'link' && !value.linkName.trim()) throw new Error('Enter a link event name.');
    if (!declarationTypes.has(properties.trigger) || !value.ref || value.ref === properties.ref) return;
    const node = BpmnEditorDocument.resolveImported(document, documents, properties.definition, value.ref);
    if (!node || node.localName !== properties.trigger)
      throw new Error(`Enter a ${properties.trigger} ID or QName from the bundle.`);
  }

  function setProperties(properties, value) {
    const { trigger, definition } = properties;
    if (trigger === 'timer') {
      for (const kind of timerKinds) if (kind !== value.expressionType) child(definition, MODEL, kind)?.remove();
      if (value.expressionType) writeExpression(definition, value.expressionType, value.expression);
    }
    if (trigger === 'conditional') writeExpression(definition, 'condition', value.expression);
    if (trigger === 'link') definition.setAttribute('name', value.linkName.trim());
    if (declarationTypes.has(trigger)) {
      const key = `${trigger}Ref`;
      if (value.ref) definition.setAttribute(key, value.ref);
      else definition.removeAttribute(key);
    }
  }

  function isEventGatewayTarget(document, target, siblingTargets) {
    const type = target.localName;
    const trigger = descriptor(document, target)?.trigger;
    if (type !== 'receiveTask' && (type !== 'intermediateCatchEvent' || !['message', 'signal', 'timer', 'conditional'].includes(trigger)))
      return false;
    if (type === 'receiveTask' && Array.from(document.index.values()).some(node =>
      node?.localName === 'boundaryEvent' && resolve(document, node, attribute(node, 'attachedToRef')) === target)) return false;
    const mix = type === 'receiveTask' ? 'receive' : trigger === 'message' ? 'message' : '';
    return !siblingTargets.some(candidate => candidate !== target && (
      mix === 'receive' && descriptor(document, candidate)?.trigger === 'message' ||
      mix === 'message' && candidate?.localName === 'receiveTask'));
  }

  return { types, isEvent, descriptor, createDefinition, editorProperties, verifyProperties, setProperties, isEventGatewayTarget };
})();
