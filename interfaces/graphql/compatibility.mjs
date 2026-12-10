export class CompatibilityError extends Error {}

const id = /^[A-Za-z0-9][A-Za-z0-9_-]{0,47}$/;
const semanticTerm = ({ name: _label, ...term }) => term;

function same(left, right) {
  if (left === right) return true;
  if (!left || !right || typeof left !== 'object' || typeof right !== 'object' ||
      Array.isArray(left) !== Array.isArray(right)) return false;
  const keys = Object.keys(left);
  return keys.length === Object.keys(right).length &&
    keys.every(key => Object.hasOwn(right, key) && same(left[key], right[key]));
}

function stableTerms(before, after, representation = semanticTerm) {
  const next = new Map(after.map(item => [item.id, item]));
  return before.every(item => next.has(item.id) && same(representation(item), representation(next.get(item.id))));
}

function stableBindings(before, after) {
  return Object.entries(before).every(([classId, original]) => {
    const target = after[classId];
    return target && original.relation === target.relation && original.legacy === target.legacy &&
      same(original.key, target.key) && stableTerms(original.properties, target.properties);
  });
}

export async function reviewedCompatibility(scope, consumer, run) {
  const { tenant, catalog, version } = scope;
  const activation = await run({ op: 'ontologyConsumerActivation', tenant, catalog, consumer });
  if (activation.tenant !== tenant || activation.catalog !== catalog || activation.baseVersion !== version ||
      typeof activation.targetVersion !== 'string' || !id.test(activation.targetVersion) || activation.targetVersion === version ||
      activation.fromConsumer?.[0] !== 'consumer' || activation.fromConsumer?.[2] !== consumer ||
      activation.toConsumer?.[0] !== 'consumer' || activation.toConsumer?.[2] !== consumer ||
      !Number.isSafeInteger(activation.migrationRevision) || activation.migrationRevision < 1 ||
      !Number.isSafeInteger(activation.reviewedAt) || activation.reviewedAt < 1 || activation.reviewedAt >= activation.migrationRevision ||
      !activation.reviewer || !activation.publisher ||
      Object.entries(activation.bindings).some(([old, replacement]) => old !== replacement)) {
    throw new CompatibilityError('A reviewed stable-ID read mapping is unavailable');
  }
  const targetScope = { tenant, catalog, version: activation.targetVersion };
  const [before, after, fromSchema, toSchema] = await Promise.all([
    run({ op: 'ontologyGet', ...scope }),
    run({ op: 'ontologyGet', ...targetScope }),
    run({ op: 'ontologySchemaGet', ...scope }),
    run({ op: 'ontologySchemaGet', ...targetScope }),
  ]);
  if (![before, fromSchema].every(item => item.tenant === tenant && item.catalog === catalog && item.version === version) ||
      ![after, toSchema].every(item => item.tenant === tenant && item.catalog === catalog && item.version === activation.targetVersion) ||
      !['classes', 'properties', 'relationships', 'rules'].every(group =>
        stableTerms(before.definition[group], after.definition[group])) ||
      !stableTerms(before.shapes ?? [], after.shapes ?? []) ||
      !stableBindings(fromSchema.classes, toSchema.classes)) {
    throw new CompatibilityError('The reviewed migration changes the generated read contract');
  }
  return {
    tenant, catalog, baseVersion: version, targetVersion: activation.targetVersion,
    migrationRevision: String(activation.migrationRevision), consumer,
  };
}
