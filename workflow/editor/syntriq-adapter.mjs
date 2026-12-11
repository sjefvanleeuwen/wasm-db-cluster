const PIN_FIELDS = ['operation', 'version', 'registryRevision', 'evaluator', 'publicationRevision', 'schemaRevision'];

function exactPin(operation) {
  return operation && operation.kind === 'property' && operation.type === 'string' &&
    ['operation', 'version', 'evaluator', 'catalog', 'ontologyVersion', 'property', 'inputClass', 'relation', 'field']
      .every(key => typeof operation[key] === 'string' && operation[key].length > 0) &&
    Number.isSafeInteger(operation.revision) && operation.revision > 0 &&
    Number.isSafeInteger(operation.publicationRevision) && operation.publicationRevision > 0 &&
    Number.isSafeInteger(operation.schemaRevision) && operation.schemaRevision > 0;
}

function sameOntology(operation, ontology) {
  return operation.catalog === ontology?.catalog && operation.ontologyVersion === ontology?.version &&
    operation.publicationRevision === ontology?.publicationRevision &&
    operation.schemaRevision === ontology?.schemaRevision;
}

function reference(operation) {
  return Object.fromEntries(PIN_FIELDS.map(field => [field, field === 'registryRevision' ? operation.revision : operation[field]]));
}

/** Host props for @syntriq/bpmn-designer. Save persists only the host's draft. */
export function createSyntriqDesignerProps({ xml, fileName, onDraftChange, saveDraft, onSnapshot }) {
  if (typeof onDraftChange !== 'function' || typeof saveDraft !== 'function') {
    throw new TypeError('onDraftChange and saveDraft callbacks are required');
  }
  return {
    initialXml: xml,
    initialFileName: fileName,
    ...(typeof onSnapshot === 'function' ? { onSnapshot } : {}),
    onChange(nextXml) {
      if (typeof nextXml !== 'string') throw new TypeError('Designer XML must be text');
      onDraftChange({ xml: nextXml, dirty: true });
    },
    async onSave(nextXml, nextFileName) {
      if (typeof nextXml !== 'string' || typeof nextFileName !== 'string') {
        throw new TypeError('Designer save requires XML and a file name');
      }
      return await saveDraft({ xml: nextXml, fileName: nextFileName });
    },
  };
}

/** Only show registered property operations visible for this exact ontology pin. */
export function listRegisteredOperationChoices(records, ontology, expected = {}) {
  if (!Array.isArray(records)) return [];
  return records.filter(operation => exactPin(operation) && sameOntology(operation, ontology) &&
    (expected.type === undefined || operation.type === expected.type) &&
    (expected.inputClass === undefined || operation.inputClass === expected.inputClass))
    .map(operation => ({
      label: `${operation.operation}@${operation.version} · ${operation.inputClass}.${operation.property}`,
      value: reference(operation),
      type: operation.type,
    }))
    .sort((a, b) => a.label.localeCompare(b.label));
}

/** Validate selected bindings against the authorized registry snapshot already loaded by the host. */
export function diagnoseOperationBindings(bindings, records, ontology) {
  const diagnostics = [];
  const visible = new Map((Array.isArray(records) ? records : [])
    .filter(exactPin).map(operation => [`${operation.operation}\0${operation.version}`, operation]));
  if (!ontology || typeof ontology.catalog !== 'string' || typeof ontology.version !== 'string' ||
      !Number.isSafeInteger(ontology.publicationRevision) || !Number.isSafeInteger(ontology.schemaRevision)) {
    diagnostics.push({ code: 'ontology-pin-required', message: 'Select an adopted, published ontology version before validating operations.' });
    return diagnostics;
  }
  for (const binding of Array.isArray(bindings) ? bindings : []) {
    const ref = binding?.sourceOperation;
    if (!ref || typeof binding.task !== 'string' || typeof binding.input !== 'string' ||
        typeof ref.operation !== 'string' || typeof ref.version !== 'string') {
      diagnostics.push({ code: 'invalid-binding', task: binding?.task, input: binding?.input,
        message: 'An operation binding must identify a BPMN task, input, operation, and version.' });
      continue;
    }
    const key = `${ref.operation}\0${ref.version}`;
    const registered = visible.get(key);
    if (!registered) {
      diagnostics.push({ code: 'operation-unavailable', task: binding.task, input: binding.input,
        message: `Registered operation ${ref.operation}@${ref.version} is unavailable to this caller.` });
      continue;
    }
    if (!sameOntology(registered, ontology)) {
      diagnostics.push({ code: 'ontology-pin-mismatch', task: binding.task, input: binding.input,
        message: `Operation ${ref.operation}@${ref.version} is registered against a different ontology publication or adopted schema.` });
      continue;
    }
    if ((binding.type !== undefined && binding.type !== registered.type) ||
        (binding.inputClass !== undefined && binding.inputClass !== registered.inputClass)) {
      diagnostics.push({ code: 'binding-type-mismatch', task: binding.task, input: binding.input,
        message: `Operation ${ref.operation}@${ref.version} does not match the BPMN input's declared type or class.` });
      continue;
    }
    if (PIN_FIELDS.some(field => ref[field] !== reference(registered)[field])) {
      diagnostics.push({ code: 'operation-pin-mismatch', task: binding.task, input: binding.input,
        message: `Binding ${ref.operation}@${ref.version} does not match the immutable registry revision.` });
    }
  }
  return diagnostics;
}

/** Compare existing selected operations with operations explicitly registered for a candidate ontology version. */
export function compareOperationBindings(bindings, candidateOperations, candidateOntology) {
  const candidate = new Map((Array.isArray(candidateOperations) ? candidateOperations : [])
    .filter(exactPin).map(operation => [`${operation.operation}\0${operation.version}`, operation]));
  const changes = [];
  for (const binding of Array.isArray(bindings) ? bindings : []) {
    const old = binding?.sourceOperation;
    if (!old || typeof old.operation !== 'string' || typeof old.version !== 'string') continue;
    const next = candidate.get(`${old.operation}\0${old.version}`);
    if (!next || next.catalog !== candidateOntology?.catalog || next.ontologyVersion !== candidateOntology?.version ||
        next.publicationRevision !== candidateOntology?.publicationRevision ||
        next.schemaRevision !== candidateOntology?.schemaRevision) {
      changes.push({ code: 'operation-requires-rebinding', task: binding.task, input: binding.input,
        operation: `${old.operation}@${old.version}`, message: `No matching registered operation is available in ontology ${candidateOntology?.version ?? '(unselected)'}.` });
      continue;
    }
    const source = binding.operationSnapshot;
    if (source && (source.property !== next.property || source.inputClass !== next.inputClass ||
        source.type !== next.type || source.relation !== next.relation || source.field !== next.field ||
        source.evaluator !== next.evaluator)) {
      changes.push({ code: 'operation-semantics-changed', task: binding.task, input: binding.input,
        operation: `${old.operation}@${old.version}`, message: `Operation ${old.operation}@${old.version} changed its property, class, type, storage mapping, or evaluator.` });
    }
  }
  return changes;
}

export function pinWorkflowOperation(operation) {
  if (!exactPin(operation)) throw new TypeError('Expected a complete registered string-property operation');
  return reference(operation);
}

