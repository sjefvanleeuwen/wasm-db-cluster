"""Focused native HTTPS acceptance for relationship and identical-source token migration."""

import base64
import http.client
import hashlib
import json
import os
from pathlib import Path
import select
import signal
import socket
import sqlite3
import ssl
import subprocess
import sys
import tempfile
import time


if len(sys.argv) != 3:
    raise SystemExit("usage: acceptance.py TOKEN_ENABLED_RAFT_EXECUTABLE BPMN_PACKAGE_EXECUTABLE")
executable = str(Path(sys.argv[1]).resolve())
bpmn_package_executable = str(Path(sys.argv[2]).resolve())


def b64(value):
    return base64.urlsafe_b64encode(value).rstrip(b"=").decode()


def port_range():
    for _ in range(100):
        sockets = [socket.socket() for _ in range(6)]
        try:
            for item in sockets:
                item.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            sockets[0].bind(("127.0.0.1", 0))
            start = sockets[0].getsockname()[1]
            if start > 65529:
                for item in sockets:
                    item.close()
                continue
            for offset in range(1, 6):
                sockets[offset].bind(("127.0.0.1", start + offset))
            return start, sockets
        except OSError:
            for item in sockets:
                item.close()
    raise RuntimeError("could not reserve a six-port test range")


def reserve_port(port):
    deadline = time.monotonic() + 5
    while time.monotonic() < deadline:
        item = socket.socket()
        item.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            item.bind(("127.0.0.1", port))
            return item
        except OSError:
            item.close()
            time.sleep(0.05)
    raise RuntimeError(f"cannot reserve port {port}")


with tempfile.TemporaryDirectory(prefix="raftdb-migration-preview-") as temp_dir:
    root = Path(temp_dir)
    base_port, reservations = port_range()
    nodes = {}
    context = None
    process_sequence = 0
    api_sequence = 0

    def openssl(*args):
        subprocess.run(["openssl", *map(str, args)], check=True,
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

    openssl("req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2",
            "-subj", "/CN=RaftDB migration test CA", "-keyout", root / "ca.key",
            "-out", root / "ca.pem")
    api_extensions = root / "gateway.cnf"
    api_extensions.write_text("subjectAltName=IP:127.0.0.1\n", encoding="utf-8")
    for index in range(3):
        openssl("req", "-newkey", "rsa:2048", "-nodes", "-subj", f"/CN=node{index}",
                "-keyout", root / f"node{index}.key", "-out", root / f"node{index}.csr")
        openssl("x509", "-req", "-in", root / f"node{index}.csr", "-CA", root / "ca.pem",
                "-CAkey", root / "ca.key", "-CAcreateserial", "-days", "2",
                "-extfile", api_extensions, "-out", root / f"node{index}.pem")
    openssl("genpkey", "-algorithm", "RSA", "-pkeyopt", "rsa_keygen_bits:2048",
            "-out", root / "jwt.key")
    openssl("pkey", "-in", root / "jwt.key", "-pubout", "-out", root / "jwt.pem")

    def token(subject="alice"):
        header = b64(json.dumps({"alg": "RS256", "kid": "test", "typ": "JWT"}).encode())
        payload = b64(json.dumps({"sub": subject, "iss": "test-issuer", "aud": "raftdb",
                                 "exp": int(time.time()) + 600}).encode())
        message = header + "." + payload
        signature = subprocess.run(["openssl", "dgst", "-sha256", "-sign", str(root / "jwt.key")],
                                   input=message.encode(), capture_output=True, check=True).stdout
        return message + "." + b64(signature)

    def read_line(process):
        assert select.select([process.stdout], [], [], 8)[0], "native test process timed out"
        line = process.stdout.readline()
        assert line, (process.poll(), process.stderr.read() if process.poll() is not None else "")
        return json.loads(line)

    def start(index):
        reserved = (index, index + 3)
        assert all(reservations[item] is not None for item in reserved)
        for item in reserved:
            reservations[item].close()
            reservations[item] = None
        command = [executable, str(root / f"node{index}.sqlite"), str(index), "3", str(base_port),
                   "--tls", str(root / "ca.pem"), str(root / f"node{index}.pem"),
                   str(root / f"node{index}.key"), str(root), "--api", str(base_port + 3 + index),
                   str(root / f"node{index}.pem"), str(root / f"node{index}.key"), str(root / "jwt.pem"),
                   "test-issuer", "raftdb", "test"]
        process = subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                   stderr=subprocess.PIPE, text=True, bufsize=1, start_new_session=True)
        nodes[index] = process
        assert read_line(process) == {"ready": index}

    def call(index, line):
        process = nodes[index]
        process.stdin.write(line + "\n")
        process.stdin.flush()
        return read_line(process)

    def stop(index):
        process = nodes.pop(index)
        try:
            process.stdin.close()
            process.wait(timeout=10)
        except (BrokenPipeError, OSError, subprocess.TimeoutExpired):
            try:
                os.killpg(process.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            process.wait(timeout=5)
        process.stdout.close()
        process.stderr.close()
        for port_index in (index, index + 3):
            reservations[port_index] = reserve_port(base_port + port_index)

    def until(callback, seconds=15):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            result = callback()
            if result is not None:
                return result
            time.sleep(0.05)
        raise AssertionError("condition timeout")

    def leader():
        leaders = [index for index in nodes if call(index, "status")["role"] == 2]
        return leaders[0] if len(leaders) == 1 else None

    tls = ssl.create_default_context(cafile=str(root / "ca.pem"))
    tls.check_hostname = False

    def api(index, body, bearer):
        connection = http.client.HTTPSConnection("127.0.0.1", base_port + 3 + index,
                                                 context=tls, timeout=8)
        try:
            connection.request("POST", "/v1/execute", json.dumps(body),
                               {"Authorization": "Bearer " + bearer,
                                "Content-Type": "application/json"})
            response = connection.getresponse()
            return response.status, json.loads(response.read())
        finally:
            connection.close()

    try:
        for index in range(3):
            start(index)
        current_leader = until(leader)

        def submit(operation, **details):
            global process_sequence, current_leader
            process_sequence += 1
            command = "submit " + str(process_sequence) + " " + json.dumps(
                {"op": operation, "ts": 1000 + process_sequence, **details}, separators=(",", ":"))
            for _ in range(10):
                current_leader = until(leader)
                result = call(current_leader, command)
                if result == {"accepted": process_sequence}:
                    break
                if result != {"error": "Not leader"}:
                    raise AssertionError(result)
                time.sleep(0.05)
            else:
                raise AssertionError(f"leader changed during trusted write {process_sequence}")
            receipt = until(lambda: call(current_leader, f"receipt {process_sequence}"))
            assert receipt["outcome"] == "applied", receipt
            return receipt["revision"]

        submit("secBootstrap", subject="root", tenant="A")
        root_token = token("root")
        for action in ("read", "history", "write"):
            submit("secPolicy", actor="root", key=f"migration-preview-admin-{action}", value={
                "effect": "allow", "action": action, "role": "security-admin",
                "table": "*", "columns": "*"})
        submit("secIdentity", actor="root", subject="alice", value={
            "tenant": "A", "roles": ["writer", "ontology-author", "ontology-reviewer",
                                      "ontology-publisher", "token-author"]})
        submit("secIdentity", actor="root", subject="bob", value={
            "tenant": "A", "roles": ["writer", "ontology-reader", "token-reviewer"]})
        for action in ("read", "history", "write"):
            for table in ("WorkflowDefinition", "WorkflowCase"):
                submit("secPolicy", actor="root", key=f"migration-preview-{table}-{action}", value={
                    "effect": "allow", "action": action, "role": "writer", "table": table, "columns": "*"})
        for table in ("WorkflowMigrationProposal", "WorkflowMigrationReview"):
            policy_key = "migration-preview-proposal-write" if table == "WorkflowMigrationProposal" else "migration-preview-review-write"
            submit("secPolicy", actor="root", key=policy_key, value={
                "effect": "allow", "action": "write", "role": "writer", "table": table, "columns": "*"})
        for role, table in (
            ("token-author", "WorkflowCase"),
            ("token-author", "WorkflowMigrationProposal"),
            ("token-reviewer", "WorkflowCase"),
            ("token-reviewer", "WorkflowMigrationReview"),
        ):
            policy_key = {
                ("token-author", "WorkflowCase"): "token-author-case",
                ("token-author", "WorkflowMigrationProposal"): "token-author-proposal",
                ("token-reviewer", "WorkflowCase"): "token-reviewer-case",
                ("token-reviewer", "WorkflowMigrationReview"): "token-reviewer-review",
            }[(role, table)]
            submit("secPolicy", actor="root", key=policy_key, value={
                "effect": "allow", "action": "write", "role": role, "table": table, "columns": "*"})
        for action in ("read", "history", "write"):
            submit("secPolicy", actor="root", key=f"migration-preview-OntologyAssertions-{action}", value={
                "effect": "allow", "action": action, "role": "writer",
                "table": "OntologyAssertions", "columns": "*"})
        alice = token("alice")
        bob = token("bob")
        serial = 0

        def request(body, bearer=alice, expected_status=200):
            def attempt():
                elected = leader()
                if elected is None:
                    return None
                status, result = api(elected, body, bearer)
                if status == 503 and result.get("error") in (
                    "Leader/quorum unavailable", "Quorum unavailable; retry with same idempotency key"
                ):
                    return None
                assert status == expected_status, (body, status, expected_status, result)
                return result
            return until(attempt)

        def write(operation, bearer=alice, expected_status=200, **details):
            global serial
            serial += 1
            return request({"op": operation, "ik": f"migration-preview-{serial:04}", **details},
                           bearer=bearer, expected_status=expected_status)

        def publish_ontology(version, relationships, properties=None):
            definition = {
                "classes": [{"id": "order", "name": "Order"},
                            {"id": "supplier", "name": "Supplier"}],
                "properties": properties or [],
                "relationships": relationships,
                "rules": [],
            }
            data = json.dumps(definition, separators=(",", ":")).encode()
            chunks = [data[offset:offset + 96].hex() for offset in range(0, len(data), 96)]
            draft = f"relationship-{version}"
            write("ontologyDraft", tenant="A", catalog="supplier-model", version=version,
                  draft=draft, source=f"urn:migration-preview:{version}", parts=len(chunks))
            for offset, chunk in enumerate(chunks):
                write("ontologyPart", tenant="A", draft=draft, index=offset, hex=chunk)
            for operation in ("ontologyValidate", "ontologyReview", "ontologyPublish"):
                write(operation, tenant="A", draft=draft)
            return request({"op": "ontologyGet", "tenant": "A", "catalog": "supplier-model",
                            "version": version})

        v1 = publish_ontology("v1", [
            {"id": "supplier-link", "source": "order", "target": "supplier", "name": "Supplier"},
            {"id": "alternate-supplier-link", "source": "order", "target": "supplier",
             "name": "Alternative supplier"},
            {"id": "supplier-parent", "source": "supplier", "target": "order", "name": "Parent supplier"},
        ])
        v2 = publish_ontology("v2", [
            {"id": "primary-supplier", "source": "order", "target": "supplier", "name": "Primary supplier"},
            {"id": "backup-supplier", "source": "order", "target": "supplier", "name": "Backup supplier"},
            {"id": "third-supplier", "source": "order", "target": "supplier", "name": "Third supplier"},
            {"id": "alternate-supplier-link", "source": "order", "target": "supplier",
             "name": "Alternative supplier"},
            {"id": "supplier-parent", "source": "supplier", "target": "order", "name": "Parent supplier"},
        ])
        v3 = publish_ontology("v3", [
            {"id": "preferred-supplier", "source": "order", "target": "supplier", "name": "Preferred supplier"},
            {"id": "alternate-supplier-link", "source": "order", "target": "supplier",
             "name": "Alternative supplier"},
            {"id": "supplier-parent", "source": "supplier", "target": "order", "name": "Parent supplier"},
        ])
        v4 = publish_ontology("v4", [
            {"id": "bounded-supplier", "source": "order", "target": "supplier",
             "name": "Bounded supplier", "maxTargets": 1},
            {"id": "alternate-supplier-link", "source": "order", "target": "supplier",
             "name": "Alternative supplier"},
            {"id": "supplier-parent", "source": "supplier", "target": "order", "name": "Parent supplier"},
        ])
        v5 = publish_ontology("v5", [
            {"id": "reverse-supplier", "source": "supplier", "target": "order", "name": "Reverse supplier"},
            {"id": "alternate-supplier-link", "source": "order", "target": "supplier",
             "name": "Alternative supplier"},
            {"id": "supplier-parent", "source": "supplier", "target": "order", "name": "Parent supplier"},
        ])
        v6 = publish_ontology("v6", [
            {"id": "preferred-supplier", "source": "order", "target": "supplier", "name": "Preferred supplier"},
            {"id": "alternate-supplier-link", "source": "order", "target": "supplier",
             "name": "Alternative supplier"},
            {"id": "supplier-parent", "source": "supplier", "target": "order", "name": "Parent supplier"},
        ], properties=[{"id": "order-status", "name": "Status", "class": "order", "type": "string"}])
        assert {item["id"] for item in v1["definition"]["relationships"]} == {
            "supplier-link", "alternate-supplier-link", "supplier-parent"}
        assert {item["id"] for item in v2["definition"]["relationships"]} == {
            "primary-supplier", "backup-supplier", "third-supplier",
            "alternate-supplier-link", "supplier-parent"}
        assert {item["id"] for item in v3["definition"]["relationships"]} == {
            "preferred-supplier", "alternate-supplier-link", "supplier-parent"}
        write("ontologySchemaDraft", tenant="A", catalog="supplier-model", draft="install-v1",
              version="v1", parts=0)
        schema_preview = request({"op": "ontologySchemaPreview", "tenant": "A", "draft": "install-v1"})
        write("ontologySchemaApply", tenant="A", draft="install-v1", base=schema_preview["base"])
        order_table = schema_preview["classes"]["order"]["relation"]
        supplier_table = schema_preview["classes"]["supplier"]["relation"]
        submit("secWrite", actor="root", changes=[
            {"op": "set", "table": order_table, "key": "order-1", "from": 0,
             "value": {"tenant": "A"}},
            {"op": "set", "table": supplier_table, "key": "supplier-1", "from": 0,
             "value": {"tenant": "A"}},
        ])
        # Give the pinned v1 relationship a real, versioned assertion so this is
        # not only a catalogue-shape test.
        live_relationship = request({"op": "ontologyAssert", "tenant": "A", "catalog": "supplier-model",
                 "version": "v1", "predicate": "supplier-link", "subject": "order-1",
                 "object": "supplier-1", "assertion": "supplier-of",
                 "source": "urn:migration-preview:order-1", "from": 0,
                 "ik": "migration-preview-live-relationship"}, bearer=root_token)

        source = (b'<?xml version="1.0"?><bpmn:definitions '
                  b'xmlns:bpmn="http://www.omg.org/spec/BPMN/20100524/MODEL">'
                  b'<bpmn:process id="RelationshipMigration" isExecutable="true"/>'
                  b'</bpmn:definitions>')
        graph_template = {
            "id": "RelationshipMigration",
            "initial": "start",
            "steps": {"start": {"submit": "review"},
                      "review": {"approve": "done"}, "done": {}},
        }

        def publish_workflow(version, ontology_version="v1", target_review="review"):
            graph = {**graph_template, "version": version}
            graph["steps"] = {"start": {"submit": target_review},
                              target_review: {"approve": "done"}, "done": {}}
            package = {
                "format": "raftdb-bpmn-bundle-v1",
                "graph": graph,
                "source": {"entry": "migration.bpmn",
                           "files": {"migration.bpmn": base64.b64encode(source).decode()}},
            }
            if ontology_version is not None:
                package["bindings"] = {
                    "ontology": {"catalog": "supplier-model", "version": ontology_version},
                    "tasks": [],
                }
            encoded = json.dumps(package, separators=(",", ":")).encode()
            chunks = [encoded[offset:offset + 96].hex() for offset in range(0, len(encoded), 96)]
            draft = f"relationship-workflow-{version}"
            write("workflowDraft", tenant="A", definition=graph["id"], version=version,
                  draft=draft, parts=len(chunks))
            for offset, chunk in enumerate(chunks):
                write("workflowPart", tenant="A", draft=draft, index=offset, hex=chunk)
            write("workflowDeploy", tenant="A", draft=draft)

        publish_workflow("v1")
        publish_workflow("v2", ontology_version="v2")
        publish_workflow("v3", ontology_version="v3", target_review="review-v3")
        publish_workflow("v4", ontology_version="v1", target_review="review-v4")
        publish_workflow("v5", ontology_version="v4", target_review="review-v5")
        publish_workflow("v6", ontology_version="v5", target_review="review-v6")
        publish_workflow("v7", ontology_version="v6", target_review="review-v7")
        bulk_relationships = [
            {"id": f"bulk-{index:02}", "source": "order", "target": "supplier",
             "name": f"Bulk relation {index}"}
            for index in range(25)
        ]
        publish_ontology("many-v1", bulk_relationships)
        publish_ontology("many-v2", bulk_relationships)
        publish_workflow("v8", ontology_version="many-v1", target_review="review-v8")
        publish_workflow("v9", ontology_version="many-v2", target_review="review-v9")
        publish_workflow("v10", ontology_version=None, target_review="review-v10")
        publish_workflow("v11", ontology_version=None, target_review="review-v11")
        full_map_old = [
            {"id": f"s{index:02}" + ("x" * 45), "source": "order", "target": "supplier",
             "name": f"Original relationship {index}"}
            for index in range(24)
        ]
        full_map_new = [
            {"id": f"t{index:02}" + ("y" * 45), "source": "order", "target": "supplier",
             "name": f"Renamed relationship {index}"}
            for index in range(24)
        ]
        full_map_v1 = publish_ontology("full-map-v1", full_map_old)
        full_map_v2 = publish_ontology("full-map-v2", full_map_new)
        publish_workflow("v12", ontology_version="full-map-v1", target_review="review-v12")
        publish_workflow("v13", ontology_version="full-map-v2", target_review="review-v13")
        instance = "unmapped-relationship-split"
        request({"op": "workflowStart", "tenant": "A", "definition": "RelationshipMigration",
                 "version": "v1", "instance": instance, "at": 150,
                 "ik": "migration-preview-case-start"})
        request({"op": "workflowSignal", "tenant": "A", "definition": "RelationshipMigration",
                 "version": "v1", "instance": instance, "at": 151, "event": "submit",
                 "expected": 1, "ik": "migration-preview-case-enter"})
        scope = {"op": "workflowState", "tenant": "A", "instance": instance}
        before = request(scope)
        before_state = before["state"]
        assert before_state["version"] == "v1" and before_state["state"] == "review", before_state
        edge = request({"op": "ontologyAssertions", "tenant": "A", "catalog": "supplier-model",
                        "version": "v1", "predicate": "supplier-link", "entity": "order-1",
                        "direction": "outgoing", "at": 151,
                        "revision": before_state["dataRevision"]}, bearer=root_token)
        assert any(row["values"]["object"] == "supplier-1" and
                   row["values"]["recordingRevision"] == live_relationship["revision"]
                   for row in edge["rows"]), edge

        common = {
            "tenant": "A", "instance": instance, "definition": "RelationshipMigration",
            "expectedInstanceRevision": before_state["instanceRevision"],
            "expectedDataRevision": before_state["dataRevision"],
        }
        def request_at(index, body, bearer=alice, expected_status=200):
            status, result = api(index, body, bearer)
            assert status == expected_status, (body, status, expected_status, result)
            return result

        def upload_relationship_map(migration_id, upload_id, mapping, *,
                                    declared_digest=None, omit_parts=(), reverse=False,
                                    instance_id=None, definition="RelationshipMigration",
                                    from_version="v1", to_version="v3"):
            encoded = json.dumps(mapping, sort_keys=True, separators=(",", ":")).encode()
            digest = declared_digest or hashlib.sha256(encoded).hexdigest()
            chunks = [encoded[i:i + 96].decode("utf-8") for i in range(0, len(encoded), 96)]
            begin = {"tenant": "A", "migrationId": migration_id, "uploadId": upload_id,
                     "instance": instance_id or instance, "definition": definition,
                     "fromVersion": from_version, "toVersion": to_version, "entryCount": len(mapping),
                     "partCount": len(chunks), "mappingDigest": digest}
            max_begin = {"op": "workflowMigrationMapBegin", "actor": "a" * 22,
                         "tenant": "t" * 22, "migrationId": "m" * 22, "uploadId": "u" * 22,
                         "instance": "i" * 30, "definition": "d" * 22, "fromVersion": "f" * 22,
                         "toVersion": "v" * 22, "entryCount": 24, "partCount": 128,
                         "mappingDigest": "d" * 64, "ik": "k" * 24, "ts": 9999999999999999999}
            max_part = {"op": "workflowMigrationMapPart", "actor": "a" * 22,
                        "tenant": "t" * 22, "migrationId": "m" * 22, "uploadId": "u" * 22,
                        "partIndex": 127, "partData": '"' * 96, "ik": "k" * 24,
                        "ts": 9999999999999999999}
            assert len(json.dumps(max_begin, separators=(",", ":")).encode()) < 512
            assert len(json.dumps(max_part, separators=(",", ":")).encode()) < 512
            write("workflowMigrationMapBegin", **begin)
            order = list(range(len(chunks)))
            if reverse:
                order.reverse()
            for index in order:
                if index in omit_parts:
                    continue
                write("workflowMigrationMapPart", tenant="A", migrationId=migration_id,
                      uploadId=upload_id, partIndex=index, partData=chunks[index])
            return {"uploadId": upload_id, "entryCount": len(mapping), "digest": digest}, chunks

        def preview(to_version, target_review, relationship_mapping=None,
                    relationship_mapping_upload=None, migration_id=None):
            details = {**common, "fromVersion": "v1", "toVersion": to_version,
                       "steps": {"review": target_review, "done": "done"}}
            if relationship_mapping is not None:
                details["relationshipMapping"] = relationship_mapping
            if relationship_mapping_upload is not None:
                details["migrationId"] = migration_id
                details["relationshipMappingUpload"] = relationship_mapping_upload
            return request({"op": "workflowMigrationPreview", **details})

        same_pin = preview("v4", "review-v4")
        assert same_pin["ready"] is True and same_pin["relationshipMapping"] == {}, same_pin
        assert same_pin["relationshipBound"] is True, same_pin
        assert same_pin["relationshipSourcePublicationRevision"] == v1["publicationRevision"], same_pin
        assert same_pin["relationshipTargetPublicationRevision"] == v1["publicationRevision"], same_pin

        missing = preview("v3", "review-v3")
        assert missing == {"kind": "workflow-migration-preview", "ready": False,
                           "code": "incomplete-relationship-mapping"}, missing

        mapped_relationship = {"supplier-link": "preferred-supplier",
                               "alternate-supplier-link": "alternate-supplier-link",
                               "supplier-parent": "supplier-parent"}
        migration_id = "rename-link"
        steps = {"review": "review-v3", "done": "done"}

        # Reject malformed metadata before it can create an immutable manifest.
        invalid_begin = {"op": "workflowMigrationMapBegin", "ik": "map-invalid-length",
                         "tenant": "A", "migrationId": migration_id, "uploadId": "map-valid",
                         "instance": instance, "definition": "RelationshipMigration",
                         "fromVersion": "v1", "toVersion": "v3", "entryCount": 25,
                         "partCount": 2, "mappingDigest": "0" * 64}
        request(invalid_begin, expected_status=400)

        encoded_mapping = json.dumps(mapped_relationship, sort_keys=True, separators=(",", ":")).encode()
        digest = hashlib.sha256(encoded_mapping).hexdigest()
        chunks = [encoded_mapping[i:i + 96].decode("utf-8")
                  for i in range(0, len(encoded_mapping), 96)]
        assert len(chunks) >= 2, chunks
        max_relationship_mapping = {
            f"s{index:02d}" + "s" * 45: f"t{index:02d}" + "t" * 45
            for index in range(24)
        }
        max_mapping_bytes = json.dumps(max_relationship_mapping, sort_keys=True,
                                       separators=(",", ":")).encode()
        max_mapping_parts = (len(max_mapping_bytes) + 95) // 96
        assert len(max_mapping_bytes) == 2449 and max_mapping_parts == 26, (
            len(max_mapping_bytes), max_mapping_parts)

        bad_digest_ref, _ = upload_relationship_map(
            migration_id, "map-bad-digest", mapped_relationship,
            declared_digest="0" * 64, reverse=True)
        assert preview("v3", "review-v3", relationship_mapping_upload=bad_digest_ref,
                       migration_id=migration_id)["code"] == "incomplete-relationship-mapping-upload"

        incomplete_ref, _ = upload_relationship_map(
            migration_id, "map-incomplete", mapped_relationship, omit_parts=(0,))
        assert preview("v3", "review-v3", relationship_mapping_upload=incomplete_ref,
                       migration_id=migration_id)["code"] == "incomplete-relationship-mapping-upload"

        # Stage a valid artifact out of order. An identical repeated chunk is
        # idempotent; a changed repeat conflicts without replacing the chunk.
        begin_details = {"tenant": "A", "migrationId": migration_id, "uploadId": "map-valid",
                         "instance": instance, "definition": "RelationshipMigration",
                         "fromVersion": "v1", "toVersion": "v3", "entryCount": 3,
                         "partCount": len(chunks), "mappingDigest": digest}
        write("workflowMigrationMapBegin", **begin_details)
        conflicted_begin = {**begin_details, "mappingDigest": "1" * 64}
        request({"op": "workflowMigrationMapBegin", "ik": "map-begin-conflict",
                 **conflicted_begin}, expected_status=409)
        oversized_part = {"op": "workflowMigrationMapPart", "ik": "map-part-oversize",
                          "tenant": "A", "migrationId": migration_id, "uploadId": "map-valid",
                          "partIndex": 0, "partData": "x" * 97}
        request(oversized_part, expected_status=400)
        for index in reversed(range(len(chunks))):
            write("workflowMigrationMapPart", tenant="A", migrationId=migration_id,
                  uploadId="map-valid", partIndex=index, partData=chunks[index])
        duplicate = request({"op": "workflowMigrationMapPart", "ik": "map-part-retry",
                             "tenant": "A", "migrationId": migration_id, "uploadId": "map-valid",
                             "partIndex": len(chunks) - 1, "partData": chunks[-1]},
                            expected_status=409)
        assert duplicate["outcome"] == "workflow-duplicate", duplicate
        conflict = request({"op": "workflowMigrationMapPart", "ik": "map-part-conflict",
                            "tenant": "A", "migrationId": migration_id, "uploadId": "map-valid",
                            "partIndex": 0, "partData": "x"},
                           expected_status=409)
        assert conflict["outcome"] == "workflow-conflict", conflict
        mapping_ref = {"uploadId": "map-valid", "entryCount": 3, "digest": digest}
        current_leader = leader()
        assert current_leader is not None, "no leader before map replay"
        follower = next(index for index in nodes if index != current_leader)
        upload_commit = call(current_leader, "status")["commit"]
        def follower_applied_commit():
            status = call(follower, "status")
            return status if status["applied"] >= upload_commit else None

        caught_up = until(follower_applied_commit, seconds=10)
        assert caught_up["applied"] >= upload_commit, caught_up
        stop(follower)
        start(follower)
        # The local status pipe works on followers, unlike the HTTPS API. Its
        # applied index proves this restarted node replayed through every
        # committed manifest and part before the cluster election.
        replayed_status = call(follower, "status")
        assert replayed_status["applied"] >= upload_commit, replayed_status
        # Force an election among the remaining current voters before reading
        # the reconstructed map through the leader-only HTTPS API.
        stop(current_leader)
        assert until(lambda: leader(), seconds=20) is not None, "no leader after map-upload restart"
        reloaded = request({"op": "workflowMigrationPreview", **common,
                            "migrationId": migration_id, "fromVersion": "v1", "toVersion": "v3",
                            "steps": steps, "relationshipMappingUpload": mapping_ref})
        assert reloaded["ready"] is True and reloaded["relationshipMapping"] == mapped_relationship, reloaded
        start(current_leader)
        assert until(lambda: leader(), seconds=20) is not None, "cluster did not recover its third node"

        compatible = preview("v3", "review-v3", mapped_relationship)
        assert compatible["ready"] is True and compatible["targetActiveStep"] == "review-v3", compatible
        assert compatible["relationshipMapping"] == mapped_relationship, compatible
        assert compatible["relationshipBound"] is True, compatible
        assert compatible["relationshipSourcePublicationRevision"] == v1["publicationRevision"], compatible
        assert compatible["relationshipTargetPublicationRevision"] == v3["publicationRevision"], compatible

        ambiguous = preview("v2", "review", {"supplier-link": "primary-supplier"})
        assert ambiguous == {"kind": "workflow-migration-preview", "ready": False,
                             "code": "ambiguous-relationship-mapping"}, ambiguous

        cardinality = preview("v5", "review-v5", {"supplier-link": "bounded-supplier"})
        assert cardinality == {"kind": "workflow-migration-preview", "ready": False,
                               "code": "incompatible-relationship-mapping"}, cardinality

        endpoint = preview("v6", "review-v6", {"supplier-link": "reverse-supplier"})
        assert endpoint == {"kind": "workflow-migration-preview", "ready": False,
                            "code": "incompatible-relationship-mapping"}, endpoint

        ontology_drift = preview("v7", "review-v7", {"supplier-link": "preferred-supplier"})
        assert ontology_drift == {"kind": "workflow-migration-preview", "ready": False,
                                  "code": "incompatible-workflow-binding"}, ontology_drift

        request({"op": "workflowMigrationPreview", **{
            **common, "fromVersion": "v1", "toVersion": "v3",
            "steps": {"review": "review-v3", "done": "done"},
            "relationshipMapping": {"supplier-link": "preferred-supplier",
                                    "unknown": "preferred-supplier"},
        }}, expected_status=400)

        after_previews = request(scope)
        assert after_previews["state"] == before_state, (before_state, after_previews["state"])

        migration_id = "rename-link"
        steps = {"review": "review-v3", "done": "done"}
        proposal_details = {
            "tenant": "A", "migrationId": migration_id, "instance": instance,
            "definition": "RelationshipMigration", "fromVersion": "v1", "toVersion": "v3",
            "expectedInstanceRevision": before_state["instanceRevision"],
            "expectedDataRevision": before_state["dataRevision"], "steps": steps,
            "relationshipMappingUpload": mapping_ref,
        }
        # The Raft log carries each command in a fixed 512-byte payload. Prove an
        # oversized envelope is rejected without changing the live workflow case.
        oversized = {"op": "workflowMigrationPropose", "ik": "migration-preview-0200",
                     **{**proposal_details, "migrationId": "r" * 48}}
        max_timestamp_envelope = {**oversized, "actor": "alice", "ts": 9999999999999999999}
        assert len(json.dumps(max_timestamp_envelope, separators=(",", ":")).encode()) >= 512
        request(oversized, expected_status=400)
        assert request(scope)["state"] == before_state

        proposal = {"op": "workflowMigrationPropose", "ik": "map-propose", **proposal_details}
        bounded_envelope = {**proposal, "actor": "alice", "ts": 9999999999999999999}
        assert len(json.dumps(bounded_envelope, separators=(",", ":")).encode()) < 512
        request(proposal)
        write("workflowMigrationReview", bearer=bob, tenant="A", migrationId=migration_id,
              decision="approve")
        applied = write("workflowMigrationApply", bearer=bob, tenant="A", migrationId=migration_id)
        assert applied["outcome"] == "applied", applied
        migration_receipt = applied["migration"]
        assert migration_receipt["relationshipBound"] is True, migration_receipt
        assert migration_receipt["relationshipMapping"] == mapped_relationship, migration_receipt
        assert migration_receipt["proposal"]["relationshipMappingUpload"] == mapping_ref, migration_receipt
        assert migration_receipt["relationshipSourcePublicationRevision"] == v1["publicationRevision"], migration_receipt
        assert migration_receipt["relationshipTargetPublicationRevision"] == v3["publicationRevision"], migration_receipt

        after = request(scope)
        assert after["state"]["version"] == "v3" and after["state"]["state"] == "review-v3", after["state"]
        assert after["state"]["instanceRevision"] == before_state["instanceRevision"] + 1, after["state"]

        exact_retry = request({"op": "workflowMigrationPropose", "ik": "map-retry",
                               **proposal_details}, expected_status=409)
        assert exact_retry["outcome"] == "workflow-duplicate", exact_retry
        conflict_retry = request({"op": "workflowMigrationPropose", "ik": "map-conflict",
                                  **{**proposal_details, "steps": {"review": "missing-step"}}},
                                 expected_status=409)
        assert conflict_retry["outcome"] == "workflow-conflict", conflict_retry

        historical_after = request({"op": "ontologyAssertions", "tenant": "A", "catalog": "supplier-model",
                                    "version": "v1", "predicate": "supplier-link", "entity": "order-1",
                                    "direction": "outgoing", "at": 151,
                                    "revision": before_state["dataRevision"]}, bearer=root_token)
        assert historical_after == edge, (edge, historical_after)

        full_instance = "relationship-map-24"
        request({"op": "workflowStart", "tenant": "A", "definition": "RelationshipMigration",
                 "version": "v12", "instance": full_instance, "at": 190,
                 "ik": "migration-preview-full24-start"})
        request({"op": "workflowSignal", "tenant": "A", "definition": "RelationshipMigration",
                 "version": "v12", "instance": full_instance, "at": 191, "event": "submit",
                 "expected": 1, "ik": "migration-preview-full24-enter"})
        full_before = request({"op": "workflowState", "tenant": "A", "instance": full_instance})["state"]
        full_relationship_mapping = {
            f"s{index:02}" + ("x" * 45): f"t{index:02}" + ("y" * 45)
            for index in range(24)
        }
        full_mapping_ref, full_chunks = upload_relationship_map(
            "full24", "map-full-24", full_relationship_mapping,
            reverse=True, instance_id=full_instance, from_version="v12", to_version="v13")
        full_map_bytes = json.dumps(full_relationship_mapping, sort_keys=True,
                                    separators=(",", ":")).encode()
        assert len(full_relationship_mapping) == 24
        assert all(len(source) == 48 and len(target) == 48
                   for source, target in full_relationship_mapping.items())
        assert len(full_map_bytes) == 2449 and len(full_chunks) == 26
        assert len(full_chunks) <= 128
        full_steps = {"review-v12": "review-v13", "done": "done"}
        full_preview = request({"op": "workflowMigrationPreview", "tenant": "A",
                                "migrationId": "full24", "instance": full_instance,
                                "definition": "RelationshipMigration", "fromVersion": "v12",
                                "toVersion": "v13",
                                "expectedInstanceRevision": full_before["instanceRevision"],
                                "expectedDataRevision": full_before["dataRevision"],
                                "steps": full_steps,
                                "relationshipMappingUpload": full_mapping_ref})
        assert full_preview["ready"] is True, full_preview
        assert full_preview["relationshipMapping"] == full_relationship_mapping, full_preview
        assert full_preview["relationshipSourcePublicationRevision"] == full_map_v1["publicationRevision"], full_preview
        assert full_preview["relationshipTargetPublicationRevision"] == full_map_v2["publicationRevision"], full_preview
        full_proposal = write(
            "workflowMigrationPropose", tenant="A", migrationId="full24", instance=full_instance,
            definition="RelationshipMigration", fromVersion="v12", toVersion="v13",
            expectedInstanceRevision=full_before["instanceRevision"],
            expectedDataRevision=full_before["dataRevision"], steps=full_steps,
            relationshipMappingUpload=full_mapping_ref)
        assert full_proposal["outcome"] == "applied", full_proposal
        write("workflowMigrationReview", bearer=bob, tenant="A", migrationId="full24",
              decision="approve")
        full_apply = write("workflowMigrationApply", bearer=bob, tenant="A", migrationId="full24")
        assert full_apply["outcome"] == "applied", full_apply
        full_audit = full_apply["migration"]
        assert full_audit["relationshipMapping"] == full_relationship_mapping, full_audit
        assert len(full_audit["relationshipMapping"]) == 24, full_audit
        assert full_audit["proposal"]["relationshipMappingUpload"] == full_mapping_ref, full_audit
        assert full_audit["relationshipSourcePublicationRevision"] == full_map_v1["publicationRevision"], full_audit
        assert full_audit["relationshipTargetPublicationRevision"] == full_map_v2["publicationRevision"], full_audit
        full_after = request({"op": "workflowState", "tenant": "A", "instance": full_instance})["state"]
        assert full_after["version"] == "v13" and full_after["state"] == "review-v13", full_after

        large_instance = "relationship-map-limit"
        request({"op": "workflowStart", "tenant": "A", "definition": "RelationshipMigration",
                 "version": "v8", "instance": large_instance, "at": 170,
                 "ik": "migration-preview-large-start"})
        request({"op": "workflowSignal", "tenant": "A", "definition": "RelationshipMigration",
                 "version": "v8", "instance": large_instance, "at": 171, "event": "submit",
                 "expected": 1, "ik": "migration-preview-large-enter"})
        large_state = request({"op": "workflowState", "tenant": "A", "instance": large_instance})["state"]
        limited = request({"op": "workflowMigrationPreview", "tenant": "A", "instance": large_instance,
                           "definition": "RelationshipMigration", "fromVersion": "v8", "toVersion": "v9",
                           "expectedInstanceRevision": large_state["instanceRevision"],
                           "expectedDataRevision": large_state["dataRevision"],
                           "steps": {"review-v8": "review-v9", "done": "done"}})
        assert limited == {"kind": "workflow-migration-preview", "ready": False,
                           "code": "relationship-mapping-limit"}, limited

        unbound_instance = "unbound-relationship-migration"
        request({"op": "workflowStart", "tenant": "A", "definition": "RelationshipMigration",
                 "version": "v10", "instance": unbound_instance, "at": 180,
                 "ik": "migration-preview-unbound-start"})
        request({"op": "workflowSignal", "tenant": "A", "definition": "RelationshipMigration",
                 "version": "v10", "instance": unbound_instance, "at": 181, "event": "submit",
                 "expected": 1, "ik": "migration-preview-unbound-enter"})
        unbound_state = request({"op": "workflowState", "tenant": "A", "instance": unbound_instance})["state"]
        unbound = request({"op": "workflowMigrationPreview", "tenant": "A", "instance": unbound_instance,
                           "definition": "RelationshipMigration", "fromVersion": "v10", "toVersion": "v11",
                           "expectedInstanceRevision": unbound_state["instanceRevision"],
                           "expectedDataRevision": unbound_state["dataRevision"],
                           "steps": {"review-v10": "review-v11", "done": "done"}})
        assert unbound["ready"] is True and unbound["relationshipBound"] is False, unbound
        assert unbound["relationshipMapping"] == {}, unbound
        assert unbound["relationshipSourcePublicationRevision"] is None, unbound
        assert unbound["relationshipTargetPublicationRevision"] is None, unbound
        def publish_token_program(version, ontology_version="v1", changed_source=False):
            fixture = Path(__file__).parent.parent / "fixtures" / "execution" / "parallel.bpmn"
            package = json.loads(subprocess.check_output(
                [bpmn_package_executable, "--package", str(fixture), version], text=True))
            assert package["format"] == "raftdb-bpmn-token-bundle-v1", package
            package["bindings"] = {
                "ontology": {"catalog": "supplier-model", "version": ontology_version},
                "tasks": [],
            }
            if changed_source:
                entry = package["source"]["entry"]
                xml = base64.b64decode(package["source"]["files"][entry])
                package["source"]["files"][entry] = base64.b64encode(
                    xml + b"<!-- changed bytes, unchanged process shape -->").decode()
            raw = json.dumps(package, separators=(",", ":")).encode()
            parts = [raw[offset:offset + 96].hex() for offset in range(0, len(raw), 96)]
            draft = f"token-migration-{version}"
            write("workflowDraft", tenant="A", definition="parallel", version=version,
                  draft=draft, parts=len(parts))
            for index, chunk in enumerate(parts):
                write("workflowPart", tenant="A", draft=draft, index=index, hex=chunk)
            write("workflowDeploy", tenant="A", draft=draft)
            return request({"op": "workflowDefinition", "tenant": "A",
                            "definition": "parallel", "version": version})

        token_v1 = publish_token_program("v1")
        token_v2 = publish_token_program("v2")
        token_v3 = publish_token_program("v3", changed_source=True)
        token_v4 = publish_token_program("v4", ontology_version="v2")
        token_instance = "token-identical-source-migration"
        token_started = write("workflowTokenStart", tenant="A", definition="parallel",
                              version="v1", instance=token_instance, at=200,
                              values={"reference": "order-7", "orderTotal": 125.5})
        token_before = request({"op": "workflowState", "tenant": "A",
                                "instance": token_instance})["state"]
        assert token_before["version"] == "v1" and token_before["state"] == "waiting", token_before
        assert token_before["programFingerprint"] == token_v1["program"]["fingerprint"], token_before
        token_base = {
            "tenant": "A", "instance": token_instance, "definition": "parallel",
            "fromVersion": "v1", "expectedInstanceRevision": token_before["instanceRevision"],
            "expectedDataRevision": token_before["dataRevision"], "steps": {},
            "tokenProgramMapping": "identical-source-v1",
        }
        token_preview = request({"op": "workflowMigrationPreview", **token_base, "toVersion": "v2"})
        assert token_preview["ready"] is True, token_preview
        assert token_preview["sourceProgramFingerprint"] == token_v1["program"]["fingerprint"], token_preview
        assert token_preview["targetProgramFingerprint"] == token_v2["program"]["fingerprint"], token_preview
        pinned_ontology_revision = token_v1["bindings"]["ontology"]["publicationRevision"]
        assert token_preview["relationshipBound"] is True, token_preview
        assert token_preview["relationshipSourcePublicationRevision"] == pinned_ontology_revision, token_preview
        assert token_preview["relationshipTargetPublicationRevision"] == pinned_ontology_revision, token_preview
        assert token_preview["steps"] == {}, token_preview
        changed_preview = request({"op": "workflowMigrationPreview", **token_base, "toVersion": "v3"})
        assert changed_preview == {"kind": "workflow-migration-preview", "ready": False,
                                   "code": "incompatible-token-program"}, changed_preview
        binding_preview = request({"op": "workflowMigrationPreview", **token_base, "toVersion": "v4"})
        assert binding_preview == {"kind": "workflow-migration-preview", "ready": False,
                                   "code": "incompatible-workflow-binding"}, binding_preview

        # A concurrent token completion advances the case while preserving its
        # waiting status. The earlier preview must fail against both revision pins.
        stale_instance = "token-stale-migration-revision"
        write("workflowTokenStart", tenant="A", definition="parallel", version="v1",
              instance=stale_instance, at=190, values={"reference": "order-stale", "orderTotal": 125.5})
        stale_before = request({"op": "workflowState", "tenant": "A",
                                "instance": stale_instance})["state"]
        stale_base = {"tenant": "A", "instance": stale_instance, "definition": "parallel",
                      "fromVersion": "v1", "toVersion": "v2",
                      "expectedInstanceRevision": stale_before["instanceRevision"],
                      "expectedDataRevision": stale_before["dataRevision"], "steps": {},
                      "tokenProgramMapping": "identical-source-v1"}
        assert request({"op": "workflowMigrationPreview", **stale_base})["ready"] is True
        stale_activation = stale_before["work"][0]["activation"]
        write("workflowTokenComplete", tenant="A", definition="parallel", version="v1",
              instance=stale_instance, at=191, expected=stale_before["instanceRevision"],
              activation=stale_activation, values={})
        stale_result = request({"op": "workflowMigrationPreview", **stale_base})
        assert stale_result["ready"] is False and stale_result["code"] == "stale-case-checkpoint", stale_result
        mcp_stale_args = dict(stale_base)

        # A completed token case must not be re-opened as a nonterminal migration.
        terminal_instance = "token-terminal-migration-rejection"
        write("workflowTokenStart", tenant="A", definition="parallel", version="v1",
              instance=terminal_instance, at=180, values={"reference": "order-terminal", "orderTotal": 125.5})
        terminal_state = request({"op": "workflowState", "tenant": "A",
                                  "instance": terminal_instance})["state"]
        for offset in range(32):
            if terminal_state["terminal"]:
                break
            assert terminal_state["work"], terminal_state
            activation = terminal_state["work"][0]["activation"]
            write("workflowTokenComplete", tenant="A", definition="parallel", version="v1",
                  instance=terminal_instance, at=181 + offset,
                  expected=terminal_state["instanceRevision"], activation=activation, values={})
            terminal_state = request({"op": "workflowState", "tenant": "A",
                                      "instance": terminal_instance})["state"]
        assert terminal_state["terminal"] is True, terminal_state
        terminal_preview = request({"op": "workflowMigrationPreview", "tenant": "A",
            "instance": terminal_instance, "definition": "parallel", "fromVersion": "v1",
            "toVersion": "v2", "expectedInstanceRevision": terminal_state["instanceRevision"],
            "expectedDataRevision": terminal_state["dataRevision"], "steps": {},
            "tokenProgramMapping": "identical-source-v1"})
        assert terminal_preview["ready"] is False and terminal_preview["code"] == "case-terminal", terminal_preview

        assert request({"op": "workflowState", "tenant": "A",
                        "instance": token_instance})["state"] == token_before

        token_migration_id = "token-source-identity"
        proposal = write("workflowMigrationPropose", tenant="A", migrationId=token_migration_id,
                         instance=token_instance, definition="parallel", fromVersion="v1",
                         toVersion="v2", expectedInstanceRevision=token_before["instanceRevision"],
                         expectedDataRevision=token_before["dataRevision"], steps={},
                         tokenProgramMapping="identical-source-v1")
        assert proposal["outcome"] == "applied", proposal
        conflicting_migration_id = write(
            "workflowMigrationPropose", expected_status=409, tenant="A",
            migrationId=token_migration_id, instance=token_instance, definition="parallel",
            fromVersion="v1", toVersion="v3",
            expectedInstanceRevision=token_before["instanceRevision"],
            expectedDataRevision=token_before["dataRevision"], steps={},
            tokenProgramMapping="identical-source-v1")
        assert conflicting_migration_id.get("outcome") == "workflow-conflict", conflicting_migration_id
        assert request({"op": "workflowState", "tenant": "A",
                        "instance": token_instance})["state"] == token_before
        write("workflowMigrationReview", bearer=bob, tenant="A", migrationId=token_migration_id,
              decision="approve")
        submit("secPolicy", actor="root", key="token-migration-review-target-deny", value={
            "effect": "deny", "action": "write", "role": "writer", "table": "WorkflowCase",
            "columns": "*", "where": {"field": "programFingerprint",
                                      "equals": token_v2["program"]["fingerprint"]}})
        denied_apply = write("workflowMigrationApply", bearer=bob, expected_status=403,
                             tenant="A", migrationId=token_migration_id)
        assert denied_apply.get("outcome") == "rejected: authorization denied", denied_apply
        assert request({"op": "workflowState", "tenant": "A",
                        "instance": token_instance})["state"] == token_before

        # The author must still be allowed to write the checkpoint pinned to
        # its v1 token fingerprint at commit time.
        submit("secPolicy", actor="root", key="token-author-source-deny", value={
            "effect": "deny", "action": "write", "role": "token-author",
            "table": "WorkflowCase", "columns": "*",
            "where": {"field": "programFingerprint",
                      "equals": token_v1["program"]["fingerprint"]}})
        source_author_denied = write("workflowMigrationApply", bearer=bob, expected_status=403,
                                     tenant="A", migrationId=token_migration_id)
        assert source_author_denied.get("outcome") == "rejected: authorization denied", source_author_denied
        assert request({"op": "workflowState", "tenant": "A",
                        "instance": token_instance})["state"] == token_before
        submit("secPolicy", actor="root", key="token-author-source-deny", value={
            "effect": "allow", "action": "write", "role": "token-author",
            "table": "WorkflowCase", "columns": "*",
            "where": {"field": "programFingerprint",
                      "equals": token_v1["program"]["fingerprint"]}})

        # The applying reviewer is independently checked against the same
        # source fingerprint before a target event can be appended.
        submit("secPolicy", actor="root", key="token-reviewer-source-deny", value={
            "effect": "deny", "action": "write", "role": "token-reviewer",
            "table": "WorkflowCase", "columns": "*",
            "where": {"field": "programFingerprint",
                      "equals": token_v1["program"]["fingerprint"]}})
        source_reviewer_denied = write("workflowMigrationApply", bearer=bob, expected_status=403,
                                       tenant="A", migrationId=token_migration_id)
        assert source_reviewer_denied.get("outcome") == "rejected: authorization denied", source_reviewer_denied
        assert request({"op": "workflowState", "tenant": "A",
                        "instance": token_instance})["state"] == token_before
        submit("secPolicy", actor="root", key="token-reviewer-source-deny", value={
            "effect": "allow", "action": "write", "role": "token-reviewer",
            "table": "WorkflowCase", "columns": "*",
            "where": {"field": "programFingerprint",
                      "equals": token_v1["program"]["fingerprint"]}})

        submit("secPolicy", actor="root", key="token-migration-review-target-deny", value={
            "effect": "allow", "action": "write", "role": "writer", "table": "WorkflowCase",
            "columns": "*", "where": {"field": "programFingerprint",
                                      "equals": token_v2["program"]["fingerprint"]}})
        token_apply_request = {
            "op": "workflowMigrationApply", "ik": "token-migration-apply-exact-retry",
            "tenant": "A", "migrationId": token_migration_id,
        }
        token_applied = request(token_apply_request, bearer=bob)
        assert token_applied["outcome"] == "applied", token_applied
        token_apply_retry = request(token_apply_request, bearer=bob)
        assert token_apply_retry == token_applied, (token_applied, token_apply_retry)
        token_audit = token_applied["migration"]
        assert token_audit["tokenProgramMapping"] == "identical-source-v1", token_audit
        assert token_audit["sourceProgramFingerprint"] == token_v1["program"]["fingerprint"], token_audit
        assert token_audit["targetProgramFingerprint"] == token_v2["program"]["fingerprint"], token_audit
        assert token_audit["relationshipBound"] is True, token_audit
        assert token_audit["relationshipSourcePublicationRevision"] == pinned_ontology_revision, token_audit
        assert token_audit["relationshipTargetPublicationRevision"] == pinned_ontology_revision, token_audit
        token_after = request({"op": "workflowState", "tenant": "A",
                               "instance": token_instance})["state"]
        assert token_after["version"] == "v2" and token_after["state"] == token_before["state"], token_after
        assert token_after["instanceRevision"] == token_before["instanceRevision"] + 1, token_after
        assert token_after["programFingerprint"] == token_v2["program"]["fingerprint"], token_after
        assert token_after["work"] == token_before["work"] and token_after["data"] == token_before["data"], token_after
        assert request({"op": "workflowState", "tenant": "A",
                        "instance": token_instance})["state"] == token_after

        # Inspect the temporal journal at the applied Raft revision: the v1
        # checkpoint stays pinned and the migration appends a v2 checkpoint.
        current_leader = until(leader)
        database = root / f"node{current_leader}.sqlite"
        with sqlite3.connect(f"file:{database}?mode=ro", uri=True) as connection:
            rows = connection.execute(
                "SELECT entity_key,value_json FROM temporal_versions "
                "WHERE relation=? AND tx_from<=? AND (tx_to IS NULL OR tx_to>?)",
                ("@workflow/events", token_applied["revision"], token_applied["revision"]),
            ).fetchall()
        history = {}
        for entity_key, encoded in rows:
            event = json.loads(encoded)
            if event.get("instance") == "A/" + token_instance:
                history[event["revision"]] = event
        old_event = history[token_before["instanceRevision"]]
        migrated_event = history[token_after["instanceRevision"]]
        assert old_event["version"] == "v1" and old_event["checkpoint"]["program"] == token_v1["program"]["fingerprint"], old_event
        assert migrated_event["version"] == "v2" and migrated_event["checkpoint"]["program"] == token_v2["program"]["fingerprint"], migrated_event
        assert old_event["projection"] == migrated_event["projection"], (old_event, migrated_event)
        with sqlite3.connect(f"file:{database}?mode=ro", uri=True) as connection:
            # Read every persisted journal row after the retry, including any
            # later transaction revision; do not constrain this query to the
            # original apply revision or deduplicate by workflow revision.
            all_event_rows = connection.execute(
                "SELECT value_json FROM temporal_versions "
                "WHERE relation=? AND entity_key>=? AND entity_key<?",
                ("@workflow/events", f"A/{token_instance}:", f"A/{token_instance};"),
            ).fetchall()
            audit_rows = connection.execute(
                "SELECT value_json FROM temporal_versions WHERE relation=? AND entity_key=?",
                ("@workflow/migration-audit", f"A/{token_migration_id}"),
            ).fetchall()
        persisted_events = [json.loads(row[0]) for row in all_event_rows]
        migration_events = [event for event in persisted_events
                            if event.get("event") == "migration"]
        assert len(migration_events) == 1, migration_events
        assert migration_events[0]["version"] == "v2", migration_events
        assert migration_events[0]["revision"] == token_after["instanceRevision"], migration_events
        assert len(audit_rows) == 1, audit_rows
        stored_audit = json.loads(audit_rows[0][0])
        assert stored_audit["migrationId"] == token_migration_id, stored_audit
        assert stored_audit["instance"] == token_instance, stored_audit
        assert stored_audit["caseRevision"] == token_after["instanceRevision"], stored_audit
        assert stored_audit["applyActor"] == "bob" and stored_audit["reviewer"] == "bob", stored_audit

        activation = token_after["work"][0]["activation"]
        resumed = write("workflowTokenComplete", tenant="A", definition="parallel", version="v2",
                        instance=token_instance, at=201, expected=token_after["instanceRevision"],
                        activation=activation, values={})
        assert resumed["outcome"] == "applied", resumed
        resumed_state = request({"op": "workflowState", "tenant": "A",
                                 "instance": token_instance})["state"]
        assert resumed_state["version"] == "v2" and resumed_state["instanceRevision"] == token_after["instanceRevision"] + 1, resumed_state

        print("PASS: relationship migration mapping and history remain verified")
        print("PASS: identical-source token checkpoint migration survives review/apply and resumes on the target version")

        mcp_instance = "mcp-token-program-migration"
        mcp_migration_id = "mcp-token-program-migration"
        write("workflowTokenStart", tenant="A", definition="parallel", version="v1",
              instance=mcp_instance, at=300,
              values={"reference": "mcp-order-9", "orderTotal": 125.5})
        mcp_before = request({"op": "workflowState", "tenant": "A",
                              "instance": mcp_instance})["state"]
        mcp_args = {
            "tenant": "A", "instance": mcp_instance, "definition": "parallel",
            "fromVersion": "v1", "toVersion": "v2",
            "expectedInstanceRevision": mcp_before["instanceRevision"],
            "expectedDataRevision": mcp_before["dataRevision"], "steps": {},
            "tokenProgramMapping": "identical-source-v1",
        }
        mcp_leader = until(leader)
        mcp_environment = os.environ.copy()
        mcp_environment.update({
            "RAFTDB_HTTPS_ORIGIN": f"https://127.0.0.1:{base_port + 3 + mcp_leader}",
            "RAFTDB_HTTPS_CA": str(root / "ca.pem"),
            "RAFTDB_TOKEN_MIGRATION_PROPOSER": alice,
            "RAFTDB_TOKEN_MIGRATION_REVIEWER": bob,
            "RAFTDB_TOKEN_MIGRATION_ARGS": json.dumps(mcp_args, separators=(",", ":")),
            "RAFTDB_TOKEN_MIGRATION_STALE_ARGS": json.dumps(mcp_stale_args, separators=(",", ":")),
        })
        subprocess.run(["node", "interfaces/mcp/workflow-migration-raft-test.mjs"],
                       check=True, env=mcp_environment)
        mcp_after = request({"op": "workflowState", "tenant": "A",
                             "instance": mcp_instance})["state"]
        assert mcp_after["version"] == "v2" and mcp_after["state"] == mcp_before["state"], mcp_after
        assert mcp_after["instanceRevision"] == mcp_before["instanceRevision"] + 1, mcp_after
        assert mcp_after["programFingerprint"] == token_v2["program"]["fingerprint"], mcp_after
        assert mcp_after["work"] == mcp_before["work"] and mcp_after["data"] == mcp_before["data"], mcp_after

        mcp_leader = until(leader)
        mcp_database = root / f"node{mcp_leader}.sqlite"
        with sqlite3.connect(f"file:{mcp_database}?mode=ro", uri=True) as connection:
            mcp_event_rows = connection.execute(
                "SELECT entity_key,value_json FROM temporal_versions "
                "WHERE relation=? AND entity_key>=? AND entity_key<?",
                ("@workflow/events", f"A/{mcp_instance}:", f"A/{mcp_instance};"),
            ).fetchall()
            mcp_audit_rows = connection.execute(
                "SELECT value_json FROM temporal_versions WHERE relation=? AND entity_key=?",
                ("@workflow/migration-audit", f"A/{mcp_migration_id}"),
            ).fetchall()
        mcp_events = [json.loads(encoded) for _, encoded in mcp_event_rows]
        mcp_migration_events = [event for event in mcp_events
                                if event.get("event") == "migration"]
        assert len(mcp_events) == 2, mcp_events
        assert len(mcp_migration_events) == 1, mcp_migration_events
        mcp_migration_event = mcp_migration_events[0]
        assert mcp_migration_event["version"] == "v2", mcp_migration_event
        assert mcp_migration_event["revision"] == mcp_after["instanceRevision"], mcp_migration_event
        assert mcp_migration_event["checkpoint"]["program"] == token_v2["program"]["fingerprint"], mcp_migration_event
        mcp_source_events = [event for event in mcp_events if event.get("event") != "migration"]
        assert len(mcp_source_events) == 1, mcp_source_events
        assert mcp_source_events[0]["version"] == "v1", mcp_source_events
        assert mcp_source_events[0]["projection"] == mcp_migration_event["projection"], mcp_events
        assert len(mcp_audit_rows) == 1, mcp_audit_rows
        mcp_audit = json.loads(mcp_audit_rows[0][0])
        assert mcp_audit["migrationId"] == mcp_migration_id, mcp_audit
        assert mcp_audit["instance"] == mcp_instance, mcp_audit
        assert mcp_audit["caseRevision"] == mcp_after["instanceRevision"], mcp_audit
        assert mcp_audit["author"] == "alice", mcp_audit
        assert mcp_audit["applyActor"] == "bob" and mcp_audit["reviewer"] == "bob", mcp_audit
        assert mcp_audit["sourceProgramFingerprint"] == token_v1["program"]["fingerprint"], mcp_audit
        assert mcp_audit["targetProgramFingerprint"] == token_v2["program"]["fingerprint"], mcp_audit
    finally:
        for index in list(nodes):
            stop(index)
        for item in reservations:
            if item is not None:
                item.close()

