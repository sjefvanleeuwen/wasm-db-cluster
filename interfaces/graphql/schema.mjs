import {
  GraphQLBoolean, GraphQLEnumType, GraphQLFloat, GraphQLID, GraphQLInputObjectType, GraphQLInt,
  GraphQLList, GraphQLNonNull, GraphQLObjectType, GraphQLSchema, GraphQLString,
} from 'graphql';
import { decodeScalar, Revision, scalarByType, ValidTime } from './scalars.mjs';

const required = type => new GraphQLNonNull(type);
const list = type => new GraphQLList(required(type));

// Escapes are injective over RaftDB identifiers. A label change preserves
// the corresponding field name, and adding a term cannot rename an old one.
function identifier(id) {
  if (!/^[a-z0-9][a-z0-9_-]{0,47}$/i.test(id)) throw new TypeError('Invalid ontology term ID');
  return id.replaceAll('_', '_u').replaceAll('-', '_h').replace(/^\d/, digit => '_n' + digit);
}

const propertyType = type => {
  if (Object.hasOwn(scalarByType, type)) return scalarByType[type];
  if (type === 'string') return GraphQLString;
  if (type === 'number') return GraphQLFloat;
  if (type === 'boolean') return GraphQLBoolean;
  throw new TypeError('Unknown ontology scalar type');
};

const coordinates = {
  revision: { type: Revision },
  at: { type: ValidTime },
};

function pointQuery(binding, key, revision, at) {
  if (typeof key !== 'string' || Buffer.byteLength(key) < 1 ||
      Buffer.byteLength(key) > 100 || key.includes('\0')) throw new TypeError('Invalid entity key');
  const command = { op: 'query', plan: { op: 'scan', table: binding.relation, key } };
  if (revision != null) command.revision = Number(revision);
  if (at != null) command.at = at;
  return command;
}

async function loadRow(context, binding, key, revision, at) {
  const result = await context.execute(pointQuery(binding, key, revision, at));
  const row = result.rows[0];
  if (result.rows.length > 1) throw new Error('Entity has overlapping facts');
  if (!row) return null;
  return {
    key,
    values: row.values,
    revision: result.revision,
    at: row.validFrom,
  };
}

const textField = { type: required(GraphQLString) };
const scalarType = new GraphQLObjectType({
  name: 'CatalogProperty',
  fields: {
    id: { type: required(GraphQLID) }, name: textField, owner: { ...textField, resolve: p => p.class },
    scalar: { ...textField, resolve: p => p.type },
    required: { type: required(GraphQLBoolean), resolve: p => p.required === true },
    unique: { type: required(GraphQLBoolean), resolve: p => p.unique === true },
  },
});
const classType = new GraphQLObjectType({
  name: 'CatalogClass',
  fields: { id: { type: required(GraphQLID) }, name: textField },
});
const relationshipType = new GraphQLObjectType({
  name: 'CatalogRelationship',
  fields: {
    id: { type: required(GraphQLID) }, name: textField, source: textField, target: textField,
    minTargets: { type: scalarByType.integer }, maxTargets: { type: scalarByType.integer },
  },
});
const catalogType = new GraphQLObjectType({
  name: 'OntologyCatalog',
  fields: {
    id: { type: required(GraphQLID), resolve: item => item.catalog },
    version: textField,
    publicationRevision: { type: required(Revision), resolve: item => String(item.publicationRevision) },
    schemaRevision: { type: required(Revision), resolve: item => String(item.schemaRevision) },
    classes: { type: required(list(classType)), resolve: item => item.definition.classes },
    properties: { type: required(list(scalarType)), resolve: item => item.definition.properties },
    relationships: { type: required(list(relationshipType)), resolve: item => item.definition.relationships },
  },
});

const foldType = new GraphQLEnumType({
  name: 'TimeFold',
  values: { REJECT: { value: 'reject' }, EARLIER: { value: 'earlier' }, LATER: { value: 'later' } },
});
const transitionType = new GraphQLInputObjectType({
  name: 'ZoneTransition',
  fields: { at: { type: required(scalarByType.instant) }, offsetSeconds: { type: required(GraphQLInt) } },
});
const ruleSetType = new GraphQLInputObjectType({
  name: 'ZoneRuleSet',
  fields: {
    zone: { type: required(scalarByType.zone) },
    version: { type: required(GraphQLString) },
    fromUtc: { type: required(scalarByType.instant) },
    toUtc: { type: required(scalarByType.instant) },
    initialOffsetSeconds: { type: required(GraphQLInt) },
    transitions: { type: required(list(transitionType)) },
  },
});
const occurrenceType = new GraphQLObjectType({
  name: 'ScheduledOccurrence',
  fields: {
    date: { type: required(scalarByType.date), resolve: value => decodeScalar('date', value.date) },
    time: { type: required(scalarByType.time), resolve: value => decodeScalar('time', value.time) },
    zone: { type: required(scalarByType.zone), resolve: value => decodeScalar('zone', value.zone) },
    instant: { type: required(scalarByType.instant), resolve: value => decodeScalar('instant', value.instant) },
    zoneRulesVersion: textField,
    offsetSeconds: { type: required(GraphQLInt) },
  },
});

function scheduledOccurrence(adoption) {
  return {
    type: occurrenceType,
    args: {
      classId: { type: required(GraphQLID) }, key: { type: required(GraphQLID) },
      dateProperty: { type: required(GraphQLID) }, timeProperty: { type: required(GraphQLID) },
      zoneProperty: { type: required(GraphQLID) }, fold: { type: foldType, defaultValue: 'reject' },
      rules: { type: required(ruleSetType) }, ...coordinates,
    },
    async resolve(_, args, context) {
      const { classId, key, revision, at, fold, rules } = args;
      if (!Object.hasOwn(adoption.classes, classId)) throw new Error('Unknown schedule class');
      const binding = adoption.classes[classId];
      const command = pointQuery(binding, key, revision, at == null ? null : Date.parse(at));
      const operands = {};
      for (const kind of ['date', 'time', 'zone']) {
        const property = binding.properties.find(p => p.id === args[kind + 'Property'] && p.type === kind);
        if (!property) throw new Error('Invalid schedule property');
        operands[kind] = { field: property.field };
      }
      command.plan = {
        op: 'project', input: command.plan,
        fields: [{ as: 'occurrence', compute: { op: 'resolveZone', ...operands, fold, rules } }],
      };
      const { rows } = await context.execute(command);
      if (rows.length > 1) throw new Error('Scheduled entity has overlapping facts');
      return rows[0]?.values.occurrence ?? null;
    },
  };
}

export async function publishedSchema(scope, execute) {
  const publication = await execute({ op: 'ontologyGet', ...scope });
  const adoption = await execute({ op: 'ontologySchemaGet', ...scope });
  const { definition } = publication;
  if (publication.publicationRevision !== adoption.publicationRevision ||
      ['tenant', 'catalog', 'version'].some(field => publication[field] !== scope[field] || adoption[field] !== scope[field])) {
    throw new Error('Catalog adoption does not match the publication');
  }
  const terms = new Map(definition.properties.map(property => [property.id, property]));
  const types = new Map();
  for (const cls of definition.classes) {
    const binding = adoption.classes[cls.id];
    if (!binding) throw new Error('Missing class binding');
    types.set(cls.id, new GraphQLObjectType({
      name: 'Entity_' + identifier(cls.id),
      description: cls.name,
      fields: () => {
        const fields = {
          _key: { type: required(GraphQLID), resolve: row => row.key },
          _revision: { type: required(Revision), resolve: row => String(row.revision) },
          _at: { type: required(ValidTime), resolve: row => new Date(row.at).toISOString() },
        };
        for (const prop of binding.properties) {
          fields[identifier(prop.id)] = {
            type: propertyType(prop.type),
            description: terms.get(prop.id)?.name,
            resolve: row => decodeScalar(prop.type, row.values[prop.field]),
          };
        }
        for (const relationship of definition.relationships.filter(rel => rel.source === cls.id)) {
          const targetType = types.get(relationship.target);
          const singular = relationship.maxTargets === 1;
          fields[identifier(relationship.id)] = {
            type: singular ? targetType : list(targetType),
            description: relationship.name,
            async resolve(row, _, context) {
              const { rows } = await context.execute({
                op: 'ontologyAssertions', ...scope, predicate: relationship.id, entity: row.key,
                direction: 'outgoing', revision: row.revision, at: row.at,
              });
              const keys = [...new Set(rows.map(edge => edge.values.object))];
              if (singular && keys.length > 1) throw new Error('Relationship violates its published cardinality');
              const targets = await Promise.all(keys.map(key =>
                loadRow(context, adoption.classes[relationship.target], key, row.revision, row.at)));
              return singular ? targets[0] ?? null : targets.filter(Boolean);
            },
          };
        }
        return fields;
      },
    }));
  }
  const fields = {
    _catalog: {
      type: required(catalogType),
      resolve: () => ({ ...publication, schemaRevision: adoption.schemaRevision }),
    },
    _scheduledOccurrence: scheduledOccurrence(adoption),
  };
  for (const cls of definition.classes) {
    fields[identifier(cls.id)] = {
      type: types.get(cls.id),
      args: { key: { type: required(GraphQLID) }, ...coordinates },
      resolve: (_, args, context) =>
        loadRow(context, adoption.classes[cls.id], args.key, args.revision, args.at == null ? null : Date.parse(args.at)),
    };
  }
  return new GraphQLSchema({
    query: new GraphQLObjectType({ name: 'Query', fields }),
    types: [Revision, ValidTime, ...Object.values(scalarByType)],
  });
}
