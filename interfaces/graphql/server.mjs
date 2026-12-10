import { createServer } from 'node:http';
import { readFile } from 'node:fs/promises';
import { pathToFileURL } from 'node:url';
import { execute, GraphQLError, parse, printSchema, validate } from 'graphql';
import { publishedSchema } from './schema.mjs';
import { CompatibilityError, reviewedCompatibility } from './compatibility.mjs';
import { gateway, GatewayError, readText } from '../raftdb-https.mjs';

function jsonResponse(res, status, value) {
  res.writeHead(status, { 'content-type': 'application/json', 'cache-control': 'no-store' });
  res.end(JSON.stringify(value));
}

const route = /^\/v1\/graphql\/([a-z0-9][a-z0-9_-]{0,47})\/([a-z0-9][a-z0-9_-]{0,47})\/([a-z0-9][a-z0-9_-]{0,47})(?:(\/schema)|\/compatibility\/([a-z0-9][a-z0-9_-]{0,47}))?$/i;

export function createGraphQLServer({ origin, ca }) {
  if (new URL(origin).protocol !== 'https:') throw new TypeError('RaftDB requires an HTTPS origin');
  return createServer(async (req, res) => {
    const match = route.exec(req.url);
    if (!match) return jsonResponse(res, 404, { error: 'GraphQL endpoint unavailable' });
    const [, tenant, catalog, version, sdl, consumer] = match;
    if (req.method !== (sdl || consumer ? 'GET' : 'POST')) {
      return jsonResponse(res, 405, { error: 'Method unavailable' });
    }
    const bearer = req.headers.authorization;
    if (!/^Bearer [A-Za-z0-9._-]{1,16384}$/i.test(bearer ?? '')) {
      return jsonResponse(res, 401, { error: 'Bearer credential required' });
    }

    try {
      const run = gateway(origin, 'Bearer ' + bearer.slice(7), ca);
      if (consumer) {
        return jsonResponse(res, 200, await reviewedCompatibility({ tenant, catalog, version }, consumer, run));
      }
      let document, variableValues, operationName;
      if (!sdl) {
        if (req.headers['content-type']?.split(';')[0].trim() !== 'application/json') {
          return jsonResponse(res, 415, { error: 'GraphQL requires JSON' });
        }
        try {
          const input = JSON.parse(await readText(req, 65536));
          ({ variables: variableValues, operationName } = input);
          if (typeof input.query !== 'string' || (operationName != null && typeof operationName !== 'string') ||
              (variableValues != null && (Array.isArray(variableValues) || typeof variableValues !== 'object'))) {
            throw new GraphQLError('Invalid GraphQL request');
          }
          document = parse(input.query, { maxTokens: 2000 });
        } catch (error) {
          if (error instanceof GatewayError) throw error;
          return jsonResponse(res, 400, { errors: [{ message: error instanceof GraphQLError ? error.message : 'Invalid JSON request' }] });
        }
      }
      const schema = await publishedSchema({ tenant, catalog, version }, run);
      if (sdl) {
        res.writeHead(200, { 'content-type': 'text/plain; charset=utf-8', 'cache-control': 'no-store' });
        res.end(printSchema(schema) + '\n');
        return;
      }
      const errors = validate(schema, document);
      if (errors.length) return jsonResponse(res, 400, { errors });
      const result = await execute({ schema, document, variableValues, operationName, contextValue: { execute: run } });
      jsonResponse(res, 200, result);
    } catch (error) {
      if (error instanceof CompatibilityError) return jsonResponse(res, 409, { errors: [{ message: error.message }] });
      const status = error instanceof GatewayError && [401, 403, 404, 413, 503].includes(error.status) ? error.status : 502;
      jsonResponse(res, status, { errors: [{ message: status === 413 ? 'GraphQL request is too large' : 'RaftDB catalog unavailable' }] });
    }
  });
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  const { RAFTDB_HTTPS_ORIGIN: origin, RAFTDB_HTTPS_CA: caFile, RAFTDB_GRAPHQL_PORT: port = '8081' } = process.env;
  const ca = caFile ? await readFile(caFile) : undefined;
  const server = createGraphQLServer({ origin, ca });
  server.listen(Number(port), '127.0.0.1', () => {
    console.log('RaftDB GraphQL listening on', server.address().port);
  });
}
