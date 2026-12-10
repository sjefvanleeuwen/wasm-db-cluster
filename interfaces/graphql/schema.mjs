import {
  GraphQLBoolean, GraphQLEnumType, GraphQLFloat, GraphQLID, GraphQLInputObjectType, GraphQLInt,
  GraphQLList, GraphQLNonNull, GraphQLObjectType, GraphQLSchema, GraphQLString,
} from 'graphql';
import { decodeScalar, Revision, scalarByType, ValidTime } from './scalars.mjs';
import { entityKey, entityPaths, loadEntities, pageCursor } from './selection.mjs';
import { graphMutation } from './mutations.mjs';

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
const pagination = {
  first: { type: required(GraphQLInt), defaultValue: 20 },
  after: { type: GraphQLString },
};

function pointQuery(binding, key, revision, at) {
  const command = { op: 'query', plan: { op: 'scan', table: binding.relation, key: entityKey(key) } };
  if (revision != null) command.revision = Number(revision);
  if (at != null) command.at = at;
  return command;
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
const shapeType = new GraphQLObjectType({
  name: 'CatalogShape',
  fields: {
    id: { type: required(GraphQLID) }, shapeIri: textField, propertyShape: textField,
    graph: { type: GraphQLString }, class: { type: required(GraphQLID) }, predicate: { type: required(GraphQLID) },
    valueClass: { type: GraphQLID }, minCount: { type: GraphQLInt }, maxCount: { type: GraphQLInt },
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
    shapes: { type: required(list(shapeType)), resolve: item => item.shapes ?? [] },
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
  const timelines = new Map();
  const connections = new Map();
  const typeName = (id, timeline) => (timeline ? 'History_' : 'Entity_') + identifier(id);
  const relationships = new Map(definition.classes.map(cls => [cls.id, new Map()]));
  for (const relationship of definition.relationships) {
    relationships.get(relationship.source).set(identifier(relationship.id), relationship);
  }
  function connection(id, timeline) {
    const name = (timeline ? 'HistoryPage_' : 'EntityPage_') + identifier(id);
    if (!connections.has(name)) connections.set(name, new GraphQLObjectType({ name,
      fields: () => ({
        nodes: { type: required(list((timeline ? timelines : types).get(id))) },
        hasNext: { type: required(GraphQLBoolean) },
        nextCursor: { type: GraphQLString, resolve: (page, _, context) => pageCursor(context, page) },
      }),
    }));
    return connections.get(name);
  }
  function entityType(cls, timeline) {
    const binding = adoption.classes[cls.id];
    if (!binding) throw new Error('Missing class binding');
    return new GraphQLObjectType({
      name: typeName(cls.id, timeline),
      description: cls.name,
      fields: () => {
        const fields = {
          _key: { type: required(GraphQLID), resolve: row => row.key },
          _revision: { type: required(Revision), resolve: row => String(row.revision) },
          _at: { type: required(ValidTime), resolve: row => new Date(row.at).toISOString() },
        };
        if (timeline) {
          fields._validFrom = { type: required(ValidTime), resolve: row => new Date(row.validFrom).toISOString() };
          fields._validTo = { type: ValidTime, resolve: row => row.validTo == null ? null : new Date(row.validTo).toISOString() };
        }
        for (const prop of binding.properties) {
          fields[identifier(prop.id)] = {
            type: propertyType(prop.type),
            description: terms.get(prop.id)?.name,
            resolve: row => decodeScalar(prop.type, row.values[prop.field]),
          };
        }
        for (const [field, relationship] of relationships.get(cls.id)) {
          if (!timeline) {
            const targetType = types.get(relationship.target);
            const singular = relationship.maxTargets === 1;
            fields[field] = {
              type: singular ? targetType : list(targetType),
              description: relationship.name,
              resolve(row) {
                const targets = row.relationships[relationship.id];
                return singular ? targets[0] ?? null : targets;
              },
            };
          }
          fields[timeline ? field : '_page_' + field] = {
            type: connection(relationship.target, timeline), args: pagination, description: relationship.name,
            resolve: (row, _args, _context, info) => row.relationships['_' + info.path.key],
          };
        }
        return fields;
      },
    });
  }
  for (const cls of definition.classes) {
    types.set(cls.id, entityType(cls, false));
    timelines.set(cls.id, entityType(cls, true));
  }
  const fields = {
    _catalog: {
      type: required(catalogType),
      resolve: () => ({ ...publication, schemaRevision: adoption.schemaRevision }),
    },
    _scheduledOccurrence: scheduledOccurrence(adoption),
  };
  for (const cls of definition.classes) {
    function select(args, context, info, timeline) {
      const { paths, after } = entityPaths(info, cls.id, relationships, typeName, timeline, args.after);
      const root = { classId: cls.id, key: entityKey(args.key), paths };
      if (timeline) root.first = args.first;
      return loadEntities(context, scope, root, args, after);
    }
    fields[identifier(cls.id)] = {
      type: types.get(cls.id),
      args: { key: { type: required(GraphQLID) }, ...coordinates },
      resolve: (_, args, context, info) => select(args, context, info, false),
    };
    fields['_history_' + identifier(cls.id)] = {
      type: connection(cls.id, true),
      args: { key: { type: required(GraphQLID) }, revision: { type: Revision }, from: { type: required(ValidTime) },
        to: { type: ValidTime }, ...pagination },
      resolve: (_, args, context, info) => select(args, context, info, true),
    };
  }
  return new GraphQLSchema({
    query: new GraphQLObjectType({ name: 'Query', fields }),
    mutation: graphMutation(scope, definition, identifier, propertyType),
    types: [Revision, ValidTime, ...Object.values(scalarByType)],
  });
}
