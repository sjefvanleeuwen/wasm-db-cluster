import assert from 'node:assert/strict';
import { fileURLToPath } from 'node:url';
import { Client } from '@modelcontextprotocol/client';
import { StdioClientTransport } from '@modelcontextprotocol/client/stdio';

const client = new Client({ name: 'raftdb-mcp-ontology-explanations', version: '0.1.0' });
await client.connect(new StdioClientTransport({
  command: process.execPath,
  args: [fileURLToPath(new URL('./server.mjs', import.meta.url))],
  env: {
    RAFTDB_HTTPS_ORIGIN: process.env.RAFTDB_HTTPS_ORIGIN,
    RAFTDB_HTTPS_CA: process.env.RAFTDB_HTTPS_CA,
    RAFTDB_ACCESS_TOKEN: process.env.RAFTDB_ACCESS_TOKEN,
  },
}));

try {
  const { inference, impact, expectedProofPremises } = JSON.parse(process.env.RAFTDB_TEST_ONTOLOGY_TOOLS);
  assert.ok(Array.isArray(expectedProofPremises), 'expected proof premise sets are required');
  const { tools } = await client.listTools();
  for (const name of ['explain_inference', 'preview_ontology_impact']) {
    const tool = tools.find(item => item.name === name);
    assert.ok(tool, `missing MCP tool ${name}`);
    assert.equal(tool.annotations?.readOnlyHint, true, `${name} must be declared read-only`);
  }

  async function call(name, args) {
    const result = await client.callTool({ name, arguments: args });
    assert.ok(!result.isError, JSON.stringify(result.content));
    assert.ok(result.structuredContent, JSON.stringify(result.content));
    return result.structuredContent;
  }

  const explanation = await call('explain_inference', inference);
  assert.equal(explanation.kind, 'inferred');
  assert.equal(explanation.tenant, inference.tenant);
  assert.equal(explanation.catalog, inference.catalog);
  assert.equal(explanation.version, inference.version);
  assert.equal(explanation.revision, inference.revision);
  const conclusion = explanation.conclusions.find(row => row.values.object === 'supplier-1');
  assert.ok(conclusion, JSON.stringify(explanation));
  const normalizePremiseSets = sets => sets.map(items => [...items].sort())
    .sort((left, right) => left.join('\\0').localeCompare(right.join('\\0')));
  const proofPremiseSets = proofs => normalizePremiseSets(
    proofs.map(proof => proof.premises.map(item => item.values.assertion)));
  assert.deepEqual(proofPremiseSets(conclusion.values.proofs), normalizePremiseSets(expectedProofPremises),
    'explanation must return exactly the independently authorized complete proof paths');
  assert.ok(conclusion.values.proofs.every(proof => proof.rules[0].publicationRevision > 0));

  const proposal = await call('preview_ontology_impact', impact);
  assert.equal(proposal.kind, 'proposal');
  assert.equal(proposal.preview.base.version, 'v1');
  assert.equal(proposal.preview.draft.id, 'split');
  assert.equal(proposal.preview.draft.revision > 0, true);
  assert.equal(proposal.preview.complete, true);
  const removed = proposal.preview.inferences.find(item => item.status === 'removed')?.before?.values;
  assert.equal(removed?.predicate, 'summary');
  assert.deepEqual(proofPremiseSets(removed.proofs), normalizePremiseSets(expectedProofPremises),
    'impact preview must return exactly the independently authorized complete proof paths');
  assert.ok(removed.proofs.every(proof => proof.rules[0].publicationRevision > 0));
  assert.ok(proposal.preview.inferences.some(item => item.status === 'added'));

  const repeated = await call('preview_ontology_impact', impact);
  assert.deepEqual(repeated, proposal, 'preview should be deterministic and read-only');
} finally {
  await client.close();
}
