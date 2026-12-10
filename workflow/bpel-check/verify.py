"""Check BPMN to WS-BPEL structure, optional official XSDs, and an isolated ODE runtime."""

import argparse
import ctypes
import ctypes.util
from hashlib import sha256
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import io
import os
from pathlib import Path
import queue
import shutil
import subprocess
import tempfile
import threading
import time
from urllib.error import URLError
from urllib.request import Request, urlopen
import xml.etree.ElementTree as ET
from xml.sax.saxutils import escape
from zipfile import ZipFile


BPEL = '{http://docs.oasis-open.org/wsbpel/2.0/process/executable}'
SOAP = 'http://schemas.xmlsoap.org/soap/envelope/'
CONTRACT = 'urn:raftdb:bpel:contract'
ODE_SHA256 = '176683123da69da750e687fce539dd0b94a8f0f262ccaf07861be2272f123294'
XSD_SHA256 = 'e28692b17c13bf1532224041b70d92cff13b0c98b3e0b1aa61dbd87dd33a2240'
XML_SCHEMA_SHA256 = '61960fb3131e38022caad5360e2f33a3382578ab3c80cd58bd74320ede61b20c'


def convert(mapper, source):
    return subprocess.run([mapper, source], check=True, stdout=subprocess.PIPE).stdout


def check_structure(mapper, fixture, work):
    source = fixture / 'intake.bpmn'
    output = convert(mapper, source)
    assert convert(mapper, source) == output
    process = ET.fromstring(output)
    assert process.tag == BPEL + 'process' and process.get('name') == 'MappedIntake'
    imported = process.find(BPEL + 'import')
    assert imported.get('namespace') == CONTRACT and imported.get('location') == 'contract.wsdl'
    assert imported.get('importType') == 'http://schemas.xmlsoap.org/wsdl/'
    links = process.find(BPEL + 'partnerLinks')
    assert [link.get('myRole') or link.get('partnerRole') for link in links] == ['intake', 'audit']
    sequence = process.find(BPEL + 'sequence')
    assert [child.tag.removeprefix(BPEL) for child in sequence] == [
        'receive', 'assign', 'empty', 'flow', 'empty', 'assign', 'invoke', 'empty',
    ]
    assert sequence[0].get('createInstance') == 'yes' and sequence[0].get('operation') == 'submit'
    forks = sequence[3]
    assert [branch.find(BPEL + 'invoke').get('operation') for branch in forks] == ['sendWest', 'sendEast']
    assert sequence[6].get('operation') == 'finish'
    names = [entry.get('name') for entry in sequence.iter() if entry.get('name')]
    assert len(set(names)) == len(names)
    assert sequence[2].get('name') == 'Writeaudit' and sequence[4].get('name') == 'Writeaudit_2'
    assert process.find(BPEL + 'variables')[0].get('element').endswith(':Order')
    for copy in process.iter(BPEL + 'copy'):
        assert [node.tag for node in copy] == [BPEL + 'from', BPEL + 'to']
    assert len(list(process.iter(BPEL + 'copy'))) == 4

    bad_dir = work / 'rejected'
    bad_dir.mkdir()
    shutil.copyfile(fixture / 'contract.wsdl', bad_dir / 'contract.wsdl')
    model = source.read_text(encoding='utf-8')
    invalid_models = [
        (model.replace('location="contract.wsdl"', 'location="../contract.wsdl"'), 'WSDL import path'),
        (model.replace('gatewayDirection="Diverging"', 'gatewayDirection="Converging"'), 'parallel split or merge'),
        (model.replace('<bpmn:task id="prepare"', '<bpmn:userTask id="prepare"'), 'outside this BPEL profile'),
        (model.replace('dataObjectRef="payload"', 'dataObjectRef="missing"'), 'Unresolved data object'),
        (model.replace('<bpmn:sequenceFlow id="begin"', '<bpmn:sequenceFlow id="payload"'), 'Duplicate ID'),
        (model.replace('sourceRef="tns:west" targetRef="tns:Audit"', 'sourceRef="tns:west" targetRef="tns:Customer"'),
         'participant must declare'),
        (model.replace('operationRef="tns:sendWestOperation"', 'operationRef="tns:missingOperation"'), 'Unresolved operation'),
    ]
    for bad_model, message in invalid_models:
        candidate = bad_dir / 'invalid.bpmn'
        candidate.write_text(bad_model, encoding='utf-8')
        result = subprocess.run([mapper, candidate], stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False)
        assert result.returncode != 0 and not result.stdout and message.encode() in result.stderr, result.stderr.decode()

    candidate.write_text(model.replace('name="Received Payload"', 'name="Received.Payload"'), encoding='utf-8')
    variables = ET.fromstring(convert(mapper, candidate)).find(BPEL + 'variables')
    assert variables[0].get('name') == 'Received_Payload'

    path = work / 'intake.bpel'
    path.write_bytes(output)
    print('PASS: deterministic mapped BPEL, typed payload routes, matched parallel structure and refusal diagnostics')
    return path


def validate_schema(document, schema_path):
    lib = ctypes.CDLL(ctypes.util.find_library('xml2'))
    pointer = ctypes.c_void_p
    signatures = {
        'xmlSchemaNewParserCtxt': ([ctypes.c_char_p], pointer),
        'xmlSchemaParse': ([pointer], pointer),
        'xmlSchemaNewValidCtxt': ([pointer], pointer),
        'xmlReadFile': ([ctypes.c_char_p, ctypes.c_char_p, ctypes.c_int], pointer),
        'xmlSchemaValidateDoc': ([pointer, pointer], ctypes.c_int),
        'xmlFreeDoc': ([pointer], None),
        'xmlSchemaFreeValidCtxt': ([pointer], None),
        'xmlSchemaFree': ([pointer], None),
        'xmlSchemaFreeParserCtxt': ([pointer], None),
    }
    for name, (arguments, result) in signatures.items():
        function = getattr(lib, name)
        function.argtypes, function.restype = arguments, result
    parser = lib.xmlSchemaNewParserCtxt(os.fsencode(schema_path))
    assert parser
    schema = None
    validator = None
    parsed = None
    try:
        schema = lib.xmlSchemaParse(parser)
        assert schema, schema_path
        validator = lib.xmlSchemaNewValidCtxt(schema)
        parsed = lib.xmlReadFile(os.fsencode(document), None, 2048)
        assert validator and parsed and lib.xmlSchemaValidateDoc(validator, parsed) == 0, document
    finally:
        if parsed:
            lib.xmlFreeDoc(parsed)
        if validator:
            lib.xmlSchemaFreeValidCtxt(validator)
        if schema:
            lib.xmlSchemaFree(schema)
        lib.xmlSchemaFreeParserCtxt(parser)


def wait_until(operation, seconds=30):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        try:
            result = operation()
            if result:
                return result
        except (URLError, TimeoutError):
            pass
        time.sleep(0.1)
    raise AssertionError('The reference BPEL service did not reach the expected state')


def soap(url, body, action):
    document = f'<s:Envelope xmlns:s="{SOAP}"><s:Body>{body}</s:Body></s:Envelope>'.encode()
    return urlopen(Request(url, data=document, headers={
        'Content-Type': 'text/xml; charset=utf-8', 'SOAPAction': f'"{action}"',
    }), timeout=5)


def activity_trace(log):
    result = []
    for event in log.read_text(encoding='utf-8', errors='replace').split('\n\n'):
        heading, _, details = event.partition('\n')
        if heading not in ('ActivityExecStartEvent:', 'ActivityExecEndEvent:'):
            continue
        fields = dict(line.strip().split(' = ', 1) for line in details.splitlines() if ' = ' in line)
        if 'ActivityName' in fields:
            result.append((heading[:-1], fields['ActivityName'], fields['ProcessInstanceId']))
    return result


def verify_ode(archive, catalina, fixture, artifact, work):
    assert sha256(archive.read_bytes()).hexdigest() == ODE_SHA256
    base = work / 'tomcat'
    base.mkdir()
    shutil.copytree(catalina / 'conf', base / 'conf')
    for folder in ('logs', 'temp', 'work'):
        (base / folder).mkdir()
    ode = base / 'webapps' / 'ode'
    ode.mkdir(parents=True)
    with ZipFile(archive) as distribution:
        with ZipFile(io.BytesIO(distribution.read('apache-ode-war-1.3.8/ode.war'))) as runtime:
            runtime.extractall(ode)
    with (ode / 'WEB-INF' / 'conf' / 'ode-axis2.properties').open('a', encoding='utf-8') as config:
        config.write('\node-axis2.event.listeners=org.apache.ode.bpel.common.evt.DebugBpelEventListener\n'
                     'debugeventlistener.dumpToStdOut=true\n')
    process = ode / 'WEB-INF' / 'processes' / 'intake'
    process.mkdir(parents=True, exist_ok=True)
    for artifact_file in (artifact, fixture / 'contract.wsdl', fixture / 'deploy.xml'):
        shutil.copyfile(artifact_file, process / artifact_file.name)

    traffic = queue.Queue()

    class Audit(BaseHTTPRequestHandler):
        def do_POST(self):
            if self.headers.get('Transfer-Encoding', '').lower() == 'chunked':
                chunks = []
                while True:
                    length = int(self.rfile.readline().split(b';', 1)[0], 16)
                    if not length:
                        self.rfile.readline()
                        break
                    chunks.append(self.rfile.read(length))
                    self.rfile.readline()
                contents = b''.join(chunks)
            else:
                contents = self.rfile.read(int(self.headers['Content-Length']))
            envelope = ET.fromstring(contents)
            payload = envelope.find(f'{{{SOAP}}}Body/{{{CONTRACT}}}Order')
            traffic.put((self.path, self.headers.get('SOAPAction', '').strip('"'), payload.text if payload is not None else None))
            self.send_response(202)
            self.send_header('Content-Length', '0')
            self.end_headers()

        def log_message(self, *_):
            pass

    audit = ThreadingHTTPServer(('127.0.0.1', 8081), Audit)
    thread = threading.Thread(target=audit.serve_forever)
    thread.start()
    env = {**os.environ, 'CATALINA_BASE': str(base), 'CATALINA_HOME': str(catalina), 'JAVA_OPTS': '-Xms64m -Xmx384m'}
    log_path = work / 'ode.log'
    application_log = base / 'ode.log'
    with log_path.open('wb') as log:
        node = subprocess.Popen([catalina / 'bin' / 'catalina.sh', 'run'], cwd=base, env=env,
                                stdout=log, stderr=subprocess.STDOUT)
        try:
            endpoint = 'http://127.0.0.1:8080/ode/processes/intake'
            def deployed():
                assert node.poll() is None, node.returncode
                return application_log.is_file() and 'Deployment of artifact intake successful' in application_log.read_text(
                    encoding='utf-8', errors='replace')
            wait_until(deployed)
            order = 'north & west <A17>'
            with soap(endpoint, f'<m:Order xmlns:m="{CONTRACT}">{escape(order)}</m:Order>', 'urn:raftdb:bpel:submit') as accepted:
                assert accepted.status in (200, 202)
            trace = [traffic.get(timeout=15) for _ in range(3)]
            # A one-way dispatch can reach the receiving server out of activity order.
            assert sorted(entry[1] for entry in trace) == [
                'urn:raftdb:bpel:finish', 'urn:raftdb:bpel:sendEast', 'urn:raftdb:bpel:sendWest',
            ], trace
            assert all(path == '/audit' and received == order for path, _, received in trace), trace
            management = 'http://127.0.0.1:8080/ode/processes/InstanceManagement'
            def completed():
                request = ('<m:listInstances xmlns:m="http://www.apache.org/ode/pmapi">'
                           '<filter></filter><order></order><limit>10</limit></m:listInstances>')
                with soap(management, request, '') as response:
                    listing = ET.fromstring(response.read())
                states = [item.text for item in listing.iter() if item.tag.split('}')[-1] == 'status']
                assert not any(state in ('FAILED', 'TERMINATED', 'ERROR') for state in states), states
                return states == ['COMPLETED']
            wait_until(completed)
            activity_events = activity_trace(log_path)
            starts = [index for index, (event, name, _) in enumerate(activity_events)
                      if (event, name) == ('ActivityExecStartEvent', 'complete')]
            assert len(starts) == 1, activity_events
            instance = activity_events[starts[0]][2]
            for branch in ('west', 'east'):
                ends = [index for index, entry in enumerate(activity_events)
                        if entry == ('ActivityExecEndEvent', branch, instance)]
                assert len(ends) == 1 and ends[0] < starts[0], activity_events
            assert traffic.empty()
            print('PASS: Apache ODE completed the mapped receive, two joined SOAP sends and final SOAP notification')
        except Exception:
            print(log_path.read_text(encoding='utf-8', errors='replace')[-16000:])
            if application_log.is_file():
                print(application_log.read_text(encoding='utf-8', errors='replace')[-16000:])
            raise
        finally:
            node.terminate()
            try:
                node.wait(timeout=10)
            except subprocess.TimeoutExpired:
                node.kill()
                node.wait()
            audit.shutdown()
            thread.join()
            audit.server_close()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('mapper', type=Path)
    parser.add_argument('fixture', type=Path)
    parser.add_argument('--schema', type=Path)
    parser.add_argument('--xml-schema', type=Path)
    parser.add_argument('--bpmn-schema', type=Path)
    parser.add_argument('--ode', type=Path)
    parser.add_argument('--catalina-home', type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='raftdb-bpel-') as scratch:
        work = Path(scratch)
        output = check_structure(args.mapper, args.fixture, work)
        if args.bpmn_schema:
            validate_schema(args.fixture / 'intake.bpmn', args.bpmn_schema)
            print('PASS: BPMN fixture conforms to the BPMN XML schema')
        if args.schema:
            assert args.xml_schema
            content = args.schema.read_bytes()
            assert sha256(content).hexdigest() == XSD_SHA256
            assert sha256(args.xml_schema.read_bytes()).hexdigest() == XML_SCHEMA_SHA256
            local = work / 'ws-bpel_executable.xsd'
            local.write_bytes(content.replace(b'http://www.w3.org/2001/xml.xsd',
                                              args.xml_schema.resolve().as_uri().encode()))
            validate_schema(output, local)
            print('PASS: generated BPEL conforms to the OASIS WS-BPEL 2.0 executable schema')
        if args.ode:
            assert args.catalina_home
            verify_ode(args.ode, args.catalina_home, args.fixture, output, work)


if __name__ == '__main__':
    main()
