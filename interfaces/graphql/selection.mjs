import { getDirectiveValues, GraphQLIncludeDirective, GraphQLSkipDirective, Kind } from 'graphql';

export function entityKey(key) {
  if (typeof key !== 'string' || Buffer.byteLength(key) < 1 ||
      Buffer.byteLength(key) > 100 || key.includes('\0')) throw new TypeError('Invalid entity key');
  return key;
}

export function entityPaths(info, classId, relationships, typeName) {
  let edges = 0;
  let visits = 0;
  function collect(selectionSets, source, depth) {
    if (depth > 8) throw new Error('Ontology selection depth limit');
    const pending = new Map();
    const visited = new Set();
    const fields = relationships.get(source);
    function scan(selectionSet) {
      for (const selection of selectionSet?.selections ?? []) {
        if (++visits > 2000) throw new Error('Ontology selection work limit');
        if (getDirectiveValues(GraphQLSkipDirective, selection, info.variableValues)?.if ||
            getDirectiveValues(GraphQLIncludeDirective, selection, info.variableValues)?.if === false) continue;
        if (selection.kind === Kind.FIELD) {
          const relationship = fields.get(selection.name.value);
          if (!relationship) continue;
          if (!pending.has(relationship)) pending.set(relationship, []);
          pending.get(relationship).push(selection.selectionSet);
        } else if (selection.kind === Kind.INLINE_FRAGMENT) {
          if (!selection.typeCondition || selection.typeCondition.name.value === typeName(source)) scan(selection.selectionSet);
        } else if (selection.kind === Kind.FRAGMENT_SPREAD) {
          const name = selection.name.value;
          if (visited.has(name)) continue;
          visited.add(name);
          const fragment = info.fragments[name];
          if (fragment?.typeCondition.name.value === typeName(source)) scan(fragment.selectionSet);
        }
      }
    }
    for (const selectionSet of selectionSets) scan(selectionSet);
    return [...pending].map(([relationship, nested]) => {
      if (++edges > 64) throw new Error('Ontology selection edge limit');
      return { id: relationship.id, paths: collect(nested, relationship.target, depth + 1) };
    });
  }
  return collect(info.fieldNodes.map(node => node.selectionSet), classId, 0);
}

const batches = new WeakMap();

export function loadEntities(context, scope, selector, { revision, at }) {
  const coordinates = {};
  if (revision != null) coordinates.revision = Number(revision);
  if (at != null) coordinates.at = Date.parse(at);
  const contextKey = JSON.stringify({ ...scope, ...coordinates });
  const existing = batches.get(context);
  if (existing && existing.contextKey !== contextKey) {
    existing.conflicting = true;
    return Promise.reject(new Error('Entity roots must use the same recording and valid-time coordinates'));
  }
  const batch = existing ?? { contextKey, pending: [], conflicting: false };
  if (!existing) {
    batches.set(context, batch);
    queueMicrotask(async () => {
      batches.delete(context);
      try {
        if (batch.conflicting) throw new Error('Entity roots must use the same recording and valid-time coordinates');
        if (batch.pending.length > 16) throw new Error('Ontology selection root limit');
        const { roots } = await context.execute({ op: 'ontologyEntityRead', ...scope, ...coordinates,
          roots: batch.pending.map(item => item.selector) });
        if (!Array.isArray(roots) || roots.length !== batch.pending.length) throw new Error('Incomplete ontology selection');
        batch.pending.forEach((item, index) => item.resolve(roots[index]));
      } catch (error) {
        batch.pending.forEach(item => item.reject(error));
      }
    });
  }
  return new Promise((resolve, reject) => batch.pending.push({ selector, resolve, reject }));
}
