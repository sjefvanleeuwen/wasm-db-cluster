import { createRequire } from 'node:module';

const require = createRequire(import.meta.url);
const { BpmnModdle } = require('bpmn-moddle');

// Small, independent reference for the accepted linear process-scope profile:
// derive reverse compensation order from BPMN SequenceFlow dependencies.
export async function compensationOrder(source) {
  const { rootElement } = await new BpmnModdle().fromXML(source);
  const process = rootElement.rootElements.find(({ $type }) => $type === 'bpmn:Process');
  if (!process) throw new Error('expected one BPMN process');
  const elements = process.flowElements;
  const normalActivities = elements.filter(({ $type, isForCompensation }) =>
    $type.endsWith('Task') && !isForCompensation);
  const normalIds = new Set(normalActivities.map(({ id }) => id));
  const incoming = new Map(normalActivities.map(({ id }) => [id, 0]));
  const outgoing = new Map(normalActivities.map(({ id }) => [id, []]));
  for (const flow of elements.filter(({ $type }) => $type === 'bpmn:SequenceFlow')) {
    if (normalIds.has(flow.sourceRef.id) && normalIds.has(flow.targetRef.id)) {
      outgoing.get(flow.sourceRef.id).push(flow.targetRef.id);
      incoming.set(flow.targetRef.id, incoming.get(flow.targetRef.id) + 1);
    }
  }
  const completedOrder = [];
  const ready = [...normalIds].filter((id) => incoming.get(id) === 0);
  while (ready.length) {
    const id = ready.shift();
    completedOrder.push(id);
    for (const next of outgoing.get(id)) {
      incoming.set(next, incoming.get(next) - 1);
      if (incoming.get(next) === 0) ready.push(next);
    }
  }
  if (completedOrder.length !== normalActivities.length) throw new Error('reference profile requires an acyclic activity flow');

  const handlers = new Map();
  for (const boundary of elements.filter(({ $type, eventDefinitions = [] }) =>
    $type === 'bpmn:BoundaryEvent' && eventDefinitions.some(({ $type: type }) => type === 'bpmn:CompensateEventDefinition'))) {
    const association = (process.artifacts ?? []).find(({ $type, sourceRef }) =>
      $type === 'bpmn:Association' && sourceRef.id === boundary.id);
    if (!association) throw new Error(`compensation boundary ${boundary.id} has no associated handler`);
    handlers.set(boundary.attachedToRef.id, association.targetRef.id);
  }
  return completedOrder.reverse().filter((id) => handlers.has(id)).map((id) => handlers.get(id));
}
