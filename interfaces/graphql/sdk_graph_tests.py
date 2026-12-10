"""Verify generated clients across one actually reviewed catalog migration."""

import os
from pathlib import Path
import subprocess

from ontology_catalog_tests import encoded_parts


def verify_sdk(write, model, scope, historical, root, port, api, token, leader, until):
    next_scope = {**scope, "version": "v2"}
    compatible = {**model, "classes": [
        {**term, "name": "Purchase order updated"} if term["id"] == "order" else term
        for term in model["classes"]
    ]}
    parts = encoded_parts(compatible)
    write("ontologyDraft", **next_scope, draft="sdk-v2-catalog", parts=len(parts), source="urn:graphql:sdk-v2")
    for index, chunk in enumerate(parts):
        write("ontologyPart", tenant="A", draft="sdk-v2-catalog", index=index, hex=chunk)
    for op in ("ontologyValidate", "ontologyReview", "ontologyPublish"):
        write(op, tenant="A", draft="sdk-v2-catalog")
    write("ontologySchemaDraft", **next_scope, draft="sdk-v2-schema", parts=0)

    def request(body, actor=root):
        def wait_for_result():
            node = leader()
            if node is None:
                return None
            status, result = api(node, body, actor)
            if status == 503:
                return None
            assert status == 200, (body, status, result)
            return result
        return until(wait_for_result)

    preview = request({"op": "ontologySchemaPreview", "tenant": "A", "draft": "sdk-v2-schema"})
    schema = write("ontologySchemaApply", tenant="A", draft="sdk-v2-schema", base=preview["base"])
    write("secIdentity", subject="sdk-reviewer", value={"tenant": "A", "roles": ["ontology-reviewer"]})
    base = write("ontologyDependencyRegister", tenant="A", catalog=scope["catalog"], visibility="tenant", **{
        "from": ["consumer", "sdk-v1", "order-sdk"], "to": ["class", "v1", "order"],
    })
    manifest = {
        "catalog": scope["catalog"], "consumer": "order-sdk", "fromConsumer": "sdk-v1", "toConsumer": "sdk-v2",
        "baseVersion": "v1", "targetVersion": "v2", "baseRevision": base["revision"], "bindings": {},
    }
    parts = encoded_parts(manifest)
    write("ontologyMigrationDraft", tenant="A", draft="sdk-compatible", parts=len(parts))
    for index, chunk in enumerate(parts):
        write("ontologyMigrationPart", tenant="A", draft="sdk-compatible", index=index, hex=chunk)
    request({"op": "ontologyMigrationReview", "tenant": "A", "draft": "sdk-compatible", "ik": "sdk-review-2026"},
            token("sdk-reviewer"))
    review = write("ontologyMigrationApply", tenant="A", draft="sdk-compatible")
    script = Path(__file__).with_name("sdk-raft-test.mjs")
    subprocess.run(["node", script], check=True, timeout=30, env={
        **os.environ,
        "RAFTDB_SDK_ORIGIN": f"http://127.0.0.1:{port}",
        "RAFTDB_SDK_TOKEN": root,
        "RAFTDB_SDK_HISTORICAL": str(historical),
        "RAFTDB_SDK_SCHEMA": str(schema["schemaRevision"]),
        "RAFTDB_SDK_MIGRATION": str(review["migrationRevision"]),
    })
