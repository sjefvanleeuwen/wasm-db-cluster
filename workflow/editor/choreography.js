'use strict';

const BpmnEditorChoreography = (() => {
  const { MODEL, BPMNDI, DC, attribute, bounds, child, children, create, resolve, setNumbers, reindex } = BpmnEditorDocument;
  const id = node => attribute(node, 'id');
  const name = node => attribute(node, 'name') || id(node);
  const local = (node, kind) => node?.namespaceURI === MODEL && node.localName === kind;
  const isTask = node => local(node, 'choreographyTask');
  const isScope = node => local(node, 'choreography');
  const member = (document, node, key) => resolve(document, node, attribute(node, key));
  const refs = (document, node, key) => children(node, MODEL, key).map(ref => resolve(document, ref, ref.textContent));

  function taskState(entry) {
    const { document, model } = entry;
    const bands = [...(entry.bands ?? [])].sort((a, b) => bounds(a.geometry).y - bounds(b.geometry).y);
    const participants = refs(document, model, 'participantRef');
    const [top, bottom] = bands.length === 2 ? bands.map(band => band.model) : participants;
    const initiating = member(document, model, 'initiatingParticipantRef');
    const flows = refs(document, model, 'messageFlowRef');
    const sent = flow => member(document, flow, 'sourceRef');
    const first = flows.find(flow => flow && sent(flow) === initiating);
    const second = flows.find(flow => flow && sent(flow) !== initiating);
    const shown = participant => ['true', '1'].includes(attribute(
      bands.find(band => band.model === participant)?.element, 'isMessageVisible'));
    return { bands, participants, top, bottom, initiating, flows, first, second, shown };
  }

  function fields(entry) {
    const { document, model } = entry;
    const current = taskState(entry);
    const participants = children(model.parentElement, MODEL, 'participant');
    const display = flow => attribute(member(document, flow, 'messageRef'), 'name') || attribute(flow, 'name');
    return { participants, top: current.top, bottom: current.bottom, initiating: current.initiating,
      request: display(current.first), response: display(current.second), responsePresent: Boolean(current.second),
      requestVisible: current.shown(current.initiating),
      responseVisible: current.shown(current.initiating === current.top ? current.bottom : current.top),
      loop: attribute(model, 'loopType') || 'None' };
  }

  function verify(entry, values) {
    const current = taskState(entry);
    const available = new Set(children(entry.model.parentElement, MODEL, 'participant').map(id));
    for (const [participant, label] of [[values.top, values.topName], [values.bottom, values.bottomName]]) {
      if ((!available.has(participant) && participant !== '@new') || !label.trim())
        throw new Error('Choose a participant and enter a name for each band.');
    }
    if (values.top !== '@new' && values.top === values.bottom)
      throw new Error('A choreography task needs two distinct participants.');
    if (!['top', 'bottom'].includes(values.initiating))
      throw new Error('Choose the initiating participant.');
    if (!isScope(entry.model.parentElement) || current.participants.length > 2 || current.bands.length > 2 ||
        current.flows.some(flow => !local(flow, 'messageFlow')) || current.flows.length > 2 ||
        current.flows.length !== Number(Boolean(current.first)) + Number(Boolean(current.second)))
      throw new Error('This task has participant or message links outside the editable profile.');
    return current;
  }

  function setReference(document, node, key, target) {
    if (member(document, node, key) !== target) node.setAttribute(key, id(target));
  }

  function setRefs(document, owner, kind, targets, before) {
    const existing = children(owner, MODEL, kind);
    targets.forEach((target, index) => {
      const ref = existing[index] ?? owner.insertBefore(create(owner, MODEL, 'bpmn', kind), before ?? null);
      if (resolve(document, ref, ref.textContent) !== target) ref.textContent = id(target);
    });
    existing.slice(targets.length).forEach(ref => ref.remove());
  }

  function writeMessage(document, scope, task, flow, from, to, label, addModel) {
    const message = member(document, flow, 'messageRef');
    const endpointChanged = member(document, flow, 'sourceRef') !== from || member(document, flow, 'targetRef') !== to;
    const labelChanged = attribute(message, 'name') !== label;
    if (flow && (endpointChanged || labelChanged) && [...document.index.values()].some(other =>
      other !== task && other && refs(document, other, 'messageFlowRef').includes(flow))) flow = null;
    const result = flow ?? addModel(document, scope, 'messageFlow', {});
    setReference(document, result, 'sourceRef', from);
    setReference(document, result, 'targetRef', to);
    if (labelChanged || !flow) {
      const shared = [...document.index.values()].some(other => other !== result && local(other, 'messageFlow') &&
        member(document, other, 'messageRef') === message);
      const target = message && !shared ? message : addModel(document, document.xml.documentElement, 'message', {});
      target.setAttribute('name', label);
      setReference(document, result, 'messageRef', target);
    }
    return result;
  }

  function writeBands(entry, participants, initiating, values, callbacks) {
    const { document, element } = entry;
    const box = bounds(entry.geometry);
    const current = taskState(entry).bands;
    const plane = element.parentElement;
    const altitude = Math.min(24, box.height / 3);
    participants.forEach((participant, index) => {
      const position = index ? 'bottom' : 'top';
      const previous = current[index];
      const band = previous?.element ?? callbacks.addDi(document, plane, participant, 'BPMNShape');
      setReference(document, band, 'bpmnElement', participant);
      const first = participant === initiating;
      band.setAttribute('participantBandKind', `${position}_${first ? 'initiating' : 'non_initiating'}`);
      band.setAttribute('choreographyActivityShape', attribute(band, 'choreographyActivityShape') || id(element));
      band.setAttribute('isMessageVisible', String(first ? values.requestVisible : values.responsePresent && values.responseVisible));
      if (!previous) setNumbers(band.appendChild(create(band, DC, 'dc', 'Bounds')), {
        x: box.x, y: index ? box.y + box.height - altitude : box.y, width: box.width, height: altitude
      });
    });
  }

  function apply(entry, values, callbacks, current) {
    const { document, model } = entry;
    const scope = model.parentElement;
    const find = (ref, label) => {
      const participant = ref === '@new' ? callbacks.addModel(document, scope, 'participant', {}) : document.index.get(ref);
      if (attribute(participant, 'name') !== label.trim()) participant.setAttribute('name', label.trim());
      return participant;
    };
    const top = find(values.top, values.topName);
    const bottom = find(values.bottom, values.bottomName);
    const [initiating, receiver] = values.initiating === 'top' ? [top, bottom] : [bottom, top];
    const first = writeMessage(document, scope, model, current.first, initiating, receiver, values.request.trim(), callbacks.addModel);
    const second = values.responsePresent && writeMessage(document, scope, model, current.second, receiver, initiating,
      values.response.trim(), callbacks.addModel);
    setReference(document, model, 'initiatingParticipantRef', initiating);
    setRefs(document, model, 'participantRef', [top, bottom], child(model, MODEL, 'messageFlowRef'));
    setRefs(document, model, 'messageFlowRef', second ? [first, second] : [first]);
    if (values.loop !== (attribute(model, 'loopType') || 'None')) model.setAttribute('loopType', values.loop);
    writeBands(entry, [top, bottom], initiating, values, callbacks);
    document.changed = true;
    reindex(document);
  }

  function initialize(entry, callbacks) {
    const participants = children(entry.model.parentElement, MODEL, 'participant');
    apply(entry, { top: participants[0] ? id(participants[0]) : '@new', topName: name(participants[0]) || 'Participant 1',
      bottom: participants[1] ? id(participants[1]) : '@new', bottomName: name(participants[1]) || 'Participant 2',
      initiating: 'top', request: 'Request', response: '', responsePresent: false,
      requestVisible: true, responseVisible: false, loop: 'None' },
    callbacks, taskState(entry));
  }

  function centerText(svg, label, box, className) {
    const text = svg('text', { x: box.x + box.width / 2, y: box.y + box.height / 2,
      'text-anchor': 'middle', 'dominant-baseline': 'central', class: className });
    text.textContent = label;
    return text;
  }

  function messageBox(box, bottom) {
    return { x: box.x + box.width / 2 - 12, y: bottom ? box.y + box.height + 16 : box.y - 31, width: 24, height: 15 };
  }

  function messageGeometry(band, box, index, length) {
    const kind = attribute(band.element, 'participantBandKind');
    return messageBox(box, kind ? kind.startsWith('bottom_') : index === length - 1);
  }

  function decorate(group, svg, band, box, index, state, offset, clipId) {
    const current = bounds(band.geometry);
    const rect = { ...current, x: current.x + offset.x, y: current.y + offset.y };
    const sender = state.initiating === band.model;
    const flow = sender ? state.first : state.second;
    const badge = ['true', '1'].includes(attribute(band.element, 'isMessageVisible')) && flow;
    const label = bounds(band.labelBounds);
    const note = label ? { ...label, x: label.x + offset.x, y: label.y + offset.y } : rect;
    const ink = svg('g', { 'data-participant-band': id(band.model), 'data-initiating': String(sender), 'clip-path': `url(#${clipId})` });
    ink.append(svg('rect', { ...rect, class: sender ? 'choreography-band' : 'choreography-band responding' }),
      centerText(svg, name(band.model), note, 'choreography-participant-label'));
    group.append(ink);
    if (!badge) return;
    const icon = messageGeometry(band, rect, index, state.bands.length);
    const bottom = icon.y > box.y;
    const mid = icon.x + icon.width / 2;
    const y = bottom ? rect.y + rect.height : rect.y;
    const end = bottom ? icon.y : icon.y + icon.height;
    const message = svg('g', { 'data-choreography-message': id(flow), 'data-initiating': String(sender) });
    message.append(svg('line', { x1: mid, x2: mid, y1: y, y2: end, class: 'choreography-message-tether' }),
      svg('rect', { ...icon, class: sender ? 'choreography-message' : 'choreography-message responding' }),
      svg('path', { d: `M ${icon.x},${icon.y} L ${mid},${icon.y + 8} L ${icon.x + icon.width},${icon.y}`,
        class: 'choreography-envelope' }),
      centerText(svg, name(member(band.document, flow, 'messageRef')) || name(flow),
        { x: icon.x, y: bottom ? icon.y + icon.height + 9 : icon.y - 9, width: icon.width, height: 0 },
        'choreography-message-label'));
    group.append(message);
  }

  function draw(svg, group, entry, box) {
    const original = bounds(entry.geometry);
    const offset = { x: box.x - original.x, y: box.y - original.y };
    const state = taskState(entry);
    const clipId = `choreography-bands-${group.getAttribute('data-entry')}`;
    const clip = svg('clipPath', { id: clipId });
    clip.append(svg('rect', { ...box, rx: 9 }));
    group.append(svg('rect', { ...box, rx: 9, class: 'shape choreography-outline' }), clip);
    state.bands.forEach((band, index) => decorate(group, svg, band, box, index, state, offset, clipId));
    group.append(svg('rect', { ...box, rx: 9, class: 'choreography-border' }));
    const y = state.bands.length ? bounds(state.bands.at(-1).geometry).y + offset.y - 9 : box.y + box.height - 10;
    const x = box.x + box.width / 2;
    const loop = attribute(entry.model, 'loopType');
    let path;
    if (loop === 'Standard') path = `M ${x + 4},${y - 2} a 5,5 0 1 0 0,5 m -3,-1 h 3 v 3`;
    if (loop === 'MultiInstanceParallel') path = [-4, 0, 4].map(dx => `M ${x + dx},${y - 4} v 8`).join(' ');
    if (loop === 'MultiInstanceSequential') path = [-3, 0, 3].map(dy => `M ${x - 5},${y + dy} h 10`).join(' ');
    if (path) group.append(svg('path', { class: 'choreography-loop-marker', d: path }));
  }

  function decorations(entry) {
    const state = taskState(entry);
    const points = [];
    for (const [index, band] of state.bands.entries()) {
      if (!state.shown(band.model) || !(state.initiating === band.model ? state.first : state.second)) continue;
      const icon = messageGeometry(band, bounds(band.geometry), index, state.bands.length);
      points.push({ x: icon.x - 60, y: icon.y - 10 }, { x: icon.x + 84, y: icon.y + icon.height + 10 });
    }
    return points;
  }

  return { isTask, isScope, initialize, verify, apply, fields, draw, decorations };
})();
