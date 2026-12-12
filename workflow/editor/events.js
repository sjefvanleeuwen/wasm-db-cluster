'use strict';

const BpmnEditorEvents = (() => {
  const { MODEL, XSI, attribute, child, children, create, resolve } = BpmnEditorDocument;
  const types = {
    messageStartEvent: ['Message start event', 'startEvent', 'message'],
    timerStartEvent: ['Timer start event', 'startEvent', 'timer'],
    signalStartEvent: ['Signal start event', 'startEvent', 'signal'],
    conditionalStartEvent: ['Conditional start event', 'startEvent', 'conditional'],
    choreographyMultipleStart: ['Multiple start event', 'startEvent', 'multiple'],
    messageEndEvent: ['Message end event', 'endEvent', 'message'],
    signalEndEvent: ['Signal end event', 'endEvent', 'signal'],
    terminateEndEvent: ['Terminate end event', 'endEvent', 'terminate'],
    errorEndEvent: ['Error end event', 'endEvent', 'error'],
    escalationEndEvent: ['Escalation end event', 'endEvent', 'escalation'],
    cancelEndEvent: ['Cancel end event', 'endEvent', 'cancel'],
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
  const multipleStartTypes = new Set(['timer', 'signal']);

  function isEvent(node) {
    return node?.namespaceURI === MODEL && semanticTypes.has(node.localName);
  }

  function descriptor(document, model, documents = new Map()) {
    if (!isEvent(model)) return null;
    const inline = Array.from(model.children).filter(node => node.namespaceURI === MODEL && node.localName.endsWith('EventDefinition'));
    const refs = children(model, MODEL, 'eventDefinitionRef');
    const definitions = [...inline, ...refs.map(ref => BpmnEditorDocument.resolveImported(document, documents, ref, ref.textContent))];
    const count = definitions.length;
    const multiple = count > 1 && model.localName === 'startEvent' && model.parentElement.namespaceURI === MODEL &&
      ['choreography', 'subChoreography'].includes(model.parentElement.localName) &&
      !['true', '1'].includes(attribute(model, 'parallelMultiple')) &&
      definitions.every(definition => multipleStartTypes.has(triggerFor(definition))) &&
      definitions.every(definition => triggerFor(definition) === triggerFor(definitions[0]));
    const definition = definitions[0];
    const trigger = multiple ? 'multiple' : triggerFor(definition);
    return {
      trigger,
      definition,
      known: multiple || count === 0 || count === 1 && trigger !== 'multiple' && triggers.has(trigger),
      multiple: multiple ? definitions : null,
      throwing: ['endEvent', 'intermediateThrowEvent'].includes(model.localName),
      boundary: model.localName === 'boundaryEvent',
      nonInterrupting: model.localName === 'boundaryEvent' ? trigger !== 'compensate' && ['false', '0'].includes(attribute(model, 'cancelActivity'))
        : model.localName === 'startEvent' && ['false', '0'].includes(attribute(model, 'isInterrupting'))
    };
  }

  function triggerFor(definition) {
    return definition?.localName.replace(/EventDefinition$/, '') ?? '';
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
    if (trigger === 'multiple') {
      createDefinition(model, 'timer');
      createDefinition(model, 'timer');
      return;
    }
    const definition = model.appendChild(create(model, MODEL, 'bpmn', `${trigger}EventDefinition`));
    if (trigger === 'conditional') writeExpression(definition, 'condition', '');
    if (trigger === 'link') definition.setAttribute('name', 'Link');
  }

  function editorProperties(document, model, documents = new Map()) {
    const event = descriptor(document, model, documents);
    if (event?.multiple) {
      const type = triggerFor(event.definition);
      const references = children(model, MODEL, 'eventDefinitionRef');
      if (!Array.from(model.children).some(node => node.namespaceURI === MODEL && node.localName.endsWith('EventDefinition')) &&
        references.length === event.multiple.length)
        return { multiple: { type, reference: true,
          rows: references.map((node, source) => ({ source, value: node.textContent.trim() })) } };
      if (event.multiple.every(node => node.parentElement === model && triggerFor(node) === type)) return { multiple: {
        type, rows: event.multiple.map((node, source) => {
          const kind = timerKinds.find(key => child(node, MODEL, key)) ?? '';
          return { kind, source, value: type === 'timer' ? child(node, MODEL, kind)?.textContent ?? '' : attribute(node, 'signalRef') };
        })
      } };
      return {};
    }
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

  function verifyMultipleStart(document, documents, model, values) {
    if (!multipleStartTypes.has(values.type) || values.rows.length < 2) throw new Error('Provide at least two timer or signal alternatives.');
    if (values.reference) {
      const expected = `${values.type}EventDefinition`;
      for (const row of values.rows) {
        const reference = children(model, MODEL, 'eventDefinitionRef')[row.source];
        const definition = BpmnEditorDocument.resolveImported(document, documents, reference ?? model, row.value.trim());
        if (!definition || definition.localName !== expected)
          throw new Error(`Enter a ${values.type} event definition ID or QName from the bundle.`);
      }
      return;
    }
    for (const row of values.rows) {
      if (values.type === 'timer') {
        if (row.kind && !timerKinds.includes(row.kind)) throw new Error('Choose a timer kind for each alternative.');
      } else if (row.value && BpmnEditorDocument.resolveImported(document, documents, model, row.value.trim())?.localName !== 'signal')
        throw new Error('Enter a signal ID or QName from the bundle.');
    }
  }

  function writeMultipleStart(model, values) {
    if (values.reference) {
      const references = children(model, MODEL, 'eventDefinitionRef');
      const retained = new Set();
      for (const row of values.rows) {
        const reference = references[row.source] ?? model.appendChild(create(model, MODEL, 'bpmn', 'eventDefinitionRef'));
        retained.add(reference);
        const value = row.value.trim();
        if (reference.textContent !== value) reference.textContent = value;
      }
      for (const reference of references) if (!retained.has(reference)) reference.remove();
      return;
    }
    const same = children(model, MODEL, `${values.type}EventDefinition`);
    const other = values.type === 'timer' ? 'signal' : 'timer';
    children(model, MODEL, `${other}EventDefinition`).forEach(node => node.remove());
    const retained = new Set();
    for (const row of values.rows) {
      const definition = same[row.source] ?? model.appendChild(create(model, MODEL, 'bpmn', `${values.type}EventDefinition`));
      retained.add(definition);
      setProperties({ definition, trigger: values.type }, { expressionType: row.kind, expression: row.value, ref: row.value.trim() });
    }
    for (const definition of same) if (!retained.has(definition)) definition.remove();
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

  return { types, isEvent, descriptor, createDefinition, editorProperties, verifyProperties, setProperties, isEventGatewayTarget,
    verifyMultipleStart, writeMultipleStart };
})();
