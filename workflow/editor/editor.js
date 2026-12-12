'use strict';

(() => {
  const documentModel = BpmnEditorDocument;
  const authoring = BpmnEditorAuthoring;
  const events = BpmnEditorEvents;
  const executable = BpmnEditorExecutable;
  const conversations = BpmnEditorConversations;
  const choreography = BpmnEditorChoreography;
  const workflowBindings = BpmnWorkflowBindings;
  const svgNS = 'http://www.w3.org/2000/svg';
  const control = id => document.getElementById(id);
  const canvas = control('canvas');
  const drawing = control('drawing');
  const form = control('properties');
  const field = name => form.elements.namedItem(name);
  const documentPicker = control('document');
  const diagramPicker = control('diagram');
  const elementPicker = control('element');
  const useLabelBounds = control('position-label');
  const shapeKind = control('shape-kind');
  const shapeScope = control('shape-scope');
  const edgeSource = control('edge-source');
  const edgeTarget = control('edge-target');
  const boundsKeys = ['x', 'y', 'width', 'height'];
  const implementationTasks = new Set(['userTask', 'serviceTask', 'sendTask', 'receiveTask', 'businessRuleTask']);
  let documents = new Map();
  let current = null;
  let entries = [];
  let selection = -1;
  let drag = null;
  let loadId = 0;
  let publishedOntology = null;
  let projectBindings = null;

  const workflowField = id => control(`workflow-${id}`);

  function workflowMessage(message) {
    workflowField('status').textContent = message;
  }

  function workflowToken() {
    return workflowField('token').value.trim();
  }

  async function workflowRequest(path, body) {
    const token = workflowToken();
    if (!token) throw new Error('Enter your RaftDB bearer token for this request.');
    workflowField('token').value = '';
    const response = await fetch(path, { method: 'POST', credentials: 'omit', cache: 'no-store', redirect: 'error',
      headers: { authorization: `Bearer ${token}`, 'content-type': 'application/json' }, body: JSON.stringify(body) });
    if (!response.ok) {
      const error = await response.json().catch(() => ({}));
      throw new Error(error.diagnostic || error.error || `RaftDB request failed (${response.status}).`);
    }
    return response.json();
  }

  function currentTaskIds() {
    return new Set(current ? workflowBindings.tasks(current).map(task => task.id) : []);
  }

  function refreshWorkflowTasks() {
    const picker = workflowField('task');
    const previous = picker.value;
    picker.replaceChildren(...(current ? workflowBindings.tasks(current) : []).map(task => option(task.id, `${task.label} · ${task.kind}`)));
    if (Array.from(picker.options).some(item => item.value === previous)) picker.value = previous;
    refreshWorkflowRules();
    control('workflow-bindings').hidden = !publishedOntology || !current;
  }

  function refreshWorkflowRules() {
    const rules = publishedOntology?.definition?.rules ?? [];
    workflowField('rule').replaceChildren(...rules.map(rule => option(rule.id, `${rule.name || rule.id} · ${rule.id}`)));
    const properties = publishedOntology?.definition?.properties ?? [];
    workflowField('property').replaceChildren(...properties.map(property => option(property.id,
      `${property.name || property.id} · ${property.class} · ${property.type}`)));
    workflowPropertyType();
    renderWorkflowMappings();
  }

  function workflowPropertyType() {
    const item = (publishedOntology?.definition?.properties ?? []).find(value => value.id === workflowField('property').value);
    workflowField('property-type').value = item?.type ?? '';
  }

  function activeTaskBinding() {
    return projectBindings?.tasks?.find(item => item.element === workflowField('task').value);
  }

  function renderWorkflowMappings() {
    const binding = activeTaskBinding();
    const list = workflowField('mapping-list');
    const rows = [];
    for (const direction of ['inputs', 'outputs']) for (const [name, mapping] of Object.entries(binding?.[direction] ?? {})) {
      const item = document.createElement('li');
      const label = document.createElement('span');
      label.textContent = `${direction}.${name} → ${mapping.property} (${mapping.type})`;
      const remove = document.createElement('button');
      remove.type = 'button';
      remove.textContent = 'Remove';
      remove.dataset.direction = direction;
      remove.dataset.mapping = name;
      item.append(label, ' ', remove);
      rows.push(item);
    }
    list.replaceChildren(...rows);
    workflowField('rule').value = binding?.rule ?? '';
  }

  function projectScope() {
    return { tenant: workflowField('tenant').value.trim(), catalog: workflowField('catalog').value.trim(),
      ontologyVersion: workflowField('ontology-version').value.trim(), definition: workflowField('definition').value.trim(),
      version: workflowField('version').value.trim() };
  }

  function validWorkflowScope(scope) {
    const id = /^[A-Za-z0-9][A-Za-z0-9_-]{0,47}$/;
    return id.test(scope.tenant) && id.test(scope.catalog) && id.test(scope.ontologyVersion) &&
      id.test(scope.definition) && id.test(scope.version);
  }

  async function base64File(blob) {
    const bytes = new Uint8Array(await blob.arrayBuffer());
    let binary = '';
    for (let offset = 0; offset < bytes.length; offset += 0x8000)
      binary += String.fromCharCode(...bytes.subarray(offset, Math.min(offset + 0x8000, bytes.length)));
    return btoa(binary);
  }

  function fromBase64(value) {
    const binary = atob(value);
    return Uint8Array.from(binary, char => char.charCodeAt(0));
  }

  async function projectFiles() {
    const files = {};
    for (const file of documents.values()) files[file.path] = await base64File(documentModel.exportFile(file));
    return files;
  }

  function canonicalToRaw(bindings) {
    if (!bindings) return null;
    return { ontology: { catalog: bindings.ontology.catalog, version: bindings.ontology.version },
      tasks: (bindings.tasks ?? []).map(task => ({ element: task.element, rule: task.rule,
        inputs: Object.fromEntries(Object.entries(task.inputs ?? {}).map(([key, value]) => [key, { ...value }])),
        outputs: Object.fromEntries(Object.entries(task.outputs ?? {}).map(([key, value]) => [key, { ...value }])) })) };
  }

  function status(message) {
    control('status').textContent = message;
  }

  function svg(name, attributes) {
    const node = document.createElementNS(svgNS, name);
    for (const [key, value] of Object.entries(attributes)) node.setAttribute(key, value);
    return node;
  }

  function option(value, text) {
    return new Option(text, value);
  }

  function labelOf(entry) {
    if (entry.model.localName === 'textAnnotation')
      return documentModel.child(entry.model, documentModel.MODEL, 'text')?.textContent ?? '';
    if (entry.model.localName === 'group') {
      const value = documentModel.resolve(entry.document, entry.model, documentModel.attribute(entry.model, 'categoryValueRef'));
      return documentModel.attribute(value, 'value');
    }
    if (entry.model.localName === 'conversationLink')
      return documentModel.attribute(entry.model, 'name') || conversations.linkLabel(entry.document, documents, entry.model);
    return documentModel.attribute(entry.model, 'name');
  }

  function expanded(entry) {
    return choreography.expanded(entry) || (authoring.isSubProcess(entry.model) &&
      ['true', '1'].includes(documentModel.attribute(entry.element, 'isExpanded')));
  }

  function textBounds(entry) {
    const explicit = documentModel.bounds(entry.labelBounds);
    if (explicit) return explicit;
    if (entry.kind === 'edge') {
      const points = entry.geometry.map(documentModel.point);
      const left = points[Math.floor((points.length - 1) / 2)];
      const right = points[Math.ceil((points.length - 1) / 2)];
      return { x: (left.x + right.x) / 2 - 60, y: (left.y + right.y) / 2 - 20, width: 120, height: 16 };
    }
    const box = documentModel.bounds(entry.geometry);
    if (choreography.isActivity(entry.model) && entry.bands?.length >= 2) {
      const gap = choreography.contentBounds(entry);
      return { x: box.x + 5, y: gap.y + 2, width: box.width - 10,
        height: choreography.expanded(entry) ? 20 : Math.max(12, gap.height - 4) };
    }
    if (['participant', 'lane'].includes(entry.model.localName)) {
      return horizontalPool(entry)
        ? { x: box.x, y: box.y, width: 30, height: box.height }
        : { x: box.x, y: box.y, width: box.width, height: 30 };
    }
    if (expanded(entry) || entry.model.localName === 'group')
      return { x: box.x + 5, y: box.y + 3, width: box.width - 10, height: 20 };
    if (authoring.isConversation(entry.model))
      return { x: box.x + box.width / 2 - 60, y: box.y + box.height + 5, width: 120, height: 18 };
    return entry.event || ['exclusiveGateway', 'parallelGateway', 'inclusiveGateway', 'eventBasedGateway', 'complexGateway', 'dataObjectReference',
      'dataStoreReference'].includes(entry.model.localName)
      ? { x: box.x + box.width / 2 - 60, y: box.y + box.height + 5, width: 120, height: 18 }
      : { x: box.x + 5, y: box.y + 5, width: box.width - 10, height: box.height - 10 };
  }

  function horizontalPool(entry) {
    return !['0', 'false'].includes(documentModel.attribute(entry.element, 'isHorizontal'));
  }

  function geometryFor(entry) {
    if (entry.kind === 'edge') return entry.geometry.map(documentModel.point);
    const { x, y, width, height } = documentModel.bounds(entry.geometry);
    return [{ x, y }, { x: x + width, y: y + height }];
  }

  function fit() {
    const points = entries.flatMap(entry => {
      const geometry = choreography.isActivity(entry.model) ? [...geometryFor(entry), ...choreography.decorations(entry)] : geometryFor(entry);
      if (!labelOf(entry)) return geometry;
      const { x, y, width, height } = textBounds(entry);
      return [...geometry, { x, y }, { x: x + width, y: y + height }];
    });
    const left = Math.min(...points.map(p => p.x)) - 24;
    const top = Math.min(...points.map(p => p.y)) - 24;
    const right = Math.max(...points.map(p => p.x)) + 24;
    const bottom = Math.max(...points.map(p => p.y)) + 24;
    canvas.setAttribute('viewBox', points.length ? `${left} ${top} ${right - left} ${bottom - top}` : '0 0 640 360');
  }

  function drawEvent(group, entry, box) {
    const { x, y, width, height } = box;
    const cx = x + width / 2;
    const cy = y + height / 2;
    const middle = !['startEvent', 'endEvent'].includes(entry.model.localName);
    const dashed = entry.event.nonInterrupting ? ' non-interrupting' : '';
    const style = entry.model.localName === 'endEvent' ? 'shape end-event' : `shape${dashed}`;
    group.append(svg('ellipse', { cx, cy, rx: width / 2, ry: height / 2, class: style }));
    if (middle) group.append(svg('ellipse', { cx, cy, rx: Math.max(1, width / 2 - 3),
      ry: Math.max(1, height / 2 - 3), class: `symbol${dashed}` }));
    const transform = `translate(${cx} ${cy}) scale(${Math.min(width, height) / 36})`;
    const outline = 'symbol event-trigger';
    const solid = entry.event.throwing ? 'filled-symbol event-trigger' : outline;
    switch (entry.event.trigger) {
      case 'message':
        group.append(svg('rect', { x: -9, y: -6, width: 18, height: 12, class: solid, transform }));
        group.append(svg('path', { d: 'M -9,-6 l 9,7 l 9,-7', class: entry.event.throwing ? 'white-symbol' : outline, transform }));
        break;
      case 'timer':
        group.append(svg('circle', { cx: 0, cy: 0, r: 9, class: outline, transform }));
        group.append(svg('path', { d: 'M 0,-6 v 6 l 5,2 M -7,0 h 2 M 7,0 h -2 M 0,7 v -2',
          class: outline, transform }));
        break;
      case 'signal':
        group.append(svg('path', { d: 'M 0,-9 L 9,7 H -9 Z', class: solid, transform }));
        break;
      case 'cancel':
        group.append(svg('path', { d: 'M -8,-5 L -5,-8 L 0,-3 L 5,-8 L 8,-5 L 3,0 L 8,5 L 5,8 L 0,3 L -5,8 L -8,5 L -3,0 Z',
          class: solid, transform }));
        break;
      case 'compensate':
        group.append(svg('path', { d: 'M -9,0 L 0,-7 V 7 Z M 0,0 L 9,-7 V 7 Z', class: solid, transform }));
        break;
      case 'terminate':
        group.append(svg('circle', { cx: 0, cy: 0, r: 9, class: 'filled-symbol event-trigger', transform }));
        break;
      case 'conditional':
        group.append(svg('path', { d: 'M -7,-9 h 14 v 18 h -14 Z M -4,-5 h 8 M -4,-1 h 8 M -4,3 h 8 M -4,7 h 8',
          class: outline, transform }));
        break;
      case 'link':
        group.append(svg('path', { d: 'M -9,-3 H 0 V -8 L 9,0 L 0,8 V 3 H -9 Z', class: solid, transform }));
        break;
      case 'multiple':
        group.append(svg('path', { d: 'M 0,-10 L 9,-3 L 6,8 H -6 L -9,-3 Z', class: outline, transform }));
        break;
      case 'error':
        group.append(svg('path', { d: 'M 0,-9 L -9,1 H -1 L -4,9 L 9,-3 H 1 Z', class: solid, transform }));
        break;
      case 'escalation':
        group.append(svg('path', { d: 'M 0,-9 L 8,8 L 0,4 L -8,8 Z', class: solid, transform }));
        break;
    }
  }

  function drawShape(group, entry, box) {
    if (choreography.isActivity(entry.model)) {
      choreography.draw(svg, group, entry, box);
      return;
    }
    const { x, y, width, height } = box;
    const cx = x + width / 2;
    const cy = y + height / 2;
    if (entry.event) {
      drawEvent(group, entry, box);
      return;
    }
    if (authoring.isConversation(entry.model)) {
      const shoulder = width * .22;
      const points = [
        [x + shoulder, y], [x + width - shoulder, y], [x + width, cy],
        [x + width - shoulder, y + height], [x + shoulder, y + height], [x, cy]
      ].map(point => point.join(',')).join(' ');
      group.append(svg('polygon', { points,
        class: entry.model.localName === 'callConversation' ? 'shape conversation call-conversation' : 'shape conversation' }));
      if (entry.model.localName === 'subConversation' || entry.model.localName === 'callConversation' &&
          conversations.called(entry.document, documents, entry.model)?.localName === 'collaboration') group.append(svg('path', {
        class: 'symbol conversation-marker', transform: `translate(${cx - 6},${y + height - 15})`,
        d: 'M 0,0 h 12 v 12 h -12 z M 2.5,6 h 7 M 6,2.5 v 7'
      }));
      return;
    }
    switch (entry.model.localName) {
      case 'exclusiveGateway':
      case 'parallelGateway':
      case 'inclusiveGateway':
      case 'eventBasedGateway':
      case 'complexGateway':
        group.append(svg('polygon', { points: `${cx},${y} ${x + width},${cy} ${cx},${y + height} ${x},${cy}`, class: 'shape' }));
        if (entry.model.localName === 'parallelGateway') {
          group.append(svg('path', { class: 'symbol', d: `M ${cx - 9},${cy} h 18 M ${cx},${cy - 9} v 18` }));
        } else if (entry.model.localName === 'inclusiveGateway') {
          group.append(svg('circle', { class: 'symbol', cx, cy, r: 10 }));
        } else if (entry.model.localName === 'eventBasedGateway') {
          group.append(svg('circle', { class: 'symbol', cx, cy, r: 12 }));
          if (!['true', '1'].includes(documentModel.attribute(entry.model, 'instantiate')))
            group.append(svg('circle', { class: 'symbol', cx, cy, r: 10 }));
          const parallel = documentModel.attribute(entry.model, 'eventGatewayType') === 'Parallel';
          group.append(svg('path', { class: 'symbol', transform: `translate(${cx},${cy})`,
            d: parallel ? 'M -5,0 h 10 m -5,-5 v 10' : 'M 0,-7 l 6.7,5 l -2.6,7.8 h -8.2 l -2.6,-7.8 z' }));
        } else if (entry.model.localName === 'complexGateway') {
          group.append(svg('path', { class: 'symbol', d: `M ${cx - 9},${cy} h 18 M ${cx},${cy - 9} v 18
            M ${cx - 6},${cy - 6} l 12,12 M ${cx + 6},${cy - 6} l -12,12` }));
        } else if (['true', '1'].includes(documentModel.attribute(entry.element, 'isMarkerVisible'))) {
          group.append(svg('path', { class: 'symbol',
            d: `M ${cx - 6},${cy - 6} l 12,12 m 0,-12 l -12,12` }));
        }
        return;
      case 'participant':
      case 'lane': {
        const lane = entry.model.localName === 'lane';
        group.append(svg('rect', { ...box, class: lane ? 'shape lane' : 'shape pool' }));
        if (lane || documentModel.attribute(entry.model, 'processRef')) {
          group.append(svg('path', { class: 'symbol', d: horizontalPool(entry)
            ? `M ${x + 30},${y} v ${height}` : `M ${x},${y + 30} h ${width}` }));
        }
        return;
      }
      case 'textAnnotation':
        group.append(svg('path', { class: 'shape annotation',
          d: `M ${x + 12},${y} h -12 v ${height} h 12` }), svg('rect', {
          ...box, fill: 'transparent', class: 'annotation-hit'
        }));
        return;
      case 'group':
        group.append(svg('rect', { ...box, rx: 12, class: 'shape group-shape' }));
        return;
      case 'dataObjectReference':
        group.append(svg('path', { class: 'shape data-object', d: `M ${x},${y} h ${width - 11} l 11,11
          v ${height - 11} h ${-width} z M ${x + width - 11},${y} v 11 h 11` }));
        return;
      case 'dataStoreReference': {
        const rx = width / 2;
        const ry = height / 7;
        group.append(svg('path', { class: 'shape data-store', d: `M ${x},${y + ry} a ${rx},${ry} 0 0 1 ${width},0
          v ${height - 2 * ry} a ${rx},${ry} 0 0 1 ${-width},0 z M ${x},${y + ry} a ${rx},${ry} 0 0 0 ${width},0
          M ${x},${y + 1.65 * ry} a ${rx},${ry} 0 0 0 ${width},0 M ${x},${y + 2.3 * ry} a ${rx},${ry} 0 0 0 ${width},0` }));
        return;
      }
      default:
        const style = [
          'shape', expanded(entry) ? 'subprocess' : '', entry.model.localName === 'callActivity' ? 'call-activity' : '',
          authoring.isEventSubProcess(entry.model) ? 'event-subprocess' : ''
        ].filter(Boolean).join(' ');
        group.append(svg('rect', { ...box, rx: 9, class: style }));
    }
    if (entry.model.localName === 'transaction') group.append(svg('rect', { x: x + 3, y: y + 3,
      width: Math.max(1, width - 6), height: Math.max(1, height - 6), rx: 7, class: 'symbol transaction-outline' }));
    if (entry.model.localName === 'userTask') {
      group.append(svg('path', { class: 'symbol', transform: `translate(${x + 8},${y + 6})`,
        d: 'M 7,5 a 3,3 0 1 0 0,-6 a 3,3 0 1 0 0,6 M 1,16 v -4 a 6,6 0 0 1 12,0 v 4 z M 4,16 v -4 M 10,16 v -4' }));
    } else if (entry.model.localName === 'serviceTask') {
      group.append(svg('path', { class: 'symbol', transform: `translate(${x + 8},${y + 7})`,
        d: 'M 6,0 l 2,0 l .6,2 l 1.5,.9 l 2,-.4 l 1,1.8 l -1.4,1.5 v 1.8 l 1.4,1.5 l -1,1.8 l -2,-.4 l -1.5,.9 l -.6,2 h -2 l -.6,-2 l -1.5,-.9 l -2,.4 l -1,-1.8 l 1.4,-1.5 v -1.8 l -1.4,-1.5 l 1,-1.8 l 2,.4 l 1.5,-.9 z M 7,4 a 2.5,2.5 0 1 0 0,5 a 2.5,2.5 0 1 0 0,-5' }));
    } else if (['sendTask', 'receiveTask'].includes(entry.model.localName)) {
      const sending = entry.model.localName === 'sendTask';
      group.append(svg('rect', { x: x + 8, y: y + 8, width: 16, height: 11,
        class: sending ? 'filled-symbol' : 'symbol' }));
      group.append(svg('path', { class: sending ? 'white-symbol' : 'symbol',
        d: `M ${x + 8},${y + 8} l 8,5 l 8,-5` }));
    } else if (entry.model.localName === 'manualTask') {
      group.append(svg('path', { class: 'symbol', transform: `translate(${x + 8},${y + 7})`,
        d: 'M 0,10 L 4,9 V 3 Q 4,0 6,1 V 7 L 7,2 Q 8,0 9,2 V 8 L 10,3 Q 11,2 12,4 V 9 L 13,6 Q 14,5 15,7 L 14,12 Q 13,16 7,16 Z' }));
    } else if (entry.model.localName === 'scriptTask') {
      group.append(svg('path', { class: 'symbol', transform: `translate(${x + 8},${y + 7})`,
        d: 'M 2,1 H 14 Q 17,3 14,5 H 12 V 14 Q 12,17 9,17 H 0 Q 3,15 3,13 V 3 Q 1,4 0,2 Z M 5,6 H 10 M 5,9 H 10 M 5,12 H 10' }));
    } else if (entry.model.localName === 'businessRuleTask') {
      group.append(svg('path', { class: 'symbol', transform: `translate(${x + 8},${y + 7})`,
        d: 'M 0,0 H 17 V 14 H 0 Z M 0,4 H 17 M 0,9 H 17 M 6,4 V 14' }));
    }
    const collapsed = entry.model.localName === 'callActivity' || (authoring.isSubProcess(entry.model) && !expanded(entry));
    const loop = authoring.loopType(entry.model);
    const markers = [];
    if (collapsed) markers.push({ style: 'expand-marker', width: 12, path: 'M 0,0 h 12 v 12 h -12 z M 2.5,6 h 7 M 6,2.5 v 7' });
    if (loop !== 'none') {
      const marker = {
        standard: 'M 3,9 a 5,5 0 1 1 5,1 M 4,6 l -1,3 l -4,-.5',
        parallel: 'M 2,0 v 11 M 6,0 v 11 M 10,0 v 11',
        sequential: 'M 0,2 h 11 M 0,6 h 11 M 0,10 h 11'
      };
      markers.push({ style: `loop-marker ${loop}`, width: 12, path: marker[loop] });
    }
    if (entry.model.localName === 'adHocSubProcess')
      markers.push({ style: 'ad-hoc-marker', width: 14, path: 'M 0,8 C 4,0 7,16 14,8' });
    if (authoring.isCompensationActivity(entry.model))
      markers.push({ style: 'compensation-marker', width: 16, path: 'M 0,6 L 8,1 V 11 Z M 8,6 L 16,1 V 11 Z' });
    let markerX = cx - (markers.reduce((total, marker) => total + marker.width, 0) + (markers.length - 1) * 4) / 2;
    for (const marker of markers) {
      group.append(svg('path', { class: `symbol ${marker.style}`, transform: `translate(${markerX},${y + height - 16})`,
        d: marker.path }));
      markerX += marker.width + 4;
    }
  }

  function drawFlowMarker(group, entry, points) {
    if (entry.model.localName !== 'sequenceFlow') return;
    const { type } = authoring.sequenceProperties(entry);
    if (type !== 'default' && (type !== 'conditional' || !authoring.isActivity(entry.source))) return;
    const [start, next] = points;
    const angle = Math.atan2(next.y - start.y, next.x - start.x) * 180 / Math.PI;
    group.append(svg('path', { class: `flow-marker ${type}`,
      transform: `translate(${start.x},${start.y}) rotate(${angle})`,
      d: type === 'default' ? 'M 11,-7 l -5,14' : 'M 0,0 L 6,-4 L 12,0 L 6,4 Z' }));
  }

  function drawLabel(group, entry, dx = 0, dy = 0) {
    const text = labelOf(entry);
    if (!text) return;
    const { x, y, width, height } = textBounds(entry);
    const cx = x + dx + width / 2;
    const cy = y + dy + height / 2;
    const label = svg('text', { x: cx, y: cy,
      'text-anchor': 'middle', 'dominant-baseline': 'central', class: 'label' });
    if (['participant', 'lane'].includes(entry.model.localName) && horizontalPool(entry) && !documentModel.bounds(entry.labelBounds))
      label.setAttribute('transform', `rotate(-90 ${cx} ${cy})`);
    const lines = text.split(/\r?\n/);
    if (lines.length === 1) label.textContent = text;
    else for (let i = 0; i < lines.length; i += 1) {
      const line = svg('tspan', { x: cx, y: cy + (i - (lines.length - 1) / 2) * 15 });
      line.textContent = lines[i];
      label.append(line);
    }
    group.append(label);
  }

  function render() {
    const order = entries.map((entry, index) => ({ entry, index }));
    const layer = entry => ['participant', 'lane', 'group'].includes(entry.model.localName) || expanded(entry)
      ? 0 : entry.kind === 'edge' ? 1 : 2;
    const area = entry => {
      const box = documentModel.bounds(entry.geometry);
      return box.width * box.height;
    };
    order.sort((a, b) => layer(a.entry) - layer(b.entry) ||
      (layer(a.entry) === 0 ? area(b.entry) - area(a.entry) : 0));
    const groups = order.map(({ entry, index }) => {
      const active = index === selection;
      const group = svg('g', { 'data-entry': index, 'data-bpmn-id': entry.id, class: active ? 'selected' : '',
        role: 'button', tabindex: '0', 'aria-label': `${labelOf(entry) || entry.id} (${entry.model.localName})` });
      const offset = drag?.index === index && drag.waypoint === undefined ? drag.offset : { x: 0, y: 0 };
      if (entry.kind === 'shape') {
        const box = documentModel.bounds(entry.geometry);
        drawShape(group, entry, { ...box, x: box.x + offset.x, y: box.y + offset.y });
      } else {
        const points = geometryFor(entry);
        if (drag?.index === index && drag.waypoint !== undefined) points[drag.waypoint] = drag.position;
        const line = points.map(p => `${p.x},${p.y}`).join(' ');
        let style = 'edge';
        if (entry.model.localName === 'messageFlow') style += ' message-flow';
        else if (entry.model.localName === 'conversationLink') style += ' conversation-link';
        else if (documentModel.isDataAssociation(entry.model)) style += ' association one-way data-association';
        else if (entry.model.localName === 'association') {
          const direction = documentModel.attribute(entry.model, 'associationDirection');
          style += direction === 'One' ? ' association one-way' : direction === 'Both' ? ' association two-way' : ' association';
        }
        group.append(svg('polyline', { points: line, class: style }), svg('polyline', { points: line, class: 'edge-hit' }));
        if (entry.model.localName === 'conversationLink')
          group.append(svg('polyline', { points: line, class: 'conversation-link-center' }));
        drawFlowMarker(group, entry, points);
        if (active) {
          for (let i = 1; i < points.length - 1; i += 1)
            group.append(svg('circle', { 'data-waypoint': i, cx: points[i].x, cy: points[i].y, r: 5, class: 'waypoint-handle' }));
        }
      }
      drawLabel(group, entry, offset.x, offset.y);
      return group;
    });
    drawing.replaceChildren(...groups);
  }

  function fillBounds(prefix, value) {
    for (const name of boundsKeys) field(`${prefix}-${name}`).value = value[name];
  }

  function readBounds(prefix) {
    const value = Object.fromEntries(boundsKeys.map(name => [name, field(`${prefix}-${name}`).valueAsNumber]));
    if (!Object.values(value).every(Number.isFinite) || value.width <= 0 || value.height <= 0)
      throw new Error('Enter finite coordinates and positive bounds.');
    return value;
  }

  function inputForPoint(name, value, axis) {
    const label = document.createElement('label');
    const input = document.createElement('input');
    input.type = 'number';
    input.step = 'any';
    input.value = value;
    input.dataset.axis = axis;
    label.append(name, input);
    return label;
  }

  function readWaypoints() {
    return Array.from(control('waypoints').children, row => ({
      x: row.querySelector('[data-axis=x]').valueAsNumber,
      y: row.querySelector('[data-axis=y]').valueAsNumber,
      original: row.dataset.original === undefined ? undefined : Number(row.dataset.original)
    }));
  }

  function fillWaypoints(points) {
    control('waypoints').replaceChildren(...points.map((point, index) => {
      const row = document.createElement('div');
      row.className = 'waypoint coordinates';
      if (point.original !== undefined) row.dataset.original = point.original;
      row.append(inputForPoint(`Point ${index + 1} X`, point.x, 'x'), inputForPoint(`Point ${index + 1} Y`, point.y, 'y'));
      if (index > 0 && index < points.length - 1) {
        const remove = document.createElement('button');
        remove.type = 'button';
        remove.textContent = `Remove point ${index + 1}`;
        remove.addEventListener('click', () => {
          const next = readWaypoints();
          next.splice(index, 1);
          fillWaypoints(next);
        });
        row.append(remove);
      }
      return row;
    }));
  }

  function select(index, draw = true) {
    selection = index;
    elementPicker.value = String(index);
    const entry = entries[index];
    form.hidden = !entry;
    control('empty').hidden = !!entry;
    if (entry) {
      const annotation = entry.model.localName === 'textAnnotation';
      control('name-field').hidden = annotation || documentModel.isDataAssociation(entry.model);
      control('annotation-field').hidden = !annotation;
      field('annotation').value = annotation ? labelOf(entry) : '';
      field('label').value = labelOf(entry);
      control('choreography-fields').hidden = !choreography.isTask(entry.model);
      if (choreography.isTask(entry.model)) choreographyFields(entry);
      const callChoreography = choreography.isCall(entry.model);
      control('subprocess-fields').hidden = !authoring.isSubProcess(entry.model);
      if (authoring.isSubProcess(entry.model))
        field('subprocess-expanded').checked = ['true', '1'].includes(documentModel.attribute(entry.element, 'isExpanded'));
      control('subchoreography-fields').hidden = !callChoreography && !choreography.isSub(entry.model);
      control('call-choreography-fields').hidden = !callChoreography;
      control('subchoreography-expand').hidden = callChoreography;
      control('subchoreography-legend').textContent = callChoreography ? 'Call choreography participants' : 'Sub-choreography participants';
      if (!control('subchoreography-fields').hidden) subChoreographyFields(entry);
      if (callChoreography) fillCallChoreography(entry);
      control('shape-fields').hidden = entry.kind !== 'shape';
      control('route-fields').hidden = entry.kind !== 'edge';
      if (entry.kind === 'shape') fillBounds('shape', documentModel.bounds(entry.geometry));
      else fillWaypoints(entry.geometry.map((node, original) => ({ ...documentModel.point(node), original })));
      useLabelBounds.checked = !!documentModel.bounds(entry.labelBounds);
      control('label-fields').hidden = !useLabelBounds.checked;
      fillBounds('label', textBounds(entry));
      const pool = entry.model.localName === 'participant' && entry.model.parentElement.localName !== 'globalConversation';
      control('process-link').hidden = !pool;
      const oriented = ['participant', 'lane'].includes(entry.model.localName);
      control('orientation').hidden = !oriented;
      field('orientation').value = String(horizontalPool(entry));
      const lanes = authoring.laneChoices(entries, entry);
      const selectedLanes = authoring.selectedLanes(lanes, entry);
      control('lane-membership').hidden = !lanes.length;
      field('lane-membership').replaceChildren(...lanes.map(lane =>
        new Option(labelOf(lane) || lane.id, lane.id, false, selectedLanes.includes(lane.id))));
      if (pool) {
        const processes = authoring.availableProcesses(current, entry.model);
        const previous = authoring.participantProcess(current, entry.model);
        field('process').replaceChildren(option('', 'Black box'), option('?new', 'Create a process'),
          ...processes.map(process => option(documentModel.attribute(process, 'id'),
            documentModel.attribute(process, 'name') || documentModel.attribute(process, 'id'))));
        field('process').value = documentModel.attribute(previous, 'id');
      }
      control('call-link').hidden = entry.model.localName !== 'callActivity';
      field('called-element').value = documentModel.attribute(entry.model, 'calledElement');
      const callConversation = entry.model.localName === 'callConversation';
      control('call-conversation').hidden = !callConversation;
      field('called-collaboration').value = documentModel.attribute(entry.model, 'calledCollaborationRef');
      const conversation = authoring.isConversation(entry.model) && !callConversation;
      control('conversation-messages').hidden = !conversation;
      if (conversation) {
        const selected = authoring.selectedConversationMessages(current, entry.model);
        field('conversation-messages').replaceChildren(...authoring.availableConversationMessages(current, entry.model).map(flow => {
          const id = documentModel.attribute(flow, 'id');
          return new Option(documentModel.attribute(flow, 'name') || id, id, false, selected.includes(flow));
        }));
      }
      refreshConversationFields(entry, callConversation, conversation);
      const object = documentModel.resolve(current, entry.model, documentModel.attribute(entry.model, 'dataObjectRef'));
      control('object-name').hidden = object?.localName !== 'dataObject';
      field('object-name').value = documentModel.attribute(object, 'name');
      const store = entry.model.localName === 'dataStoreReference';
      const typed = object?.localName === 'dataObject' ? object : store ? entry.model : null;
      control('schema-type').hidden = !typed;
      field('schema-type').value = typed ? documentModel.attribute(executable.typeTarget(current, documents, typed), 'structureRef') : '';
      const service = entry.model.localName === 'serviceTask';
      control('service-operation').hidden = !service;
      field('service-operation').value = service ? documentModel.attribute(entry.model, 'operationRef') : '';
      refreshServiceBinding();
      const bindings = service ? executable.availableWsdlOperations(documents) : [];
      control('wsdl-operation').hidden = !bindings.length;
      if (service) field('wsdl-operation').replaceChildren(option('', 'Keep BPMN operation'),
        ...bindings.map(binding => option(binding.key, binding.label)));
      const dataAssociation = documentModel.isDataAssociation(entry.model);
      control('xpath-fields').hidden = !dataAssociation;
      if (dataAssociation) {
        const mapping = executable.mapping(entry.model);
        field('xpath-transformation').value = mapping.transformation;
        drawAssignmentRows(mapping.rows);
      }
      control('store-link').hidden = !store;
      if (store) {
        const currentRef = documentModel.attribute(entry.model, 'dataStoreRef');
        const choices = authoring.dataStoreChoices(current, documents, entry.model).map(choice => option(choice.value, choice.label));
        if (currentRef && !choices.some(choice => choice.value === currentRef)) choices.push(option(currentRef, currentRef));
        field('store').replaceChildren(option('', 'Unlinked data store'), option('?new', 'Create a data store'), ...choices);
        field('store').value = currentRef;
      }
      const message = entry.model.localName === 'messageFlow';
      control('message-link').hidden = !message;
      control('message-name').hidden = true;
      if (message) {
        const currentRef = documentModel.attribute(entry.model, 'messageRef');
        const options = authoring.messages(current).map(node => {
          const id = documentModel.attribute(node, 'id');
          return option(id, `${documentModel.attribute(node, 'name') || id} (${id})`);
        });
        if (currentRef && !options.some(choice => choice.value === currentRef)) options.push(option(currentRef, currentRef));
        field('message').replaceChildren(option('', 'No message definition'), option('?new', 'Create a message'), ...options);
        field('message').value = currentRef;
        refreshMessageName();
      }
      control('association-direction').hidden = entry.model.localName !== 'association';
      field('association-direction').value = documentModel.attribute(entry.model, 'associationDirection') || 'None';
      const sequence = entry.model.localName === 'sequenceFlow';
      const sequenceProperties = sequence ? authoring.sequenceProperties(entry) : null;
      control('sequence-kind').hidden = !sequence;
      control('condition').hidden = sequenceProperties?.type !== 'conditional';
      field('sequence-kind').value = sequenceProperties?.type ?? 'unconditional';
      field('condition').value = sequenceProperties?.expression ?? '';
      control('compensation').hidden = !authoring.isActivity(entry.model);
      field('compensation').checked = authoring.isCompensationActivity(entry.model);
      control('loop-kind').hidden = !authoring.isActivity(entry.model);
      field('loop-kind').value = authoring.loopType(entry.model);
      const expressions = executable.loopExpressions(entry.model);
      field('loop-condition').value = expressions.condition;
      field('loop-cardinality').value = expressions.cardinality;
      field('loop-completion').value = expressions.completion;
      refreshLoopFields();
      control('task-implementation').hidden = !implementationTasks.has(entry.model.localName);
      field('task-implementation').value = documentModel.attribute(entry.model, 'implementation');
      control('script-task').hidden = entry.model.localName !== 'scriptTask';
      field('script-format').value = documentModel.attribute(entry.model, 'scriptFormat');
      field('script-body').value = documentModel.child(entry.model, documentModel.MODEL, 'script')?.textContent ?? '';
      control('complex-activation').hidden = entry.model.localName !== 'complexGateway';
      field('complex-activation').value = documentModel.child(entry.model, documentModel.MODEL, 'activationCondition')?.textContent ?? '';
      control('ad-hoc').hidden = entry.model.localName !== 'adHocSubProcess';
      field('ad-hoc-ordering').value = documentModel.attribute(entry.model, 'ordering') || 'Parallel';
      field('ad-hoc-completion').value = documentModel.child(entry.model, documentModel.MODEL, 'completionCondition')?.textContent ?? '';
      control('transaction-method').hidden = entry.model.localName !== 'transaction';
      field('transaction-method').value = documentModel.attribute(entry.model, 'method');
      const eventGateway = entry.model.localName === 'eventBasedGateway';
      control('event-gateway-type').hidden = !eventGateway;
      control('gateway-direction').hidden = !entry.model.localName.endsWith('Gateway');
      field('gateway-direction').value = documentModel.attribute(entry.model, 'gatewayDirection') || 'Unspecified';
      control('exclusive-marker').hidden = entry.model.localName !== 'exclusiveGateway';
      field('exclusive-marker').checked = ['true', '1'].includes(documentModel.attribute(entry.element, 'isMarkerVisible'));
      control('gateway-instantiation').hidden = !eventGateway;
      field('event-gateway-type').value = documentModel.attribute(entry.model, 'eventGatewayType') || 'Exclusive';
      field('gateway-instantiation').checked = ['true', '1'].includes(documentModel.attribute(entry.model, 'instantiate'));
      const eventProperties = events.editorProperties(current, entry.model, documents);
      control('trigger-timer-kind').hidden = eventProperties.trigger !== 'timer';
      control('trigger-link').hidden = eventProperties.trigger !== 'link';
      control('trigger-reference').hidden = !['message', 'signal', 'error', 'escalation'].includes(eventProperties.trigger);
      field('trigger-timer-kind').value = eventProperties.trigger === 'timer' ? eventProperties.expressionType : '';
      field('trigger-expression').value = eventProperties.expression ?? '';
      control('trigger-expression').hidden = eventProperties.trigger !== 'conditional' && !eventProperties.expressionType;
      field('trigger-reference').value = eventProperties.ref ?? '';
      field('trigger-link').value = eventProperties.linkName ?? '';
      control('multiple-start').hidden = !eventProperties.multiple;
      if (eventProperties.multiple) showMultipleStart(eventProperties.multiple);
      field('documentation').value = documentModel.child(entry.model, documentModel.MODEL, 'documentation')?.textContent ?? '';
    }
    if (draw) render();
  }

  function choreographyFields(entry) {
    const config = choreography.fields(entry);
    for (const side of ['top', 'bottom']) {
      const select = field(`choreography-${side}`);
      select.replaceChildren(option('', 'Choose a participant'), ...config.participants.map(participant => {
        const id = documentModel.attribute(participant, 'id');
        return option(id, documentModel.attribute(participant, 'name') || id);
      }), ...(config.newAllowed ? [option('@new', 'Create a participant')] : []));
      select.value = documentModel.attribute(config[side], 'id');
      field(`choreography-${side}-name`).value =
        documentModel.attribute(config[side], 'name') || documentModel.attribute(config[side], 'id');
      fillBandMultiplicity(side, config[side]);
    }
    field('choreography-initiator').value = config.initiating === config.bottom ? 'bottom' : 'top';
    field('choreography-request').value = config.request;
    field('choreography-request-visible').checked = config.requestVisible;
    field('choreography-reply').value = config.response;
    field('choreography-reply-present').checked = config.responsePresent;
    field('choreography-reply-visible').checked = config.responseVisible;
    field('choreography-loop').value = config.loop;
  }

  function fillBandMultiplicity(side, participant) {
    const cardinality = choreography.multiplicity(participant);
    for (const [key, value] of Object.entries(cardinality)) field(`choreography-${side}-${key}`).value = value;
  }

  function readMultipleStart() {
    const type = field('multiple-start-type').value;
    const rows = [...control('multiple-start-rows').children].map(row => ({
      mode: row.dataset.mode ?? 'inline',
      sourceKind: row.dataset.sourceKind || null,
      source: row.dataset.source === undefined ? undefined : Number(row.dataset.source),
      kind: row.querySelector('[data-role="timer-kind"]')?.value ?? '',
      value: row.querySelector('input').value
    }));
    return { type, rows };
  }

  function showMultipleStart(values) {
    field('multiple-start-type').value = values.type;
    const timers = values.type === 'timer';
    control('multiple-start-rows').replaceChildren(...values.rows.map((item, index) => {
      const row = document.createElement('div');
      row.className = 'choreography-member';
      const mode = item.mode ?? (values.reference ? 'reference' : 'inline');
      row.dataset.mode = mode;
      if (item.source !== undefined) row.dataset.source = item.source;
      if (item.sourceKind) row.dataset.sourceKind = item.sourceKind;

      const storageLabel = document.createElement('label');
      storageLabel.textContent = `Alternative ${index + 1} storage`;
      const storage = document.createElement('select');
      storage.dataset.role = 'storage';
      storage.append(option('inline', 'Inline definition'), option('reference', 'Shared definition'));
      storage.value = mode;
      storage.addEventListener('change', () => {
        const current = readMultipleStart();
        current.rows[index].mode = storage.value;
        current.rows[index].kind = '';
        current.rows[index].value = '';
        showMultipleStart(current);
      });
      storageLabel.append(storage);
      row.append(storageLabel);

      if (timers && mode === 'inline') {
        const label = document.createElement('label');
        label.textContent = `Timer ${index + 1} kind`;
        const select = document.createElement('select');
        select.dataset.role = 'timer-kind';
        select.append(option('', 'Unspecified'), option('timeDate', 'Date'), option('timeDuration', 'Duration'), option('timeCycle', 'Cycle'));
        select.value = item.kind;
        label.append(select);
        row.append(label);
      }
      const label = document.createElement('label');
      label.textContent = mode === 'reference' ? `${timers ? 'Timer' : 'Signal'} event definition ${index + 1} reference`
        : timers ? `Timer ${index + 1} expression` : `Signal ${index + 1} reference`;
      const input = document.createElement('input');
      input.value = item.value;
      label.append(input);
      const remove = document.createElement('button');
      remove.type = 'button';
      remove.textContent = 'Remove alternative';
      remove.disabled = values.rows.length <= 2;
      remove.addEventListener('click', () => {
        const current = readMultipleStart();
        current.rows.splice(index, 1);
        showMultipleStart(current);
      });
      row.append(label, remove);
      return row;
    }));
  }

  function readChoreography() {
    return { top: field('choreography-top').value, bottom: field('choreography-bottom').value,
      topName: field('choreography-top-name').value, bottomName: field('choreography-bottom-name').value,
      multiplicity: Object.fromEntries(['top', 'bottom'].map(side => [side, {
        minimum: field(`choreography-${side}-minimum`).value, maximum: field(`choreography-${side}-maximum`).value
      }])),
      initiating: field('choreography-initiator').value, request: field('choreography-request').value,
      requestVisible: field('choreography-request-visible').checked, response: field('choreography-reply').value,
      responsePresent: field('choreography-reply-present').checked,
      responseVisible: field('choreography-reply-visible').checked, loop: field('choreography-loop').value };
  }

  function readSubChoreography() {
    const rows = [...control('subchoreography-members').children];
    return { members: rows.map(row => ({ id: row.querySelector('select').value, name: row.querySelector('input[type="text"]').value,
      multiplicity: { minimum: row.querySelector('[data-multiplicity="minimum"]').value,
        maximum: row.querySelector('[data-multiplicity="maximum"]').value } })),
      initiator: rows.findIndex(row => row.querySelector('input[type="radio"]').checked),
      loop: field('subchoreography-loop').value, expanded: field('subchoreography-expanded').checked };
  }

  function subChoreographyFields(entry, values) {
    const config = choreography.subFields(entry);
    const data = values ?? config;
    control('subchoreography-members').replaceChildren(...data.members.map((member, index) => {
      const row = document.createElement('div');
      row.className = 'choreography-member';
      const chooseLabel = document.createElement('label');
      chooseLabel.textContent = `Participant ${index + 1}`;
      const choose = document.createElement('select');
      choose.append(option('', 'Choose a participant'), ...config.available.map(participant => {
        const id = documentModel.attribute(participant, 'id');
        return option(id, documentModel.attribute(participant, 'name') || id);
      }));
      if (config.newAllowed) choose.append(option('@new', 'Create a participant'));
      choose.value = member.id;
      chooseLabel.append(choose);
      const nameLabel = document.createElement('label');
      nameLabel.textContent = 'Participant name';
      const name = document.createElement('input');
      name.type = 'text';
      name.maxLength = 1024;
      name.value = member.name;
      nameLabel.append(name);
      const multiplicity = document.createElement('details');
      const summary = document.createElement('summary');
      summary.textContent = 'Participant multiplicity';
      multiplicity.append(summary);
      const limits = Object.entries(member.multiplicity ?? choreography.multiplicity(current.index.get(member.id))).map(([key, value]) => {
        const label = document.createElement('label');
        label.textContent = key === 'minimum' ? 'Minimum' : 'Maximum (blank for no limit)';
        const input = document.createElement('input');
        input.inputMode = 'numeric';
        input.maxLength = 11;
        input.dataset.multiplicity = key;
        input.value = value;
        label.append(input);
        multiplicity.append(label);
        return input;
      });
      choose.addEventListener('change', () => {
        const participant = current.index.get(choose.value);
        name.value = documentModel.attribute(participant, 'name') || documentModel.attribute(participant, 'id');
        const cardinality = choreography.multiplicity(participant);
        for (const limit of limits) limit.value = cardinality[limit.dataset.multiplicity];
        if (choreography.isCall(entry.model)) callChoreographyFields(entry, readCallChoreography());
      });
      name.addEventListener('change', () => {
        if (choreography.isCall(entry.model)) callChoreographyFields(entry, readCallChoreography());
      });
      const initiatingLabel = document.createElement('label');
      initiatingLabel.className = 'toggle';
      const initiating = document.createElement('input');
      initiating.type = 'radio';
      initiating.name = 'subchoreography-initiator';
      initiating.checked = data.initiator === index;
      initiatingLabel.append(initiating, ' Initiating participant');
      const remove = document.createElement('button');
      remove.type = 'button';
      remove.textContent = 'Remove band';
      remove.disabled = data.members.length <= 2;
      remove.addEventListener('click', () => {
        const remaining = readSubChoreography();
        const call = choreography.isCall(entry.model) && readCallChoreography();
        remaining.members.splice(index, 1);
        if (remaining.initiator === index) remaining.initiator = 0;
        else if (remaining.initiator > index) remaining.initiator -= 1;
        subChoreographyFields(entry, remaining);
        if (call) {
          call.mappings = call.mappings.filter(([, outer]) => outer !== index).map(([inner, outer]) => [inner, outer > index ? outer - 1 : outer]);
          callChoreographyFields(entry, call);
        }
      });
      row.append(chooseLabel, nameLabel, multiplicity, initiatingLabel, remove);
      return row;
    }));
    field('subchoreography-loop').value = data.loop;
    field('subchoreography-expanded').checked = values ? data.expanded : choreography.expanded(entry);
  }

  function readCallChoreography() {
    const reference = field('called-choreography').value;
    const options = control('call-choreography-mappings').querySelectorAll('select');
    return { reference, mappings: [...options].filter(select => select.value !== '').map(select => [select.dataset.inner, Number(select.value)]),
      expanded: control('call-choreography-expand').hidden ? null : field('call-choreography-expand').checked,
      editGlobal: reference === '@new' || field('edit-global-choreography').checked,
      title: field('global-choreography-title').value, request: field('global-choreography-request').value,
      response: field('global-choreography-response').value, showRequest: field('call-choreography-request').checked,
      showResponse: field('call-choreography-response').checked };
  }

  function fillCallChoreography(entry) {
    const select = field('called-choreography');
    select.replaceChildren(option('', 'Choose a choreography'), option('@new', 'Create reusable choreography task'),
      ...choreography.callTargetChoices(entry).map(([reference, label]) => option(reference, label)));
    const reference = documentModel.attribute(entry.model, 'calledChoreographyRef');
    if (reference && ![...select.options].some(option => option.value === reference)) select.append(option(reference, reference));
    select.value = reference;
    callChoreographyFields(entry);
  }

  function callChoreographyFields(entry, values) {
    const reference = field('called-choreography').value;
    const roster = readSubChoreography();
    const config = choreography.callFields(entry, reference, roster);
    const creating = reference === '@new';
    const links = new Map(values?.mappings ?? config.mappings.map(inner => [inner.id, inner.outer]));
    control('call-choreography-mappings').replaceChildren(...config.mappings.map(inner => {
      const label = document.createElement('label');
      label.textContent = `Caller participant for ${inner.name}`;
      const select = document.createElement('select');
      select.dataset.inner = inner.id;
      select.append(option('', 'Unmapped'), ...roster.members.map((member, index) => option(index, member.name || `Participant ${index + 1}`)));
      const outer = links.get(inner.id);
      select.value = outer >= 0 ? String(outer) : '';
      label.append(select);
      return label;
    }));
    const edit = Boolean(config.editableGlobal && values?.editGlobal);
    control('edit-global-choreography').hidden = !config.editableGlobal;
    control('call-choreography-expand').hidden = !config.sameDocumentChoreography;
    field('call-choreography-expand').checked = config.sameDocumentChoreography &&
      (values?.expanded ?? ((reference === documentModel.attribute(entry.model, 'calledChoreographyRef')) && choreography.expanded(entry)));
    field('edit-global-choreography').checked = edit;
    control('global-choreography-fields').hidden = !creating && !edit;
    field('global-choreography-title').value = values?.title ?? documentModel.attribute(config.target, 'name');
    field('global-choreography-request').value = values?.request ?? (creating ? 'Request' : config.request);
    field('global-choreography-response').value = values?.response ?? config.response;
    control('call-choreography-messages').hidden = !creating && !choreography.isGlobal(config.target);
    const visibility = initiator => (entry.bands ?? []).some(band =>
      (documentModel.attribute(band.model, 'id') === roster.members[roster.initiator]?.id) === initiator &&
      ['true', '1'].includes(documentModel.attribute(band.element, 'isMessageVisible')));
    field('call-choreography-request').checked = values?.showRequest ?? (creating || visibility(true));
    field('call-choreography-response').checked = values?.showResponse ?? visibility(false);
  }

  function listElements() {
    elementPicker.replaceChildren(option(-1, 'Select an element'), ...entries.map((entry, index) =>
      option(index, `${labelOf(entry) || entry.id} (${entry.model.localName})`)));
    elementPicker.disabled = !entries.length;
  }

  function authoringControls() {
    fillCollaborationChoreographies();
    const diagramIndex = Number(diagramPicker.value);
    const palette = authoring.palette(current, diagramIndex, entries);
    const previousKind = shapeKind.value;
    shapeKind.replaceChildren(...palette.map(([kind, [name]]) => option(kind, name)));
    if (palette.some(([kind]) => kind === previousKind)) shapeKind.value = previousKind;
    refreshScopes();
    const shapes = entries.flatMap((entry, index) => entry.kind === 'shape'
      ? [[index, `${labelOf(entry) || entry.id} (${entry.id})`]] : []);
    for (const picker of [edgeSource, edgeTarget])
      picker.replaceChildren(option('', 'Select an element'), ...shapes.map(([index, label]) => option(index, label)));
    control('authoring').hidden = !palette.length;
  }

  function fillCollaborationChoreographies() {
    const collaboration = authoring.choreographyCollaboration(current, Number(diagramPicker.value));
    control('collaboration-choreography').hidden = !collaboration;
    if (!collaboration) return;
    const select = control('collaboration-choreography-choice');
    const previous = select.value;
    const choices = authoring.choreographyChoices(current, collaboration);
    select.replaceChildren(...choices.map(([id, name]) => option(id, name)), option('@new', 'Create a choreography'));
    if (choices.some(([id]) => id === previous)) select.value = previous;
    else if (choices.some(([, , linked]) => linked)) select.value = choices.find(([, , linked]) => linked)[0];
    fillChoreographyMapping();
  }

  function fillChoreographyMapping() {
    const collaboration = authoring.choreographyCollaboration(current, Number(diagramPicker.value));
    const reference = control('collaboration-choreography-choice').value;
    const linked = authoring.choreographyChoices(current, collaboration).some(([id, , linked]) => reference === id && linked);
    control('map-choreography').hidden = !linked;
    control('attach-choreography-button').disabled = linked;
    if (!linked) return;
    const kind = control('choreography-mapping-kind').value;
    const options = authoring.choreographyMappingOptions(current, collaboration, reference, kind);
    const inner = control('choreography-mapping-inner');
    const old = inner.value;
    inner.replaceChildren(...options.inner.map(([id, name]) => option(id, name)));
    if (options.inner.some(([id]) => id === old)) inner.value = old;
    const outer = control('choreography-mapping-outer');
    outer.replaceChildren(option('', 'Unmapped'), ...options.outer.map(([id, name]) => option(id, name)));
    outer.value = options.pairs.find(([id]) => id === inner.value)?.[1] ?? '';
    control('map-choreography-button').disabled = !inner.value;
  }

  function refreshScopes() {
    const previousScope = shapeScope.value;
    const scopes = authoring.scopes(current, Number(diagramPicker.value), entries, shapeKind.value);
    shapeScope.replaceChildren(...scopes.map(([id, name]) => option(id, name)));
    if (scopes.some(([id]) => id === previousScope)) shapeScope.value = previousScope;
    control('scope-field').hidden = shapeKind.value === 'participant';
    control('scope-caption').textContent = events.types[shapeKind.value]?.[1] === 'boundaryEvent' ? 'Attach to' : 'In';
  }

  function refreshMessageName() {
    const id = field('message').value;
    const source = current.index.get(id);
    field('message-name').value = id === '?new' ? 'Message' : documentModel.attribute(source, 'name');
    control('message-name').hidden = id !== '?new' && !source;
  }

  function readMapping() {
    return {
      transformation: field('xpath-transformation').value,
      rows: Array.from(control('xpath-assignments').children, row => ({
        index: row.dataset.index === undefined ? null : Number(row.dataset.index),
        from: row.querySelector('[data-part=from]').value,
        to: row.querySelector('[data-part=to]').value
      }))
    };
  }

  function drawAssignmentRows(assignments) {
    const displayed = assignments.length ? assignments : [{ index: null, from: '', to: '' }];
    control('xpath-assignments').replaceChildren(...displayed.map(({ index, from, to }, position) => {
      const row = document.createElement('fieldset');
      if (index !== null) row.dataset.index = index;
      const legend = document.createElement('legend');
      legend.textContent = `Assignment ${position + 1}`;
      row.append(legend);
      for (const [part, text] of [['from', from], ['to', to]]) {
        const label = document.createElement('label');
        const input = document.createElement('textarea');
        input.dataset.part = part;
        input.name = `xpath-${part}${position ? `-${position + 1}` : ''}`;
        input.rows = 2;
        input.value = text;
        label.append(part === 'from' ? 'From' : 'To', input);
        row.append(label);
      }
      if (displayed.length > 1 || index !== null) {
        const remove = document.createElement('button');
        remove.type = 'button';
        remove.textContent = `Remove assignment ${position + 1}`;
        remove.addEventListener('click', () => drawAssignmentRows(readMapping().rows.filter((_, n) => n !== position)));
        row.append(remove);
      }
      return row;
    }));
  }

  function refreshLoopFields() {
    const activity = authoring.isActivity(entries[selection]?.model);
    const kind = field('loop-kind').value;
    control('loop-condition').hidden = !activity || kind !== 'standard';
    control('loop-cardinality').hidden = !activity || kind === 'none' || kind === 'standard';
    control('loop-completion').hidden = !activity || kind === 'none' || kind === 'standard';
  }

  function propertyList(container, data) {
    container.replaceChildren(...data.map(([label, remove]) => {
      const row = document.createElement('li');
      const button = document.createElement('button');
      button.type = 'button';
      button.textContent = 'Remove';
      button.setAttribute('aria-label', `Remove ${label}`);
      button.addEventListener('click', () => {
        try {
          remove();
          openDiagram(entries[selection].id);
        } catch (error) {
          status(error.message);
        }
      });
      row.append(label, ' ', button);
      return row;
    }));
    container.hidden = !data.length;
  }

  function refreshConversationFields(entry, call, conversation) {
    control('conversation-participants').hidden = !call;
    control('conversation-correlation').hidden = !conversation;
    if (call) {
      const participants = conversations.participantChoices(current, documents, entry.model);
      for (const [key, choices] of [['inner', participants.inner], ['outer', participants.outer]]) {
        field(`${key}-participant`).replaceChildren(option('', 'Select a participant'),
          ...choices.map(party => option(documentModel.attribute(party, 'id'), conversations.label(party))));
      }
      const pairs = conversations.participantPairs(current, documents, entry.model);
      propertyList(control('participant-mappings'), pairs.map(pair => [
        `${conversations.label(pair.inner) || 'Unresolved'} → ${conversations.label(pair.outer) || 'Unresolved'}`,
        () => conversations.removeParticipantPair(current, pair.association)
      ]));
    }
    if (conversation) {
      field('correlation-name').value = '';
      field('correlation-xpath').value = '';
      propertyList(control('correlation-keys'), conversations.correlationKeys(entry.model).map(key =>
        [conversations.label(key), () => conversations.removeCorrelation(current, key)]));
    }
  }

  function refreshServiceBinding() {
    const node = entries[selection]?.model;
    const block = control('service-binding');
    const description = node?.localName === 'serviceTask'
      ? executable.describeService(current, documents, node, field('service-operation').value.trim()) : '';
    block.hidden = !description;
    block.textContent = description;
  }

  function listDiagrams(selected = '0') {
    diagramPicker.replaceChildren(...current.diagrams.map((diagram, index) =>
      option(index, documentModel.attribute(diagram, 'name') || documentModel.attribute(diagram, 'id') || `Diagram ${index + 1}`)));
    if (current.diagrams[Number(selected)]) diagramPicker.value = selected;
    diagramPicker.disabled = !current.diagrams.length;
  }

  function openDiagram(keepId = null) {
    listDiagrams(diagramPicker.value || '0');
    const snapshot = documentModel.diagram(current, Number(diagramPicker.value), documents);
    entries = snapshot.entries;
    const missing = documentModel.missingImports(documents);
    const hints = [];
    if (!entries.length) hints.push('This document has no supported diagram elements.');
    if (snapshot.skipped) hints.push(`${snapshot.skipped} unsupported or unresolved diagram elements were preserved.`);
    if (missing.length) hints.push(`Missing local imports: ${missing.join('; ')}.`);
    const references = executable.diagnostics(current, documents);
    if (references.length) hints.push(`Unresolved executable references: ${references.join('; ')}.`);
    const incomplete = authoring.incompleteConversations(current);
    if (incomplete.length) hints.push(`Conversation needs at least two participants: ${incomplete.join(', ')}.`);
    status(hints.join(' ') || `${current.path} · ${entries.length} diagram elements`);
    listElements();
    authoringControls();
    fit();
    select(keepId ? entries.findIndex(entry => entry.id === keepId) : -1);
  }

  function openDocument() {
    current = documents.get(documentPicker.value);
    listDiagrams();
    control('save-file').disabled = false;
    control('save-folder').disabled = typeof window.showDirectoryPicker !== 'function';
    openDiagram();
    refreshWorkflowTasks();
  }

  function setDocuments(loaded, selected) {
    documents = new Map(loaded.map(file => [file.path, file]));
    documentPicker.replaceChildren(...loaded.filter(file => file.kind === 'bpmn').map(file => option(file.path, file.path)));
    documentPicker.disabled = false;
    documentPicker.value = selected.path;
    openDocument();
  }

  async function load(files, folder) {
    const id = ++loadId;
    try {
      if (files.length > 64) throw new Error('A folder can contain at most 64 bundle files.');
      const loaded = await Promise.all(files.map(source => {
        const path = folder ? source.webkitRelativePath.split('/').slice(1).join('/') : source.name;
        return folder && executable.schemaAsset(path) ? executable.parseAsset(path, source) : documentModel.parse(path, source);
      }));
      const models = loaded.filter(file => file.kind === 'bpmn');
      if (!models.length) throw new Error('No BPMN files found.');
      if (id !== loadId) return;
      setDocuments(loaded, models.find(file => file.diagrams.length) ?? models[0]);
    } catch (error) {
      if (id === loadId) status(error.message);
    }
  }

  function downloadBlob(blob, filename) {
    const link = document.createElement('a');
    link.href = URL.createObjectURL(blob);
    link.download = filename;
    document.body.append(link);
    link.click();
    link.remove();
    setTimeout(() => URL.revokeObjectURL(link.href), 1000);
  }

  async function saveWorkflowProject() {
    if (!current) throw new Error('Open or create a BPMN document first.');
    const scope = projectScope();
    if (!validWorkflowScope(scope)) throw new Error('Enter valid tenant, catalog, ontology version, definition ID and workflow version.');
    const project = { format: 'raftdb-workflow-project-v1', tenant: scope.tenant, catalog: scope.catalog,
      ontologyVersion: scope.ontologyVersion, definition: scope.definition, version: scope.version,
      entry: current.path, bindings: projectBindings, files: await projectFiles() };
    downloadBlob(new Blob([JSON.stringify(project, null, 2)], { type: 'application/json' }), `${scope.definition}-${scope.version}.raftdb-workflow.json`);
    workflowMessage('Saved the editable project package. Its token is not included.');
  }

  async function openWorkflowProject(file) {
    if (!file || file.size > 5 * 1024 * 1024) throw new Error('Project package must be at most 5 MiB.');
    const project = JSON.parse(await file.text());
    if (project?.format !== 'raftdb-workflow-project-v1' || !project.files || typeof project.files !== 'object' ||
        Array.isArray(project.files) || Object.keys(project.files).length < 1 || Object.keys(project.files).length > 64 ||
        typeof project.entry !== 'string' || project.entry.startsWith('/') || project.entry.includes('..') || project.entry.includes('\\'))
      throw new Error('This is not a valid RaftDB workflow project package.');
    const scope = { tenant: project.tenant, catalog: project.catalog, ontologyVersion: project.ontologyVersion,
      definition: project.definition, version: project.version };
    if (!validWorkflowScope(scope) || !Object.hasOwn(project.files, project.entry)) throw new Error('Project scope or entry document is invalid.');
    const loaded = await Promise.all(Object.entries(project.files).map(async ([path, encoded]) => {
      if (path.startsWith('/') || path.includes('..') || path.includes('\\') || typeof encoded !== 'string')
        throw new Error('Project contains an unsafe file path or payload.');
      const source = new Blob([fromBase64(encoded)]);
      return executable.schemaAsset(path) ? executable.parseAsset(path, source) : documentModel.parse(path, source);
    }));
    const entry = loaded.find(fileEntry => fileEntry.path === project.entry && fileEntry.kind === 'bpmn');
    if (!entry) throw new Error('Project entry must be a BPMN document.');
    workflowField('tenant').value = scope.tenant;
    workflowField('catalog').value = scope.catalog;
    workflowField('ontology-version').value = scope.ontologyVersion;
    workflowField('definition').value = scope.definition;
    workflowField('version').value = scope.version;
    projectBindings = project.bindings ? canonicalToRaw(project.bindings) : null;
    publishedOntology = null;
    setDocuments(loaded, entry);
    workflowMessage('Project package reopened. Load its published ontology to validate bindings before publishing.');
  }

  async function loadPublishedOntology() {
    const scope = projectScope();
    if (!/^[A-Za-z0-9][A-Za-z0-9_-]{0,47}$/.test(scope.tenant) ||
        !/^[A-Za-z0-9][A-Za-z0-9_-]{0,47}$/.test(scope.catalog) ||
        !/^[A-Za-z0-9][A-Za-z0-9_-]{0,47}$/.test(scope.ontologyVersion))
      throw new Error('Enter valid tenant, catalog and published ontology version.');
    const previous = projectBindings;
    const loaded = await workflowRequest('/v1/execute', { op: 'ontologyGet', tenant: scope.tenant,
      catalog: scope.catalog, version: scope.ontologyVersion });
    if (!loaded?.definition || !Array.isArray(loaded.definition.rules) || !Array.isArray(loaded.definition.properties))
      throw new Error('The published ontology response is incomplete.');
    publishedOntology = loaded;
    if (previous?.ontology) {
      const changes = workflowBindings.compare(previous, loaded.definition);
      workflowField('compatibility').textContent = `Version compatibility check: ${changes.join(' ')}`;
    } else workflowField('compatibility').textContent = 'New workflow draft: no previous ontology pin to compare.';
    projectBindings ??= { ontology: {}, tasks: [] };
    projectBindings.ontology = { catalog: scope.catalog, version: scope.ontologyVersion };
    refreshWorkflowRules();
    control('workflow-bindings').hidden = !current;
    workflowMessage(`Loaded ${scope.catalog}@${scope.ontologyVersion} (published at revision ${loaded.publicationRevision}).`);
  }

  async function openPublishedWorkflow() {
    const tenant = workflowField('tenant').value.trim();
    const definition = workflowField('definition').value.trim();
    const version = workflowField('version').value.trim();
    if (![tenant, definition, version].every(value => /^[A-Za-z0-9][A-Za-z0-9_-]{0,47}$/.test(value)))
      throw new Error('Enter valid tenant, definition ID and workflow version.');
    const publication = await workflowRequest('/v1/execute', { op: 'workflowDefinition', tenant, definition, version });
    if (!publication?.bundle?.files || !publication.bindings?.ontology)
      throw new Error('Published workflow has no ontology-bound source package.');
    const loaded = await Promise.all(Object.entries(publication.bundle.files).map(async ([path, encoded]) => {
      const source = new Blob([fromBase64(encoded)]);
      return executable.schemaAsset(path) ? executable.parseAsset(path, source) : documentModel.parse(path, source);
    }));
    const entry = loaded.find(fileEntry => fileEntry.path === publication.bundle.entry && fileEntry.kind === 'bpmn');
    if (!entry) throw new Error('Published workflow entry is not a BPMN document.');
    workflowField('tenant').value = tenant;
    workflowField('definition').value = definition;
    workflowField('version').value = version;
    workflowField('catalog').value = publication.bindings.ontology.catalog;
    workflowField('ontology-version').value = publication.bindings.ontology.version;
    projectBindings = canonicalToRaw(publication.bindings);
    publishedOntology = null;
    setDocuments(loaded, entry);
    workflowMessage(`Opened immutable workflow ${definition}@${version}; load its pinned ontology to inspect bindings.`);
  }

  async function publishWorkflowDefinition() {
    const scope = projectScope();
    if (!current || !validWorkflowScope(scope)) throw new Error('Open a BPMN document and enter valid workflow and ontology scope.');
    if (!publishedOntology || publishedOntology.catalog !== scope.catalog || publishedOntology.version !== scope.ontologyVersion)
      throw new Error('Load the exact published ontology version selected for this workflow.');
    if (!projectBindings?.ontology) throw new Error('Select a published ontology before publishing.');
    const errors = workflowBindings.validate(projectBindings, publishedOntology.definition, currentTaskIds());
    if (errors.length) throw new Error(errors.join(' '));
    verifyBpmnBundleExport();
    const draft = `draft-${crypto.randomUUID().replaceAll('-', '')}`;
    const result = await workflowRequest('/v1/workflow/publish', {
      tenant: scope.tenant, definition: scope.definition, version: scope.version, draft,
      entry: current.path, files: await projectFiles(), bindings: workflowBindings.raw(projectBindings)
    });
    if (!result?.publication || !result.definition) throw new Error('The publish service did not return the immutable definition.');
    projectBindings = canonicalToRaw(result.definition.bindings);
    workflowMessage(`Published ${scope.definition}@${scope.version} at Raft revision ${result.publication.publicationRevision}.`);
  }

  function verifyBpmnBundleExport() {
    for (const file of documents.values()) {
      if (file.kind === 'bpmn') {
        authoring.verifyGatewayExport(file);
        choreography.verifyChoreographyDataVisibility(file, documents);
      }
    }
  }

  function download() {
    try {
      authoring.verifyGatewayExport(current);
      choreography.verifyChoreographyDataVisibility(current, documents);
      const link = document.createElement('a');
      link.href = URL.createObjectURL(documentModel.exportFile(current));
      link.download = current.path.split('/').at(-1);
      document.body.append(link);
      link.click();
      link.remove();
      setTimeout(() => URL.revokeObjectURL(link.href), 1000);
      status(`Saved ${current.path}.`);
    } catch (error) {
      status(error.message);
    }
  }

  async function writeFolder() {
    const button = control('save-folder');
    const created = [];
    button.disabled = true;
    try {
      verifyBpmnBundleExport();
      const snapshot = Array.from(documents.values(), file => ({ path: file.path, kind: file.kind, data: documentModel.exportFile(file) }));
      const root = await window.showDirectoryPicker({ mode: 'readwrite' });
      const existing = [];
      for await (const name of root.keys()) existing.push(name);
      if (existing.length) throw new Error('Choose an empty export folder so the original files are preserved.');
      const directories = new Map([['', root]]);
      for (const file of snapshot) {
        const names = file.path.split('/');
        const name = names.pop();
        let directory = root;
        let relative = '';
        for (const folder of names) {
          relative += `${folder}/`;
          if (!directories.has(relative)) {
            const handle = await directory.getDirectoryHandle(folder, { create: true });
            created.push({ directory, name: folder, handle });
            directories.set(relative, handle);
          }
          directory = directories.get(relative);
        }
        const handle = await directory.getFileHandle(name, { create: true });
        created.push({ directory, name, handle });
        const output = await handle.createWritable();
        try {
          await output.write(file.data);
          await output.close();
        } catch (error) {
          await output.abort().catch(() => {});
          throw error;
        }
      }
      status(`Exported ${snapshot.length} ${snapshot.every(file => file.kind === 'bpmn') ? 'BPMN documents' : 'bundle files'}.`);
    } catch (error) {
      let cleanupFailed = false;
      for (const { directory, name, handle } of created.reverse()) {
        try {
          const current = handle.kind === 'directory' ? await directory.getDirectoryHandle(name) : await directory.getFileHandle(name);
          if (await handle.isSameEntry(current)) await directory.removeEntry(name);
        } catch (cleanupError) {
          if (cleanupError.name !== 'NotFoundError') cleanupFailed = true;
        }
      }
      if (cleanupFailed) status(`Export failed. Some files remain in the destination. ${error.message}`);
      else if (error.name !== 'AbortError') status(error.message);
    } finally {
      button.disabled = false;
    }
  }

  function canvasPoint(event) {
    return new DOMPoint(event.clientX, event.clientY).matrixTransform(canvas.getScreenCTM().inverse());
  }

  canvas.addEventListener('pointerdown', event => {
    if (event.button !== 0) return;
    const node = event.target.closest('[data-entry]');
    if (!node) return;
    const index = Number(node.dataset.entry);
    const entry = entries[index];
    const handle = event.target.dataset.waypoint;
    select(index, false);
    if (entry.kind === 'shape' || handle !== undefined) {
      const origin = canvasPoint(event);
      const waypoint = handle === undefined ? undefined : Number(handle);
      drag = { index, waypoint, origin, offset: { x: 0, y: 0 },
        position: waypoint === undefined ? origin : documentModel.point(entry.geometry[waypoint]) };
      canvas.setPointerCapture(event.pointerId);
    }
    render();
  });

  canvas.addEventListener('pointermove', event => {
    if (!drag || !canvas.hasPointerCapture(event.pointerId)) return;
    const p = canvasPoint(event);
    drag.offset = { x: p.x - drag.origin.x, y: p.y - drag.origin.y };
    if (drag.waypoint !== undefined) {
      const from = documentModel.point(entries[drag.index].geometry[drag.waypoint]);
      drag.position = { x: from.x + drag.offset.x, y: from.y + drag.offset.y };
    }
    render();
  });

  canvas.addEventListener('lostpointercapture', () => {
    if (!drag) return;
    const { index, waypoint, position, offset } = drag;
    drag = null;
    if (Math.hypot(offset.x, offset.y) > 0.1) {
      const entry = entries[index];
      try {
        if (waypoint !== undefined) documentModel.moveWaypoint(entry, waypoint, position);
        else {
          const box = documentModel.bounds(entry.geometry);
          authoring.moveShape(current, entry, { ...box, x: box.x + offset.x, y: box.y + offset.y }, entries);
        }
        status(`Edited ${current.path}.`);
      } catch (error) {
        status(error.message);
      }
    }
    fit();
    select(index);
  });

  canvas.addEventListener('pointercancel', () => {
    if (!drag) return;
    drag = null;
    render();
  });

  canvas.addEventListener('keydown', event => {
    const node = event.target.closest('[data-entry]');
    if (!node || !['Enter', ' '].includes(event.key)) return;
    event.preventDefault();
    select(Number(node.dataset.entry));
    elementPicker.focus();
  });

  control('open-file').addEventListener('change', event => {
    const files = Array.from(event.target.files);
    event.target.value = '';
    if (files.length) load(files, false);
  });
  control('new-model').addEventListener('click', async () => {
    const kind = control('new-type').value;
    loadId += 1;
    let path = `${kind}.bpmn`;
    for (let n = 2; documents.has(path); n += 1) path = `${kind}-${n}.bpmn`;
    try {
      const created = await authoring.newDocument(kind, path);
      setDocuments([...documents.values(), created], created);
    } catch (error) {
      status(error.message);
    }
  });
  control('open-folder').addEventListener('change', event => {
    const files = Array.from(event.target.files).filter(file => /(?:\.bpmn|\.bpmn20\.xml)$/i.test(file.name) || executable.schemaAsset(file.name));
    event.target.value = '';
    load(files, true);
  });
  control('save-file').addEventListener('click', download);
  control('save-folder').addEventListener('click', writeFolder);
  control('workflow-load-ontology').addEventListener('click', () => loadPublishedOntology().catch(error => workflowMessage(error.message)));
  control('workflow-open-definition').addEventListener('click', () => openPublishedWorkflow().catch(error => workflowMessage(error.message)));
  control('workflow-save-project').addEventListener('click', () => saveWorkflowProject().catch(error => workflowMessage(error.message)));
  control('workflow-open-project').addEventListener('change', event => {
    const file = event.target.files?.[0];
    event.target.value = '';
    if (file) openWorkflowProject(file).catch(error => workflowMessage(error.message));
  });
  control('workflow-publish').addEventListener('click', () => publishWorkflowDefinition().catch(error => workflowMessage(error.message)));
  workflowField('task').addEventListener('change', renderWorkflowMappings);
  workflowField('property').addEventListener('change', workflowPropertyType);
  control('workflow-apply-binding').addEventListener('click', () => {
    const element = workflowField('task').value;
    const rule = workflowField('rule').value;
    if (!element || !rule) return workflowMessage('Select a task and published ontology rule.');
    projectBindings ??= { ontology: { catalog: workflowField('catalog').value.trim(),
      version: workflowField('ontology-version').value.trim() }, tasks: [] };
    let task = projectBindings.tasks.find(item => item.element === element);
    if (!task) {
      task = { element, rule, inputs: {}, outputs: {} };
      projectBindings.tasks.push(task);
    }
    task.rule = rule;
    renderWorkflowMappings();
    workflowMessage(`Bound ${element} to rule ${rule}.`);
  });
  control('workflow-add-mapping').addEventListener('click', () => {
    const element = workflowField('task').value, rule = workflowField('rule').value;
    const name = workflowField('mapping-name').value.trim();
    const property = (publishedOntology?.definition?.properties ?? []).find(item => item.id === workflowField('property').value);
    if (!element || !rule || !/^[A-Za-z0-9][A-Za-z0-9_-]{0,47}$/.test(name) || !property)
      return workflowMessage('Choose a task, rule and property, then enter a valid mapping name.');
    projectBindings ??= { ontology: { catalog: workflowField('catalog').value.trim(),
      version: workflowField('ontology-version').value.trim() }, tasks: [] };
    let task = projectBindings.tasks.find(item => item.element === element);
    if (!task) { task = { element, rule, inputs: {}, outputs: {} }; projectBindings.tasks.push(task); }
    task.rule = rule;
    task[workflowField('direction').value][name] = { property: property.id, class: property.class, type: property.type };
    workflowField('mapping-name').value = '';
    renderWorkflowMappings();
    workflowMessage(`Added typed ${workflowField('direction').value} mapping ${name}.`);
  });
  workflowField('mapping-list').addEventListener('click', event => {
    const button = event.target.closest('button[data-direction][data-mapping]');
    if (!button) return;
    const binding = activeTaskBinding();
    if (binding) delete binding[button.dataset.direction][button.dataset.mapping];
    renderWorkflowMappings();
  });
  documentPicker.addEventListener('change', openDocument);
  diagramPicker.addEventListener('change', () => openDiagram());
  elementPicker.addEventListener('change', () => select(Number(elementPicker.value)));
  for (const side of ['top', 'bottom']) field(`choreography-${side}`).addEventListener('change', event => {
    const participant = current.index.get(event.target.value);
    field(`choreography-${side}-name`).value = documentModel.attribute(participant, 'name') || documentModel.attribute(participant, 'id');
    fillBandMultiplicity(side, participant);
  });
  control('add-choreography-band').addEventListener('click', () => {
    const entry = entries[selection];
    const values = readSubChoreography();
    const config = choreography.subFields(entry);
    const participant = config.available.find(participant =>
      !values.members.some(member => member.id === documentModel.attribute(participant, 'id')));
    if (!participant && !config.newAllowed) {
      status('All participants from the enclosing sub-choreography are already used.');
      return;
    }
    values.members.push(participant ? { id: documentModel.attribute(participant, 'id'),
      name: documentModel.attribute(participant, 'name') || documentModel.attribute(participant, 'id') }
      : { id: '@new', name: '' });
    subChoreographyFields(entry, values);
    if (choreography.isCall(entry.model)) callChoreographyFields(entry, readCallChoreography());
  });
  field('called-choreography').addEventListener('change', () => callChoreographyFields(entries[selection]));
  field('edit-global-choreography').addEventListener('change', () => {
    control('global-choreography-fields').hidden = !field('edit-global-choreography').checked;
  });
  shapeKind.addEventListener('change', refreshScopes);
  for (const id of ['collaboration-choreography-choice', 'choreography-mapping-kind', 'choreography-mapping-inner'])
    control(id).addEventListener('change', fillChoreographyMapping);
  control('attach-choreography').addEventListener('submit', event => {
    event.preventDefault();
    try {
      authoring.attachChoreography(current, Number(diagramPicker.value), control('collaboration-choreography-choice').value);
      openDiagram();
    } catch (error) {
      status(error.message);
    }
  });
  control('map-choreography').addEventListener('submit', event => {
    event.preventDefault();
    try {
      const collaboration = authoring.choreographyCollaboration(current, Number(diagramPicker.value));
      authoring.setChoreographyMapping(current, collaboration, control('collaboration-choreography-choice').value,
        control('choreography-mapping-kind').value, control('choreography-mapping-inner').value, control('choreography-mapping-outer').value, entries);
      openDiagram(entries[selection]?.id);
    } catch (error) {
      status(error.message);
    }
  });
  control('shape-maker').addEventListener('submit', event => {
    event.preventDefault();
    try {
      const id = authoring.addShape(current, Number(diagramPicker.value), entries, shapeKind.value, shapeScope.value);
      openDiagram(id);
    } catch (error) {
      status(error.message);
    }
  });
  control('edge-maker').addEventListener('submit', event => {
    event.preventDefault();
    try {
      const source = edgeSource.value === '' ? undefined : entries[Number(edgeSource.value)];
      const target = edgeTarget.value === '' ? undefined : entries[Number(edgeTarget.value)];
      const id = authoring.addConnection(current, Number(diagramPicker.value), control('edge-kind').value, source, target, documents);
      openDiagram(id);
    } catch (error) {
      status(error.message);
    }
  });
  control('delete-element').addEventListener('click', () => {
    try {
      authoring.deletion(current, entries[selection], entries);
      openDiagram();
    } catch (error) {
      status(error.message);
    }
  });
  useLabelBounds.addEventListener('change', () => {
    control('label-fields').hidden = !useLabelBounds.checked;
  });
  field('sequence-kind').addEventListener('change', () => {
    control('condition').hidden = field('sequence-kind').value !== 'conditional';
  });
  field('trigger-timer-kind').addEventListener('change', () => {
    control('trigger-expression').hidden = !field('trigger-timer-kind').value;
  });
  field('multiple-start-type').addEventListener('change', () => {
    const values = readMultipleStart();
    showMultipleStart({ type: values.type, rows: values.rows.map(row => ({ ...row, kind: '', value: '' })) });
  });
  control('multiple-start-add').addEventListener('click', () => {
    const values = readMultipleStart();
    values.rows.push({ mode: values.rows.at(-1)?.mode ?? 'inline', kind: '', value: '' });
    showMultipleStart(values);
  });
  field('message').addEventListener('change', refreshMessageName);
  field('service-operation').addEventListener('input', refreshServiceBinding);
  field('loop-kind').addEventListener('change', refreshLoopFields);
  control('add-xpath-assignment').addEventListener('click', () => {
    drawAssignmentRows([...readMapping().rows, { index: null, from: '', to: '' }]);
  });
  control('add-participant-mapping').addEventListener('click', () => {
    const entry = entries[selection];
    try {
      conversations.addParticipantPair(current, documents, entry.model, field('inner-participant').value, field('outer-participant').value);
      openDiagram(entry.id);
    } catch (error) {
      status(error.message);
    }
  });
  control('add-correlation').addEventListener('click', () => {
    const entry = entries[selection];
    try {
      conversations.addCorrelation(current, documents, entry.model, field('correlation-name').value, field('correlation-xpath').value);
      openDiagram(entry.id);
    } catch (error) {
      status(error.message);
    }
  });
  control('add-waypoint').addEventListener('click', () => {
    const points = readWaypoints();
    const before = points.at(-2);
    const after = points.at(-1);
    points.splice(-1, 0, { x: (before.x + after.x) / 2, y: (before.y + after.y) / 2 });
    fillWaypoints(points);
  });

  form.addEventListener('submit', event => {
    event.preventDefault();
    const entry = entries[selection];
    try {
      const storeRef = entry.model.localName === 'dataStoreReference'
        ? authoring.verifyDataStore(current, documents, entry.model, field('store').value) : null;
      const subprocessExpanded = authoring.isSubProcess(entry.model) ? field('subprocess-expanded').checked : null;
      let label = useLabelBounds.checked ? readBounds('label') : null;
      const pool = entry.model.localName === 'participant' && entry.model.parentElement.localName !== 'globalConversation';
      const call = entry.model.localName === 'callActivity';
      const callConversation = entry.model.localName === 'callConversation';
      const conversation = authoring.isConversation(entry.model) && !callConversation;
      const sequence = entry.model.localName === 'sequenceFlow';
      const eventGateway = entry.model.localName === 'eventBasedGateway';
      const eventProperties = events.editorProperties(current, entry.model, documents);
      const eventChanges = { expressionType: field('trigger-timer-kind').value, expression: field('trigger-expression').value,
        ref: field('trigger-reference').value.trim(), linkName: field('trigger-link').value };
      const object = documentModel.resolve(current, entry.model, documentModel.attribute(entry.model, 'dataObjectRef'));
      const typed = object?.localName === 'dataObject' ? object : entry.model.localName === 'dataStoreReference' ? entry.model : null;
      const structure = field('schema-type').value.trim();
      const operation = field('service-operation').value.trim();
      const wsdl = field('wsdl-operation').value;
      const mapping = documentModel.isDataAssociation(entry.model) ? readMapping() : null;
      const choreographyValues = choreography.isTask(entry.model) ? readChoreography() : null;
      const choreographyTask = choreographyValues && choreography.verify(entry, choreographyValues);
      const callChoreography = choreography.isCall(entry.model) ? readCallChoreography() : null;
      const subChoreography = callChoreography || choreography.isSub(entry.model) ? readSubChoreography() : null;
      if (choreography.isSub(entry.model)) choreography.verifySub(entry, subChoreography);
      const choreographyTarget = callChoreography && choreography.verifyCall(entry, subChoreography, callChoreography);
      if (callChoreography) authoring.verifyCallExpansion(entry, choreographyTarget, callChoreography.expanded);
      const [gatewayType, instantiate] = [field('event-gateway-type').value, field('gateway-instantiation').checked];
      if (pool) authoring.verifyPoolChange(current, entry.model, field('process').value, entries);
      const calledElement = call ? authoring.verifyCalledElement(current, documents, entry.model, field('called-element').value) : null;
      const calledCollaboration = callConversation ? authoring.verifyCalledCollaboration(current, documents,
        entry.model, field('called-collaboration').value) : null;
      if (sequence) authoring.verifySequenceProperties(entry, field('sequence-kind').value, field('condition').value);
      if (eventGateway) authoring.verifyEventGateway(current, entry.model, gatewayType, instantiate);
      if (eventProperties.definition) events.verifyProperties(current, documents, eventProperties, eventChanges);
      const multipleStart = eventProperties.multiple && readMultipleStart();
      if (multipleStart) events.verifyMultipleStart(current, documents, entry.model, multipleStart);
      choreography.verifyTimerEdit(entry, eventProperties, eventChanges);
      choreography.verifyLinkEdit(entry, eventProperties, eventChanges);
      const typeChanged = typed && executable.validateType(current, documents, typed, structure);
      const service = entry.model.localName === 'serviceTask';
      const newBinding = service && wsdl ? executable.verifyNewService(documents, wsdl) : null;
      const serviceChanged = service && !newBinding && executable.validateService(current, documents, entry.model, operation);
      if (mapping) executable.validateMapping(entry.model, mapping);
      const compensation = authoring.isActivity(entry.model) ? field('compensation').checked : null;
      if (compensation !== null) authoring.verifyCompensationChange(current, entry.model, compensation);
      const direction = entry.model.localName.endsWith('Gateway') ? field('gateway-direction').value : null;
      if (direction) authoring.verifyGatewayDirection(current, entry.model, direction);
      if (entry.kind === 'shape') {
        const previous = documentModel.bounds(entry.geometry);
        const lanes = authoring.laneChoices(entries, entry);
        const membership = lanes.length ? Array.from(field('lane-membership').selectedOptions, choice => choice.value) : undefined;
        const requested = readBounds('shape');
        const next = membership ? authoring.laneBoundsFor(entry, lanes, membership, requested, previous) : requested;
        const initialLabel = documentModel.bounds(entry.labelBounds);
        if (label && initialLabel && boundsKeys.every(key => label[key] === initialLabel[key]))
          label = { ...label, x: label.x + next.x - previous.x, y: label.y + next.y - previous.y };
        authoring.moveShape(current, entry, next, entries, membership);
        const oldMembership = authoring.selectedLanes(lanes, entry);
        if (membership && (membership.length !== oldMembership.length || membership.some(id => !oldMembership.includes(id))))
          authoring.setLaneMembership(current, entries, entry, lanes, membership);
      } else {
        const points = readWaypoints();
        if (!points.every(point => Number.isFinite(point.x) && Number.isFinite(point.y)))
          throw new Error('Enter finite coordinates for every waypoint.');
        const kept = new Set(points.map(point => point.original));
        for (let index = entry.geometry.length - 1; index >= 0; index -= 1) {
          if (!kept.has(index)) documentModel.removeWaypoint(entry, index);
        }
        points.forEach(({ x, y, original }, index) => {
          if (original === undefined) documentModel.insertWaypoint(entry, index, { x, y });
          else documentModel.moveWaypoint(entry, index, { x, y });
        });
      }
      documentModel.setLabel(entry, entry.model.localName === 'textAnnotation' ? field('annotation').value : field('label').value, label);
      if (call) {
        if (calledElement) entry.model.setAttribute('calledElement', calledElement);
        else entry.model.removeAttribute('calledElement');
      }
      if (callConversation) {
        if (calledCollaboration) entry.model.setAttribute('calledCollaborationRef', calledCollaboration);
        else entry.model.removeAttribute('calledCollaborationRef');
      }
      if (conversation) authoring.setConversationMessages(current, entry.model,
        Array.from(field('conversation-messages').selectedOptions, option => option.value));
      if (!control('object-name').hidden) {
        if (documentModel.attribute(object, 'name') !== field('object-name').value)
          object.setAttribute('name', field('object-name').value);
      }
      if (entry.model.localName === 'dataStoreReference') authoring.setDataStore(current, entry.model,
        storeRef, field('label').value);
      if (entry.model.localName === 'messageFlow') authoring.setMessage(current, entry.model,
        field('message').value, field('message-name').value);
      if (entry.model.localName === 'association') {
        const direction = field('association-direction').value;
        if (direction === 'None') entry.model.removeAttribute('associationDirection');
        else entry.model.setAttribute('associationDirection', direction);
        render();
      }
      if (sequence) authoring.setSequenceProperties(entry, field('sequence-kind').value, field('condition').value);
      if (authoring.isActivity(entry.model)) {
        if (compensation !== authoring.isCompensationActivity(entry.model)) {
          if (compensation) entry.model.setAttribute('isForCompensation', 'true');
          else entry.model.removeAttribute('isForCompensation');
        }
        authoring.setLoop(entry.model, field('loop-kind').value);
        executable.setLoopExpressions(entry.model, { condition: field('loop-condition').value,
          cardinality: field('loop-cardinality').value, completion: field('loop-completion').value });
      }
      if (direction && direction !== (documentModel.attribute(entry.model, 'gatewayDirection') || 'Unspecified'))
        entry.model.setAttribute('gatewayDirection', direction);
      if (['participant', 'lane'].includes(entry.model.localName) && field('orientation').value !== String(horizontalPool(entry)))
        entry.element.setAttribute('isHorizontal', field('orientation').value);
      if (entry.model.localName === 'exclusiveGateway') {
        const marked = ['true', '1'].includes(documentModel.attribute(entry.element, 'isMarkerVisible'));
        const requested = field('exclusive-marker').checked;
        if (marked !== requested) entry.element.setAttribute('isMarkerVisible', String(requested));
      }
      if (implementationTasks.has(entry.model.localName)) {
        const implementation = field('task-implementation').value.trim();
        if (implementation) entry.model.setAttribute('implementation', implementation);
        else entry.model.removeAttribute('implementation');
      }
      if (entry.model.localName === 'scriptTask') {
        const format = field('script-format').value.trim();
        if (format) entry.model.setAttribute('scriptFormat', format);
        else entry.model.removeAttribute('scriptFormat');
        const before = documentModel.child(entry.model, documentModel.MODEL, 'script');
        const source = field('script-body').value;
        if (!source) before?.remove();
        else {
          const target = before ?? entry.model.appendChild(documentModel.create(entry.model, documentModel.MODEL, 'bpmn', 'script'));
          if (target.textContent !== source) target.textContent = source;
        }
      }
      if (entry.model.localName === 'complexGateway') executable.writeXPath(entry.model, 'activationCondition', field('complex-activation').value);
      if (entry.model.localName === 'adHocSubProcess') {
        const ordering = field('ad-hoc-ordering').value;
        if (ordering !== (documentModel.attribute(entry.model, 'ordering') || 'Parallel'))
          entry.model.setAttribute('ordering', ordering);
        executable.writeXPath(entry.model, 'completionCondition', field('ad-hoc-completion').value);
      }
      if (entry.model.localName === 'transaction') {
        const method = field('transaction-method').value.trim();
        if (method) entry.model.setAttribute('method', method);
        else entry.model.removeAttribute('method');
      }
      if (eventGateway) authoring.setEventGateway(entry.model, gatewayType, instantiate);
      if (eventProperties.definition) events.setProperties(eventProperties, eventChanges);
      if (multipleStart) events.writeMultipleStart(entry.model, multipleStart);
      if (eventProperties.trigger === 'link' && choreography.isScope(entry.model.parentElement))
        authoring.applyChoreographyLinks(entry, eventProperties.linkName, eventChanges.linkName.trim());
      if (typeChanged) executable.setType(current, typed, structure);
      if (serviceChanged) executable.setService(entry.model, operation);
      if (newBinding) executable.createServiceBinding(current, documents, entry.model, newBinding);
      if (mapping) executable.setMapping(entry.model, mapping);
      authoring.setDocumentation(entry.model, field('documentation').value);
      if (choreographyTask) {
        authoring.applyChoreography(entry, choreographyValues, choreographyTask);
        openDiagram(entry.id);
      }
      if (callChoreography) {
        authoring.applyCallChoreography(entry, subChoreography, callChoreography, choreographyTarget, Number(diagramPicker.value), entries);
        openDiagram(entry.id);
      } else if (subChoreography) {
        authoring.applySubChoreography(entry, subChoreography);
        if (choreography.expanded(entry) !== subChoreography.expanded)
          entry.element.setAttribute('isExpanded', String(subChoreography.expanded));
        openDiagram(entry.id);
      }
      if (pool) {
        authoring.setPool(current, entry.model, field('process').value, entries);
        openDiagram(entry.id);
      }
      if (subprocessExpanded !== null && subprocessExpanded !==
          ['true', '1'].includes(documentModel.attribute(entry.element, 'isExpanded'))) {
        authoring.setSubProcessExpanded(entry, subprocessExpanded);
        openDiagram(entry.id);
        status(`Edited ${current.path}.`);
        return;
      }
      listElements();
      fit();
      select(selection);
      status(`Edited ${current.path}.`);
    } catch (error) {
      status(error.message);
    }
  });
})();
