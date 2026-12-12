const PIN_FIELDS = ['operation', 'version', 'registryRevision', 'evaluator', 'publicationRevision', 'schemaRevision'];
const SUPPORTED_EVALUATOR = 'raftdb-ontology-property-v1';

function exactOperation(operation) {
  return operation && operation.kind === 'property' && operation.type === 'string' &&
    operation.evaluator === SUPPORTED_EVALUATOR &&
    ['tenant', 'operation', 'version', 'catalog', 'ontologyVersion', 'property', 'inputClass', 'type', 'relation', 'field', 'evaluator']
      .every(key => typeof operation[key] === 'string' && operation[key].length > 0) &&
    ['revision', 'publicationRevision', 'schemaRevision']
      .every(key => Number.isSafeInteger(operation[key]) && operation[key] > 0);
}

function sameOntology(operation, ontology) {
  return operation.tenant === ontology?.tenant && operation.catalog === ontology?.catalog &&
    operation.ontologyVersion === ontology?.version &&
    operation.publicationRevision === ontology?.publicationRevision &&
    operation.schemaRevision === ontology?.schemaRevision;
}

function validLookup(snapshot, ontology) {
  return snapshot && snapshot.tenant === ontology?.tenant && snapshot.catalog === ontology?.catalog &&
    snapshot.ontologyVersion === ontology?.version && Number.isSafeInteger(snapshot.revision) &&
    Number.isSafeInteger(snapshot.checkpointRevision) && Array.isArray(snapshot.operations);
}

function reference(operation) {
  return Object.fromEntries(PIN_FIELDS.map(field => [field,
    field === 'registryRevision' ? operation.revision : operation[field]]));
}

function operationKey(operation) {
  return `${operation.operation}\0${operation.version}`;
}

/** Props for @syntriq/bpmn-designer. Save persists only the host's local BPMN draft. */
export function createSyntriqDesignerProps({ xml, fileName, onDraftChange, saveDraft, onSnapshot }) {
  if (typeof onDraftChange !== 'function' || typeof saveDraft !== 'function')
    throw new TypeError('onDraftChange and saveDraft callbacks are required');
  return {
    initialXml: xml,
    initialFileName: fileName,
    ...(typeof onSnapshot === 'function' ? { onSnapshot } : {}),
    onChange(nextXml) {
      if (typeof nextXml !== 'string') throw new TypeError('Designer XML must be text');
      onDraftChange({ xml: nextXml, dirty: true });
    },
    async onSave(nextXml, nextFileName) {
      if (typeof nextXml !== 'string' || typeof nextFileName !== 'string')
        throw new TypeError('Designer save requires XML and a file name');
      return await saveDraft({ xml: nextXml, fileName: nextFileName });
    },
  };
}

/** Operation choices from a caller-authorized workflowOperations response at one exact ontology pin. */
export function listRegisteredOperationChoices(snapshot, ontology, expected = {}) {
  if (!validLookup(snapshot, ontology)) return [];
  return snapshot.operations.filter(operation => exactOperation(operation) && sameOntology(operation, ontology) &&
      (expected.type === undefined || operation.type === expected.type) &&
      (expected.inputClass === undefined || operation.inputClass === expected.inputClass))
    .map(operation => ({
      label: `${operation.operation}@${operation.version} · ${operation.inputClass}.${operation.property} (${operation.type})`,
      value: reference(operation),
      type: operation.type,
    }))
    .sort((a, b) => a.label.localeCompare(b.label));
}

/** Draft-only checks against the same caller-authorized registry snapshot. Server publication remains authoritative. */
export function diagnoseOperationBindings(bindings, snapshot, ontology) {
  if (!Array.isArray(bindings) || bindings.length === 0) return [];
  const diagnostics = [];
  if (!ontology || ['tenant', 'catalog', 'version'].some(key => typeof ontology[key] !== 'string' || !ontology[key]) ||
      !Number.isSafeInteger(ontology.publicationRevision) || !Number.isSafeInteger(ontology.schemaRevision)) {
    return [{ code: 'ontology-pin-required', message: 'Select an adopted, published ontology version before validating operations.' }];
  }
  if (!validLookup(snapshot, ontology)) {
    return [{ code: 'operation-catalog-unavailable', message: 'Load registered operations for this tenant and exact ontology publication before validating bindings.' }];
  }
  const visible = new Map(snapshot.operations.filter(exactOperation).map(operation => [operationKey(operation), operation]));
  for (const binding of bindings) {
    const ref = binding?.sourceOperation;
    if (!ref || typeof binding.task !== 'string' || typeof binding.input !== 'string' ||
        typeof ref.operation !== 'string' || typeof ref.version !== 'string') {
      diagnostics.push({ code: 'invalid-binding', task: binding?.task, input: binding?.input,
        message: 'An operation binding must identify a BPMN task, input, operation, and version.' });
      continue;
    }
    const operation = visible.get(operationKey(ref));
    if (!operation) {
      diagnostics.push({ code: 'operation-unavailable', task: binding.task, input: binding.input,
        message: `Registered operation ${ref.operation}@${ref.version} is unavailable to this caller or ontology version.` });
      continue;
    }
    if (!sameOntology(operation, ontology)) {
      diagnostics.push({ code: 'ontology-pin-mismatch', task: binding.task, input: binding.input,
        message: `Operation ${ref.operation}@${ref.version} is registered against a different ontology publication or adopted schema.` });
      continue;
    }
    if ((binding.type !== undefined && binding.type !== operation.type) ||
        (binding.inputClass !== undefined && binding.inputClass !== operation.inputClass)) {
      diagnostics.push({ code: 'binding-type-mismatch', task: binding.task, input: binding.input,
        message: `Operation ${ref.operation}@${ref.version} does not match the BPMN input's declared type or class.` });
      continue;
    }
    if (PIN_FIELDS.some(field => ref[field] !== reference(operation)[field])) {
      diagnostics.push({ code: 'operation-pin-mismatch', task: binding.task, input: binding.input,
        message: `Binding ${ref.operation}@${ref.version} does not match the immutable registry revision.` });
    }
  }
  return diagnostics;
}

/** Compare immutable bindings when an author selects a candidate ontology publication. */
export function compareOperationBindings(bindings, snapshot, candidateOntology) {
  if (!Array.isArray(bindings) || bindings.length === 0) return [];
  if (!validLookup(snapshot, candidateOntology)) return bindings.map(binding => ({
    code: 'operation-catalog-unavailable', task: binding?.task, input: binding?.input,
    message: 'Load registered operations for the candidate tenant and ontology publication before comparing bindings.',
  }));
  const candidate = new Map(snapshot.operations.filter(exactOperation)
    .map(operation => [operationKey(operation), operation]));
  const changes = [];
  for (const binding of bindings) {
    const old = binding?.sourceOperation;
    if (!old || typeof old.operation !== 'string' || typeof old.version !== 'string') continue;
    const next = candidate.get(operationKey(old));
    if (!next || !sameOntology(next, candidateOntology)) {
      changes.push({ code: 'operation-requires-rebinding', task: binding.task, input: binding.input,
        operation: `${old.operation}@${old.version}`,
        message: `No matching registered operation is available in ontology ${candidateOntology.version}.` });
      continue;
    }
    const saved = binding.operationSnapshot;
    if (saved && ['kind', 'type', 'property', 'inputClass', 'relation', 'field', 'evaluator'].some(key => saved[key] !== next[key])) {
      changes.push({ code: 'operation-semantics-changed', task: binding.task, input: binding.input,
        operation: `${old.operation}@${old.version}`,
        message: `Operation ${old.operation}@${old.version} changed its property, class, type, storage mapping, or evaluator.` });
    }
  }
  return changes;
}

export function pinWorkflowOperation(operation) {
  if (!exactOperation(operation)) throw new TypeError('Expected a complete registered string-property operation');
  return reference(operation);
}


function requiredScopeText(value, label) {
  if (typeof value !== 'string' || value.length === 0 || value.length > 256 || value.trim() !== value) {
    throw new TypeError(`${label} must be a non-empty scoped identifier`);
  }
  return value;
}

function readRevision(options) {
  if (Object.hasOwn(options, 'revision') &&
      (!Number.isSafeInteger(options.revision) || options.revision < 0)) {
    throw new TypeError('revision must be a non-negative safe integer');
  }
  return Object.hasOwn(options, 'revision') ? { revision: options.revision } : {};
}

function rejectTenantOverride(options) {
  if (Object.hasOwn(options, 'tenant')) throw new TypeError('tenant is fixed when the workflow API is created');
}

const PUBLISH_IDENTIFIER = /^[A-Za-z0-9][A-Za-z0-9_-]{0,47}$/;
function publishPackage(options, tenant) {
  rejectTenantOverride(options);
  for (const key of ['definition', 'version', 'draft']) {
    if (typeof options[key] !== 'string' || !PUBLISH_IDENTIFIER.test(options[key]))
      throw new TypeError(`${key} must be a valid workflow identifier`);
  }
  const ontology = options.ontology;
  if (!ontology || ontology.tenant !== tenant ||
      typeof ontology.catalog !== 'string' || !PUBLISH_IDENTIFIER.test(ontology.catalog) ||
      typeof ontology.version !== 'string' || !PUBLISH_IDENTIFIER.test(ontology.version))
    throw new TypeError('publish requires the selected ontology pin for this tenant');
  const bindings = options.bindings;
  if (!bindings || typeof bindings !== 'object' || Array.isArray(bindings) ||
      bindings.ontology?.catalog !== ontology.catalog || bindings.ontology?.version !== ontology.version ||
      !Array.isArray(bindings.tasks))
    throw new TypeError('workflow bindings must match the selected ontology and include task bindings');
  const files = options.files;
  if (!files || typeof files !== 'object' || Array.isArray(files))
    throw new TypeError('publish requires a workflow project file map');
  const paths = Object.keys(files);
  if (!paths.length || paths.length > 64 || paths.some(path => typeof path !== 'string' || !path || path.startsWith('/') ||
      path.includes('\\\\') || path.split('/').some(part => !part || part === '.' || part === '..') ||
      typeof files[path] !== 'string' || !/^(?:[A-Za-z0-9+/]{4})*(?:[A-Za-z0-9+/]{2}==|[A-Za-z0-9+/]{3}=)?$/.test(files[path])))
    throw new TypeError('workflow project files must use safe paths and base64 content');
  if (typeof options.entry !== 'string' || !paths.includes(options.entry))
    throw new TypeError('publish entry must name a project file');
  const payload = {
    tenant, definition: options.definition, version: options.version, draft: options.draft,
    entry: options.entry, files: { ...files }, bindings: structuredClone(bindings),
  };
  if (new TextEncoder().encode(JSON.stringify(payload)).length > 5 * 1024 * 1024)
    throw new TypeError('workflow publish package exceeds the gateway request limit');
  return Object.freeze(payload);
}

/**
 * Authenticated host bridge for workflow registry reads and staged draft validation.
 * The execute callback owns the caller's existing auth context and fixed gateway route.
 */
export function createWorkflowDesignerApi({ tenant, execute, publish }) {
  const fixedTenant = requiredScopeText(tenant, 'tenant');
  if (typeof execute !== 'function') throw new TypeError('execute callback is required');

  async function send(command) {
    return await execute(Object.freeze({ ...command, tenant: fixedTenant }));
  }

  return Object.freeze({
    async listOperations(options = {}) {
      rejectTenantOverride(options);
      return send({
        op: 'workflowOperations',
        catalog: requiredScopeText(options.catalog, 'catalog'),
        ontologyVersion: requiredScopeText(options.ontologyVersion, 'ontologyVersion'),
        ...readRevision(options),
      });
    },
    async validateDraft(options = {}) {
      rejectTenantOverride(options);
      return send({
        op: 'workflowDraftValidate',
        draft: requiredScopeText(options.draft, 'draft'),
        ...readRevision(options),
      });
    },

    async publishWorkflow(options = {}) {
      if (typeof publish !== 'function') throw new TypeError('publish callback is required for explicit workflow publication');
      return await publish(publishPackage(options, fixedTenant));
    },
  });
}


const BEARER_CREDENTIAL = /^[A-Za-z0-9._-]{1,16384}$/;

/**
 * Connect the Syntriq host adapter to the fixed same-origin RaftDB workflow endpoints.
 * Resolve the current user's bearer credential for every request; never persist or accept a URL.
 */
export function createSameOriginWorkflowDesignerApi({ tenant, getCredential, fetchImpl = globalThis.fetch }) {
  if (typeof getCredential !== 'function') throw new TypeError('getCredential callback is required');
  if (typeof fetchImpl !== 'function') throw new TypeError('fetch implementation is required');

  async function request(path, payload) {
    const credential = await getCredential();
    if (typeof credential !== 'string' || !BEARER_CREDENTIAL.test(credential))
      throw new TypeError('current RaftDB bearer credential is required');

    const response = await fetchImpl(path, {
      method: 'POST',
      credentials: 'omit',
      cache: 'no-store',
      redirect: 'error',
      headers: {
        authorization: `Bearer ${credential}`,
        'content-type': 'application/json',
      },
      body: JSON.stringify(payload),
    });
    if (!response.ok) {
      const errorBody = await response.json().catch(() => ({}));
      throw new Error(errorBody.diagnostic || errorBody.error || `RaftDB request failed (${response.status}).`);
    }
    return await response.json();
  }

  return createWorkflowDesignerApi({
    tenant,
    execute: command => request('/v1/execute', command),
    publish: payload => request('/v1/workflow/publish', payload),
  });
}
