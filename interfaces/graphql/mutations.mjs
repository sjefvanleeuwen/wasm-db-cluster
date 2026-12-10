import {
  GraphQLBoolean, GraphQLID, GraphQLInputObjectType, GraphQLList, GraphQLNonNull,
  GraphQLObjectType, GraphQLString,
} from 'graphql';
import { encodeScalar, Revision, ValidTime } from './scalars.mjs';

const required = type => new GraphQLNonNull(type);
const id = { type: required(GraphQLID) };
const receipt = new GraphQLObjectType({
  name: 'OntologyWriteReceipt',
  fields: {
    requestId: { ...id, resolve: result => String(result.requestId) },
    revision: { type: required(Revision), resolve: result => String(result.revision) },
    outcome: { type: required(GraphQLString) },
    committed: { type: required(GraphQLBoolean), resolve: result => result.outcome === 'applied' },
  },
});

export function graphMutation(scope, definition, identifier, propertyType) {
  const fields = {};
  const encode = new Map();
  for (const cls of definition.classes) {
    const typeName = identifier(cls.id);
    const properties = definition.properties.filter(property => property.class === cls.id);
    for (const action of ['create', 'correct']) {
      if (action === 'correct' && properties.length === 0) continue;
      const creating = action === 'create';
      const name = `${action}_${typeName}`;
      const input = { key: id };
      if (properties.length) {
        const values = new GraphQLInputObjectType({
          name: `${name}_Fields`,
          fields: Object.fromEntries(properties.map(property => {
            const type = propertyType(property.type);
            return [identifier(property.id), { type: creating && property.required ? required(type) : type }];
          })),
        });
        input.fields = { type: !creating || properties.some(property => property.required) ? required(values) : values };
      }
      fields[name] = { type: new GraphQLInputObjectType({ name: `${name}_Input`, fields: input }) };
      encode.set(name, value => {
        const edited = {};
        for (const property of properties) {
          const field = identifier(property.id);
          if (Object.hasOwn(value.fields ?? {}, field)) edited[property.id] = encodeScalar(property.type, value.fields[field]);
        }
        return [action, cls.id, value.key, edited];
      });
    }
  }
  for (const relationship of definition.relationships) {
    for (const action of ['connect', 'disconnect']) {
      const name = `${action}_${identifier(relationship.id)}`;
      fields[name] = { type: new GraphQLInputObjectType({
        name: `${name}_Input`,
        fields: { assertion: id, subject: id, object: id },
      }) };
      encode.set(name, value => [action, relationship.id, value.assertion, value.subject, value.object]);
    }
  }
  if (!Object.keys(fields).length) return undefined;
  const edit = new GraphQLInputObjectType({ name: 'OntologyGraphEdit', fields });
  const input = new GraphQLInputObjectType({
    name: 'OntologyGraphWrite',
    fields: {
      idempotencyKey: { type: required(GraphQLString) },
      schemaRevision: { type: required(Revision) },
      dataRevision: { type: required(Revision) },
      from: { type: ValidTime },
      to: { type: ValidTime },
      source: { type: GraphQLString },
      edits: { type: required(new GraphQLList(required(edit))) },
    },
  });
  return new GraphQLObjectType({
    name: 'Mutation',
    fields: {
      ontologyGraphWrite: {
        type: required(receipt),
        args: { input: { type: required(input) } },
        resolve(_, { input }, context) {
          if (input.edits.length < 1 || input.edits.length > 8) throw new TypeError('Expected one to eight graph edits');
          const edits = input.edits.map(value => {
            const entries = Object.entries(value);
            if (entries.length !== 1 || entries[0][1] == null) throw new TypeError('Select one graph edit operation');
            const [[name, payload]] = entries;
            return encode.get(name)(payload);
          });
          const command = {
            op: 'ontologyGraphWrite', ...scope, ik: input.idempotencyKey,
            schemaRevision: Number(input.schemaRevision), dataRevision: Number(input.dataRevision), edits,
          };
          if (input.from != null) command.from = Date.parse(input.from);
          if (input.to != null) command.to = Date.parse(input.to);
          if (input.source != null) command.source = input.source;
          return context.execute(command);
        },
      },
    },
  });
}
