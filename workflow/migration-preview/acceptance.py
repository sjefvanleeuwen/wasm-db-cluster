"""Focused native HTTPS acceptance for metadata-only relationship migration mapping."""

import base64
import http.client
import json
import os
from pathlib import Path
import select
import signal
import socket
import ssl
import subprocess
import sys
import tempfile
import time


if len(sys.argv) != 2:
    raise SystemExit("usage: acceptance.py NATIVE_RAFT_EXECUTABLE")
executable = str(Path(sys.argv[1]).resolve())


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
            "tenant": "A", "roles": ["writer", "ontology-author", "ontology-reviewer", "ontology-publisher"]})
        submit("secIdentity", actor="root", subject="bob", value={
            "tenant": "A", "roles": ["writer", "ontology-reader"]})
        for action in ("read", "history", "write"):
            for table in ("WorkflowDefinition", "WorkflowCase"):
                submit("secPolicy", actor="root", key=f"migration-preview-{table}-{action}", value={
                    "effect": "allow", "action": action, "role": "writer", "table": table, "columns": "*"})
        for table in ("WorkflowMigrationProposal", "WorkflowMigrationReview"):
            policy_key = "migration-preview-proposal-write" if table == "WorkflowMigrationProposal" else "migration-preview-review-write"
            submit("secPolicy", actor="root", key=policy_key, value={
                "effect": "allow", "action": "write", "role": "writer", "table": table, "columns": "*"})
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

        def write(operation, bearer=alice, **details):
            global serial
            serial += 1
            return request({"op": operation, "ik": f"migration-preview-{serial:04}", **details},
                           bearer=bearer)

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
        def preview(to_version, target_review, relationship_mapping=None):
            details = {**common, "fromVersion": "v1", "toVersion": to_version,
                       "steps": {"review": target_review, "done": "done"}}
            if relationship_mapping is not None:
                details["relationshipMapping"] = relationship_mapping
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
            "relationshipMapping": mapped_relationship,
        }
        # The Raft log carries each command in a fixed 512-byte payload. Prove an
        # oversized envelope is rejected without changing the live workflow case.
        oversized = {"op": "workflowMigrationPropose", "ik": "migration-preview-0200",
                     **{**proposal_details, "migrationId": "rename-supplier-relationship"}}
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
        print("PASS: reviewed one-to-one relationship maps preserve historical facts; parallel identity mappings work; introduced splits and incompatible contracts fail; proposal retry/conflict, 24-entry limit, publication pins and unbound behavior are verified")
    finally:
        for index in list(nodes):
            stop(index)
        for item in reservations:
            if item is not None:
                item.close()

