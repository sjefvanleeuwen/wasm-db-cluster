'use strict';

const BpmnEditorAuthoring = (() => {
  const { MODEL, BPMNDI, DI, DC, XSI, attribute, bounds, child, children, create, parse, resolve, resolveImported,
    reindex, setNumbers, isDataAssociation, routeEndpoints, importPath } = BpmnEditorDocument;
  const choreography = BpmnEditorChoreography;
  const types = {
    startEvent: ['Start event', 36, 36],
    task: ['Task', 108, 72],
    userTask: ['User task', 108, 72],
    serviceTask: ['Service task', 108, 72],
    sendTask: ['Send task', 108, 72],
    receiveTask: ['Receive task', 108, 72],
    manualTask: ['Manual task', 108, 72],
    scriptTask: ['Script task', 108, 72],
    businessRuleTask: ['Business rule task', 118, 72],
    choreographyTask: ['Choreography task', 155, 94],
    expandedSubChoreography: ['Expanded sub-choreography', 565, 225, 'subChoreography'],
    collapsedSubChoreography: ['Collapsed sub-choreography', 180, 90, 'subChoreography'],
    callChoreography: ['Call choreography', 180, 90],
    callActivity: ['Call activity', 128, 80],
    expandedSubProcess: ['Expanded subprocess', 440, 184, 'subProcess'],
    collapsedSubProcess: ['Collapsed subprocess', 140, 80, 'subProcess'],
    eventSubProcess: ['Event subprocess', 440, 184, 'subProcess'],
    adHocSubProcess: ['Ad-hoc subprocess', 440, 184, 'adHocSubProcess'],
    transaction: ['Transaction subprocess', 440, 184, 'transaction'],
    exclusiveGateway: ['Exclusive gateway', 48, 48],
    parallelGateway: ['Parallel gateway', 48, 48],
    inclusiveGateway: ['Inclusive gateway', 48, 48],
    eventBasedGateway: ['Event-based gateway', 48, 48],
    complexGateway: ['Complex gateway', 48, 48],
    endEvent: ['End event', 36, 36],
    participant: ['Pool', 680, 180],
    lane: ['Lane', 650, 124],
    dataObjectReference: ['Data object', 43, 58],
    dataStoreReference: ['Data store', 62, 54],
    group: ['Group', 260, 145],
    conversation: ['Conversation', 72, 46],
    subConversation: ['Sub-conversation', 80, 52],
    callConversation: ['Call conversation', 80, 52],
    textAnnotation: ['Text annotation', 150, 68],
    ...Object.fromEntries(Object.entries(BpmnEditorEvents.types).map(([id, [label, element]]) => [id, [label, 36, 36, element]]))
  };
  const subprocesses = new Set(['subProcess', 'adHocSubProcess', 'transaction']);
  const activities = new Set(['task', 'userTask', 'serviceTask', 'sendTask', 'receiveTask', 'manualTask', 'scriptTask',
    'businessRuleTask', 'callActivity', ...subprocesses]);
  const flowNodes = new Set([...activities, 'startEvent', 'endEvent', 'exclusiveGateway', 'parallelGateway',
    'inclusiveGateway', 'eventBasedGateway', 'complexGateway', 'choreographyTask', 'subChoreography', 'callChoreography']);
  const choreographyTypes = new Set(['choreographyTask', 'expandedSubChoreography', 'collapsedSubChoreography', 'callChoreography']);
  const choreographyOnly = new Set([...choreographyTypes, 'choreographyMultipleStart']);
  const choreographyBandTriggers = new Set(['message', 'cancel', 'compensate']);
  const choreographyBoundaries = new Set(['boundaryMessage', 'boundaryMessageNonInterrupting', 'boundaryTimer',
    'boundaryTimerNonInterrupting', 'boundarySignal', 'boundarySignalNonInterrupting', 'boundaryConditional',
    'boundaryConditionalNonInterrupting', 'boundaryCancel', 'boundaryCompensation']);
  const choreographyPalette = new Set(['startEvent', 'endEvent', 'timerStartEvent', 'signalStartEvent', 'conditionalStartEvent', 'choreographyMultipleStart',
    'timerCatch', 'signalCatch', 'conditionalCatch', 'linkCatch', 'linkThrow', 'terminateEndEvent', ...choreographyTypes, 'exclusiveGateway', 'parallelGateway',
    'inclusiveGateway', 'eventBasedGateway', 'complexGateway', 'textAnnotation', ...choreographyBoundaries]);
  const artifacts = new Set(['association', 'textAnnotation', 'group']);
  const conversations = new Set(['conversation', 'subConversation', 'callConversation']);
  const dataShapes = new Set(['dataObjectReference', 'dataStoreReference']);
  const afterFlow = new Set(['resourceRole', 'performer', 'humanPerformer', 'potentialOwner', 'correlationSubscription', 'supports']);
  const flowNodeChildren = ['documentation', 'extensionElements', 'auditing', 'monitoring', 'categoryValueRef', 'incoming', 'outgoing'];
  const beforeLoop = [...flowNodeChildren, 'ioSpecification', 'property', 'dataInputAssociation', 'dataOutputAssociation',
    'resourceRole', 'performer', 'humanPerformer', 'potentialOwner'];
  const removableReferences = new Set(['incoming', 'outgoing', 'flowNodeRef', 'participantRef', 'messageFlowRef']);
  const dependentReferences = new Set(['attachedToRef', 'calledElement', 'calledCollaborationRef', 'dataObjectRef', 'dataStoreRef',
    'default', 'eventDefinitionRef', 'messageRef', 'participantRef', 'processRef', 'sourceRef', 'targetRef']);

  function local(node, name) {
    return node?.namespaceURI === MODEL && node.localName === name;
  }

  function isConversation(node) { return node?.namespaceURI === MODEL && conversations.has(node.localName); }
  function isCollaboration(node) { return local(node, 'collaboration') || local(node, 'globalConversation'); }
  function isSubProcess(node) { return node?.namespaceURI === MODEL && subprocesses.has(node.localName); }
  function isEventSubProcess(node) { return isSubProcess(node) && ['true', '1'].includes(attribute(node, 'triggeredByEvent')); }
  function isCompensationActivity(node) {
    return node?.namespaceURI === MODEL && activities.has(node.localName) &&
      ['true', '1'].includes(attribute(node, 'isForCompensation'));
  }

  function isProcessCompensationBoundary(document, node) {
    return local(node, 'boundaryEvent') && !choreography.isScope(node.parentElement) &&
      BpmnEditorEvents.descriptor(document, node)?.trigger === 'compensate';
  }

  function verifyCompensationChange(document, node, enabled) {
    if (enabled === isCompensationActivity(node)) return;
    const id = indexId(node);
    if (enabled && (incomingSequenceFlows(document, id).length || outgoingSequenceFlows(document, id).length))
      throw new Error('Keep a compensation activity outside normal sequence flow.');
    if (!enabled && Array.from(document.index.values()).some(association => local(association, 'association') &&
        readRef(document, association, 'targetRef') === node &&
        isProcessCompensationBoundary(document, readRef(document, association, 'sourceRef'))))
      throw new Error('Remove the compensation association before clearing the compensation marker.');
  }

  function indexId(node) {
    return attribute(node, 'id');
  }

  function rootNodes(document, name) {
    return children(document.xml.documentElement, MODEL, name);
  }

  function semanticName(node) {
    return attribute(node, 'name') || indexId(node);
  }

  function readRef(document, node, key) {
    return resolve(document, node, attribute(node, key));
  }

  function diagramScope(document, diagramIndex) {
    const plane = child(document.diagrams[diagramIndex], BPMNDI, 'BPMNPlane');
    return { plane, scope: readRef(document, plane, 'bpmnElement') };
  }

  function linkedChoreographies(document, collaboration) {
    return children(collaboration, MODEL, 'choreographyRef').map(ref => resolve(document, ref, ref.textContent))
      .filter(model => local(model, 'choreography'));
  }

  function choreographyCollaboration(document, diagramIndex) {
    const { scope } = diagramScope(document, diagramIndex);
    return local(scope, 'collaboration') ? scope : null;
  }

  function choreographyChoices(document, collaboration) {
    const linked = new Set(linkedChoreographies(document, collaboration));
    return rootNodes(document, 'choreography').map(node => [indexId(node), semanticName(node), linked.has(node)]);
  }

  function choreographyDiagram(document, model) {
    return document.diagrams.map(diagram => child(diagram, BPMNDI, 'BPMNPlane')).find(plane =>
      readRef(document, plane, 'bpmnElement') === model);
  }

  function copyChoreographyDiagram(document, targetPlane, choreographyModel, offset) {
    const source = choreographyDiagram(document, choreographyModel);
    if (!source) return;
    const drawn = [...source.children].filter(element => element.namespaceURI === BPMNDI &&
      ['BPMNShape', 'BPMNEdge'].includes(element.localName));
    const shift = offset ?? { x: [...targetPlane.children].map(element => bounds(child(element, DC, 'Bounds'))).filter(Boolean)
      .reduce((right, box) => Math.max(right, box.x + box.width + 54), 0), y: 0 };
    const ids = new Map();
    const copies = drawn.map(element => {
      const copy = element.cloneNode(true);
      const id = makeId(document, copy.localName);
      ids.set(indexId(element), id);
      copy.setAttribute('id', id);
      targetPlane.appendChild(copy);
      for (const child of copy.querySelectorAll('[id]')) {
        if (![BPMNDI, DI, DC].includes(child.namespaceURI)) continue;
        const fresh = makeId(document, child.localName);
        ids.set(indexId(child), fresh);
        child.setAttribute('id', fresh);
      }
      return [element, copy];
    });
    for (const [original, copy] of copies) {
      const semantic = readRef(document, original, 'bpmnElement');
      if (semantic && readRef(document, copy, 'bpmnElement') !== semantic) copy.setAttribute('bpmnElement', indexId(semantic));
      for (const attributeName of ['choreographyActivityShape', 'sourceElement', 'targetElement']) {
        const reference = BpmnEditorDocument.localDiReference(document, original, attribute(original, attributeName));
        if (ids.has(reference)) copy.setAttribute(attributeName, ids.get(reference));
      }
      for (const geometry of [...copy.getElementsByTagNameNS(DC, 'Bounds'), ...children(copy, DI, 'waypoint')]) {
        for (const key of ['x', 'y']) {
          const value = attribute(geometry, key);
          if (value && Number.isFinite(Number(value))) setNumbers(geometry, { [key]: Number(value) + shift[key] });
        }
      }
    }
  }

  function attachChoreography(document, diagramIndex, reference) {
    const { plane, scope } = diagramScope(document, diagramIndex);
    if (!local(scope, 'collaboration')) throw new Error('Open a collaboration diagram to include a choreography.');
    const model = reference === '@new' ? addModel(document, document.xml.documentElement, 'choreography', { name: 'Choreography' })
      : document.index.get(reference);
    if (!local(model, 'choreography')) throw new Error('Choose a choreography to include.');
    if (linkedChoreographies(document, scope).includes(model)) throw new Error('This choreography is already included.');
    const ref = create(scope, MODEL, 'bpmn', 'choreographyRef');
    ref.textContent = indexId(model);
    scope.insertBefore(ref, child(scope, MODEL, 'conversationLink') ?? null);
    copyChoreographyDiagram(document, plane, model);
    changed(document);
  }

  function callProjections(document, plane, target) {
    return [...plane.children].filter(element => element.namespaceURI === BPMNDI && target.contains(readRef(document, element, 'bpmnElement')));
  }

  function primaryChoreography(document, entry, target) {
    const root = readRef(document, entry.element.parentElement, 'bpmnElement');
    return root === target || linkedChoreographies(document, root).includes(target);
  }

  function otherCallInDiagram(entry, target, expandedOnly) {
    return children(entry.element.parentElement, BPMNDI, 'BPMNShape').some(shape => {
      if (shape === entry.element) return false;
      const call = readRef(entry.document, shape, 'bpmnElement');
      return choreography.isCall(call) && readRef(entry.document, call, 'calledChoreographyRef') === target &&
        (!expandedOnly || choreography.expanded({ model: call, element: shape }));
    });
  }

  function verifyCallExpansion(entry, target, value) {
    if (!value) return;
    const { document, element } = entry;
    if (!local(target, 'choreography') || target.ownerDocument !== document.xml)
      throw new Error('Choose a full choreography in this document to expand this call.');
    if (primaryChoreography(document, entry, target) || otherCallInDiagram(entry, target, true))
      throw new Error('A choreography can appear only once in the same BPMN diagram.');
    const source = choreographyDiagram(document, target);
    if (!children(source, BPMNDI, 'BPMNShape').some(shape => bounds(child(shape, DC, 'Bounds'))) &&
        !callProjections(document, element.parentElement, target).some(shape => bounds(child(shape, DC, 'Bounds'))))
      throw new Error('Add a diagram for the called choreography before expanding it.');
  }

  function clearCallProjection(entry, target) {
    const { document, element } = entry;
    if (local(target, 'choreography') && !primaryChoreography(document, entry, target) && !otherCallInDiagram(entry, target, false))
      callProjections(document, element.parentElement, target).forEach(shape => shape.remove());
  }

  function setCallExpansion(entry, oldTarget, oldReference, choice, values, diagramIndex, entries) {
    const { document, element } = entry;
    if (oldTarget !== choice) clearCallProjection(entry, oldTarget);
    if (values.expanded === null) {
      if (oldReference !== values.reference) element.removeAttribute('isExpanded');
      return;
    }
    if (choreography.expanded(entry) !== values.expanded) element.setAttribute('isExpanded', String(values.expanded));
    if (!values.expanded) return;
    const plane = element.parentElement;
    const projections = callProjections(document, plane, choice);
    const outer = bounds(entry.geometry);
    const existing = projections.map(shape => bounds(child(shape, DC, 'Bounds'))).filter(Boolean);
    if (existing.length && existing.every(box => box.x >= outer.x && box.y >= outer.y &&
        box.x + box.width <= outer.x + outer.width && box.y + box.height <= outer.y + outer.height)) return;
    const source = choreographyDiagram(document, choice);
    if (!source) return;
    for (const shape of projections) shape.remove();
    const points = [...source.getElementsByTagNameNS(DC, 'Bounds')].map(bounds).filter(Boolean);
    for (const waypoint of source.getElementsByTagNameNS(DI, 'waypoint')) {
      const position = BpmnEditorDocument.point(waypoint);
      if (position) points.push({ ...position, width: 0, height: 0 });
    }
    const outline = {
      x: Math.min(...points.map(box => box.x)), y: Math.min(...points.map(box => box.y)),
      right: Math.max(...points.map(box => box.x + box.width)), bottom: Math.max(...points.map(box => box.y + box.height))
    };
    const snapshot = BpmnEditorDocument.diagram(document, diagramIndex, entry.documents);
    const current = snapshot.entries.find(item => item.element === element) ?? entry;
    const content = choreography.contentBounds(current);
    BpmnEditorDocument.moveShape(current, { ...outer,
      width: Math.max(outer.width, outline.right - outline.x + 64),
      height: Math.max(outer.height, (outline.bottom - outline.y + 90) * outer.height / Math.max(1, content.height)) }, entries);
    const inner = choreography.contentBounds(current);
    copyChoreographyDiagram(document, plane, choice, { x: inner.x + 24 - outline.x, y: inner.y + 38 - outline.y });
  }

  const choreographyMappings = {
    participant: ['participantAssociation', 'innerParticipantRef', 'outerParticipantRef', 'participant'],
    message: ['messageFlowAssociation', 'innerMessageFlowRef', 'outerMessageFlowRef', 'messageFlow']
  };

  function choreographyMappingTarget(document, association, key) {
    const ref = child(association, MODEL, key);
    return ref ? resolve(document, ref, ref.textContent) : readRef(document, association, key);
  }

  function choreographyMappingOptions(document, collaboration, reference, kind) {
    const [type, innerRef, outerRef, elementType] = choreographyMappings[kind];
    const model = linkedChoreographies(document, collaboration).find(node => indexId(node) === reference);
    const choices = owner => children(owner, MODEL, elementType).map(node =>
      [indexId(node), attribute(node, 'name') || attribute(readRef(document, node, 'messageRef'), 'name') || indexId(node)]);
    const pairs = children(collaboration, MODEL, type).map(association => {
      const inner = choreographyMappingTarget(document, association, innerRef);
      const outer = choreographyMappingTarget(document, association, outerRef);
      return inner?.parentElement === model && outer?.parentElement === collaboration ? [indexId(inner), indexId(outer)] : null;
    }).filter(Boolean);
    return { inner: choices(model), outer: choices(collaboration), pairs };
  }

  function mappedChoreographyEndpoints(document, collaboration, inner, outer) {
    return ['sourceRef', 'targetRef'].map(key => [indexId(readRef(document, inner, key)),
      indexId(participantFor(document, collaboration, readRef(document, outer, key)))]);
  }

  function setChoreographyMapping(document, collaboration, reference, kind, innerId, outerId, entries) {
    const [type, innerRef, outerRef] = choreographyMappings[kind];
    const { inner, outer, pairs } = choreographyMappingOptions(document, collaboration, reference, kind);
    if (!inner.some(([id]) => id === innerId) || outerId && !outer.some(([id]) => id === outerId))
      throw new Error('Choose a choreography element and a matching collaboration element.');
    if (pairs.some(([inner, outer]) => outer === outerId && inner !== innerId))
      throw new Error('Choose a collaboration element that is not already mapped in this choreography.');
    const model = document.index.get(innerId);
    const target = document.index.get(outerId);
    if (kind === 'message' && target) {
      const { pairs } = choreographyMappingOptions(document, collaboration, reference, 'participant');
      const participants = new Map(pairs);
      if (mappedChoreographyEndpoints(document, collaboration, model, target).some(([party, pool]) =>
        participants.has(party) && participants.get(party) !== pool)) throw new Error('The message direction must match the mapped pools.');
    }
    if (kind === 'participant' && target) {
      const { pairs } = choreographyMappingOptions(document, collaboration, reference, 'message');
      for (const [inner, outer] of pairs) {
        const endpoints = mappedChoreographyEndpoints(document, collaboration, document.index.get(inner), document.index.get(outer));
        if (endpoints.some(([party, pool]) => party === innerId && pool !== outerId))
          throw new Error('Remove the conflicting message mapping before changing this pool.');
      }
    }
    const existing = children(collaboration, MODEL, type).find(association => choreographyMappingTarget(document, association, innerRef) === model);
    if (!outerId) existing?.remove();
    else {
      const association = existing ?? addModel(document, collaboration, type, {});
      if (!existing) {
        const after = ['correlationKey', 'choreographyRef', 'conversationLink'];
        if (kind === 'participant') after.unshift('messageFlowAssociation');
        const next = [...collaboration.children].find(node => node.namespaceURI === MODEL && after.includes(node.localName));
        collaboration.insertBefore(association, next ?? null);
      }
      for (const [key, value] of [[innerRef, innerId], [outerRef, outerId]]) {
        const ref = child(association, MODEL, key);
        const previous = choreographyMappingTarget(document, association, key);
        if (indexId(previous) === value) continue;
        if (kind === 'message') association.setAttribute(key, value);
        else if (ref) ref.textContent = value;
        else if (association.hasAttribute(key)) association.setAttribute(key, value);
        else association.appendChild(create(association, MODEL, 'bpmn', key)).textContent = value;
      }
      if (kind === 'message') routeMappedChoreographyMessage(document, model, target, entries);
    }
    changed(document);
  }

  async function newDocument(kind, path) {
    const id = `${kind[0].toUpperCase()}${kind.slice(1)}_1`;
    const source = `<?xml version="1.0" encoding="UTF-8"?>
<bpmn:definitions xmlns:bpmn="${MODEL}" xmlns:bpmndi="${BPMNDI}" xmlns:di="${DI}" xmlns:dc="${DC}"
    id="Definitions_1" targetNamespace="urn:raftdb:bpmn:${crypto.randomUUID()}">
  <bpmn:${kind} id="${id}"/>
  <bpmndi:BPMNDiagram id="Diagram_1"><bpmndi:BPMNPlane id="Plane_1" bpmnElement="${id}"/></bpmndi:BPMNDiagram>
</bpmn:definitions>`;
    return parse(path, new Blob([source], { type: 'application/xml' }));
  }

  function makeId(document, prefix) {
    const present = new Set(Array.from(document.xml.querySelectorAll('[id]'), indexId));
    for (let n = 1; ; n += 1) {
      const id = `${prefix}_${n}`;
      if (!present.has(id)) return id;
    }
  }

  function addModel(document, parent, type, attributes) {
    const model = create(parent, MODEL, 'bpmn', type);
    model.setAttribute('id', makeId(document, type));
    for (const [key, value] of Object.entries(attributes)) model.setAttribute(key, value);
    const before = Array.from(parent.children).find(child => {
      if (local(parent, 'definitions')) return child.namespaceURI === BPMNDI || local(child, 'relationship');
      if (child.namespaceURI !== MODEL) return false;
      if (choreography.isSub(parent)) return !artifacts.has(type) && artifacts.has(child.localName);
      if (isCollaboration(parent) || choreography.isScope(parent) || choreography.isGlobal(parent)) {
        if (type === 'participant') return !['documentation', 'extensionElements', 'participant'].includes(child.localName);
        if (type === 'messageFlow') return !['documentation', 'extensionElements', 'participant', 'messageFlow'].includes(child.localName);
        if (artifacts.has(type)) return !['documentation', 'extensionElements', 'participant', 'messageFlow'].includes(child.localName)
          && !artifacts.has(child.localName);
        if (conversations.has(type)) return !['documentation', 'extensionElements', 'participant', 'messageFlow'].includes(child.localName)
          && !artifacts.has(child.localName) && !conversations.has(child.localName);
      }
      if (local(parent, 'process') || isSubProcess(parent))
        return afterFlow.has(child.localName) || (!artifacts.has(type) && artifacts.has(child.localName)) ||
          local(parent, 'adHocSubProcess') && child.localName === 'completionCondition';
      return false;
    });
    parent.insertBefore(model, before ?? null);
    return model;
  }

  function addDi(document, plane, model, type, before = null) {
    const node = create(plane, BPMNDI, 'bpmndi', type);
    node.setAttribute('id', makeId(document, type));
    node.setAttribute('bpmnElement', indexId(model));
    plane.insertBefore(node, before);
    return node;
  }

  function changed(document) {
    document.changed = true;
    reindex(document);
  }

  function participantProcess(document, participant) {
    const model = readRef(document, participant, 'processRef');
    return local(model, 'process') ? model : null;
  }

  function participantFor(document, collaboration, node) {
    if (!node) return null;
    if (local(node, 'participant')) return node.parentElement === collaboration ? node : null;
    const process = processOf(node);
    return children(collaboration, MODEL, 'participant').find(pool => participantProcess(document, pool) === process);
  }

  function processOf(node) {
    for (let parent = node.parentElement; parent; parent = parent.parentElement) {
      if (local(parent, 'process')) return parent;
    }
    return null;
  }

  function flowScope(node) {
    for (let parent = node; parent; parent = parent.parentElement) {
      if (local(parent, 'process') || isSubProcess(parent)) return parent;
    }
    return null;
  }

  function directLaneIds(lane) {
    return children(lane, MODEL, 'flowNodeRef').map(ref => ref.textContent.trim());
  }

  function isHorizontal(shape) {
    return !['0', 'false'].includes(attribute(shape?.element, 'isHorizontal'));
  }

  function scopes(document, diagramIndex, entries, shapeKind = '') {
    const eventType = BpmnEditorEvents.types[shapeKind];
    if (eventType?.[1] === 'boundaryEvent') {
      const hosts = [];
      for (const entry of entries) {
        if (activities.has(entry.model.localName) &&
            (eventType[2] !== 'cancel' || local(entry.model, 'transaction'))) hosts.push([entry.id, semanticName(entry.model)]);
        if (!choreographyBoundaries.has(shapeKind) || !choreography.isActivity(entry.model)) continue;
        if (!choreographyBandTriggers.has(eventType[2])) hosts.push([entry.id, semanticName(entry.model)]);
        else if (eventType[2] !== 'message' || choreography.isTask(entry.model))
          hosts.push(...(entry.bands ?? []).map(band => [`${entry.id}#${band.id}`, `${semanticName(entry.model)} · ${semanticName(band.model)} band`]));
      }
      return hosts;
    }
    const { scope } = diagramScope(document, diagramIndex);
    if (choreography.isScope(scope)) return [[indexId(scope), semanticName(scope)],
      ...entries.filter(entry => choreography.isSub(entry.model) && choreography.expanded(entry)).map(entry => [entry.id, semanticName(entry.model)])];
    if (conversations.has(shapeKind)) {
      if (!isCollaboration(scope)) return [];
      return [[indexId(scope), semanticName(scope)], ...entries.filter(entry => local(entry.model, 'subConversation'))
        .map(entry => [entry.id, semanticName(entry.model)])];
    }
    const choices = [];
    if (local(scope, 'collaboration') && choreographyPalette.has(shapeKind)) {
      const linked = linkedChoreographies(document, scope);
      choices.push(...linked.map(model => [indexId(model), semanticName(model)]),
        ...entries.filter(entry => choreography.isSub(entry.model) && choreography.expanded(entry) && linked.some(model => model.contains(entry.model)))
          .map(entry => [entry.id, semanticName(entry.model)]));
    }
    if (choreographyOnly.has(shapeKind)) return choices;
    if (local(scope, 'process') || isSubProcess(scope) || (isCollaboration(scope) && artifacts.has(shapeKind)))
      choices.push([indexId(scope), semanticName(scope)]);
    for (const entry of entries) {
      if (local(entry.model, 'participant')) {
        const process = participantProcess(document, entry.model);
        if (process) choices.push([indexId(process), semanticName(entry.model)]);
      } else if (isSubProcess(entry.model) && ['true', '1'].includes(attribute(entry.element, 'isExpanded'))) {
        choices.push([entry.id, semanticName(entry.model)]);
      } else if (local(entry.model, 'lane') && (shapeKind === 'lane' || flowNodes.has(types[shapeKind]?.[3] ?? shapeKind) ||
          Boolean(BpmnEditorEvents.types[shapeKind]))) {
        choices.push([entry.id, semanticName(entry.model)]);
      }
    }
    if (shapeKind === 'cancelEndEvent') return choices.filter(([id]) => {
      const owner = document.index.get(id);
      return local(local(owner, 'lane') ? flowScope(owner) : owner, 'transaction');
    });
    if (shapeKind === 'compensationStartEvent') return choices.filter(([id]) => isEventSubProcess(document.index.get(id)));
    return choices;
  }

  function palette(document, diagramIndex, entries = []) {
    const { scope } = diagramScope(document, diagramIndex);
    const hasEventSubProcess = isEventSubProcess(scope) || entries.some(entry => isEventSubProcess(entry.model));
    const allowed = type => type !== 'compensationStartEvent' || hasEventSubProcess;
    if (choreography.isScope(scope)) return Object.entries(types).filter(([type]) => choreographyPalette.has(type) && allowed(type));
    if (local(scope, 'globalConversation')) return [['participant', types.participant]];
    if (isCollaboration(scope)) return Object.entries(types).filter(([type]) => allowed(type) &&
      (!choreographyOnly.has(type) || linkedChoreographies(document, scope).length));
    if (local(scope, 'process') || isSubProcess(scope)) return Object.entries(types).filter(([type]) =>
      allowed(type) && type !== 'participant' && !choreographyOnly.has(type) && !conversations.has(type));
    return [];
  }

  function positionFor(container, entries, width, height, origin) {
    const outer = container ? bounds(container.geometry) : null;
    const subChoreography = choreography.isSub(container?.model);
    const containerBounds = subChoreography ? choreography.contentBounds(container) : outer;
    const parentModel = container && (container.model.localName === 'participant'
      ? participantProcess(container.document, container.model) : container.model);
    const laneMembers = local(parentModel, 'lane') ? new Set(directLaneIds(parentModel)) : null;
    const occupied = entries.filter(entry => entry.kind === 'shape' &&
      (!container || entry.model.parentElement === parentModel || laneMembers?.has(entry.id))).map(entry => bounds(entry.geometry));
    const x0 = containerBounds ? containerBounds.x + (isHorizontal(container) ? 54 : 24) : origin?.x ?? 50;
    const y0 = containerBounds ? containerBounds.y + (isHorizontal(container) ? 24 : 54) : origin?.y ?? 70;
    const columns = containerBounds ? Math.max(1, Math.floor((containerBounds.width - 56) / 145)) : 5;
    for (let i = 0; ; i += 1) {
      const x = x0 + (i % columns) * 145;
      const y = y0 + Math.floor(i / columns) * 94;
      if (!occupied.some(box => x < box.x + box.width + 12 && x + width + 12 > box.x &&
          y < box.y + box.height + 12 && y + height + 12 > box.y)) {
        if (containerBounds && (x + width + 12 > containerBounds.x + containerBounds.width ||
            y + height + 12 > containerBounds.y + containerBounds.height)) {
          const growth = {
            width: Math.max(outer.width, x - containerBounds.x + width + 20),
            height: outer.height + Math.max(0, y - containerBounds.y + height + 20 - containerBounds.height)
          };
          if (subChoreography) BpmnEditorDocument.moveShape(container, { ...outer, ...growth }, entries);
          else setNumbers(container.geometry, growth);
        }
        return { x, y, width, height };
      }
    }
  }

  function groupPosition(entries, container) {
    const candidates = entries.filter(entry => entry.kind === 'shape' && !['participant', 'lane', 'group'].includes(entry.model.localName)
      && (!container || (local(container.model, 'participant') ? participantProcess(container.document, container.model) : container.model)
        ?.contains(entry.model)));
    if (!candidates.length) return positionFor(container, entries, 260, 145);
    const [first, second] = candidates.map(entry => bounds(entry.geometry));
    const x = Math.min(first.x, second?.x ?? first.x) - 13;
    const y = Math.min(first.y, second?.y ?? first.y) - 18;
    return { x, y, width: Math.max(first.x + first.width, (second?.x ?? first.x) + (second?.width ?? first.width)) - x + 13,
      height: Math.max(first.y + first.height, (second?.y ?? first.y) + (second?.height ?? first.height)) - y + 13 };
  }

  function conversationPosition(entries, width, height) {
    const pools = entries.filter(entry => local(entry.model, 'participant')).map(entry => bounds(entry.geometry));
    if (pools.length < 2) return positionFor(null, entries, width, height);
    const [first, second] = pools.sort((a, b) => a.y - b.y);
    const count = entries.filter(entry => isConversation(entry.model)).length;
    return {
      x: first.x + (count % 5 + 1) * (first.width - width) / 6,
      y: (first.y + first.height + second.y - height) / 2 + Math.floor(count / 5) * (height + 16),
      width, height
    };
  }

  function addSubDiagram(document, model) {
    const definitions = document.xml.documentElement;
    const diagram = definitions.appendChild(create(definitions, BPMNDI, 'bpmndi', 'BPMNDiagram'));
    diagram.setAttribute('id', makeId(document, 'Diagram'));
    diagram.setAttribute('name', semanticName(model));
    const plane = diagram.appendChild(create(diagram, BPMNDI, 'bpmndi', 'BPMNPlane'));
    plane.setAttribute('id', makeId(document, 'Plane'));
    plane.setAttribute('bpmnElement', indexId(model));
  }

  function subprocessPlane(document, model) {
    return document.diagrams.map(diagram => child(diagram, BPMNDI, 'BPMNPlane'))
      .find(plane => readRef(document, plane, 'bpmnElement') === model);
  }

  function subprocessDiagrams(document, model, shape) {
    const rootPlane = shape.parentElement;
    let nestedPlane = subprocessPlane(document, model);
    if (!nestedPlane) {
      const diagram = document.xml.documentElement.appendChild(create(document.xml.documentElement, BPMNDI, 'bpmndi', 'BPMNDiagram'));
      diagram.setAttribute('id', makeId(document, 'Diagram'));
      diagram.setAttribute('name', semanticName(model));
      nestedPlane = diagram.appendChild(create(diagram, BPMNDI, 'bpmndi', 'BPMNPlane'));
      nestedPlane.setAttribute('id', makeId(document, 'Plane'));
      nestedPlane.setAttribute('bpmnElement', indexId(model));
    }
    return { rootPlane, nestedPlane };
  }

  function subprocessGeometry(element) {
    const box = bounds(child(element, DC, 'Bounds'));
    if (box) return [{ x: box.x, y: box.y }, { x: box.x + box.width, y: box.y + box.height }];
    return children(element, DI, 'waypoint').map(point => ({ x: Number(attribute(point, 'x')), y: Number(attribute(point, 'y')) }))
      .filter(point => Number.isFinite(point.x) && Number.isFinite(point.y));
  }

  function moveSubprocessContents(model, from, to, target) {
    const drawn = [...from.children].filter(element => element.namespaceURI === BPMNDI &&
      ['BPMNShape', 'BPMNEdge'].includes(element.localName) &&
      readRef(target.document, element, 'bpmnElement') !== model &&
      model.contains(readRef(target.document, element, 'bpmnElement')));
    if (!drawn.length) return [];
    const geometries = drawn.map(subprocessGeometry);
    if (geometries.some(points => points.length < 2))
      throw new Error('Every subprocess child shape and flow needs valid diagram geometry before changing its layout.');
    const points = geometries.flat();
    const minX = Math.min(...points.map(point => point.x));
    const minY = Math.min(...points.map(point => point.y));
    const maxX = Math.max(...points.map(point => point.x));
    const maxY = Math.max(...points.map(point => point.y));
    const shift = { x: target.offset.x - minX, y: target.offset.y - minY };
    for (const element of drawn) {
      for (const geometry of [...element.getElementsByTagNameNS(DC, 'Bounds'), ...children(element, DI, 'waypoint')]) {
        for (const key of ['x', 'y']) {
          const value = Number(attribute(geometry, key));
          if (Number.isFinite(value)) setNumbers(geometry, { [key]: value + shift[key] });
        }
      }
      to.appendChild(element);
    }
    return [{ x: target.offset.x, y: target.offset.y },
      { x: maxX + shift.x, y: maxY + shift.y }];
  }

  function containExpandedAncestors(entry, plane) {
    const childBox = bounds(child(entry.element, DC, 'Bounds'));
    if (!childBox) throw new Error('Expanded subprocess needs valid diagram bounds.');
    for (let ancestor = entry.model.parentElement; ancestor; ancestor = ancestor.parentElement) {
      if (!isSubProcess(ancestor)) continue;
      const shape = children(plane, BPMNDI, 'BPMNShape').find(element =>
        readRef(entry.document, element, 'bpmnElement') === ancestor && ['true', '1'].includes(attribute(element, 'isExpanded')));
      if (!shape) continue;
      const parent = bounds(child(shape, DC, 'Bounds'));
      if (!parent) throw new Error('Expanded subprocess ancestors need valid diagram bounds.');
      setNumbers(child(shape, DC, 'Bounds'), { ...parent,
        width: Math.max(parent.width, childBox.x + childBox.width + 14 - parent.x),
        height: Math.max(parent.height, childBox.y + childBox.height + 14 - parent.y) });
    }
  }

  function setSubProcessExpanded(entry, expanded) {
    if (!entry || !isSubProcess(entry.model) || entry.kind !== 'shape')
      throw new Error('Select an embedded Sub-Process to change its diagram layout.');
    const current = ['true', '1'].includes(attribute(entry.element, 'isExpanded'));
    if (current === expanded) return;
    const { rootPlane, nestedPlane } = subprocessDiagrams(entry.document, entry.model, entry.element);
    const outer = bounds(child(entry.element, DC, 'Bounds'));
    if (!outer) throw new Error('The Sub-Process needs valid diagram bounds before changing its layout.');
    if (expanded) {
      const extent = moveSubprocessContents(entry.model, nestedPlane, rootPlane,
        { document: entry.document, offset: { x: outer.x + 18, y: outer.y + 42 } });
      const width = extent.length ? Math.max(440, extent[1].x - outer.x + 18) : 440;
      const height = extent.length ? Math.max(184, extent[1].y - outer.y + 14) : 184;
      setNumbers(child(entry.element, DC, 'Bounds'), { ...outer, width, height });
      entry.element.setAttribute('isExpanded', 'true');
      containExpandedAncestors(entry, rootPlane);
    } else {
      moveSubprocessContents(entry.model, rootPlane, nestedPlane,
        { document: entry.document, offset: { x: 42, y: 42 } });
      setNumbers(child(entry.element, DC, 'Bounds'), { ...outer, width: 140, height: 80 });
      entry.element.setAttribute('isExpanded', 'false');
    }
    changed(entry.document);
  }

  function laneSet(document, parent) {
    const name = local(parent, 'lane') ? 'childLaneSet' : 'laneSet';
    const existing = child(parent, MODEL, name);
    if (existing) return existing;
    const node = create(parent, MODEL, 'bpmn', name);
    node.setAttribute('id', makeId(document, name));
    const before = !local(parent, 'lane') && Array.from(parent.children).find(child =>
      child.namespaceURI === MODEL && ![
        'documentation', 'extensionElements', 'supportedInterfaceRef', 'ioSpecification', 'ioBinding', 'incoming',
        'outgoing', 'auditing', 'monitoring', 'property', 'dataInputAssociation', 'dataOutputAssociation',
        'resourceRole', 'performer', 'humanPerformer', 'potentialOwner', 'standardLoopCharacteristics',
        'multiInstanceLoopCharacteristics', 'laneSet'
      ].includes(child.localName));
    parent.insertBefore(node, before || null);
    return node;
  }

  function addLane(document, plane, parent, container, entries) {
    const set = laneSet(document, parent);
    const area = container ? bounds(container.geometry) : { x: 42, y: 42, width: 680, height: 140 };
    const horizontal = isHorizontal(container);
    const axis = horizontal ? 'y' : 'x';
    const size = horizontal ? 'height' : 'width';
    const siblings = entries.filter(entry => local(entry.model, 'lane') && entry.model.parentElement === set);
    const offset = siblings.reduce((end, entry) => {
      const box = bounds(entry.geometry);
      return Math.max(end, box[axis] + box[size]);
    }, area[axis]);
    const box = horizontal ? { x: area.x + (container ? 30 : 0), y: offset, width: area.width - (container ? 30 : 0),
      height: siblings.length ? 124 : area.height } : {
      x: offset, y: area.y + (container ? 30 : 0), width: siblings.length ? 124 : area.width, height: area.height - (container ? 30 : 0)
    };
    if (container && box[axis] + box[size] > area[axis] + area[size])
      setNumbers(container.geometry, { [size]: box[axis] + box[size] - area[axis] });
    const model = addModel(document, set, 'lane', { name: 'Lane' });
    const before = Array.from(plane.children).find(element => {
      const ref = readRef(document, element, 'bpmnElement');
      return !local(ref, 'participant') && !(local(parent, 'lane') && ref === parent) &&
        !(isSubProcess(parent) && ref === parent) && !siblings.some(entry => entry.model === ref);
    });
    const shape = addDi(document, plane, model, 'BPMNShape', before ?? null);
    shape.setAttribute('isHorizontal', String(horizontal));
    setNumbers(shape.appendChild(create(shape, DC, 'dc', 'Bounds')), box);
    changed(document);
    return indexId(model);
  }

  function addLaneMember(lane, node) {
    const reference = create(lane, MODEL, 'bpmn', 'flowNodeRef');
    reference.textContent = indexId(node);
    lane.insertBefore(reference, child(lane, MODEL, 'childLaneSet') || null);
  }

  function laneChoices(entries, entry) {
    if ((!flowNodes.has(entry.model.localName) && !BpmnEditorEvents.isEvent(entry.model)) ||
        local(entry.model, 'boundaryEvent')) return [];
    return entries.filter(candidate => local(candidate.model, 'lane') && flowScope(candidate.model) === entry.model.parentElement);
  }

  function selectedLanes(choices, entry) {
    return choices.filter(lane => directLaneIds(lane.model).includes(entry.id)).map(lane => lane.id);
  }

  function laneBoundsFor(entry, lanes, selected, next, previous) {
    if (selected.length !== 1 || selectedLanes(lanes, entry).includes(selected[0]) ||
        ['x', 'y', 'width', 'height'].some(key => next[key] !== previous[key])) return next;
    const lane = lanes.find(lane => lane.id === selected[0]);
    if (!lane) return next;
    const box = bounds(lane.geometry);
    const insetX = isHorizontal(lane) ? 32 : 4;
    const insetY = isHorizontal(lane) ? 4 : 32;
    const maxX = box.x + box.width - next.width - 4;
    const maxY = box.y + box.height - next.height - 4;
    if (maxX < box.x + insetX || maxY < box.y + insetY)
      throw new Error('Resize the element or lane to fit the selected lane.');
    return { ...next, x: Math.max(box.x + insetX, Math.min(next.x, maxX)),
      y: Math.max(box.y + insetY, Math.min(next.y, maxY)) };
  }

  function setLaneMembership(document, entries, entry, lanes, selected) {
    const choices = new Set(selected);
    const affected = [entry.model, ...entries.filter(candidate => local(candidate.model, 'boundaryEvent') &&
      readRef(document, candidate.model, 'attachedToRef') === entry.model).map(candidate => candidate.model)];
    for (const lane of lanes) {
      for (const node of affected) {
        const refs = children(lane.model, MODEL, 'flowNodeRef').filter(reference => reference.textContent.trim() === indexId(node));
        if (choices.has(lane.id) && !refs.length) addLaneMember(lane.model, node);
        else if (!choices.has(lane.id)) for (const ref of refs) ref.remove();
      }
    }
    document.changed = true;
  }

  function addBoundary(document, plane, parent, entries, [label, width, height], [,, trigger, nonInterrupting], bandId) {
    const host = entries.find(entry => entry.model === parent);
    if (!host) throw new Error('Choose an activity for the boundary event.');
    if (local(parent, 'receiveTask') && incomingSequenceFlows(document, host.id).some(flow =>
      local(readRef(document, flow, 'sourceRef'), 'eventBasedGateway')))
      throw new Error('An event-based gateway receive task cannot have an attached boundary event.');
    const box = bounds(host.geometry);
    const inChoreography = choreography.isActivity(parent);
    const roleBand = bandId && host.bands?.find(band => band.id === bandId);
    if (inChoreography && trigger === 'timer') choreography.verifyBoundaryTimer(document, parent);
    if (inChoreography && choreographyBandTriggers.has(trigger) && !roleBand) throw new Error('Choose the receiving participant band.');
    const attached = entries.filter(entry => readRef(document, entry.model, 'attachedToRef') === parent);
    const offset = (attached.length + 1) * width;
    const model = addModel(document, parent.parentElement, 'boundaryEvent', { name: label, attachedToRef: host.id });
    if (nonInterrupting) model.setAttribute('cancelActivity', 'false');
    BpmnEditorEvents.createDefinition(model, trigger);
    for (const lane of entries.filter(entry => local(entry.model, 'lane') && directLaneIds(entry.model).includes(host.id)))
      addLaneMember(lane.model, model);
    const shape = addDi(document, plane, model, 'BPMNShape');
    const x = box.x + Math.max(width / 2, box.width - offset);
    const eventBox = { x, y: box.y + box.height - height / 2, width, height };
    if (inChoreography && !roleBand) {
      eventBox.x = box.x + box.width - width / 2;
      const content = choreography.contentBounds(host);
      eventBox.y = content.y + (content.height - height) / 2;
    }
    setNumbers(shape.appendChild(create(shape, DC, 'dc', 'Bounds')), inChoreography ? snapChoreographyBoundary(eventBox, host, roleBand) : eventBox);
    changed(document);
    return indexId(model);
  }

  function addShape(document, diagramIndex, entries, type, scopeId) {
    const { plane, scope } = diagramScope(document, diagramIndex);
    if (!plane || !palette(document, diagramIndex, entries).some(([kind]) => kind === type)) throw new Error('Choose a supported element type.');
    const [label, width, height, modelType = type] = types[type];
    if (type === 'participant') {
      const model = addModel(document, scope, type, { name: label });
      const shape = addDi(document, plane, model, 'BPMNShape', plane.firstElementChild);
      shape.setAttribute('isHorizontal', 'true');
      const gap = linkedChoreographies(document, scope).length ? 164 : 92;
      const last = entries.filter(entry => local(entry.model, 'participant'))
        .reduce((bottom, entry) => {
          const box = bounds(entry.geometry);
          return Math.max(bottom, box.y + box.height + gap);
        }, 42);
      setNumbers(shape.appendChild(create(shape, DC, 'dc', 'Bounds')), { x: 42, y: last, width, height });
      changed(document);
      return indexId(model);
    }
    const [parentId, bandId] = scopeId.split('#');
    const parent = document.index.get(parentId);
    if (type === 'compensationStartEvent' && !isEventSubProcess(parent))
      throw new Error('A Compensation Start Event must start an Event Sub-Process.');
    if (type === 'cancelEndEvent' && !local(local(parent, 'lane') ? flowScope(parent) : parent, 'transaction'))
      throw new Error('Place a Cancel End event inside a transaction.');
    if (!parent || !scopes(document, diagramIndex, entries, type).some(([id]) => id === scopeId))
      throw new Error('Choose a process or link a pool to a process first.');
    if (choreography.isSub(parent) && choreographyTypes.has(type) && new Set(choreography.membersFor(document, parent)).size < 2)
      throw new Error('Give the sub-choreography two participants before adding an activity.');
    const eventType = BpmnEditorEvents.types[type];
    if (modelType === 'boundaryEvent') return addBoundary(document, plane, parent, entries, types[type], eventType, bandId);
    const container = entries.find(entry => entry.model === parent ||
      local(entry.model, 'participant') && participantProcess(document, entry.model) === parent);
    if (type === 'lane') return addLane(document, plane, parent, container, entries);
    const isLane = local(parent, 'lane');
    const modelParent = isLane ? flowScope(parent) : parent;
    if (local(modelParent, 'adHocSubProcess') && ['startEvent', 'endEvent'].includes(modelType))
      throw new Error('An ad-hoc subprocess cannot contain start or end events.');
    if (isEventSubProcess(modelParent) && modelType === 'startEvent' &&
        (!eventType || children(modelParent, MODEL, 'startEvent').length))
      throw new Error('An event subprocess needs one start event with a trigger.');
    const attributes = artifacts.has(type) ? {} : { name: label };
    if (type === 'eventSubProcess') attributes.triggeredByEvent = 'true';
    if (type === 'dataObjectReference') attributes.dataObjectRef = indexId(addModel(document, modelParent, 'dataObject', { name: label }));
    if (type === 'dataStoreReference') attributes.dataStoreRef =
      indexId(addModel(document, document.xml.documentElement, 'dataStore', { name: label }));
    if (type === 'group') {
      const category = addModel(document, document.xml.documentElement, 'category', {});
      attributes.categoryValueRef = indexId(addModel(document, category, 'categoryValue', { value: label }));
    }
    const model = addModel(document, modelParent, modelType, attributes);
    if (eventType) BpmnEditorEvents.createDefinition(model, eventType[2]);
    if (eventType?.[2] === 'link' && choreography.isScope(modelParent)) choreography.addLink(document, model, makeId);
    if (isLane) addLaneMember(parent, model);
    if (type === 'textAnnotation') model.appendChild(create(model, MODEL, 'bpmn', 'text')).textContent = label;
    const shape = addDi(document, plane, model, 'BPMNShape');
    if (isSubProcess(model)) {
      shape.setAttribute('isExpanded', type === 'collapsedSubProcess' ? 'false' : 'true');
      if (type === 'collapsedSubProcess') addSubDiagram(document, model);
    }
    if (choreography.isSub(model)) {
      shape.setAttribute('isExpanded', type === 'expandedSubChoreography' ? 'true' : 'false');
    }
    const upperPool = local(scope, 'collaboration') && local(modelParent, 'choreography') &&
      entries.filter(entry => local(entry.model, 'participant')).map(entry => bounds(entry.geometry)).sort((a, b) => a.y - b.y)[0];
    const origin = upperPool ? { x: upperPool.x + 54, y: upperPool.y + upperPool.height + 16 } : undefined;
    const box = type === 'group' ? groupPosition(entries, container)
      : conversations.has(type) ? conversationPosition(entries, width, height) : positionFor(container, entries, width, height, origin);
    const geometry = shape.appendChild(create(shape, DC, 'dc', 'Bounds'));
    setNumbers(geometry, box);
    if (choreography.isActivity(model)) choreography.initialize({ document, model, element: shape, geometry }, { addModel, addDi });
    changed(document);
    return indexId(model);
  }

  function availableProcesses(document, participant) {
    const siblings = children(participant.parentElement, MODEL, 'participant').filter(pool => pool !== participant);
    const used = new Set(siblings.map(pool => participantProcess(document, pool)));
    return rootNodes(document, 'process').filter(process => !used.has(process));
  }

  function verifyPoolChange(document, participant, processId, entries) {
    const existing = participantProcess(document, participant);
    if (indexId(existing) === processId) return false;
    if (existing && entries.some(entry => processOf(entry.model) === existing))
      throw new Error('Delete or move the visible process elements before changing this pool’s process.');
    if (processId && processId !== '?new' && !availableProcesses(document, participant).some(process => indexId(process) === processId))
      throw new Error('Select an available local process.');
    return true;
  }

  function setPool(document, participant, processId, entries) {
    if (!verifyPoolChange(document, participant, processId, entries)) return;
    if (processId === '?new') {
      const definitions = document.xml.documentElement;
      const process = create(definitions, MODEL, 'bpmn', 'process');
      processId = makeId(document, 'Process');
      process.setAttribute('id', processId);
      process.setAttribute('name', semanticName(participant));
      definitions.insertBefore(process, document.diagrams[0]);
    }
    if (processId) participant.setAttribute('processRef', processId);
    else participant.removeAttribute('processRef');
    changed(document);
  }

  function endpoint(type, box, towards) {
    const center = { x: box.x + box.width / 2, y: box.y + box.height / 2 };
    const dx = towards.x - center.x;
    const dy = towards.y - center.y;
    if (!dx && !dy) return center;
    const u = Math.abs(dx) / (box.width / 2);
    const v = Math.abs(dy) / (box.height / 2);
    const distance = type.endsWith('Event') ? Math.hypot(u, v)
      : type.endsWith('Gateway') ? u + v : conversations.has(type) ? Math.max(v, u + 0.44 * v) : Math.max(u, v);
    return { x: Math.round(center.x + dx / distance), y: Math.round(center.y + dy / distance) };
  }

  function route(from, to) {
    const source = bounds(from.geometry);
    const target = bounds(to.geometry);
    const sourceCenter = { x: source.x + source.width / 2, y: source.y + source.height / 2 };
    if (from === to) {
      const x = source.x + source.width + 26;
      const y = source.y - 24;
      return [endpoint(from.model.localName, source, { x, y: sourceCenter.y }),
        { x, y: sourceCenter.y }, { x, y }, { x: sourceCenter.x, y },
        endpoint(from.model.localName, source, { x: sourceCenter.x, y })];
    }
    const targetCenter = { x: target.x + target.width / 2, y: target.y + target.height / 2 };
    return [endpoint(from.model.localName, source, targetCenter), endpoint(to.model.localName, target, sourceCenter)];
  }

  function routeMappedChoreographyMessage(document, inner, outer, entries) {
    const edge = entries.find(entry => entry.model === outer && entry.kind === 'edge');
    if (!edge || edge.geometry.length !== 2) return;
    const activity = entries.find(entry => choreography.isTask(entry.model) && children(entry.model, MODEL, 'messageFlowRef')
      .some(ref => resolve(document, ref, ref.textContent) === inner));
    const [source, target] = ['sourceRef', 'targetRef'].map(key => entries.find(entry => entry.model === readRef(document, outer, key)));
    if (!activity || !source || !target) return;
    const first = route(source, activity);
    const last = route(activity, target);
    setNumbers(edge.geometry[0], first[0]);
    setNumbers(edge.geometry[1], last[1]);
    BpmnEditorDocument.insertWaypoint(edge, 1, first[1]);
    BpmnEditorDocument.insertWaypoint(edge, 2, last[0]);
  }

  function moveShape(document, entry, value, entries, selected) {
    const previous = bounds(entry.geometry);
    const attachment = readRef(document, entry.model, 'attachedToRef');
    const anchor = attachment && entries.find(candidate => candidate.model === attachment);
    if (anchor) value = choreography.isActivity(anchor.model) ? snapChoreographyBoundary(value, anchor, receivingBand(entry, anchor))
      : snapBoundary(value, bounds(anchor.geometry));
    const dx = value.x - previous.x;
    const dy = value.y - previous.y;
    const container = local(entry.model, 'participant') ? participantProcess(document, entry.model)
      : isSubProcess(entry.model) || choreography.isSub(entry.model) ? entry.model : entry.expansionModel;
    const laneMembers = local(entry.model, 'lane') ? new Set([entry.model, ...entry.model.querySelectorAll('*')]
      .filter(model => local(model, 'lane')).flatMap(directLaneIds)) : null;
    const members = entries.filter(candidate => candidate !== entry && candidate.kind === 'shape' &&
      (container?.contains(candidate.model) || (laneMembers && (laneMembers.has(candidate.id) || entry.model.contains(candidate.model)))));
    if ((value.width < previous.width || value.height < previous.height) && members.some(member => {
      const box = bounds(member.geometry);
      return box.x - previous.x + box.width > value.width || box.y - previous.y + box.height > value.height;
    })) throw new Error('Pool bounds must contain its visible process elements.');
    const owner = processOf(entry.model);
    const lanes = selected === undefined ? entries.filter(candidate => local(candidate.model, 'lane') &&
      directLaneIds(candidate.model).includes(entry.id)) : laneChoices(entries, entry).filter(candidate => selected.includes(candidate.id));
    const area = ({ geometry }) => {
      const { width, height } = bounds(geometry);
      return width * height;
    };
    const lane = lanes.reduce((smallest, candidate) => !smallest || area(candidate) < area(smallest) ? candidate : smallest, null);
    const containingShape = lane ?? entries.find(candidate => ((isSubProcess(candidate.model) || choreography.isSub(candidate.model)) &&
      candidate.model === entry.model.parentElement) || candidate.expansionModel === entry.model.parentElement) ??
      (owner && entries.find(candidate => local(candidate.model, 'participant') &&
      participantProcess(document, candidate.model) === owner));
    if (containingShape && (dx || dy || value.width !== previous.width || value.height !== previous.height)) {
      const box = choreography.isActivity(containingShape.model) ? choreography.contentBounds(containingShape) : bounds(containingShape.geometry);
      if (value.x < box.x || value.y < box.y || value.x + value.width > box.x + box.width ||
          value.y + value.height > box.y + box.height) throw new Error('Keep the shape inside its container.');
    }
    if (members.length && (dx || dy)) {
      const memberIds = new Set(members.map(member => member.id));
      for (const member of members) {
        const box = bounds(member.geometry);
        BpmnEditorDocument.moveShape(member, { ...box, x: box.x + dx, y: box.y + dy }, entries);
      }
      for (const edge of entries) {
        if (edge.kind !== 'edge' || !routeEndpoints(edge.model).every(id => memberIds.has(id))) continue;
        for (const node of edge.geometry.slice(1, -1)) {
          const point = BpmnEditorDocument.point(node);
          setNumbers(node, { x: point.x + dx, y: point.y + dy });
        }
        const label = bounds(edge.labelBounds);
        if (label) setNumbers(edge.labelBounds, { x: label.x + dx, y: label.y + dy });
      }
    }
    if (activities.has(entry.model.localName) || choreography.isActivity(entry.model)) {
      for (const candidate of entries) {
        if (readRef(document, candidate.model, 'attachedToRef') !== entry.model) continue;
        const box = bounds(candidate.geometry);
        const x = value.x + (box.x + box.width / 2 - previous.x) * value.width / previous.width - box.width / 2;
        const y = value.y + (box.y + box.height / 2 - previous.y) * value.height / previous.height - box.height / 2;
        const eventBox = { ...box, x, y };
        const positioned = choreography.isActivity(entry.model) ? snapChoreographyBoundary(eventBox, entry, receivingBand(candidate, entry), value)
          : snapBoundary(eventBox, value);
        BpmnEditorDocument.moveShape(candidate, positioned, entries);
      }
    }
    BpmnEditorDocument.moveShape(entry, value, entries);
  }

  function snapBoundary(box, host) {
    const x = box.x + box.width / 2;
    const y = box.y + box.height / 2;
    const clampX = Math.max(host.x, Math.min(x, host.x + host.width));
    const clampY = Math.max(host.y, Math.min(y, host.y + host.height));
    const candidates = [[clampX, host.y], [clampX, host.y + host.height], [host.x, clampY], [host.x + host.width, clampY]];
    candidates.sort(([ax, ay], [bx, by]) => Math.hypot(ax - x, ay - y) - Math.hypot(bx - x, by - y));
    const [[cx, cy]] = candidates;
    return { ...box, x: cx - box.width / 2, y: cy - box.height / 2 };
  }

  function receivingBand(entry, host) {
    if (!choreographyBandTriggers.has(entry.event?.trigger)) return null;
    const event = bounds(entry.geometry);
    const cy = event.y + event.height / 2;
    const distance = band => {
      const box = bounds(band.geometry);
      return Math.abs(cy - box.y - box.height / 2);
    };
    return (host.bands ?? []).reduce((match, band) => !match || distance(band) < distance(match) ? band : match, null);
  }

  function snapChoreographyBoundary(box, entry, band, host = bounds(entry.geometry)) {
    const cx = box.x + box.width / 2, cy = box.y + box.height / 2;
    const original = bounds(entry.geometry);
    const sideX = host.x + (cx < host.x + host.width / 2 ? 0 : host.width) - box.width / 2;
    if (band) {
      const side = attribute(band.element, 'participantBandKind').split('_')[0];
      if (side === 'middle') {
        const role = bounds(band.geometry);
        const anchored = host.y + (role.y + role.height / 2 - original.y) * host.height / original.height;
        return { ...box, x: sideX, y: anchored - box.height / 2 };
      }
      const x = Math.max(host.x + box.width / 2, Math.min(cx, host.x + host.width - box.width / 2));
      return { ...box, x: x - box.width / 2, y: host.y + (side === 'top' ? 0 : host.height) - box.height / 2 };
    }
    const content = choreography.contentBounds(entry);
    const y1 = host.y + (content.y - original.y) * host.height / original.height;
    const y2 = y1 + content.height * host.height / original.height;
    const inset = Math.min(box.height / 2, (y2 - y1) / 2);
    const clamped = Math.max(y1 + inset, Math.min(cy, y2 - inset));
    return { ...box, x: sideX, y: clamped - box.height / 2 };
  }

  function insertBeforeKinds(parent, node, permittedBefore) {
    const before = Array.from(parent.children).find(child =>
      child.namespaceURI === MODEL && !permittedBefore.includes(child.localName));
    parent.insertBefore(node, before ?? null);
    return node;
  }

  function semanticChild(parent, type, value) {
    const node = create(parent, MODEL, 'bpmn', type);
    node.textContent = value;
    return node;
  }

  function dataPort(document, activity, output) {
    const io = child(activity, MODEL, 'ioSpecification') ??
      insertBeforeKinds(activity, create(activity, MODEL, 'bpmn', 'ioSpecification'), flowNodeChildren);
    const ioChildren = ['documentation', 'extensionElements', 'dataInput'];
    if (output) ioChildren.push('dataOutput');
    const kind = output ? 'dataOutput' : 'dataInput';
    const port = insertBeforeKinds(io, create(io, MODEL, 'bpmn', kind), ioChildren);
    port.setAttribute('id', makeId(document, kind));
    port.setAttribute('name', output ? 'Output' : 'Input');
    const inputSet = child(io, MODEL, 'inputSet') ??
      insertBeforeKinds(io, create(io, MODEL, 'bpmn', 'inputSet'), ['documentation', 'extensionElements', 'dataInput', 'dataOutput', 'inputSet']);
    const outputSet = child(io, MODEL, 'outputSet') ?? io.appendChild(create(io, MODEL, 'bpmn', 'outputSet'));
    const set = output ? outputSet : inputSet;
    const ref = `${kind}Refs`;
    insertBeforeKinds(set, semanticChild(set, ref, indexId(port)), ['documentation', 'extensionElements', ref]);
    return { port };
  }

  function eventDataPort(document, event, output, data) {
    const portKind = output ? 'dataOutput' : 'dataInput';
    const associationKind = output ? 'dataOutputAssociation' : 'dataInputAssociation';
    const setKind = output ? 'outputSet' : 'inputSet';
    const prior = [...flowNodeChildren, 'property', portKind];
    const port = insertBeforeKinds(event, create(event, MODEL, 'bpmn', portKind), prior);
    port.setAttribute('id', makeId(document, portKind));
    port.setAttribute('name', output ? 'Output' : 'Input');
    const backing = readRef(document, data, 'dataObjectRef');
    const subject = readRef(document, data, 'itemSubjectRef') ?? (backing && readRef(document, backing, 'itemSubjectRef'));
    if (subject?.localName === 'itemDefinition') port.setAttribute('itemSubjectRef', indexId(subject));
    prior.push(associationKind);
    const set = child(event, MODEL, setKind) ?? insertBeforeKinds(event, create(event, MODEL, 'bpmn', setKind), prior);
    const refKind = `${portKind}Refs`;
    insertBeforeKinds(set, semanticChild(set, refKind, indexId(port)), ['documentation', 'extensionElements', refKind]);
    return { port, prior };
  }

  function addDataAssociation(document, source, target, type) {
    const output = type === 'dataOutputAssociation';
    const endpoint = output ? source : target;
    const node = endpoint.model;
    const data = output ? target.model : source.model;
    const activity = activities.has(node.localName);
    const event = endpoint.event?.trigger === 'message' && endpoint.event.throwing !== output;
    if ((!activity && !event) || !dataShapes.has(data.localName) || node.parentElement !== data.parentElement)
      throw new Error('A data association joins an activity and a data object or store, or a compatible message event and data object or store, in the same scope.');
    const { port, prior } = activity ? dataPort(document, node, output) : eventDataPort(document, node, output, data);
    const permitted = prior ?? [...flowNodeChildren, 'ioSpecification', 'property', 'dataInputAssociation', ...(output ? ['dataOutputAssociation'] : [])];
    const association = insertBeforeKinds(node, create(node, MODEL, 'bpmn', type), permitted);
    association.setAttribute('id', makeId(document, type));
    association.append(semanticChild(association, 'sourceRef', indexId(output ? port : data)),
      semanticChild(association, 'targetRef', indexId(output ? data : port)));
    return association;
  }

  function conversationMembers(document, node, key) {
    return children(node, MODEL, key).map(ref => resolve(document, ref, ref.textContent)).filter(Boolean);
  }

  function addConversationMember(document, node, key, member) {
    if (conversationMembers(document, node, key).includes(member)) return;
    const earlier = key === 'participantRef' ? ['documentation', 'extensionElements', 'participantRef']
      : ['documentation', 'extensionElements', 'participantRef', 'messageFlowRef'];
    insertBeforeKinds(node, semanticChild(node, key, indexId(member)), earlier);
  }

  function conversationCollaboration(node) {
    for (let parent = node.parentElement; parent; parent = parent.parentElement) if (isCollaboration(parent)) return parent;
    return null;
  }

  function linkedConversationEndpoint(document, collaboration, node, endpoint) {
    if (conversationCollaboration(node) !== collaboration)
      throw new Error('The conversation and endpoint must be visible in the same collaboration.');
    const participant = participantFor(document, collaboration, endpoint);
    if (!participant) throw new Error('Choose a participant or an interaction node within one of its processes.');
    const parent = node.parentElement;
    if (local(parent, 'subConversation') && !conversationMembers(document, parent, 'participantRef').includes(participant))
      throw new Error('A nested conversation uses participants of its parent sub-conversation.');
    return participant;
  }

  function addConnection(document, diagramIndex, type, source, target, documents) {
    const { scope, plane } = diagramScope(document, diagramIndex);
    if (!source || !target || source.kind !== 'shape' || target.kind !== 'shape')
      throw new Error('Select two diagram shapes.');
    let parent;
    let model;
    let compensation = false;
    if (type === 'sequenceFlow') {
      if (![source, target].every(entry => flowNodes.has(entry.model.localName) || BpmnEditorEvents.isEvent(entry.model)) ||
          local(source.model, 'endEvent') || local(target.model, 'startEvent') || local(target.model, 'boundaryEvent'))
        throw new Error('Sequence flows join flow nodes and cannot leave an end event or enter a start or boundary event.');
      if (isEventSubProcess(source.model) || isEventSubProcess(target.model))
        throw new Error('An event subprocess cannot have incoming or outgoing sequence flows.');
      if (isCompensationActivity(source.model) || isCompensationActivity(target.model))
        throw new Error('Keep a compensation activity outside normal sequence flow.');
      if (isProcessCompensationBoundary(document, source.model))
        throw new Error('Use an association from a Compensation Boundary event to its handler.');
      if (choreography.isScope(source.model.parentElement) && source.event?.boundary && source.event.trigger === 'compensate')
        throw new Error('Use an association for a choreography compensation handler.');
      if (local(source.model, 'eventBasedGateway') && !choreography.isScope(source.model.parentElement)) {
        const siblings = Array.from(document.index.values()).filter(node => local(node, 'sequenceFlow') &&
          readRef(document, node, 'sourceRef') === source.model).map(node => readRef(document, node, 'targetRef'));
        if (!BpmnEditorEvents.isEventGatewayTarget(document, target.model, siblings, target.documents))
          throw new Error('Connect the event-based gateway to a receive task or compatible intermediate catch event.');
      }
      if (local(target.model, 'eventBasedGateway') && ['true', '1'].includes(attribute(target.model, 'instantiate')))
        throw new Error('An instantiating event-based gateway cannot have an incoming sequence flow.');
      const incoming = incomingSequenceFlows(document, target.id);
      if (attribute(target.model, 'gatewayDirection') === 'Diverging' && incoming.length)
        throw new Error('A diverging gateway cannot have multiple incoming sequence flows.');
      if (attribute(source.model, 'gatewayDirection') === 'Converging' && outgoingSequenceFlows(document, source.id).length)
        throw new Error('A converging gateway cannot have multiple outgoing sequence flows.');
      if (incoming.length && (local(source.model, 'eventBasedGateway') ||
          incoming.some(flow => local(document.index.get(attribute(flow, 'sourceRef')), 'eventBasedGateway'))))
        throw new Error('An event-based gateway target cannot have other incoming sequence flows.');
      parent = source.model.parentElement;
      if (parent !== target.model.parentElement || (!local(parent, 'process') && !isSubProcess(parent) && !choreography.isScope(parent)))
        throw new Error(choreography.isScope(parent) || choreography.isScope(target.model.parentElement)
          ? 'Sequence flows must stay within one choreography.' : 'Sequence flows must stay within one process or subprocess.');
      if (choreography.isScope(parent)) choreography.verifySequence(document, source.model, target.model, documents);
    } else if (type === 'messageFlow') {
      const supported = (entry, throwing) => local(entry.model, 'participant') || activities.has(entry.model.localName) ||
        (entry.event?.trigger === 'message' && entry.event.throwing === throwing);
      if (!supported(source, true) || !supported(target, false) || !isCollaboration(scope))
        throw new Error('Choose pools, activities or compatible message events in a collaboration for message flow.');
      const first = participantFor(document, scope, source.model);
      const last = participantFor(document, scope, target.model);
      if (!first || !last || first === last) throw new Error('Message flows must join separate pools.');
      parent = scope;
    } else if (type === 'association') {
      if (source === target) throw new Error('Choose distinct endpoints for an association.');
      compensation = isProcessCompensationBoundary(document, source.model) && activities.has(target.model.localName);
      if (isProcessCompensationBoundary(document, target.model) && activities.has(source.model.localName))
        throw new Error('Start the compensation association at the boundary event.');
      if (compensation && (!isCompensationActivity(target.model) || isEventSubProcess(target.model) ||
          source.model.parentElement !== target.model.parentElement))
        throw new Error('Choose a marked compensation activity in the same process or subprocess.');
      if (compensation && (incomingSequenceFlows(document, target.id).length || outgoingSequenceFlows(document, target.id).length))
        throw new Error('Keep a compensation activity outside normal sequence flow.');
      parent = source.model.parentElement === target.model.parentElement ? source.model.parentElement : scope;
      if (!local(parent, 'process') && !isSubProcess(parent) && !isCollaboration(parent) && !choreography.isScope(parent))
        throw new Error('Add the association to a process, subprocess, collaboration or choreography.');
    } else if (['dataInputAssociation', 'dataOutputAssociation'].includes(type)) {
      model = addDataAssociation(document, source, target, type);
    } else if (type === 'conversationLink') {
      const [node, endpoint] = isConversation(source.model) ? [source.model, target.model] : [target.model, source.model];
      if (!isCollaboration(scope) || !isConversation(node) ||
          !(local(endpoint, 'participant') || activities.has(endpoint.localName) || BpmnEditorEvents.isEvent(endpoint)))
        throw new Error('Conversation links connect a conversation and a participant, activity or event.');
      const participant = linkedConversationEndpoint(document, scope, node, endpoint);
      if (children(scope, MODEL, 'conversationLink').some(link =>
        [readRef(document, link, 'sourceRef'), readRef(document, link, 'targetRef')].includes(node) &&
        [readRef(document, link, 'sourceRef'), readRef(document, link, 'targetRef')].includes(endpoint)))
        throw new Error('This conversation already links to the selected element.');
      addConversationMember(document, node, 'participantRef', participant);
      parent = scope;
    } else {
      throw new Error('Choose a supported connection type.');
    }
    model ??= addModel(document, parent, type, { sourceRef: source.id, targetRef: target.id });
    if (compensation) model.setAttribute('associationDirection', 'One');
    const edge = addDi(document, plane, model, 'BPMNEdge');
    for (const point of route(source, target)) setNumbers(edge.appendChild(create(edge, DI, 'di', 'waypoint')), point);
    changed(document);
    return indexId(model);
  }

  function isFlow(node) {
    return ['sequenceFlow', 'messageFlow', 'association', 'dataInputAssociation', 'dataOutputAssociation',
      'conversationLink'].includes(node?.localName) &&
      node.namespaceURI === MODEL;
  }

  function deletion(document, entry, entries) {
    if (local(entry.model, 'participant')) verifyPoolChange(document, entry.model, '', entries);
    const removed = new Set([entry.model]);
    for (const node of entry.model.querySelectorAll('[id]')) if (node.namespaceURI === MODEL) removed.add(node);
    for (const node of document.index.values()) {
      if (local(node, 'boundaryEvent') && removed.has(readRef(document, node, 'attachedToRef'))) removed.add(node);
    }
    for (const node of document.index.values()) {
      if (isFlow(node) && (isDataAssociation(node)
        ? routeEndpoints(node).some(ref => removed.has(document.index.get(ref)))
        : removed.has(readRef(document, node, 'sourceRef')) || removed.has(readRef(document, node, 'targetRef'))))
        removed.add(node);
    }
    const membership = removedConversationMembership(document, removed);
    const diagramShapes = document.diagrams.flatMap(diagram => children(child(diagram, BPMNDI, 'BPMNPlane'), BPMNDI, 'BPMNShape'));
    const removedShapes = new Set(diagramShapes.filter(shape => removed.has(readRef(document, shape, 'bpmnElement')))
      .map(indexId).filter(Boolean));
    const diReference = (node, key) => BpmnEditorDocument.localDiReference(document, node, attribute(node, key));
    const removedBands = new Set(diagramShapes.filter(shape => removedShapes.has(diReference(shape, 'choreographyActivityShape'))));
    for (const band of removedBands) if (indexId(band)) removedShapes.add(indexId(band));
    const cleanup = [];
    for (const node of document.xml.documentElement.querySelectorAll('*')) {
      if (removed.has(node) || [...removed].some(removedNode => removedNode.contains(node))) continue;
      if (node.namespaceURI === BPMNDI && (removed.has(readRef(document, node, 'bpmnElement')) || removedBands.has(node) ||
          node.localName === 'BPMNEdge' && ['sourceElement', 'targetElement'].some(key => removedShapes.has(diReference(node, key))))) {
        cleanup.push(node.localName === 'BPMNPlane' ? node.parentElement : node);
      } else if (node.namespaceURI === MODEL) {
        if (local(node.parentElement, 'collaboration') && ['participantAssociation', 'messageFlowAssociation'].includes(node.localName)) {
          const keys = node.localName === 'participantAssociation' ? ['innerParticipantRef', 'outerParticipantRef']
            : ['innerMessageFlowRef', 'outerMessageFlowRef'];
          if (keys.some(key => removed.has(choreographyMappingTarget(document, node, key)))) cleanup.push(node);
        }
        const target = removableReferences.has(node.localName) && resolve(document, node, node.textContent);
        if (removed.has(target)) cleanup.push(node);
        if (['innerParticipantRef', 'outerParticipantRef'].includes(node.localName) &&
            removed.has(resolve(document, node, node.textContent)) && !membership.includes(node.parentElement) && !cleanup.includes(node.parentElement))
          throw new Error('A call conversation mapping still references this participant.');
        for (const { localName, namespaceURI, value } of node.attributes) {
          if (namespaceURI || !dependentReferences.has(localName) || !removed.has(resolve(document, node, value))) continue;
          if (localName === 'default') cleanup.push(node.getAttributeNode(localName));
          else throw new Error(`${semanticName(node)} still references this element.`);
        }
      }
    }
    if (choreography.isCall(entry.model)) clearCallProjection(entry, readRef(document, entry.model, 'calledChoreographyRef'));
    const linkScope = entry.model.parentElement;
    const link = choreography.linkDefinition(entry.model);
    const linkName = attribute(link, 'name');
    for (const node of cleanup) {
      if (node.nodeType === Node.ATTRIBUTE_NODE) node.ownerElement.removeAttributeNode(node);
      else node.remove();
    }
    for (const node of removed) node.remove();
    if (linkName && choreography.isScope(linkScope)) choreography.syncLinks(document, linkScope, [linkName], makeId);
    for (const reference of membership) reference.remove();
    changed(document);
  }

  function removedConversationMembership(document, removed) {
    function endpoints(link) {
      const source = readRef(document, link, 'sourceRef');
      const target = readRef(document, link, 'targetRef');
      return isConversation(source) ? [source, target] : [target, source];
    }

    const cleanup = [];
    for (const link of removed) {
      if (!local(link, 'conversationLink')) continue;
      const [node, endpoint] = endpoints(link);
      if (!node || removed.has(node)) continue;
      const collaboration = conversationCollaboration(node);
      const participant = participantFor(document, collaboration, endpoint);
      if (!participant) continue;
      if (children(collaboration, MODEL, 'conversationLink').some(candidate => {
        if (removed.has(candidate)) return false;
        const [other, interaction] = endpoints(candidate);
        return other === node && participantFor(document, collaboration, interaction) === participant;
      })) continue;
      if (children(node, MODEL, 'subConversation').some(child =>
        conversationMembers(document, child, 'participantRef').includes(participant)))
        throw new Error('Remove the participant links of the nested sub-conversation first.');
      for (const reference of children(node, MODEL, 'participantRef')) {
        if (resolve(document, reference, reference.textContent) === participant) cleanup.push(reference);
      }
      for (const reference of children(node, MODEL, 'messageFlowRef')) {
        const message = resolve(document, reference, reference.textContent);
        if (message && ['sourceRef', 'targetRef'].some(key =>
          participantFor(document, collaboration, readRef(document, message, key)) === participant)) cleanup.push(reference);
      }
      for (const association of children(node, MODEL, 'participantAssociation')) {
        const outer = child(association, MODEL, 'outerParticipantRef');
        if (outer && resolve(document, outer, outer.textContent) === participant) cleanup.push(association);
      }
    }
    return cleanup;
  }

  function verifyCalledElement(document, documents, activity, value) {
    const normalized = value.trim();
    if (!normalized || normalized === attribute(activity, 'calledElement')) return normalized;
    const target = BpmnEditorDocument.resolveImported(document, documents, activity, normalized);
    if (!target || !['process', 'globalTask', 'globalUserTask', 'globalManualTask', 'globalScriptTask',
      'globalBusinessRuleTask'].includes(target.localName)) throw new Error('Enter a process or global task ID or QName from the bundle.');
    return normalized;
  }

  function verifyCalledCollaboration(document, documents, conversation, value) {
    const normalized = value.trim();
    if (normalized === attribute(conversation, 'calledCollaborationRef')) return normalized;
    const target = normalized && resolveImported(document, documents, conversation, normalized);
    if (normalized && (!isCollaboration(target) || target === conversationCollaboration(conversation)))
      throw new Error('Enter another collaboration or global conversation ID or QName from the bundle.');
    const previous = resolveImported(document, documents, conversation, attribute(conversation, 'calledCollaborationRef'));
    if (previous !== target && children(conversation, MODEL, 'participantAssociation').length)
      throw new Error('Remove the existing participant mappings before changing the called collaboration.');
    return normalized;
  }

  function availableConversationMessages(document, node) {
    const collaboration = conversationCollaboration(node);
    const participants = conversationMembers(document, node, 'participantRef');
    return children(collaboration, MODEL, 'messageFlow').filter(flow => ['sourceRef', 'targetRef'].every(key => {
      const endpoint = readRef(document, flow, key);
      return endpoint && participants.includes(participantFor(document, collaboration, endpoint));
    }));
  }

  function setConversationMessages(document, node, selected) {
    const ids = new Set(selected);
    const available = availableConversationMessages(document, node);
    for (const reference of children(node, MODEL, 'messageFlowRef')) {
      const message = resolve(document, reference, reference.textContent);
      if (available.includes(message) && !ids.has(indexId(message))) reference.remove();
    }
    for (const flow of available) {
      if (ids.has(indexId(flow))) addConversationMember(document, node, 'messageFlowRef', flow);
    }
  }

  function incompleteConversations(document) {
    return Array.from(document.index.values()).filter(node => isConversation(node) &&
      new Set(conversationMembers(document, node, 'participantRef')).size < 2).map(indexId);
  }

  function dataStores(document) {
    return rootNodes(document, 'dataStore');
  }

  function dataStoreChoices(document, documents, scope) {
    const choices = dataStores(document).map(node => {
      const id = indexId(node);
      return { node, value: id, label: `${attribute(node, 'name') || id} (${id})` };
    });
    const root = document.xml.documentElement;
    for (const item of children(root, MODEL, 'import')) {
      const namespace = attribute(item, 'namespace');
      if (attribute(item, 'importType') !== MODEL || !namespace) continue;
      let foreign;
      try { foreign = documents.get(importPath(document.path, attribute(item, 'location'))); }
      catch (error) { if (error instanceof URIError) continue; throw error; }
      if (foreign?.kind !== 'bpmn' || attribute(foreign.xml.documentElement, 'targetNamespace') !== namespace) continue;
      const prefix = (scope ?? root).lookupPrefix(namespace);
      if (!prefix) continue;
      for (const node of dataStores(foreign)) {
        const id = indexId(node);
        const value = `${prefix}:${id}`;
        if (resolveImported(document, documents, scope ?? root, value) !== node || choices.some(choice => choice.value === value)) continue;
        choices.push({ node, value, label: `${attribute(node, 'name') || id} (${value})` });
      }
    }
    return choices;
  }

  function verifyDataStore(document, documents, reference, value) {
    if (!value || value === '?new') return value;
    const local = document.index.get(value);
    if (local?.localName === 'dataStore') return value;
    if (resolveImported(document, documents, reference, value)?.localName === 'dataStore') return value;
    throw new Error('Choose a data store declared in this BPMN document or an explicitly imported BPMN document.');
  }

  function setDataStore(document, reference, value, name) {
    if (value === '?new') value = indexId(addModel(document, document.xml.documentElement, 'dataStore', { name }));
    if (value) reference.setAttribute('dataStoreRef', value);
    else reference.removeAttribute('dataStoreRef');
    changed(document);
  }

  function messages(document) {
    return rootNodes(document, 'message');
  }

  function setMessage(document, flow, id, name) {
    if (id === '?new') id = indexId(addModel(document, document.xml.documentElement, 'message', { name }));
    else {
      const named = document.index.get(id);
      if (local(named, 'message') && semanticName(named) !== name) named.setAttribute('name', name);
    }
    if (id) flow.setAttribute('messageRef', id);
    else flow.removeAttribute('messageRef');
    changed(document);
  }

  function sequenceProperties(entry) {
    const condition = child(entry.model, MODEL, 'conditionExpression');
    const isDefault = attribute(entry.source, 'default') === entry.id;
    return { type: isDefault ? 'default' : condition ? 'conditional' : 'unconditional', expression: condition?.textContent ?? '' };
  }

  function verifySequenceProperties(entry, type, expression) {
    const previous = sequenceProperties(entry);
    if (previous.type === type && previous.expression === expression) return false;
    const kind = entry.source?.localName;
    if (kind === 'eventBasedGateway' && type === 'conditional')
      throw new Error('Event-based gateway outgoing sequence flows cannot have conditions.');
    if (type !== 'unconditional' && !['exclusiveGateway', 'inclusiveGateway', 'complexGateway'].includes(kind) && !activities.has(kind))
      throw new Error('Conditional and default flows must leave an activity or a gateway that supports them.');
    return true;
  }

  function setSequenceProperties(entry, type, expression) {
    if (!verifySequenceProperties(entry, type, expression)) return;
    const existing = child(entry.model, MODEL, 'conditionExpression');
    if (type === 'conditional') {
      const condition = existing ?? entry.model.appendChild(create(entry.model, MODEL, 'bpmn', 'conditionExpression'));
      if (!existing) condition.setAttributeNS(XSI, 'xsi:type', `${condition.lookupPrefix(MODEL) || 'bpmn'}:tFormalExpression`);
      // Some inputs use a default namespace only. Bind the prefix used by the QName.
      if (!condition.lookupPrefix(MODEL)) condition.setAttributeNS('http://www.w3.org/2000/xmlns/', 'xmlns:bpmn', MODEL);
      if (condition.textContent !== expression) condition.textContent = expression;
    } else if (existing) existing.remove();
    if (type === 'default') entry.source.setAttribute('default', entry.id);
    else if (attribute(entry.source, 'default') === entry.id) entry.source.removeAttribute('default');
    entry.document.changed = true;
  }

  function loopType(model) {
    if (child(model, MODEL, 'standardLoopCharacteristics')) return 'standard';
    const multi = child(model, MODEL, 'multiInstanceLoopCharacteristics');
    if (multi) return ['true', '1'].includes(attribute(multi, 'isSequential')) ? 'sequential' : 'parallel';
    return 'none';
  }

  function setLoop(model, type) {
    if (loopType(model) === type) return;
    const standard = child(model, MODEL, 'standardLoopCharacteristics');
    const multi = child(model, MODEL, 'multiInstanceLoopCharacteristics');
    if (type === 'none') {
      standard?.remove();
      multi?.remove();
    } else if (type === 'standard') {
      multi?.remove();
      if (!standard) insertBeforeKinds(model, create(model, MODEL, 'bpmn', 'standardLoopCharacteristics'), beforeLoop);
    } else {
      standard?.remove();
      const loop = multi ?? insertBeforeKinds(model, create(model, MODEL, 'bpmn', 'multiInstanceLoopCharacteristics'), beforeLoop);
      loop.setAttribute('isSequential', String(type === 'sequential'));
    }
  }

  function setDocumentation(model, value) {
    const previous = child(model, MODEL, 'documentation');
    if (previous) {
      if (previous.textContent !== value) previous.textContent = value;
    } else if (value) model.prepend(semanticChild(model, 'documentation', value));
  }

  function incomingSequenceFlows(document, id) {
    return Array.from(document.index.values()).filter(node => local(node, 'sequenceFlow') && attribute(node, 'targetRef') === id);
  }

  function outgoingSequenceFlows(document, id) {
    return Array.from(document.index.values()).filter(node => local(node, 'sequenceFlow') && attribute(node, 'sourceRef') === id);
  }

  function verifyGatewayDirection(document, model, direction) {
    if ((attribute(model, 'gatewayDirection') || 'Unspecified') === direction) return;
    const id = indexId(model);
    if (direction === 'Diverging' && incomingSequenceFlows(document, id).length > 1)
      throw new Error('A diverging gateway cannot have multiple incoming sequence flows.');
    if (direction === 'Converging' && outgoingSequenceFlows(document, id).length > 1)
      throw new Error('A converging gateway cannot have multiple outgoing sequence flows.');
  }

  function verifyEventGateway(document, model, type, instantiate) {
    if (type === 'Parallel' && !instantiate) throw new Error('Parallel event-based gateways must instantiate the process.');
    if (instantiate && incomingSequenceFlows(document, indexId(model)).length)
      throw new Error('An instantiating event-based gateway cannot have an incoming sequence flow.');
  }

  function semanticElements(document, name) {
    const found = [];
    const visit = parent => {
      for (const node of parent.children ?? []) {
        if (node.namespaceURI !== MODEL || node.localName === 'extensionElements') continue;
        if (node.localName === name) found.push(node);
        visit(node);
      }
    };
    visit(document.xml.documentElement);
    return found;
  }

  function verifyGatewayDirectionsExport(document, flows) {
    const gatewayNames = ['eventBasedGateway', 'exclusiveGateway', 'inclusiveGateway', 'parallelGateway', 'complexGateway'];
    const gateways = gatewayNames.flatMap(name => semanticElements(document, name));
    for (const gateway of gateways) {
      const incoming = flows.filter(flow => resolve(document, flow, attribute(flow, 'targetRef')) === gateway).length;
      const outgoing = flows.filter(flow => resolve(document, flow, attribute(flow, 'sourceRef')) === gateway).length;
      const direction = attribute(gateway, 'gatewayDirection') || 'Unspecified';
      if (incoming < 2 && outgoing < 2) {
        const name = attribute(gateway, 'id') || 'anonymous gateway';
        throw new Error(`Gateways need at least two incoming or two outgoing sequence flows before BPMN export or publication. (${name}: ${incoming} incoming, ${outgoing} outgoing.)`);
      }
      if (direction === 'Converging' && (incoming < 2 || outgoing > 1))
        throw new Error('Converging gateways need at least two incoming and no more than one outgoing sequence flow before BPMN export or publication.');
      if (direction === 'Diverging' && (outgoing < 2 || incoming > 1))
        throw new Error('Diverging gateways need at least two outgoing and no more than one incoming sequence flow before BPMN export or publication.');
      if (direction === 'Mixed' && (incoming < 2 || outgoing < 2))
        throw new Error('Mixed gateways need at least two incoming and two outgoing sequence flows before BPMN export or publication.');
    }
  }

  function verifyGatewayDefaultsExport(document, flows) {
    const gateways = [...semanticElements(document, 'exclusiveGateway'), ...semanticElements(document, 'inclusiveGateway')];
    for (const gateway of gateways) {
      if (!gateway.hasAttribute('default')) continue;
      const reference = attribute(gateway, 'default');
      const defaultFlow = resolve(document, gateway, reference);
      const isOutgoing = defaultFlow && flows.some(flow =>
        flow === defaultFlow && resolve(document, flow, attribute(flow, 'sourceRef')) === gateway);
      if (!isOutgoing) {
        const name = attribute(gateway, 'id') || 'anonymous gateway';
        throw new Error(`Gateway default must reference one of its outgoing sequence flows before BPMN export or publication. (${name}.)`);
      }
    }
  }

  function verifyGatewayExport(document) {
    const flows = semanticElements(document, 'sequenceFlow');
    for (const model of semanticElements(document, 'eventBasedGateway')) {
      const outgoing = flows.filter(flow => resolve(document, flow, attribute(flow, 'sourceRef')) === model);
      if (outgoing.length < 2)
        throw new Error('Event-based gateways need at least two outgoing sequence flows before BPMN export or publication.');
    }
    verifyGatewayDirectionsExport(document, flows);
    verifyGatewayDefaultsExport(document, flows);
  }

  function setEventGateway(model, type, instantiate) {
    if (type !== (attribute(model, 'eventGatewayType') || 'Exclusive')) model.setAttribute('eventGatewayType', type);
    if (instantiate !== ['true', '1'].includes(attribute(model, 'instantiate')))
      model.setAttribute('instantiate', String(instantiate));
  }

  return { newDocument, palette, scopes, addShape, moveShape, addConnection, availableProcesses, participantProcess,
    isCompensationActivity, verifyCompensationChange,
    choreographyCollaboration, choreographyChoices, attachChoreography, choreographyMappingOptions, setChoreographyMapping,
    verifyPoolChange, setPool, deletion, verifyCalledElement, dataStores, setDataStore, sequenceProperties, verifySequenceProperties,
    setSequenceProperties, verifyEventGateway, setEventGateway, verifyGatewayExport, verifyGatewayDirection, messages, setMessage, isActivity: model => activities.has(model?.localName),
    loopType, setLoop, setDocumentation, isConversation, incompleteConversations, verifyCalledCollaboration,
    availableConversationMessages, selectedConversationMessages: (document, node) => conversationMembers(document, node, 'messageFlowRef'),
    setConversationMessages, addActivityPort: (document, activity, output) => dataPort(document, activity, output).port,
    conversationMembers, addRootDeclaration: (document, type, attributes) => addModel(document, document.xml.documentElement, type, attributes),
    applyChoreography: (entry, values, validated) => choreography.apply(entry, values, { addModel, addDi }, validated),
    applySubChoreography: (entry, values) => choreography.applySub(entry, values, { addModel, addDi }),
    verifyCallExpansion,
    applyChoreographyLinks: (entry, oldName, newName) =>
      choreography.syncLinks(entry.document, entry.model.parentElement, [oldName, newName], makeId),
    applyCallChoreography: (entry, roster, values, target, diagramIndex, entries) => {
      const oldTarget = readRef(entry.document, entry.model, 'calledChoreographyRef');
      const oldReference = attribute(entry.model, 'calledChoreographyRef');
      choreography.applyCall(entry, roster, values, target, { addModel, addDi });
      setCallExpansion(entry, oldTarget, oldReference, target, values, diagramIndex, entries);
    },
    makeId, isSubProcess, isEventSubProcess, setSubProcessExpanded, laneChoices, selectedLanes, laneBoundsFor, setLaneMembership,
    dataStoreChoices, verifyDataStore };
})();
