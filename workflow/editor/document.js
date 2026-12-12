'use strict';

const BpmnEditorDocument = (() => {
  const MODEL = 'http://www.omg.org/spec/BPMN/20100524/MODEL';
  const BPMNDI = 'http://www.omg.org/spec/BPMN/20100524/DI';
  const DI = 'http://www.omg.org/spec/DD/20100524/DI';
  const DC = 'http://www.omg.org/spec/DD/20100524/DC';
  const XSI = 'http://www.w3.org/2001/XMLSchema-instance';
  const SHAPES = new Set(['startEvent', 'endEvent', 'task', 'userTask', 'serviceTask', 'callActivity',
    'exclusiveGateway', 'parallelGateway', 'participant', 'subProcess', 'textAnnotation', 'lane',
    'dataObjectReference', 'dataStoreReference', 'sendTask', 'receiveTask', 'inclusiveGateway', 'eventBasedGateway', 'group',
    'conversation', 'subConversation', 'callConversation', 'manualTask', 'scriptTask', 'businessRuleTask',
    'adHocSubProcess', 'transaction', 'complexGateway', 'choreographyTask', 'subChoreography', 'callChoreography']);
  const BOUNDS = ['x', 'y', 'width', 'height'];

  function children(node, ns, name) {
    return Array.from(node?.children ?? []).filter(child => child.namespaceURI === ns && child.localName === name);
  }

  function child(node, ns, name) {
    return children(node, ns, name)[0];
  }

  function attribute(node, name) {
    return node?.getAttribute(name) ?? '';
  }

  function number(node, key) {
    const text = attribute(node, key).trim();
    return text ? Number(text) : NaN;
  }

  function bounds(node) {
    const value = Object.fromEntries(BOUNDS.map(key => [key, number(node, key)]));
    return Object.values(value).every(Number.isFinite) && value.width > 0 && value.height > 0 ? value : null;
  }

  function point(node) {
    const value = { x: number(node, 'x'), y: number(node, 'y') };
    return Number.isFinite(value.x) && Number.isFinite(value.y) ? value : null;
  }

  function create(parent, ns, prefix, name) {
    return parent.ownerDocument.createElementNS(ns, `${parent.lookupPrefix(ns) || prefix}:${name}`);
  }

  function setNumbers(node, values) {
    for (const [key, value] of Object.entries(values)) {
      if (number(node, key) !== value) node.setAttribute(key, String(value));
    }
  }

  function indexSemantic(parent, index) {
    for (const node of parent.children) {
      if (node.namespaceURI !== MODEL || node.localName === 'extensionElements') continue;
      const id = attribute(node, 'id');
      if (id) index.set(id, index.has(id) ? null : node);
      indexSemantic(node, index);
    }
  }

  function reindex(document) {
    document.index.clear();
    indexSemantic(document.xml.documentElement, document.index);
    document.diagrams = children(document.xml.documentElement, BPMNDI, 'BPMNDiagram');
  }

  async function parseXml(path, source) {
    if (source.size > 1024 * 1024) throw new Error(`${path} exceeds 1 MiB.`);
    const bytes = await source.arrayBuffer();
    const sample = new TextDecoder().decode(bytes.slice(0, 256));
    const declaration = sample.match(/^<\?xml\s+[^?]*encoding=['"]([^'"]+)['"]/i);
    const first = new Uint8Array(bytes, 0, Math.min(2, bytes.byteLength));
    const utf16 = first[0] === 255 && first[1] === 254 ? 'utf-16le' :
      first[0] === 254 && first[1] === 255 ? 'utf-16be' : null;
    const text = new TextDecoder(utf16 ?? declaration?.[1] ?? 'utf-8', { fatal: true }).decode(bytes);
    const xml = new DOMParser().parseFromString(text, 'application/xml');
    if (xml.doctype || !xml.documentElement || xml.getElementsByTagNameNS('http://www.mozilla.org/newlayout/xml/parsererror.xml', 'parsererror').length)
      throw new Error(`${path} must contain well-formed XML without a DTD.`);
    return xml;
  }

  async function parse(path, source) {
    const xml = await parseXml(path, source);
    if (xml.documentElement.namespaceURI !== MODEL || xml.documentElement.localName !== 'definitions')
      throw new Error(`${path} must contain BPMN definitions.`);
    const document = { path, source, xml, kind: 'bpmn', index: new Map(), changed: false };
    reindex(document);
    return document;
  }

  function resolve(document, scope, value) {
    const name = value.trim().split(':');
    if (name.length === 1) return document.index.get(name[0]);
    if (name.length !== 2 || !name[0] || !name[1]) return;
    const ns = scope.lookupNamespaceURI(name[0]);
    if (ns && ns === attribute(document.xml.documentElement, 'targetNamespace')) return document.index.get(name[1]);
  }

  function resolveImported(document, documents, scope, value) {
    const local = resolve(document, scope, value);
    if (local) return local;
    const [prefix, id, extra] = value.trim().split(':');
    if (!prefix || !id || extra !== undefined) return null;
    const ns = scope.lookupNamespaceURI(prefix);
    let target = null;
    for (const item of children(document.xml.documentElement, MODEL, 'import')) {
      if (!ns || attribute(item, 'namespace') !== ns || attribute(item, 'importType') !== MODEL) continue;
      try {
        const foreign = documents.get(importPath(document.path, attribute(item, 'location')));
        if (foreign?.kind === 'bpmn' && attribute(foreign.xml.documentElement, 'targetNamespace') === ns && foreign.index.has(id)) {
          if (target) return null;
          target = foreign.index.get(id);
        }
      } catch (error) {
        if (!(error instanceof URIError)) throw error;
      }
    }
    return target;
  }

  function isDataAssociation(model) {
    return ['dataInputAssociation', 'dataOutputAssociation'].includes(model?.localName);
  }

  function routeEndpoints(model) {
    if (model.localName === 'dataInputAssociation')
      return [child(model, MODEL, 'sourceRef')?.textContent.trim(), attribute(model.parentElement, 'id')];
    if (model.localName === 'dataOutputAssociation')
      return [attribute(model.parentElement, 'id'), child(model, MODEL, 'targetRef')?.textContent.trim()];
    return [attribute(model, 'sourceRef').trim(), attribute(model, 'targetRef').trim()];
  }

  function localDiReference(document, scope, value) {
    const parts = value.trim().split(':');
    if (parts.length === 1) return parts[0];
    if (parts.length === 2 && scope.lookupNamespaceURI(parts[0]) === attribute(document.xml.documentElement, 'targetNamespace'))
      return parts[1];
    return '';
  }

  function diagram(document, index, documents) {
    const node = document.diagrams[index];
    const plane = child(node, BPMNDI, 'BPMNPlane');
    const root = resolve(document, plane, attribute(plane, 'bpmnElement'));
    const collaboration = root?.localName === 'collaboration' ? root : null;
    const visibleRoots = new Set([root, ...children(collaboration, MODEL, 'choreographyRef').map(ref => resolve(document, ref, ref.textContent))]);
    const entries = [];
    const bands = [];
    let skipped = 0;
    const collapsed = [];
    const hiddenShapes = new Set();
    const expandedCalls = new Map(), collapsedCalls = new Set();
    for (const shape of children(plane, BPMNDI, 'BPMNShape')) {
      const model = resolve(document, shape, attribute(shape, 'bpmnElement'));
      if (model?.localName === 'subChoreography' && !['true', '1'].includes(attribute(shape, 'isExpanded'))) collapsed.push(model);
      if (model?.localName === 'callChoreography') {
        const target = resolve(document, model, attribute(model, 'calledChoreographyRef'));
        if (target?.localName !== 'choreography' || visibleRoots.has(target)) continue;
        if (['true', '1'].includes(attribute(shape, 'isExpanded'))) expandedCalls.set(shape, target);
        else collapsedCalls.add(target);
      }
    }
    for (const target of expandedCalls.values()) collapsedCalls.delete(target);
    collapsed.push(...collapsedCalls);
    for (const element of plane?.children ?? []) {
      if (element.namespaceURI !== BPMNDI || !['BPMNShape', 'BPMNEdge'].includes(element.localName)) continue;
      const model = resolve(document, element, attribute(element, 'bpmnElement'));
      if (model && collapsed.some(scope => scope !== model && scope.contains(model))) {
        if (element.localName === 'BPMNShape') hiddenShapes.add(attribute(element, 'id'));
        continue;
      }
      const id = attribute(model, 'id');
      const label = child(element, BPMNDI, 'BPMNLabel');
      const labelBounds = child(label, DC, 'Bounds');
      const base = { element, model, id, label, labelBounds, document, documents, collaboration, expansionModel: expandedCalls.get(element) };
      if (element.localName === 'BPMNShape') {
        const geometry = child(element, DC, 'Bounds');
        if (attribute(element, 'choreographyActivityShape') && model?.localName === 'participant' && bounds(geometry)) {
          bands.push({ ...base, geometry, owner: localDiReference(document, element, attribute(element, 'choreographyActivityShape')) });
          continue;
        }
        const event = BpmnEditorEvents.descriptor(document, model, documents);
        if ((event ? event.known : SHAPES.has(model?.localName)) && bounds(geometry)) {
          entries.push({ ...base, geometry, event, kind: 'shape' });
          continue;
        }
      } else {
        const geometry = children(element, DI, 'waypoint');
        const source = document.index.get(attribute(model, 'sourceRef').trim());
        if ((isDataAssociation(model) || ['sequenceFlow', 'messageFlow', 'association', 'conversationLink'].includes(model?.localName)) &&
            geometry.length >= 2 && geometry.every(point)) {
          entries.push({ ...base, geometry, source, kind: 'edge' });
          continue;
        }
      }
      skipped += 1;
    }
    const choreographyShapes = new Map(entries.filter(entry => ['choreographyTask', 'subChoreography', 'callChoreography'].includes(entry.model.localName))
      .map(entry => [attribute(entry.element, 'id'), entry]));
    for (const band of bands) {
      const owner = choreographyShapes.get(band.owner);
      if (owner) (owner.bands ??= []).push(band);
      else if (!hiddenShapes.has(band.owner)) skipped += 1;
    }
    return { entries, skipped };
  }

  function moveShape(entry, value, entries) {
    const previous = bounds(entry.geometry);
    if (BOUNDS.every(key => previous[key] === value[key])) return;
    const dx = value.x - previous.x;
    const dy = value.y - previous.y;
    const mappedMessages = new Set(children(entry.model, MODEL, 'messageFlowRef').map(ref => resolve(entry.document, ref, ref.textContent)));
    const through = new Set(children(entry.collaboration, MODEL, 'messageFlowAssociation').filter(link =>
      mappedMessages.has(resolve(entry.document, link, attribute(link, 'innerMessageFlowRef'))))
      .map(link => resolve(entry.document, link, attribute(link, 'outerMessageFlowRef'))).filter(Boolean));
    for (const edge of entries) {
      if (edge.kind !== 'edge') continue;
      const [source, target] = routeEndpoints(edge.model);
      for (const [ref, waypoint] of [[source, edge.geometry[0]], [target, edge.geometry.at(-1)]]) {
        if (ref !== entry.id) continue;
        const endpoint = point(waypoint);
        setNumbers(waypoint, {
          x: value.x + (endpoint.x - previous.x) * value.width / previous.width,
          y: value.y + (endpoint.y - previous.y) * value.height / previous.height
        });
      }
      if (through.has(edge.model)) for (const waypoint of edge.geometry.slice(1, -1)) {
        const anchor = point(waypoint);
        if (anchor.x < previous.x - 0.1 || anchor.x > previous.x + previous.width + 0.1 ||
            anchor.y < previous.y - 0.1 || anchor.y > previous.y + previous.height + 0.1) continue;
        setNumbers(waypoint, { x: value.x + (anchor.x - previous.x) * value.width / previous.width,
          y: value.y + (anchor.y - previous.y) * value.height / previous.height });
      }
    }
    for (const band of entry.bands ?? []) {
      for (const geometry of [band.geometry, band.labelBounds]) {
        const old = bounds(geometry);
        if (!old) continue;
        const sizeX = length => value.width === previous.width ? length : length / previous.width * value.width;
        const sizeY = length => value.height === previous.height ? length : length / previous.height * value.height;
        setNumbers(geometry, { x: value.x + sizeX(old.x - previous.x), y: value.y + sizeY(old.y - previous.y),
          width: sizeX(old.width), height: sizeY(old.height) });
      }
    }
    if (bounds(entry.labelBounds) && (dx || dy)) {
      const old = bounds(entry.labelBounds);
      setNumbers(entry.labelBounds, { x: old.x + dx, y: old.y + dy });
    }
    setNumbers(entry.geometry, value);
    entry.document.changed = true;
  }

  function moveWaypoint(entry, index, value) {
    setNumbers(entry.geometry[index], value);
    entry.document.changed = true;
  }

  function insertWaypoint(entry, index, value) {
    const node = create(entry.element, DI, 'di', 'waypoint');
    setNumbers(node, value);
    entry.element.insertBefore(node, entry.geometry[index]);
    entry.geometry.splice(index, 0, node);
    entry.document.changed = true;
  }

  function removeWaypoint(entry, index) {
    entry.geometry[index].remove();
    entry.geometry.splice(index, 1);
    entry.document.changed = true;
  }

  function setLabel(entry, name, geometry) {
    if (entry.model.localName === 'textAnnotation') {
      const text = child(entry.model, MODEL, 'text') ?? entry.model.appendChild(create(entry.model, MODEL, 'bpmn', 'text'));
      if (text.textContent !== name) text.textContent = name;
    } else if (entry.model.localName === 'group') {
      const value = resolve(entry.document, entry.model, attribute(entry.model, 'categoryValueRef'));
      if (value?.localName === 'categoryValue' && attribute(value, 'value') !== name) value.setAttribute('value', name);
    } else if (!isDataAssociation(entry.model) && attribute(entry.model, 'name') !== name)
      entry.model.setAttribute('name', name);
    if (geometry) {
      entry.label ??= entry.element.appendChild(create(entry.element, BPMNDI, 'bpmndi', 'BPMNLabel'));
      entry.labelBounds ??= entry.label.appendChild(create(entry.label, DC, 'dc', 'Bounds'));
      setNumbers(entry.labelBounds, geometry);
    } else if (bounds(entry.labelBounds)) {
      entry.labelBounds.remove();
      entry.labelBounds = null;
    }
    entry.document.changed = true;
  }

  function importPath(path, location) {
    if (!location || /^[\\/]|[\\:?#]/.test(location)) return null;
    const parts = path.split('/');
    parts.pop();
    for (const name of location.split('/')) {
      const part = decodeURIComponent(name);
      if (part === '..') {
        if (!parts.length) return null;
        parts.pop();
      } else if (part && part !== '.') {
        if (/[\\/:]/.test(part)) return null;
        parts.push(part);
      }
    }
    return parts.join('/');
  }

  function missingImports(documents) {
    const missing = [];
    for (const document of documents.values()) {
      if (document.kind !== 'bpmn') continue;
      for (const item of children(document.xml.documentElement, MODEL, 'import')) {
        const type = attribute(item, 'importType');
        const kind = type === MODEL ? 'bpmn' : BpmnEditorExecutable.importKind(type);
        if (!kind) continue;
        const source = attribute(item, 'location');
        let target;
        try { target = documents.get(importPath(document.path, source)); }
        catch (error) { if (!(error instanceof URIError)) throw error; }
        if (target?.kind !== kind || attribute(target.xml.documentElement, 'targetNamespace') !== attribute(item, 'namespace'))
          missing.push(`${document.path} → ${source || '(unspecified)'}`);
      }
    }
    return missing;
  }

  function exportFile(document) {
    if (!document.changed) return document.source;
    const xml = new XMLSerializer().serializeToString(document.xml)
      .replace(/^<\?xml\s+[^?]*\?>\r?\n?/i, '');
    return new Blob(['<?xml version="1.0" encoding="UTF-8"?>\n', xml], { type: 'application/xml' });
  }

  return { MODEL, BPMNDI, DI, DC, XSI, children, child, attribute, bounds, point, create, setNumbers,
    parse, parseXml, importPath, resolve, resolveImported, reindex, diagram, isDataAssociation, routeEndpoints, localDiReference,
    moveShape, moveWaypoint, insertWaypoint, removeWaypoint,
    setLabel, missingImports, exportFile };
})();
