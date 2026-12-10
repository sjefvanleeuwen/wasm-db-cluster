'use strict';

const BpmnWorkflowBindings = (() => {
  const taskKinds = new Set(['task', 'userTask', 'serviceTask']);

  function tasks(document) {
    return Array.from(document.index, ([id, node]) => ({ id, node }))
      .filter(({ id, node }) => id && node && taskKinds.has(node.localName))
      .map(({ id, node }) => ({ id, label: node.getAttribute('name') || id, kind: node.localName }))
      .sort((a, b) => a.id.localeCompare(b.id));
  }

  function byId(values) {
    return new Map((Array.isArray(values) ? values : []).filter(value => value && typeof value.id === 'string')
      .map(value => [value.id, value]));
  }

  function validate(bindings, ontology, taskIds) {
    const errors = [];
    if (!bindings || typeof bindings !== 'object' || !bindings.ontology || !Array.isArray(bindings.tasks))
      return ['Choose a published ontology and add task bindings.'];
    const rules = byId(ontology?.rules);
    const properties = byId(ontology?.properties);
    const seen = new Set();
    for (const task of bindings.tasks) {
      if (!task || !taskIds.has(task.element)) errors.push(`Task ${task?.element ?? '(missing)'} is not in this BPMN document.`);
      if (seen.has(task?.element)) errors.push(`Task ${task.element} has more than one binding.`);
      seen.add(task?.element);
      if (!rules.has(task?.rule)) errors.push(`Task ${task?.element ?? '(missing)'} references a missing ontology rule.`);
      for (const direction of ['inputs', 'outputs']) {
        const mappings = task?.[direction];
        if (!mappings || typeof mappings !== 'object' || Array.isArray(mappings)) {
          errors.push(`Task ${task?.element ?? '(missing)'} has invalid ${direction}.`);
          continue;
        }
        for (const [name, mapping] of Object.entries(mappings)) {
          const property = properties.get(mapping?.property);
          if (!property) errors.push(`Task ${task.element} ${direction}.${name} references a missing property.`);
          else if (property.type !== mapping.type) errors.push(`Task ${task.element} ${direction}.${name} expects ${property.type}, not ${mapping.type}.`);
          else if (mapping.class && property.class !== mapping.class) errors.push(`Task ${task.element} ${direction}.${name} expects class ${property.class}, not ${mapping.class}.`);
        }
      }
    }
    return errors;
  }

  function compare(oldBindings, candidateOntology) {
    if (!oldBindings?.ontology) return ['No existing ontology pin to compare.'];
    const rules = byId(candidateOntology?.rules);
    const properties = byId(candidateOntology?.properties);
    const changes = [];
    for (const task of oldBindings.tasks ?? []) {
      if (!rules.has(task.rule)) changes.push(`${task.element}: rule ${task.rule} is missing.`);
      for (const direction of ['inputs', 'outputs']) for (const [name, mapping] of Object.entries(task[direction] ?? {})) {
        const property = properties.get(mapping.property);
        if (!property) changes.push(`${task.element} ${direction}.${name}: property ${mapping.property} is missing.`);
        else if (property.type !== mapping.type) changes.push(`${task.element} ${direction}.${name}: type changed from ${mapping.type} to ${property.type}.`);
        else if (mapping.class && property.class !== mapping.class) changes.push(`${task.element} ${direction}.${name}: class changed from ${mapping.class} to ${property.class}.`);
      }
    }
    return changes.length ? changes : ['Existing task rule and property bindings resolve with matching types in this published version.'];
  }

  function raw(bindings) {
    if (!bindings) return undefined;
    return {
      ontology: { catalog: bindings.ontology.catalog, version: bindings.ontology.version },
      tasks: (bindings.tasks ?? []).map(task => {
        const result = { element: task.element, rule: task.rule, inputs: {}, outputs: {} };
        for (const direction of ['inputs', 'outputs']) for (const [name, mapping] of Object.entries(task[direction] ?? {}))
          result[direction][name] = { property: mapping.property, type: mapping.type };
        return result;
      })
    };
  }

  return { tasks, validate, compare, raw };
})();

if (typeof globalThis !== 'undefined') globalThis.BpmnWorkflowBindings = BpmnWorkflowBindings;
if (typeof module !== 'undefined' && module.exports) module.exports = BpmnWorkflowBindings;
