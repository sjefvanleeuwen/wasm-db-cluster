'use strict';

(() => {
  const documentModel = BpmnEditorDocument;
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
  const boundsKeys = ['x', 'y', 'width', 'height'];
  let documents = new Map();
  let current = null;
  let entries = [];
  let selection = -1;
  let drag = null;
  let loadId = 0;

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
    return documentModel.attribute(entry.model, 'name');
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
    return ['startEvent', 'endEvent', 'exclusiveGateway'].includes(entry.model.localName)
      ? { x: box.x + box.width / 2 - 60, y: box.y + box.height + 5, width: 120, height: 18 }
      : { x: box.x + 5, y: box.y + 5, width: box.width - 10, height: box.height - 10 };
  }

  function geometryFor(entry) {
    if (entry.kind === 'edge') return entry.geometry.map(documentModel.point);
    const { x, y, width, height } = documentModel.bounds(entry.geometry);
    return [{ x, y }, { x: x + width, y: y + height }];
  }

  function fit() {
    const points = entries.flatMap(entry => {
      const geometry = geometryFor(entry);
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

  function drawShape(group, entry, box) {
    const { x, y, width, height } = box;
    const cx = x + width / 2;
    const cy = y + height / 2;
    switch (entry.model.localName) {
      case 'startEvent':
      case 'endEvent':
        group.append(svg('ellipse', { cx, cy, rx: width / 2, ry: height / 2,
          class: entry.model.localName === 'endEvent' ? 'shape end-event' : 'shape' }));
        return;
      case 'exclusiveGateway':
        group.append(svg('polygon', { points: `${cx},${y} ${x + width},${cy} ${cx},${y + height} ${x},${cy}`, class: 'shape' }));
        if (['true', '1'].includes(documentModel.attribute(entry.element, 'isMarkerVisible'))) {
          group.append(svg('path', { class: 'symbol',
            d: `M ${cx - 6},${cy - 6} l 12,12 m 0,-12 l -12,12` }));
        }
        return;
      default:
        group.append(svg('rect', { ...box, rx: 9, class: entry.model.localName === 'callActivity' ? 'shape call-activity' : 'shape' }));
    }
    if (entry.model.localName === 'userTask') {
      group.append(svg('path', { class: 'symbol', transform: `translate(${x + 8},${y + 6})`,
        d: 'M 7,5 a 3,3 0 1 0 0,-6 a 3,3 0 1 0 0,6 M 1,16 v -4 a 6,6 0 0 1 12,0 v 4 z M 4,16 v -4 M 10,16 v -4' }));
    } else if (entry.model.localName === 'serviceTask') {
      group.append(svg('path', { class: 'symbol', transform: `translate(${x + 8},${y + 7})`,
        d: 'M 6,0 l 2,0 l .6,2 l 1.5,.9 l 2,-.4 l 1,1.8 l -1.4,1.5 v 1.8 l 1.4,1.5 l -1,1.8 l -2,-.4 l -1.5,.9 l -.6,2 h -2 l -.6,-2 l -1.5,-.9 l -2,.4 l -1,-1.8 l 1.4,-1.5 v -1.8 l -1.4,-1.5 l 1,-1.8 l 2,.4 l 1.5,-.9 z M 7,4 a 2.5,2.5 0 1 0 0,5 a 2.5,2.5 0 1 0 0,-5' }));
    } else if (entry.model.localName === 'callActivity') {
      group.append(svg('path', { class: 'symbol', transform: `translate(${cx - 6},${y + height - 14})`,
        d: 'M 0,0 h 12 v 12 h -12 z M 2.5,6 h 7 M 6,2.5 v 7' }));
    }
  }

  function drawLabel(group, entry, dx = 0, dy = 0) {
    const text = labelOf(entry);
    if (!text) return;
    const { x, y, width, height } = textBounds(entry);
    const label = svg('text', { x: x + dx + width / 2, y: y + dy + height / 2,
      'text-anchor': 'middle', 'dominant-baseline': 'central', class: 'label' });
    label.textContent = text;
    group.append(label);
  }

  function render() {
    const order = entries.map((entry, index) => ({ entry, index }));
    order.sort((a, b) => Number(a.entry.kind === 'shape') - Number(b.entry.kind === 'shape'));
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
        group.append(svg('polyline', { points: line, class: 'edge' }), svg('polyline', { points: line, class: 'edge-hit' }));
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
      field('label').value = labelOf(entry);
      control('shape-fields').hidden = entry.kind !== 'shape';
      control('route-fields').hidden = entry.kind !== 'edge';
      if (entry.kind === 'shape') fillBounds('shape', documentModel.bounds(entry.geometry));
      else fillWaypoints(entry.geometry.map((node, original) => ({ ...documentModel.point(node), original })));
      useLabelBounds.checked = !!documentModel.bounds(entry.labelBounds);
      control('label-fields').hidden = !useLabelBounds.checked;
      fillBounds('label', textBounds(entry));
    }
    if (draw) render();
  }

  function listElements() {
    elementPicker.replaceChildren(option(-1, 'Select an element'), ...entries.map((entry, index) =>
      option(index, `${labelOf(entry) || entry.id} (${entry.model.localName})`)));
    elementPicker.disabled = !entries.length;
  }

  function openDiagram() {
    const snapshot = documentModel.diagram(current, Number(diagramPicker.value));
    entries = snapshot.entries;
    const missing = documentModel.missingImports(documents);
    const hints = [];
    if (!entries.length) hints.push('This document has no supported diagram elements.');
    if (snapshot.skipped) hints.push(`${snapshot.skipped} unsupported or unresolved diagram elements were preserved.`);
    if (missing.length) hints.push(`Missing local imports: ${missing.join('; ')}.`);
    status(hints.join(' ') || `${current.path} · ${entries.length} diagram elements`);
    listElements();
    fit();
    select(-1);
  }

  function openDocument() {
    current = documents.get(documentPicker.value);
    diagramPicker.replaceChildren(...current.diagrams.map((diagram, index) =>
      option(index, documentModel.attribute(diagram, 'name') || documentModel.attribute(diagram, 'id') || `Diagram ${index + 1}`)));
    diagramPicker.disabled = !current.diagrams.length;
    control('save-file').disabled = false;
    control('save-folder').disabled = typeof window.showDirectoryPicker !== 'function';
    openDiagram();
  }

  async function load(files, folder) {
    const id = ++loadId;
    try {
      if (files.length > 64) throw new Error('A folder can contain at most 64 BPMN documents.');
      const loaded = await Promise.all(files.map(source => {
        const path = folder ? source.webkitRelativePath.split('/').slice(1).join('/') : source.name;
        return documentModel.parse(path, source);
      }));
      if (!loaded.length) throw new Error('No BPMN files found.');
      if (id !== loadId) return;
      documents = new Map(loaded.map(file => [file.path, file]));
      documentPicker.replaceChildren(...loaded.map(file => option(file.path, file.path)));
      documentPicker.disabled = false;
      documentPicker.value = (loaded.find(file => file.diagrams.length) ?? loaded[0]).path;
      openDocument();
    } catch (error) {
      if (id === loadId) status(error.message);
    }
  }

  function download() {
    const link = document.createElement('a');
    link.href = URL.createObjectURL(documentModel.exportFile(current));
    link.download = current.path.split('/').at(-1);
    document.body.append(link);
    link.click();
    link.remove();
    setTimeout(() => URL.revokeObjectURL(link.href), 1000);
    status(`Saved ${current.path}.`);
  }

  async function writeFolder() {
    const snapshot = Array.from(documents.values(), file => ({ path: file.path, data: documentModel.exportFile(file) }));
    const button = control('save-folder');
    const created = [];
    button.disabled = true;
    try {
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
      status(`Exported ${snapshot.length} BPMN documents.`);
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
      if (waypoint !== undefined) documentModel.moveWaypoint(entry, waypoint, position);
      else {
        const box = documentModel.bounds(entry.geometry);
        documentModel.moveShape(entry, { ...box, x: box.x + offset.x, y: box.y + offset.y }, entries);
      }
      status(`Edited ${current.path}.`);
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
  control('open-folder').addEventListener('change', event => {
    const files = Array.from(event.target.files).filter(file => /(?:\.bpmn|\.bpmn20\.xml)$/i.test(file.name));
    event.target.value = '';
    load(files, true);
  });
  control('save-file').addEventListener('click', download);
  control('save-folder').addEventListener('click', writeFolder);
  documentPicker.addEventListener('change', openDocument);
  diagramPicker.addEventListener('change', openDiagram);
  elementPicker.addEventListener('change', () => select(Number(elementPicker.value)));
  useLabelBounds.addEventListener('change', () => {
    control('label-fields').hidden = !useLabelBounds.checked;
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
      let label = useLabelBounds.checked ? readBounds('label') : null;
      if (entry.kind === 'shape') {
        const previous = documentModel.bounds(entry.geometry);
        const next = readBounds('shape');
        const initialLabel = documentModel.bounds(entry.labelBounds);
        if (label && initialLabel && boundsKeys.every(key => label[key] === initialLabel[key]))
          label = { ...label, x: label.x + next.x - previous.x, y: label.y + next.y - previous.y };
        documentModel.moveShape(entry, next, entries);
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
      documentModel.setLabel(entry, field('label').value, label);
      listElements();
      fit();
      select(selection);
      status(`Edited ${current.path}.`);
    } catch (error) {
      status(error.message);
    }
  });
})();
