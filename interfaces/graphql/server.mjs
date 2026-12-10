import { createServer } from 'node:http';
import { request as httpsRequest } from 'node:https';
import { readFile } from 'node:fs/promises';
import { pathToFileURL } from 'node:url';
import { execute, GraphQLError, parse, printSchema, validate } from 'graphql';
import { publishedSchema } from './schema.mjs';

class GatewayError extends Error {
  constructor(status) {
    super(status === 503 ? 'RaftDB quorum unavailable' : 'RaftDB request unavailable');
    this.status = status;
  }
}

function gateway(origin, bearer, ca) {
  const endpoint = new URL('/v1/execute', origin);
  let requests = 0;
  return command => new Promise((resolve, reject) => {
    if (++requests > 256) return reject(new Error('GraphQL request exceeds its RaftDB call budget'));
    const body = JSON.stringify(command);
    const req = httpsRequest(endpoint, {
      ca, method: 'POST',
      headers: { authorization: bearer, 'content-type': 'application/json', 'content-length': Buffer.byteLength(body) },
    }, async response => {
      try {
        if (response.statusCode !== 200) {
          response.resume();
          reject(new GatewayError(response.statusCode));
          return;
        }
        resolve(JSON.parse(await readText(response, 4 * 1024 * 1024)));
      } catch (error) {
        reject(error);
      }
    });
    req.on('error', () => reject(new GatewayError(503)));
    req.setTimeout(8000, () => req.destroy());
    req.end(body);
  });
}

async function readText(stream, limit) {
  const chunks = [];
  let size = 0;
  for await (const chunk of stream) {
    if ((size += chunk.length) > limit) throw new GatewayError(413);
    chunks.push(chunk);
  }
  return Buffer.concat(chunks).toString('utf8');
}

function jsonResponse(res, status, value) {
  res.writeHead(status, { 'content-type': 'application/json', 'cache-control': 'no-store' });
  res.end(JSON.stringify(value));
}

const route = /^\/v1\/graphql\/([a-z0-9][a-z0-9_-]{0,47})\/([a-z0-9][a-z0-9_-]{0,47})\/([a-z0-9][a-z0-9_-]{0,47})(\/schema)?$/i;

export function createGraphQLServer({ origin, ca }) {
  if (new URL(origin).protocol !== 'https:') throw new TypeError('RaftDB requires an HTTPS origin');
  return createServer(async (req, res) => {
    const match = route.exec(req.url);
    if (!match) return jsonResponse(res, 404, { error: 'GraphQL endpoint unavailable' });
    const [, tenant, catalog, version, sdl] = match;
    if (req.method !== (sdl ? 'GET' : 'POST')) {
      return jsonResponse(res, 405, { error: 'Method unavailable' });
    }
    const bearer = req.headers.authorization;
    if (!/^Bearer [A-Za-z0-9._-]+$/i.test(bearer ?? '')) {
      return jsonResponse(res, 401, { error: 'Bearer credential required' });
    }

    try {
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
      const run = gateway(origin, bearer, ca);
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
