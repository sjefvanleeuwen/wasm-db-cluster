import { getArgumentValues, getDirectiveValues, GraphQLIncludeDirective, GraphQLSkipDirective, Kind } from 'graphql';

export function entityKey(key) {
  if (typeof key !== 'string' || Buffer.byteLength(key) < 1 ||
      Buffer.byteLength(key) > 100 || key.includes('\0')) throw new TypeError('Invalid entity key');
  return key;
}

export function entityPaths(info, classId, relationships, typeName, timeline = false, firstCursor = null) {
  let edges = 0;
  let visits = 0;
  const cursors = new Set(firstCursor == null ? [] : [firstCursor]);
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
          const name = selection.name.value;
          const paged = timeline || name.startsWith('_page_');
          const relationship = fields.get(!timeline && paged ? name.slice(6) : name);
          if (!relationship) continue;
          const alias = paged ? '_' + (selection.alias?.value ?? name) : relationship.id;
          if (!pending.has(alias)) {
            let args = {};
            if (paged) args = getArgumentValues(info.schema.getType(typeName(source, timeline)).getFields()[name],
              selection, info.variableValues);
            if (args.after != null) cursors.add(args.after);
            pending.set(alias, { relationship, paged, first: args.first, nested: [] });
          }
          pending.get(alias).nested.push(selection.selectionSet);
        } else if (selection.kind === Kind.INLINE_FRAGMENT) {
          if (!selection.typeCondition || selection.typeCondition.name.value === typeName(source, timeline)) scan(selection.selectionSet);
        } else if (selection.kind === Kind.FRAGMENT_SPREAD) {
          const name = selection.name.value;
          if (visited.has(name)) continue;
          visited.add(name);
          const fragment = info.fragments[name];
          if (fragment?.typeCondition.name.value === typeName(source, timeline)) scan(fragment.selectionSet);
        }
      }
    }
    for (const selectionSet of selectionSets) scan(selectionSet);
    return [...pending].map(([alias, { relationship, nested, paged, first }]) => {
      if (++edges > 64) throw new Error('Ontology selection edge limit');
      const inputs = paged ? pageNodes(nested, info) : nested;
      return { id: relationship.id, paths: collect(inputs, relationship.target, depth + 1),
        ...(paged ? { slot: alias, first } : {}) };
    });
  }
  const root = info.fieldNodes.map(node => node.selectionSet);
  const paths = collect(timeline ? pageNodes(root, info) : root, classId, 0);
  if (cursors.size > 1) throw new Error('Use one ontology continuation per operation');
  return { paths, after: [...cursors][0] };
}

function pageNodes(selectionSets, info) {
  const output = [];
  const seen = new Set();
  function collect(set) {
    for (const selection of set?.selections ?? []) {
      if (getDirectiveValues(GraphQLSkipDirective, selection, info.variableValues)?.if ||
          getDirectiveValues(GraphQLIncludeDirective, selection, info.variableValues)?.if === false) continue;
      if (selection.kind === Kind.FIELD) {
        if (selection.name.value === 'nodes') output.push(selection.selectionSet);
      } else if (selection.kind === Kind.INLINE_FRAGMENT) collect(selection.selectionSet);
      else if (selection.kind === Kind.FRAGMENT_SPREAD && !seen.has(selection.name.value)) {
        seen.add(selection.name.value);
        collect(info.fragments[selection.name.value]?.selectionSet);
      }
    }
  }
  for (const set of selectionSets) collect(set);
  return output;
}

const batches = new WeakMap();
const cursorIndexes = new WeakMap();

export function pageCursor(context, page) {
  return page.cursorRef == null ? null : cursorIndexes.get(context)?.[page.cursorRef] ?? null;
}

export function loadEntities(context, scope, selector, { revision, at, from, to }, after) {
  const coordinates = {};
  if (revision != null) coordinates.revision = Number(revision);
  if (at != null) coordinates.at = Date.parse(at);
  if (from != null) coordinates.from = Date.parse(from);
  if (to != null) coordinates.to = Date.parse(to);
  const contextKey = JSON.stringify({ ...scope, ...coordinates });
  const existing = batches.get(context);
  if (existing && existing.contextKey !== contextKey) {
    existing.conflicting = true;
    return Promise.reject(new Error('Entity roots must use the same recording and valid-time coordinates'));
  }
  const batch = existing ?? { contextKey, pending: [], conflicting: false, after };
  if (after != null) {
    if (batch.after != null && batch.after !== after) {
      batch.conflicting = true;
      return Promise.reject(new Error('Use one ontology continuation per operation'));
    }
    batch.after = after;
  }
  if (!existing) {
    batches.set(context, batch);
    queueMicrotask(async () => {
      batches.delete(context);
      try {
        if (batch.conflicting) throw new Error('Entity roots must use the same recording and valid-time coordinates');
        if (batch.pending.length > 16) throw new Error('Ontology selection root limit');
        const { roots, cursors } = await context.execute({ op: 'ontologyEntityRead', ...scope, ...coordinates,
          ...(batch.after == null ? {} : { cursor: batch.after }),
          roots: batch.pending.map(item => item.selector) });
        if (!Array.isArray(roots) || roots.length !== batch.pending.length) throw new Error('Incomplete ontology selection');
        cursorIndexes.set(context, cursors ?? {});
        batch.pending.forEach((item, index) => item.resolve(roots[index]));
      } catch (error) {
        batch.pending.forEach(item => item.reject(error));
      }
    });
  }
  return new Promise((resolve, reject) => batch.pending.push({ selector, resolve, reject }));
}
