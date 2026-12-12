"""Focused native HTTPS acceptance for an unmapped relationship split."""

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
        submit("secIdentity", actor="root", subject="alice", value={
            "tenant": "A", "roles": ["writer", "ontology-author", "ontology-reviewer", "ontology-publisher"]})
        for action in ("read", "history", "write"):
            for table in ("WorkflowDefinition", "WorkflowCase"):
                submit("secPolicy", actor="root", key=f"migration-preview-{table}-{action}", value={
                    "effect": "allow", "action": action, "role": "writer", "table": table, "columns": "*"})
        for action in ("read", "history", "write"):
            submit("secPolicy", actor="root", key=f"migration-preview-OntologyAssertions-{action}", value={
                "effect": "allow", "action": action, "role": "writer",
                "table": "OntologyAssertions", "columns": "*"})
        alice = token("alice")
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

        def write(operation, **details):
            global serial
            serial += 1
            return request({"op": operation, "ik": f"migration-preview-{serial:04}", **details})

        def publish_ontology(version, relationships):
            definition = {
                "classes": [{"id": "order", "name": "Order"},
                            {"id": "supplier", "name": "Supplier"}],
                "properties": [],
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

        v1 = publish_ontology("v1", [{"id": "supplier-link", "source": "order", "target": "supplier",
                                       "name": "Supplier"}])
        v2 = publish_ontology("v2", [
            {"id": "primary-supplier", "source": "order", "target": "supplier", "name": "Primary supplier"},
            {"id": "backup-supplier", "source": "order", "target": "supplier", "name": "Backup supplier"},
        ])
        assert [item["id"] for item in v1["definition"]["relationships"]] == ["supplier-link"]
        assert {item["id"] for item in v2["definition"]["relationships"]} == {
            "primary-supplier", "backup-supplier"}
        write("ontologySchemaDraft", tenant="A", catalog="supplier-model", draft="install-v1",
              version="v1", parts=0)
        schema_preview = request({"op": "ontologySchemaPreview", "tenant": "A", "draft": "install-v1"})
        write("ontologySchemaApply", tenant="A", draft="install-v1", base=schema_preview["base"])
        order_table = schema_preview["classes"]["order"]["relation"]
        supplier_table = schema_preview["classes"]["supplier"]["relation"]
        for label, table in (("order", order_table), ("supplier", supplier_table)):
            submit("secPolicy", actor="root", key=f"migration-preview-root-{label}", value={
                "effect": "allow", "action": "write", "role": "security-admin",
                "table": table, "columns": "*"})
            for action in ("read", "history"):
                submit("secPolicy", actor="root", key=f"migration-preview-writer-{label}-{action}", value={
                    "effect": "allow", "action": action, "role": "writer",
                    "table": table, "columns": "*"})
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
                 "ik": "migration-preview-live-relationship"})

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
                "bindings": {"ontology": {"catalog": "supplier-model", "version": ontology_version},
                             "tasks": []},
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
        publish_workflow("v3", ontology_version="v1", target_review="review-v3")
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
                        "revision": before_state["dataRevision"]})
        assert any(row["values"]["object"] == "supplier-1" and
                   row["values"]["recordingRevision"] == live_relationship["revision"]
                   for row in edge["rows"]), edge

        compatible = request({
            "op": "workflowMigrationPreview", "tenant": "A", "instance": instance,
            "definition": "RelationshipMigration", "fromVersion": "v1", "toVersion": "v3",
            "expectedInstanceRevision": before_state["instanceRevision"],
            "expectedDataRevision": before_state["dataRevision"],
            "steps": {"review": "review-v3", "done": "done"},
        })
        assert compatible["ready"] is True and compatible["targetActiveStep"] == "review-v3", compatible

        preview = request({
            "op": "workflowMigrationPreview", "tenant": "A", "instance": instance,
            "definition": "RelationshipMigration", "fromVersion": "v1", "toVersion": "v2",
            "expectedInstanceRevision": before_state["instanceRevision"],
            "expectedDataRevision": before_state["dataRevision"],
            "steps": {"review": "review", "done": "done"},
        })
        assert preview == {"kind": "workflow-migration-preview", "ready": False,
                           "code": "incompatible-workflow-binding"}, preview

        after = request(scope)
        assert after["state"] == before_state, (before_state, after["state"])
        assert after["state"]["version"] == "v1"
        assert after["state"]["instanceRevision"] == before_state["instanceRevision"]
        assert after["state"]["dataRevision"] == before_state["dataRevision"]
        print("PASS: a pinned ontology change covering a live relationship is rejected read-only; same-pin migration is accepted")
    finally:
        for index in list(nodes):
            stop(index)
        for item in reservations:
            if item is not None:
                item.close()

