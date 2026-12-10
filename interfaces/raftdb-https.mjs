import { request as httpsRequest } from 'node:https';

export class GatewayError extends Error {
  constructor(status) {
    super(status === 503 ? 'RaftDB quorum unavailable' : 'RaftDB request unavailable');
    this.status = status;
  }
}

export async function readText(stream, limit) {
  const chunks = [];
  let size = 0;
  for await (const chunk of stream) {
    if ((size += chunk.length) > limit) throw new GatewayError(413);
    chunks.push(chunk);
  }
  return Buffer.concat(chunks).toString('utf8');
}

export function gateway(origin, bearer, ca, requestLimit = 256) {
  const endpoint = new URL('/v1/execute', origin);
  if (endpoint.protocol !== 'https:' || endpoint.username || endpoint.password) {
    throw new TypeError('RaftDB requires an HTTPS origin without embedded credentials');
  }
  if (!/^Bearer [A-Za-z0-9._-]{1,16384}$/.test(bearer)) throw new TypeError('Invalid RaftDB bearer credential');
  let requests = 0;
  return command => new Promise((resolve, reject) => {
    if (++requests > requestLimit) return reject(new Error('Request exceeds its RaftDB call budget'));
    const body = JSON.stringify(command);
    const size = Buffer.byteLength(body);
    if (size > 65536) return reject(new GatewayError(413));
    const req = httpsRequest(endpoint, {
      ca, method: 'POST', minVersion: 'TLSv1.3',
      headers: { authorization: bearer, 'content-type': 'application/json', 'content-length': size },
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
    const timeout = setTimeout(() => req.destroy(), 8000);
    req.once('close', () => clearTimeout(timeout));
    req.on('error', () => reject(new GatewayError(503)));
    req.end(body);
  });
}
