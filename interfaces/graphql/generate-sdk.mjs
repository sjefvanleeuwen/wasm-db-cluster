import { readFileSync } from 'node:fs';
import { readFile, writeFile } from 'node:fs/promises';
import { pathToFileURL } from 'node:url';
import { buildSchema, getNamedType, isInputObjectType, isListType, isNonNullType, isObjectType, lexicographicSortSchema } from 'graphql';

const scalars = new Map([
  ['String', 'string'], ['ID', 'string'], ['Boolean', 'boolean'], ['Float', 'number'], ['Int', 'number'],
  ['SafeInteger', 'number'], ['LocalDate', 'LocalDate'], ['LocalTime', 'LocalTime'], ['Instant', 'Instant'],
  ['Zone', 'Zone'], ['Decimal', 'Decimal'], ['BigInt', 'BigIntString'], ['Bytes', 'Bytes'],
  ['Revision', 'Revision'], ['ValidTime', 'ValidTime'],
]);

function dataType(type) {
  if (isNonNullType(type)) return nonNull(type.ofType);
  return nonNull(type) + ' | null';
}

function nonNull(type) {
  if (isListType(type)) return `ReadonlyArray<${dataType(type.ofType)}>`;
  if (scalars.has(type.name)) return scalars.get(type.name);
  if (isObjectType(type) || isInputObjectType(type)) return type.name;
  throw new Error(`Unsupported generated type ${type.name}`);
}

function sdkOutputs(schema) {
  const supported = /^(?:Entity_|EntityPage_|History_|HistoryPage_|OntologyWriteReceipt$)/;
  return Object.values(schema.getTypeMap()).filter(type => isObjectType(type) && supported.test(type.name));
}

function wireType(type) {
  const required = isNonNullType(type);
  const value = required ? type.ofType : type;
  return isListType(value) ? { required, item: wireType(value.ofType) } : { required, name: value.name };
}
function argumentsFor(field) {
  return '{' + field.args.map(arg => `${JSON.stringify(arg.name)}: [${JSON.stringify(String(arg.type))}, options.${arg.name}]`).join(', ') + '}';
}
function rootMethods(schema) {
  const methods = [];
  for (const field of Object.values(schema.getQueryType().getFields())) {
    if (!isObjectType(field.type)) continue;
    if (field.type.name.startsWith('HistoryPage_')) {
      const history = getNamedType(field.type.getFields().nodes.type).name;
      const args = argumentsFor(field);
      methods.push(`  history_${field.name.slice('_history_'.length)}<const S extends Selection<${history}>>(
    options: HistoryWindow & { select: S & ValidSelection<${history}, S> }
  ): Promise<Page<Picked<${history}, S>> | null> {
    return this.request(${JSON.stringify(field.name)}, ${args},
      { hasNext: true, nextCursor: true, nodes: options.select }, ${JSON.stringify(wireType(field.type))});
  }`);
      continue;
    }
    if (!field.type.name.startsWith('Entity_')) continue;
    if (field.args.map(arg => `${arg.name}:${arg.type}`).sort().join(',') !== 'at:ValidTime,key:ID!,revision:Revision') continue;
    const type = field.type.name;
    const method = 'find_' + field.name;
    const defaults = Object.values(field.type.getFields()).filter(prop => {
      const base = isNonNullType(prop.type) ? prop.type.ofType : prop.type;
      return scalars.has(base.name);
    });
    const selection = '{' + defaults.map(prop => `${JSON.stringify(prop.name)}: true`).join(', ') + '}';
    methods.push(`  ${method}<const S extends Selection<${type}>>(options: Point & { select: S & ValidSelection<${type}, S>; include?: never }):
    Promise<Picked<${type}, S> | null>;
  ${method}<const S extends Includes<${type}>>(options: Point & { include: S & ValidSelection<${type}, S>; select?: never }):
    Promise<Picked<${type}, ScalarFields<${type}> & S> | null>;
  ${method}(options: Point & { select?: never; include?: never }): Promise<Picked<${type}, ScalarFields<${type}>> | null>;
  ${method}(options: Point & { select?: object; include?: object }): Promise<unknown> {
    if (options.select && options.include) throw new Error('Choose select or include');
    const select = options.select ?? { ...${selection}, ...options.include };
    return this.request(${JSON.stringify(field.name)}, ${argumentsFor(field)}, select, ${JSON.stringify(wireType(field.type))});
  }`);
  }
  return methods.join('\n\n');
}
function mutationTypes(schema) {
  const mutation = schema.getMutationType()?.getFields().ontologyGraphWrite;
  if (!mutation) return [];
  const seen = new Map();
  function collect(type) {
    const input = getNamedType(type);
    if (!isInputObjectType(input) || seen.has(input.name)) return;
    seen.set(input.name, input);
    for (const field of Object.values(input.getFields())) collect(field.type);
  }
  collect(mutation.args.find(arg => arg.name === 'input').type);
  return [...seen.values()].map(type => {
    const fields = Object.values(type.getFields()).map(field =>
      `  ${field.name}${isNonNullType(field.type) ? '' : '?'}: ${dataType(field.type)};`);
    const body = `{\n${fields.join('\n')}\n}`;
    return `export type ${type.name} = ${type.name === 'OntologyGraphEdit' ? `OneOf<${body}>` : body};`;
  });
}
function writeMethod(schema) {
  const field = schema.getMutationType()?.getFields().ontologyGraphWrite;
  if (!field) return '';
  return `  write(input: OntologyGraphWrite): Promise<OntologyWriteReceipt> {
    return this.request('ontologyGraphWrite', {input:['OntologyGraphWrite!', input]},
      {requestId:true,revision:true,outcome:true,committed:true}, ${JSON.stringify(wireType(field.type))}, true);
  }`;
}

const clientTemplate = readFileSync(new URL('./sdk-client.template.ts.txt', import.meta.url), 'utf8');

export function generateClient(sdl, contractPath) {
  const reference = /^\/v1\/graphql\/(?:[A-Za-z0-9][A-Za-z0-9_-]{0,47}\/){2}[A-Za-z0-9][A-Za-z0-9_-]{0,47}$/;
  if (!reference.test(contractPath)) throw new TypeError('Expected a tenant, catalog and exact version in the contract path');
  const schema = lexicographicSortSchema(buildSchema(sdl));
  const outputs = sdkOutputs(schema);
  const declarations = outputs.map(type => {
    const fields = Object.values(type.getFields()).map(field => `  ${field.name}: ${dataType(field.type)};`);
    return `export type ${type.name} = {\n${fields.join('\n')}\n};`;
  });
  return [
    '// Generated by RaftDB from a published GraphQL contract.',
    `const contractPath = ${JSON.stringify(contractPath)};`,
    `const outputTypes = ${JSON.stringify(Object.fromEntries(outputs.map(type => [
      type.name,
      Object.fromEntries(Object.values(type.getFields()).map(field => [field.name, wireType(field.type)])),
    ])))};`,
    ...declarations,
    ...mutationTypes(schema),
    clientTemplate.replace('  /* root methods */', rootMethods(schema)).replace('  /* write method */', writeMethod(schema)),
  ].join('\n\n');
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  const [schemaPath, contractPath, destination] = process.argv.slice(2);
  if (!schemaPath || !contractPath || !destination) {
    throw new Error('Usage: node generate-sdk.mjs SCHEMA.graphql /v1/graphql/TENANT/CATALOG/VERSION OUTPUT.ts');
  }
  const generated = generateClient(await readFile(schemaPath, 'utf8'), contractPath);
  await writeFile(destination, generated);
}
