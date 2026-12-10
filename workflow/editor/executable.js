'use strict';

const BpmnEditorExecutable = (() => {
  const { MODEL, BPMNDI, XSI, attribute, child, children, create, importPath, parseXml,
    resolve, resolveImported, reindex } = BpmnEditorDocument;
  const XSD = 'http://www.w3.org/2001/XMLSchema';
  const WSDL20 = 'http://www.w3.org/ns/wsdl';
  const WSDL11 = 'http://schemas.xmlsoap.org/wsdl/';
  const XPATH = 'http://www.w3.org/1999/XPath';
  const BUILTINS = new Set(('anyType anySimpleType string boolean decimal float double duration dateTime time date ' +
    'gYearMonth gYear gMonthDay gDay gMonth hexBinary base64Binary anyURI QName NOTATION normalizedString token ' +
    'language NMTOKEN NMTOKENS Name NCName ID IDREF IDREFS ENTITY ENTITIES integer nonPositiveInteger negativeInteger ' +
    'long int short byte nonNegativeInteger unsignedLong unsignedInt unsignedShort unsignedByte positiveInteger').split(' '));
  const assetKinds = new Map([
    [XSD, ['xsd', 'schema']],
    [WSDL20, ['wsdl20', 'description']],
    [WSDL11, ['wsdl11', 'definitions']]
  ]);
  const NCNAME = /^[\p{L}_][\p{L}\p{M}\p{N}_.\-\u00b7\u203f\u2040]*$/u;

  function importKind(type) {
    if (type === 'http://www.w3.org/TR/wsdl20/') return 'wsdl20';
    return assetKinds.get(type)?.[0];
  }

  async function parseAsset(path, file) {
    const xml = await parseXml(path, file);
    const root = xml.documentElement;
    const [kind, name] = assetKinds.get(root.namespaceURI) ?? [];
    if (root.localName !== name) throw new Error(`${path} must contain an XML Schema or WSDL definition.`);
    return { kind, path, source: file, xml, changed: false };
  }

  function schemaAsset(name) {
    return /\.(?:xsd|wsdl|wsdl2)$/i.test(name);
  }

  function qname(scope, value) {
    const parts = value.trim().split(':');
    if (parts.length !== 2 || !parts.every(part => NCNAME.test(part))) return null;
    const [prefix, local] = parts;
    const namespace = scope.lookupNamespaceURI(prefix);
    return namespace ? { namespace, local } : null;
  }

  function explicitImports(model, files, namespace, kinds) {
    const result = [];
    for (const declaration of children(model.xml.documentElement, MODEL, 'import')) {
      if (attribute(declaration, 'namespace') !== namespace) continue;
      const kind = importKind(attribute(declaration, 'importType'));
      if (!kinds.includes(kind)) continue;
      try {
        const candidate = files.get(importPath(model.path, attribute(declaration, 'location')));
        if (candidate?.kind === kind && attribute(candidate.xml.documentElement, 'targetNamespace') === namespace &&
            !result.includes(candidate)) result.push(candidate);
      } catch (error) {
        if (!(error instanceof URIError)) throw error;
      }
    }
    return result;
  }

  function schemaType(model, files, scope, value) {
    const match = qname(scope, value);
    if (!match) return null;
    const { namespace, local } = match;
    if (namespace === XSD && BUILTINS.has(local)) return { local, namespace };
    const declarations = declarationsIn(explicitImports(model, files, namespace, ['xsd']), namespace, local);
    return declarations.length === 1 ? declarations[0] : null;
  }

  function declarationsIn(assets, namespace, local, kinds = ['complexType', 'simpleType', 'element']) {
    return assets.flatMap(asset => Array.from(asset.xml.documentElement.children).filter(node =>
      node.namespaceURI === XSD && kinds.includes(node.localName) && attribute(node, 'name') === local)
      .map(node => ({ local, namespace, asset, node })));
  }

  function wsdlInterface(model, files, scope, value) {
    const match = qname(scope, value);
    if (!match) return null;
    const { namespace, local } = match;
    const definitions = explicitImports(model, files, namespace, ['wsdl20', 'wsdl11']).flatMap(asset =>
      children(asset.xml.documentElement, asset.kind === 'wsdl20' ? WSDL20 : WSDL11,
        asset.kind === 'wsdl20' ? 'interface' : 'portType').filter(node => attribute(node, 'name') === local)
        .map(node => ({ asset, node, namespace, local })));
    return definitions.length === 1 ? definitions[0] : null;
  }

  function wsdlOperation(context, scope, value) {
    if (!context) return null;
    const match = qname(scope, value);
    if (!match || match.namespace !== context.namespace) return null;
    const options = children(context.node, context.node.namespaceURI, 'operation')
      .filter(node => attribute(node, 'name') === match.local);
    return options.length === 1 ? options[0] : null;
  }

  function typeTarget(model, files, node) {
    const subject = resolveImported(model, files, node, attribute(node, 'itemSubjectRef'));
    return subject?.localName === 'itemDefinition' ? subject : null;
  }

  function validateType(model, files, node, value) {
    const previous = typeTarget(model, files, node);
    const old = attribute(previous, 'structureRef');
    if (value === old) return false;
    if (value && !schemaType(model, files, node, value))
      throw new Error('Choose a declared XML Schema element or type QName from a local import.');
    return true;
  }

  function freshElement(model, parent, kind, attributes, before) {
    const created = create(parent, MODEL, 'bpmn', kind);
    const ids = new Set(Array.from(model.xml.querySelectorAll('[id]'), node => attribute(node, 'id')));
    let number = 1;
    while (ids.has(`${kind}_${number}`)) number += 1;
    created.setAttribute('id', `${kind}_${number}`);
    for (const [key, value] of Object.entries(attributes)) created.setAttribute(key, value);
    parent.insertBefore(created, before ?? null);
    reindex(model);
    return created;
  }

  function freshRoot(model, kind, attributes) {
    const root = model.xml.documentElement;
    const boundary = Array.from(root.children).find(node => node.namespaceURI === BPMNDI ||
      node.namespaceURI === MODEL && node.localName === 'relationship');
    return freshElement(model, root, kind, attributes, boundary);
  }

  function setType(model, node, value) {
    if (!value) {
      node.removeAttribute('itemSubjectRef');
      return;
    }
    const localPrefix = value.split(':')[0];
    const item = freshRoot(model, 'itemDefinition', { structureRef: value });
    const namespace = node.lookupNamespaceURI(localPrefix);
    if (item.lookupNamespaceURI(localPrefix) !== namespace)
      item.setAttributeNS('http://www.w3.org/2000/xmlns/', `xmlns:${localPrefix}`, namespace);
    node.setAttribute('itemSubjectRef', attribute(item, 'id'));
  }

  function serviceBinding(model, files, task, value) {
    const operation = resolveImported(model, files, task, value);
    if (operation?.localName !== 'operation' || operation.parentElement?.localName !== 'interface') return null;
    const iface = operation.parentElement;
    const owner = model.xml === operation.ownerDocument ? model : Array.from(files.values()).find(file => file.xml === operation.ownerDocument);
    if (!owner) return null;
    const input = child(operation, MODEL, 'inMessageRef');
    const message = input && resolveImported(owner, files, input, input.textContent);
    if (message?.localName !== 'message') return null;
    const imported = wsdlInterface(owner, files, iface, attribute(iface, 'implementationRef'));
    const target = wsdlOperation(imported, operation, attribute(operation, 'implementationRef'));
    return { operation, iface, imported, target };
  }

  function describeService(model, files, task, value) {
    if (!value) return '';
    const binding = serviceBinding(model, files, task, value);
    if (!binding?.target) return 'Unresolved BPMN or WSDL operation.';
    return `${binding.imported.asset.path} · ${binding.imported.local} / ${attribute(binding.target, 'name')}`;
  }

  function validateService(model, files, task, value) {
    if (value === attribute(task, 'operationRef')) return false;
    if (value && !serviceBinding(model, files, task, value)?.target)
      throw new Error('Choose a BPMN operation with an interface and operation resolved in an imported WSDL.');
    return true;
  }

  function setService(task, value) {
    if (value) task.setAttribute('operationRef', value);
    else task.removeAttribute('operationRef');
  }

  function availableWsdlOperations(files) {
    const operations = [];
    for (const asset of files.values()) {
      if (asset.kind !== 'wsdl20') continue;
      const namespace = attribute(asset.xml.documentElement, 'targetNamespace');
      if (!namespace) continue;
      for (const iface of children(asset.xml.documentElement, WSDL20, 'interface')) {
        const name = attribute(iface, 'name');
        if (!NCNAME.test(name)) continue;
        for (const operation of children(iface, WSDL20, 'operation')) {
          const local = attribute(operation, 'name');
          const inputs = children(operation, WSDL20, 'input');
          const outputs = children(operation, WSDL20, 'output');
          if (!NCNAME.test(local) || inputs.length !== 1 || outputs.length > 1) continue;
          operations.push({ asset, iface, operation, name, local, namespace, input: inputs[0], output: outputs[0],
            key: JSON.stringify([asset.path, name, local]), label: `${name} / ${local} · ${asset.path}` });
        }
      }
    }
    return operations;
  }

  function wsdlMessage(files, message, name) {
    if (!message) return null;
    const type = attribute(message, 'element');
    if (!type || ['#any', '#none'].includes(type)) return { name };
    const qualified = qname(message, type);
    const schemas = qualified && Array.from(files.values()).filter(asset => asset.kind === 'xsd' &&
      attribute(asset.xml.documentElement, 'targetNamespace') === qualified.namespace);
    const matches = schemas ? declarationsIn(schemas, qualified.namespace, qualified.local, ['element']) : [];
    if (matches.length !== 1) throw new Error(`The WSDL message element ${type} must resolve to one loaded XML Schema element.`);
    return { name, structure: matches[0] };
  }

  function verifyNewService(files, key) {
    const operation = availableWsdlOperations(files).find(entry => entry.key === key);
    if (!operation) throw new Error('Choose a supported local WSDL 2.0 operation.');
    return { ...operation, input: wsdlMessage(files, operation.input, `${operation.local} input`),
      output: wsdlMessage(files, operation.output, `${operation.local} output`) };
  }

  function relativeLocation(model, asset) {
    const source = model.path.split('/').slice(0, -1);
    const target = asset.path.split('/');
    while (source.length && source[0] === target[0]) {
      source.shift();
      target.shift();
    }
    return [...source.map(() => '..'), ...target.map(encodeURIComponent)].join('/');
  }

  function useImport(model, asset, namespace, type) {
    const root = model.xml.documentElement;
    const location = relativeLocation(model, asset);
    for (const previous of children(root, MODEL, 'import')) {
      if (attribute(previous, 'namespace') !== namespace || importKind(attribute(previous, 'importType')) !== asset.kind) continue;
      try {
        if (importPath(model.path, attribute(previous, 'location')) === asset.path) return;
      } catch (error) {
        if (!(error instanceof URIError)) throw error;
      }
    }
    const declaration = create(root, MODEL, 'bpmn', 'import');
    declaration.setAttribute('namespace', namespace);
    declaration.setAttribute('location', location);
    declaration.setAttribute('importType', type);
    const before = Array.from(root.children).find(node => node.namespaceURI !== MODEL || node.localName !== 'import');
    root.insertBefore(declaration, before ?? null);
  }

  function qualifiedName(model, namespace, local, stem, scope = model.xml.documentElement) {
    const root = model.xml.documentElement;
    let prefix = scope.lookupPrefix(namespace);
    if (!prefix) {
      let n = 1;
      while (scope.lookupNamespaceURI(`${stem}${n}`) || root.lookupNamespaceURI(`${stem}${n}`)) n += 1;
      prefix = `${stem}${n}`;
      root.setAttributeNS('http://www.w3.org/2000/xmlns/', `xmlns:${prefix}`, namespace);
    }
    return `${prefix}:${local}`;
  }

  function createMessage(model, descriptor) {
    const attributes = { name: descriptor.name };
    if (descriptor.structure) {
      const { asset, namespace, local } = descriptor.structure;
      useImport(model, asset, namespace, XSD);
      const structureRef = qualifiedName(model, namespace, local, 'types');
      const root = model.xml.documentElement;
      const prior = children(root, MODEL, 'itemDefinition').find(item => {
        const ref = qname(item, attribute(item, 'structureRef'));
        return ref?.namespace === namespace && ref.local === local;
      });
      attributes.itemRef = attribute(prior || freshRoot(model, 'itemDefinition', { structureRef }), 'id');
    }
    return freshRoot(model, 'message', attributes);
  }

  function createServiceBinding(model, files, task, binding) {
    const { asset, namespace, name, local, input, output } = binding;
    useImport(model, asset, namespace, 'http://www.w3.org/TR/wsdl20/');
    const root = model.xml.documentElement;
    const existing = children(root, MODEL, 'interface').find(current =>
      wsdlInterface(model, files, current, attribute(current, 'implementationRef'))?.node === binding.iface);
    const iface = existing ?? freshRoot(model, 'interface', {
      name, implementationRef: qualifiedName(model, namespace, name, 'wsdl')
    });
    let operation = children(iface, MODEL, 'operation').find(node => {
      if (wsdlOperation({ namespace, node: binding.iface }, node, attribute(node, 'implementationRef')) !== binding.operation) return false;
      const current = child(node, MODEL, 'inMessageRef');
      return current && resolveImported(model, files, current, current.textContent)?.localName === 'message';
    });
    if (!operation) {
      const required = createMessage(model, input);
      const response = output ? createMessage(model, output) : null;
      operation = freshElement(model, iface, 'operation', { name: local,
        implementationRef: qualifiedName(model, namespace, local, 'wsdl', iface) });
      const incoming = operation.appendChild(create(operation, MODEL, 'bpmn', 'inMessageRef'));
      incoming.textContent = attribute(required, 'id');
      if (response) {
        const outgoing = operation.appendChild(create(operation, MODEL, 'bpmn', 'outMessageRef'));
        outgoing.textContent = attribute(response, 'id');
      }
    }
    setService(task, attribute(operation, 'id'));
    for (const [direction, output] of [['in', false], ['out', true]]) {
      const ref = child(operation, MODEL, `${direction}MessageRef`);
      const message = ref && resolveImported(model, files, ref, ref.textContent);
      if (!message || children(child(task, MODEL, 'ioSpecification'), MODEL, output ? 'dataOutput' : 'dataInput').length)
        continue;
      const item = resolveImported(model, files, message, attribute(message, 'itemRef'));
      const port = BpmnEditorAuthoring.addActivityPort(model, task, output);
      const name = attribute(message, 'name');
      if (name) port.setAttribute('name', name);
      if (item?.ownerDocument === model.xml) port.setAttribute('itemSubjectRef', attribute(item, 'id'));
    }
    reindex(model);
  }

  function mapping(association) {
    return {
      transformation: child(association, MODEL, 'transformation')?.textContent ?? '',
      rows: children(association, MODEL, 'assignment').map((data, index) => ({
        index,
        from: child(data, MODEL, 'from')?.textContent ?? '',
        to: child(data, MODEL, 'to')?.textContent ?? ''
      }))
    };
  }

  function validateMapping(node, changes) {
    const previous = mapping(node).rows;
    if (changes.rows.some(row => {
      const before = previous[row.index];
      return (row.from !== before?.from || row.to !== before?.to) && Boolean(row.from.trim()) !== Boolean(row.to.trim());
    }))
      throw new Error('An XPath assignment needs both From and To expressions.');
  }

  function writeXPath(parent, kind, value, before = null) {
    const previous = child(parent, MODEL, kind);
    if (previous?.textContent === value) return;
    if (!value.trim()) {
      previous?.remove();
      return;
    }
    const target = previous ?? parent.insertBefore(create(parent, MODEL, 'bpmn', kind), before);
    if (kind !== 'transformation') {
      const prefix = target.lookupPrefix(MODEL) || 'bpmn';
      if (!target.lookupPrefix(MODEL)) target.setAttributeNS('http://www.w3.org/2000/xmlns/', 'xmlns:bpmn', MODEL);
      target.setAttributeNS(XSI, 'xsi:type', `${prefix}:tFormalExpression`);
    }
    target.setAttribute('language', XPATH);
    target.textContent = value;
  }

  function setMapping(node, changes) {
    const previous = children(node, MODEL, 'assignment');
    writeXPath(node, 'transformation', changes.transformation, previous[0] ?? null);
    const current = changes.rows.filter(row => row.from.trim() || row.to.trim());
    const kept = new Set(current.map(row => row.index));
    for (const [index, assignment] of previous.entries()) if (!kept.has(index)) assignment.remove();
    for (const row of current) {
      const expression = row.index === null ? node.appendChild(create(node, MODEL, 'bpmn', 'assignment')) : previous[row.index];
      writeXPath(expression, 'from', row.from, child(expression, MODEL, 'to') ?? null);
      writeXPath(expression, 'to', row.to);
    }
  }

  function loopExpressions(activity) {
    const standard = child(activity, MODEL, 'standardLoopCharacteristics');
    const multi = child(activity, MODEL, 'multiInstanceLoopCharacteristics');
    return {
      condition: child(standard, MODEL, 'loopCondition')?.textContent ?? '',
      cardinality: child(multi, MODEL, 'loopCardinality')?.textContent ?? '',
      completion: child(multi, MODEL, 'completionCondition')?.textContent ?? ''
    };
  }

  function setLoopExpressions(activity, fields) {
    const standard = child(activity, MODEL, 'standardLoopCharacteristics');
    if (standard) writeXPath(standard, 'loopCondition', fields.condition);
    const multi = child(activity, MODEL, 'multiInstanceLoopCharacteristics');
    if (multi) {
      const before = Array.from(multi.children).find(node => node.namespaceURI === MODEL &&
        !['documentation', 'extensionElements'].includes(node.localName));
      writeXPath(multi, 'loopCardinality', fields.cardinality, before ?? null);
      writeXPath(multi, 'completionCondition', fields.completion);
    }
  }

  function diagnostics(model, files) {
    const messages = [];
    for (const node of model.index.values()) {
      const id = attribute(node, 'id');
      if (node?.localName === 'itemDefinition' && attribute(node, 'structureRef') &&
          !schemaType(model, files, node, attribute(node, 'structureRef'))) messages.push(`${id} XML Schema type`);
      if (node?.localName === 'serviceTask' && attribute(node, 'operationRef') &&
          !serviceBinding(model, files, node, attribute(node, 'operationRef'))?.target) messages.push(`${id} WSDL operation`);
    }
    return messages;
  }

  return { importKind, parseAsset, schemaAsset, typeTarget, validateType, setType, describeService, validateService,
    setService, availableWsdlOperations, verifyNewService, createServiceBinding, mapping, validateMapping, setMapping,
    loopExpressions, setLoopExpressions, writeXPath, diagnostics };
})();
