import assert from 'node:assert/strict';
import { createServer } from 'node:http';
import test from 'node:test';
import { createWorkflowEditorServer } from './server.mjs';

test('serves same-origin editor assets and proxies only authenticated read/publication commands', async t => {
  const seen = [];
  const probe = createServer();
  await new Promise(resolve => probe.listen(0, '127.0.0.1', resolve));
  const port = probe.address().port;
  await new Promise(resolve => probe.close(resolve));
  const publicOrigin = `http://127.0.0.1:${port}`;
  const app = createWorkflowEditorServer({
    origin: 'https://raftdb.example.test',
    publicOrigin,
    executeCommand: async (authorization, command) => {
      seen.push({ authorization, command });
      return { outcome: 'applied', op: command.op };
    },
    publishCommand: async (authorization, command) => {
      seen.push({ authorization, command, publish: true });
      return { publication: { publicationRevision: 9 } };
    },
  });
  await new Promise(resolve => app.listen(port, '127.0.0.1', resolve));
  t.after(() => app.close());
  const base = publicOrigin;

  const page = await fetch(`${base}/editor.html`);
  assert.equal(page.status, 200);
  assert.match(page.headers.get('content-security-policy'), /connect-src 'self'/);
  assert.match(page.headers.get('content-security-policy'), /default-src 'none'/);
  assert.match(await page.text(), /workflow-bindings\.js/);
  assert.equal((await fetch(`${base}/%2e%2e/native-identity-dashboard.h`)).status, 404);

  const unauthorized = await fetch(`${base}/v1/execute`, {
    method: 'POST', headers: { origin: base, 'content-type': 'application/json' }, body: JSON.stringify({ op: 'ontologyGet' })
  });
  assert.equal(unauthorized.status, 401);
  const allowed = await fetch(`${base}/v1/execute`, {
    method: 'POST', headers: { origin: base, authorization: 'Bearer transient-token', 'content-type': 'application/json' },
    body: JSON.stringify({ op: 'ontologyGet', tenant: 'A', catalog: 'procurement', version: 'v1' })
  });
  assert.equal(allowed.status, 200);
  assert.deepEqual(await allowed.json(), { outcome: 'applied', op: 'ontologyGet' });
  const operations = await fetch(`${base}/v1/execute`, {
    method: 'POST', headers: { origin: base, authorization: 'Bearer transient-token', 'content-type': 'application/json' },
    body: JSON.stringify({ op: 'workflowOperations', tenant: 'A', catalog: 'procurement', ontologyVersion: 'v1' })
  });
  assert.equal(operations.status, 200);
  assert.deepEqual(await operations.json(), { outcome: 'applied', op: 'workflowOperations' });
  const validation = await fetch(`${base}/v1/execute`, {
    method: 'POST', headers: { origin: base, authorization: 'Bearer transient-token', 'content-type': 'application/json' },
    body: JSON.stringify({ op: 'workflowDraftValidate', tenant: 'A', draft: 'approval' })
  });
  assert.equal(validation.status, 200);
  assert.deepEqual(await validation.json(), { outcome: 'applied', op: 'workflowDraftValidate' });
  const denied = await fetch(`${base}/v1/execute`, {
    method: 'POST', headers: { origin: base, authorization: 'Bearer transient-token', 'content-type': 'application/json' },
    body: JSON.stringify({ op: 'arbitraryAdminOperation' })
  });
  assert.equal(denied.status, 403);
  const crossOrigin = await fetch(`${base}/v1/execute`, {
    method: 'POST', headers: { origin: 'https://evil.example', authorization: 'Bearer transient-token', 'content-type': 'application/json' },
    body: JSON.stringify({ op: 'ontologyGet', tenant: 'A', catalog: 'trade', version: 'v1' })
  });
  assert.equal(crossOrigin.status, 403);
  const publish = await fetch(`${base}/v1/workflow/publish`, {
    method: 'POST', headers: { origin: base, authorization: 'Bearer transient-publish', 'content-type': 'application/json' },
    body: JSON.stringify({ definition: 'approval' })
  });
  assert.equal(publish.status, 200);
  assert.deepEqual(await publish.json(), { publication: { publicationRevision: 9 } });
  assert.equal(seen.length, 4);
  assert.equal(seen[0].authorization, 'Bearer transient-token');
  assert.equal(seen[0].command.op, 'ontologyGet');
  assert.equal(seen[1].authorization, 'Bearer transient-token');
  assert.equal(seen[1].command.op, 'workflowOperations');
  assert.equal(seen[2].authorization, 'Bearer transient-token');
  assert.equal(seen[2].command.op, 'workflowDraftValidate');
  assert.equal(seen[3].authorization, 'Bearer transient-publish');
  assert.equal(seen[3].publish, true);
});

test('rejects non-HTTPS and credential-bearing upstream origins', () => {
  assert.throws(() => createWorkflowEditorServer({ origin: 'http://example.test' }), /HTTPS/);
  assert.throws(() => createWorkflowEditorServer({ origin: 'https://user:pass@example.test' }), /HTTPS/);
});
