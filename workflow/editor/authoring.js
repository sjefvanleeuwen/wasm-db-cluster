'use strict';

const BpmnEditorAuthoring = (() => {
  const { MODEL, BPMNDI, DI, DC, attribute, bounds, child, children, create, parse, resolve,
    reindex, setNumbers } = BpmnEditorDocument;
  const types = {
    startEvent: ['Start event', 36, 36],
    task: ['Task', 108, 72],
    userTask: ['User task', 108, 72],
    serviceTask: ['Service task', 108, 72],
    callActivity: ['Call activity', 128, 80],
    exclusiveGateway: ['Exclusive gateway', 48, 48],
    parallelGateway: ['Parallel gateway', 48, 48],
    endEvent: ['End event', 36, 36],
    participant: ['Pool', 680, 180]
  };
  const activities = new Set(['task', 'userTask', 'serviceTask', 'callActivity', 'subProcess']);
  const removableReferences = new Set(['incoming', 'outgoing', 'flowNodeRef']);
  const dependentReferences = new Set(['attachedToRef', 'calledElement', 'dataObjectRef', 'dataStoreRef',
    'default', 'eventDefinitionRef', 'messageRef', 'participantRef', 'processRef', 'sourceRef', 'targetRef']);

  function local(node, name) {
    return node?.namespaceURI === MODEL && node.localName === name;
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

  async function newDocument(kind, path) {
    const id = kind === 'collaboration' ? 'Collaboration_1' : 'Process_1';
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
    const before = local(parent, 'collaboration') && type === 'participant'
      ? children(parent, MODEL, 'messageFlow')[0] : undefined;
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

  function scopes(document, diagramIndex, entries) {
    const { scope } = diagramScope(document, diagramIndex);
    if (local(scope, 'process') || local(scope, 'subProcess')) return [[indexId(scope), semanticName(scope)]];
    if (!local(scope, 'collaboration')) return [];
    return entries.flatMap(entry => {
      if (!local(entry.model, 'participant')) return [];
      const process = participantProcess(document, entry.model);
      return process ? [[indexId(process), semanticName(entry.model)]] : [];
    });
  }

  function palette(document, diagramIndex) {
    const { scope } = diagramScope(document, diagramIndex);
    if (local(scope, 'collaboration')) return Object.entries(types);
    if (local(scope, 'process') || local(scope, 'subProcess')) return Object.entries(types).filter(([type]) => type !== 'participant');
    return [];
  }

  function positionFor(container, entries, width, height) {
    const containerBounds = container ? bounds(container.geometry) : null;
    const parentModel = container && (container.model.localName === 'participant'
      ? participantProcess(container.document, container.model) : container.model);
    const occupied = entries.filter(entry => entry.kind === 'shape' &&
      (!container || entry.model.parentElement === parentModel)).map(entry => bounds(entry.geometry));
    const x0 = containerBounds ? containerBounds.x + 54 : 50;
    const y0 = containerBounds ? containerBounds.y + 24 : 70;
    const columns = containerBounds ? Math.max(1, Math.floor((containerBounds.width - 56) / 145)) : 5;
    for (let i = 0; ; i += 1) {
      const x = x0 + (i % columns) * 145;
      const y = y0 + Math.floor(i / columns) * 94;
      if (!occupied.some(box => x < box.x + box.width + 12 && x + width + 12 > box.x &&
          y < box.y + box.height + 12 && y + height + 12 > box.y)) {
        if (containerBounds && (x + width + 12 > containerBounds.x + containerBounds.width ||
            y + height + 12 > containerBounds.y + containerBounds.height)) {
          setNumbers(container.geometry, {
            width: Math.max(containerBounds.width, x - containerBounds.x + width + 20),
            height: Math.max(containerBounds.height, y - containerBounds.y + height + 20)
          });
        }
        return { x, y, width, height };
      }
    }
  }

  function addShape(document, diagramIndex, entries, type, scopeId) {
    const { plane, scope } = diagramScope(document, diagramIndex);
    if (!plane || !palette(document, diagramIndex).some(([kind]) => kind === type)) throw new Error('Choose a supported element type.');
    const [label, width, height] = types[type];
    if (type === 'participant') {
      const model = addModel(document, scope, type, { name: label });
      const shape = addDi(document, plane, model, 'BPMNShape', plane.firstElementChild);
      shape.setAttribute('isHorizontal', 'true');
      const last = entries.filter(entry => local(entry.model, 'participant'))
        .reduce((bottom, entry) => {
          const box = bounds(entry.geometry);
          return Math.max(bottom, box.y + box.height + 54);
        }, 42);
      setNumbers(shape.appendChild(create(shape, DC, 'dc', 'Bounds')), { x: 42, y: last, width, height });
      changed(document);
      return indexId(model);
    }
    const parent = document.index.get(scopeId);
    if (!parent || !scopes(document, diagramIndex, entries).some(([id]) => id === scopeId))
      throw new Error('Choose a process or link a pool to a process first.');
    const container = entries.find(entry =>
      local(entry.model, 'participant') && participantProcess(document, entry.model) === parent);
    const model = addModel(document, parent, type, { name: label });
    const shape = addDi(document, plane, model, 'BPMNShape');
    setNumbers(shape.appendChild(create(shape, DC, 'dc', 'Bounds')), positionFor(container, entries, width, height));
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
      : type.endsWith('Gateway') ? u + v : Math.max(u, v);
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

  function moveShape(document, entry, value, entries) {
    const previous = bounds(entry.geometry);
    const dx = value.x - previous.x;
    const dy = value.y - previous.y;
    const process = local(entry.model, 'participant') ? participantProcess(document, entry.model) : null;
    const members = process ? entries.filter(candidate => candidate.kind === 'shape' && processOf(candidate.model) === process) : [];
    if ((value.width < previous.width || value.height < previous.height) && members.some(member => {
      const box = bounds(member.geometry);
      return box.x - previous.x + box.width > value.width || box.y - previous.y + box.height > value.height;
    })) throw new Error('Pool bounds must contain its visible process elements.');
    const owner = processOf(entry.model);
    const containingPool = owner && entries.find(candidate => local(candidate.model, 'participant') &&
      participantProcess(document, candidate.model) === owner);
    if (containingPool && (dx || dy || value.width !== previous.width || value.height !== previous.height)) {
      const box = bounds(containingPool.geometry);
      if (value.x < box.x || value.y < box.y || value.x + value.width > box.x + box.width ||
          value.y + value.height > box.y + box.height) throw new Error('Keep the shape inside its pool.');
    }
    if (members.length && (dx || dy)) {
      const memberIds = new Set(members.map(member => member.id));
      for (const member of members) {
        const box = bounds(member.geometry);
        BpmnEditorDocument.moveShape(member, { ...box, x: box.x + dx, y: box.y + dy }, entries);
      }
      for (const edge of entries) {
        if (edge.kind !== 'edge' || !memberIds.has(attribute(edge.model, 'sourceRef')) ||
            !memberIds.has(attribute(edge.model, 'targetRef'))) continue;
        for (const node of edge.geometry.slice(1, -1)) {
          const point = BpmnEditorDocument.point(node);
          setNumbers(node, { x: point.x + dx, y: point.y + dy });
        }
        const label = bounds(edge.labelBounds);
        if (label) setNumbers(edge.labelBounds, { x: label.x + dx, y: label.y + dy });
      }
    }
    BpmnEditorDocument.moveShape(entry, value, entries);
  }

  function addConnection(document, diagramIndex, type, source, target) {
    const { scope, plane } = diagramScope(document, diagramIndex);
    if (!source || !target || source.kind !== 'shape' || target.kind !== 'shape')
      throw new Error('Select two diagram shapes.');
    let parent;
    if (type === 'sequenceFlow') {
      const flowNodes = [source, target].every(entry => entry.model.localName in types && !local(entry.model, 'participant'));
      if (!flowNodes || local(source.model, 'endEvent') || local(target.model, 'startEvent'))
        throw new Error('Sequence flows join flow nodes and cannot leave an end event or enter a start event.');
      parent = source.model.parentElement;
      if (parent !== target.model.parentElement || (!local(parent, 'process') && !local(parent, 'subProcess')))
        throw new Error('Sequence flows must stay within one process or subprocess.');
    } else if (type === 'messageFlow') {
      const poolsOrActivities = [source, target].every(entry =>
        local(entry.model, 'participant') || activities.has(entry.model.localName));
      if (!poolsOrActivities || !local(scope, 'collaboration'))
        throw new Error('Choose pools or activities in a collaboration for message flow.');
      const first = participantFor(document, scope, source.model);
      const last = participantFor(document, scope, target.model);
      if (!first || !last || first === last) throw new Error('Message flows must join separate pools.');
      parent = scope;
    } else {
      throw new Error('Choose a supported connection type.');
    }
    const model = addModel(document, parent, type, { sourceRef: source.id, targetRef: target.id });
    const edge = addDi(document, plane, model, 'BPMNEdge');
    for (const point of route(source, target)) setNumbers(edge.appendChild(create(edge, DI, 'di', 'waypoint')), point);
    changed(document);
    return indexId(model);
  }

  function isFlow(node) {
    return local(node, 'sequenceFlow') || local(node, 'messageFlow');
  }

  function deletion(document, entry, entries) {
    if (local(entry.model, 'participant')) verifyPoolChange(document, entry.model, '', entries);
    const removed = new Set([entry.model]);
    for (const node of entry.model.querySelectorAll('[id]')) if (node.namespaceURI === MODEL) removed.add(node);
    for (const node of document.index.values()) {
      if (isFlow(node) && (removed.has(readRef(document, node, 'sourceRef')) || removed.has(readRef(document, node, 'targetRef'))))
        removed.add(node);
    }
    const cleanup = [];
    for (const node of document.xml.documentElement.querySelectorAll('*')) {
      if (removed.has(node) || [...removed].some(removedNode => removedNode.contains(node))) continue;
      if (node.namespaceURI === BPMNDI && removed.has(readRef(document, node, 'bpmnElement'))) {
        cleanup.push(node);
      } else if (node.namespaceURI === MODEL) {
        const target = removableReferences.has(node.localName) && resolve(document, node, node.textContent);
        if (removed.has(target)) cleanup.push(node);
        for (const { localName, namespaceURI, value } of node.attributes) {
          if (namespaceURI || !dependentReferences.has(localName) || !removed.has(resolve(document, node, value))) continue;
          if (localName === 'default') cleanup.push(node.getAttributeNode(localName));
          else throw new Error(`${semanticName(node)} still references this element.`);
        }
      }
    }
    for (const node of cleanup) {
      if (node.nodeType === Node.ATTRIBUTE_NODE) node.ownerElement.removeAttributeNode(node);
      else node.remove();
    }
    for (const node of removed) node.remove();
    changed(document);
  }

  return { newDocument, palette, scopes, addShape, moveShape, addConnection, availableProcesses, participantProcess,
    verifyPoolChange, setPool, deletion };
})();
