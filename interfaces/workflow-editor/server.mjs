import { createServer } from 'node:http';
import { readFile, mkdtemp, mkdir, writeFile, rm } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { dirname, resolve, sep } from 'node:path';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { execFile } from 'node:child_process';
import { promisify } from 'node:util';
import { randomUUID } from 'node:crypto';
import { gateway, GatewayError, readText } from '../raftdb-https.mjs';

const execFileAsync = promisify(execFile);
const editorRoot = resolve(dirname(fileURLToPath(import.meta.url)), '../../workflow/editor');
const assets = new Map([
  ['/', ['editor.html', 'text/html; charset=utf-8']],
  ['/editor.html', ['editor.html', 'text/html; charset=utf-8']],
  ['/editor.css', ['editor.css', 'text/css; charset=utf-8']],
  ['/editor.js', ['editor.js', 'text/javascript; charset=utf-8']],
  ['/document.js', ['document.js', 'text/javascript; charset=utf-8']],
  ['/events.js', ['events.js', 'text/javascript; charset=utf-8']],
  ['/executable.js', ['executable.js', 'text/javascript; charset=utf-8']],
  ['/choreography.js', ['choreography.js', 'text/javascript; charset=utf-8']],
  ['/authoring.js', ['authoring.js', 'text/javascript; charset=utf-8']],
  ['/conversations.js', ['conversations.js', 'text/javascript; charset=utf-8']],
]);
const allowedOperations = new Set([
  'ontologyGet', 'workflowDefinition', 'workflowOperations', 'workflowDraftValidate',
]);

function send(res, status, value, type = 'application/json; charset=utf-8') {
  const body = typeof value === 'string' ? value : JSON.stringify(value);
  res.writeHead(status, {
    'content-type': type,
    'content-length': Buffer.byteLength(body),
    'cache-control': 'no-store',
    'x-content-type-options': 'nosniff',
    'content-security-policy': "default-src 'none'; script-src 'self'; style-src 'self'; connect-src 'self'; img-src 'self' data:; frame-ancestors 'none'; base-uri 'none'; form-action 'none'",
    'referrer-policy': 'no-referrer',
  });
  res.end(body);
}

function bearer(req) {
  const value = req.headers.authorization;
  if (typeof value !== 'string' || !/^Bearer [A-Za-z0-9._-]{1,16384}$/.test(value)) return null;
  return value;
}

function safePath(value) {
  return typeof value === 'string' && value.length > 0 && value.length <= 256 &&
    !value.startsWith('/') && !value.includes('\\') && !value.includes(':') &&
    value.split('/').every(part => part && part !== '.' && part !== '..' && !/[\x00-\x1f\x7f]/.test(part));
}

async function requestJson(req, limit) {
  if (req.headers['content-type']?.split(';')[0].trim() !== 'application/json') throw new GatewayError(415);
  const raw = await readText(req, limit);
  try { return JSON.parse(raw); } catch { throw new GatewayError(400); }
}

async function compilePackage(model, body) {
  if (!model) throw new GatewayError(503);
  if (!body || typeof body !== 'object' || Array.isArray(body) || !safePath(body.entry) ||
      typeof body.version !== 'string' || !/^[A-Za-z0-9][A-Za-z0-9_-]{0,47}$/.test(body.version) ||
      !body.files || typeof body.files !== 'object' || Array.isArray(body.files)) throw new GatewayError(400);
  const paths = Object.keys(body.files);
  if (paths.length < 1 || paths.length > 64 || !paths.includes(body.entry)) throw new GatewayError(400);
  let total = 0;
  for (const [path, encoded] of Object.entries(body.files)) {
    if (!safePath(path) || typeof encoded !== 'string' || !/^(?:[A-Za-z0-9+/]{4})*(?:[A-Za-z0-9+/]{2}==|[A-Za-z0-9+/]{3}=)?$/.test(encoded))
      throw new GatewayError(400);
    const bytes = Buffer.from(encoded, 'base64');
    if (bytes.toString('base64') !== encoded || bytes.length > 1024 * 1024 || (total += bytes.length) > 4 * 1024 * 1024)
      throw new GatewayError(413);
  }
  const root = await mkdtemp(resolve(tmpdir(), 'raftdb-workflow-'));
  try {
    for (const [path, encoded] of Object.entries(body.files)) {
      const target = resolve(root, path);
      if (!target.startsWith(root + sep)) throw new GatewayError(400);
      await mkdir(dirname(target), { recursive: true });
      await writeFile(target, Buffer.from(encoded, 'base64'));
    }
    let stdout;
    try {
      ({ stdout } = await execFileAsync(model, ['--package', resolve(root, body.entry), body.version],
        { windowsHide: true, timeout: 15000, maxBuffer: 4 * 1024 * 1024 }));
    } catch (error) {
      throw Object.assign(new GatewayError(422), { diagnostic: String(error.stderr || error.message).slice(0, 8000) });
    }
    let result;
    try { result = JSON.parse(stdout); } catch { throw new GatewayError(502); }
    if (body.bindings !== undefined) result.bindings = body.bindings;
    return result;
  } finally {
    await rm(root, { recursive: true, force: true });
  }
}

function clientKey() {
  return `wf${randomUUID().replaceAll('-', '')}`;
}

async function publishWorkflow(model, origin, ca, authorization, body) {
  const { tenant, definition, version, draft } = body ?? {};
  const identifier = /^[A-Za-z0-9][A-Za-z0-9_-]{0,47}$/;
  if (![tenant, definition, version, draft].every(value => typeof value === 'string' && identifier.test(value)) ||
      !body.bindings?.ontology || !identifier.test(body.bindings.ontology.catalog) || !identifier.test(body.bindings.ontology.version))
    throw new GatewayError(400);
  const verifyCatalog = gateway(origin, authorization, ca, 1);
  await verifyCatalog({ op: 'ontologyGet', tenant, catalog: body.bindings.ontology.catalog, version: body.bindings.ontology.version });
  const packageBody = { entry: body?.entry, version: body?.version, files: body?.files, bindings: body?.bindings };
  const bundle = await compilePackage(model, packageBody);
  const bytes = Buffer.from(JSON.stringify(bundle), 'utf8');
  const chunks = [];
  for (let offset = 0; offset < bytes.length; offset += 96) chunks.push(bytes.subarray(offset, offset + 96).toString('hex'));
  if (!chunks.length || chunks.length > 2048) throw new GatewayError(413);
  if (bundle.graph.id !== definition || bundle.graph.version !== version) throw new GatewayError(400);
  const send = gateway(origin, authorization, ca, chunks.length + 3);
  const draftReceipt = await send({ op: 'workflowDraft', tenant, draft, definition, version, parts: chunks.length, ik: clientKey() });
  for (let index = 0; index < chunks.length; index += 1)
    await send({ op: 'workflowPart', tenant, draft, index, hex: chunks[index], ik: clientKey() });
  const publication = await send({ op: 'workflowDeploy', tenant, draft, ik: clientKey() });
  const stored = await send({ op: 'workflowDefinition', tenant, definition, version });
  return { draft: draftReceipt, publication, definition: stored };
}

export function createWorkflowEditorServer({ origin, ca, model, publicOrigin, executeCommand, publishCommand }) {
  const endpoint = new URL(origin);
  if (endpoint.protocol !== 'https:' || endpoint.username || endpoint.password) throw new TypeError('RaftDB requires an HTTPS origin');
  const execute = executeCommand ?? ((auth, command) => gateway(origin, auth, ca)(command));
  const publish = publishCommand ?? ((auth, command) => publishWorkflow(model, origin, ca, auth, command));
  return createServer(async (req, res) => {
    const route = new URL(req.url ?? '/', 'http://localhost').pathname;
    if (req.method === 'GET' && assets.has(route)) {
      const [name, type] = assets.get(route);
      try { return send(res, 200, await readFile(resolve(editorRoot, name), 'utf8'), type); }
      catch { return send(res, 404, { error: 'Editor asset unavailable' }); }
    }
    if (req.method !== 'POST' || !['/v1/execute', '/v1/workflow/publish'].includes(route))
      return send(res, 404, { error: 'Route unavailable' });
    const requestOrigin = req.headers.origin;
    if (!requestOrigin || !publicOrigin || requestOrigin !== publicOrigin)
      return send(res, 403, { error: 'Same-origin request required' });
    const auth = bearer(req);
    if (!auth) return send(res, 401, { error: 'Bearer credential required' });
    try {
      const body = await requestJson(req, route === '/v1/workflow/publish' ? 5 * 1024 * 1024 : 65536);
      if (route === '/v1/workflow/publish') {
        return send(res, 200, await publish(auth, body));
      }
      if (!body || typeof body.op !== 'string' || !allowedOperations.has(body.op))
        return send(res, 403, { error: 'Operation unavailable' });
      return send(res, 200, await execute(auth, body));
    } catch (error) {
      const status = error instanceof GatewayError ? error.status : 502;
      return send(res, status, { error: status === 401 ? 'Unauthorized' : status === 403 ? 'Forbidden' :
        status === 413 ? 'Request too large' : status === 422 ? 'BPMN package validation failed' :
        status === 503 ? 'RaftDB quorum unavailable' : 'Request unavailable',
        ...(error.diagnostic ? { diagnostic: error.diagnostic } : {}) });
    }
  });
}

if (process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href) {
  const { RAFTDB_HTTPS_ORIGIN: origin, RAFTDB_HTTPS_CA: caFile, RAFTDB_WORKFLOW_MODEL: model,
    RAFTDB_WORKFLOW_EDITOR_PORT: port = '8082' } = process.env;
  if (!origin) throw new Error('Set RAFTDB_HTTPS_ORIGIN');
  const ca = caFile ? await readFile(caFile) : undefined;
  const server = createWorkflowEditorServer({ origin, ca, model,
    publicOrigin: process.env.RAFTDB_WORKFLOW_EDITOR_ORIGIN ?? `http://127.0.0.1:${port}` });
  server.listen(Number(port), '127.0.0.1', () => console.log('RaftDB workflow editor listening on', server.address().port));
}
