"""Check BPMN to WS-BPEL structure, optional official XSDs, and an isolated ODE runtime."""

import argparse
import ctypes
import ctypes.util
from hashlib import sha256
from datetime import datetime, timedelta, timezone
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import io
import os
import re
from pathlib import Path
import queue
import shutil
import subprocess
import tempfile
import threading
import time
import uuid
from urllib.error import HTTPError, URLError
from urllib.request import Request, urlopen
import xml.etree.ElementTree as ET
from xml.sax.saxutils import escape
from zipfile import ZipFile


BPEL = '{http://docs.oasis-open.org/wsbpel/2.0/process/executable}'
SOAP = 'http://schemas.xmlsoap.org/soap/envelope/'
CONTRACT = 'urn:raftdb:bpel:contract'
WSDL = '{http://schemas.xmlsoap.org/wsdl/}'
VARPROP = '{http://docs.oasis-open.org/wsbpel/2.0/varprop}'
PROCESS = 'urn:raftdb:bpel:process'
ERROR_END = 'OrderRejected'
HELD_TERMINATE_CASE = 'hold this instance'
SAMPLE = 'north & west <A17>'
ODE_SHA256 = 'a8e81c459ba146cd5eba1356c8a64e79e85d1633e6f94d34c04db767544c94ec'
XSD_SHA256 = 'e28692b17c13bf1532224041b70d92cff13b0c98b3e0b1aa61dbd87dd33a2240'
VARPROP_SHA256 = 'ef572cc9731cd360e1cec8670a3e0b0be043344c4fee4514c38edfd9f90d3ad3'
XML_SCHEMA_SHA256 = '61960fb3131e38022caad5360e2f33a3382578ab3c80cd58bd74320ede61b20c'
WSDL_SCHEMA_SHA256 = '5ba4c0d0c2804572f1afca3ecda2e9c66b98601d781519e404136fdf766573e6'


def convert(mapper, source, *args):
    return subprocess.run([mapper, source, *args], check=True, stdout=subprocess.PIPE).stdout


def reject_models(mapper, directory, variants, *args):
    candidate = directory / 'invalid.bpmn'
    for model, diagnostic in variants:
        candidate.write_text(model, encoding='utf-8')
        result = subprocess.run([mapper, candidate, *args], stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False)
        assert result.returncode != 0 and not result.stdout and diagnostic.encode() in result.stderr, result.stderr.decode()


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
    reject_models(mapper, bad_dir, invalid_models)
    candidate = bad_dir / 'period.bpmn'
    candidate.write_text(model.replace('name="Received Payload"', 'name="Received.Payload"'), encoding='utf-8')
    variables = ET.fromstring(convert(mapper, candidate)).find(BPEL + 'variables')
    assert variables[0].get('name') == 'Received_Payload'

    path = work / 'intake.bpel'
    path.write_bytes(output)
    print('PASS: deterministic mapped BPEL, typed payload routes, matched parallel structure and refusal diagnostics')
    return path


def check_exclusive(mapper, fixture, work):
    model = (fixture / 'intake.bpmn').read_text(encoding='utf-8')
    model = model.replace('xmlns:tns=', 'xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance" xmlns:tns=', 1)
    model = model.replace('parallelGateway', 'exclusiveGateway')
    model = model.replace('id="fork" gatewayDirection="Diverging"',
                          'id="fork" gatewayDirection="Diverging" default="chooseEast"')
    model = model.replace('<bpmn:exclusiveGateway id="merge"', '<bpmn:task id="central"/>\n    <bpmn:exclusiveGateway id="merge"')
    choice_west = '<bpmn:sequenceFlow id="chooseWest" sourceRef="fork" targetRef="west"/>'
    condition = ('<bpmn:conditionExpression xsi:type="bpmn:tFormalExpression" '
                 'language="http://www.w3.org/1999/XPath">')
    west = f"{condition}getDataObject('Received Payload') = '{escape(SAMPLE)}'</bpmn:conditionExpression>"
    central = f"{condition}getDataObject('Received Payload') != 'fallback'</bpmn:conditionExpression>"
    model = model.replace(choice_west, f'{choice_west[:-2]}>{west}</bpmn:sequenceFlow>')
    model = model.replace('<bpmn:sequenceFlow id="joinWest"',
                          '<bpmn:sequenceFlow id="chooseCentral" sourceRef="fork" targetRef="central">'
                          f'{central}</bpmn:sequenceFlow>\n'
                          '    <bpmn:sequenceFlow id="joinCentral" sourceRef="central" targetRef="merge"/>\n'
                          '    <bpmn:sequenceFlow id="joinWest"')

    directory = work / 'exclusive'
    directory.mkdir()
    shutil.copyfile(fixture / 'contract.wsdl', directory / 'contract.wsdl')
    source = directory / 'intake.bpmn'
    source.write_text(model, encoding='utf-8')
    mapped = convert(mapper, source)
    decision = ET.fromstring(mapped).find(f'{BPEL}sequence/{BPEL}if')
    assert [child.tag.removeprefix(BPEL) for child in decision] == ['condition', 'sequence', 'elseif', 'else']
    assert decision[0].text == f"$ReceivedPayload = '{SAMPLE}'"
    assert decision[2].findtext(BPEL + 'condition') == "$ReceivedPayload != 'fallback'"
    assert decision[2].find(f'{BPEL}sequence/{BPEL}empty').get('name') == 'central'
    assert decision[3].find(f'{BPEL}sequence/{BPEL}invoke').get('operation') == 'sendEast'

    reject_models(mapper, directory, [
        (model.replace(' default="chooseEast"', ''), 'exclusive branch condition'),
        (model.replace('default="chooseEast"', 'default="chooseWest"'), 'default flow cannot have a condition'),
        (model.replace('getDataObject(\'Received Payload\')', 'getDataObject(\'unknown\')'), 'must initialize the XPath data object'),
        (model.replace('getDataObject(\'Received Payload\')', 'otherFunction()'), 'Expected getDataObject'),
        (model.replace('http://www.w3.org/1999/XPath', 'urn:unknown:language'), 'Expected XPath 1.0'),
    ])

    artifact = directory / 'intake.bpel'
    artifact.write_bytes(mapped)
    print('PASS: ordered XPath conditions, explicit exclusive default, matched merge and refusal diagnostics')
    return source, artifact


def check_inclusive(mapper, exclusive_source, fixture, work):
    model = exclusive_source.read_text(encoding='utf-8').replace('exclusiveGateway', 'inclusiveGateway')
    directory = work / 'inclusive'
    directory.mkdir()
    shutil.copyfile(fixture / 'contract.wsdl', directory / 'contract.wsdl')
    source = directory / 'intake.bpmn'
    source.write_text(model, encoding='utf-8')
    mapped = convert(mapper, source)
    process = ET.fromstring(mapped)
    flow = process.find(f'.//{BPEL}flow')
    assert flow is not None and flow.get('name') == 'fork'
    branches = flow.findall(BPEL + 'if')
    assert len(branches) == 3
    assert branches[0].findtext(BPEL + 'condition') == f"$ReceivedPayload = '{SAMPLE}'"
    assert branches[1].findtext(BPEL + 'condition') == "$ReceivedPayload != 'fallback'"
    assert branches[2].findtext(BPEL + 'condition') == (
        f"not ($ReceivedPayload = '{SAMPLE}' or $ReceivedPayload != 'fallback')")
    assert branches[0].find(f'{BPEL}sequence/{BPEL}invoke').get('operation') == 'sendWest'
    assert branches[1].find(f'{BPEL}sequence/{BPEL}empty').get('name') == 'central'
    assert branches[2].find(f'{BPEL}sequence/{BPEL}invoke').get('operation') == 'sendEast'
    artifact = directory / 'intake.bpel'
    artifact.write_bytes(mapped)
    mismatch = model.replace('<bpmn:inclusiveGateway id="merge"',
                             '<bpmn:exclusiveGateway id="merge"')
    reject_models(mapper, directory, [
        (model.replace(' default="chooseEast"', ''), 'The inclusive split requires an explicit default flow'),
        (model.replace('default="chooseEast"', 'default="missingFlow"'),
         'The inclusive default must reference an outgoing sequence flow'),
        (model.replace("getDataObject('Received Payload')", 'unknownFunction()'),
         'Expected getDataObject with one literal name compared to one string literal'),
        (mismatch, 'Gateway branches need a matching merge'),
    ])
    print('PASS: inclusive split maps all matching conditions, default fallback and matched merge')
    return source, artifact


def check_standard_loop(mapper, fixture, work):
    model = (fixture / 'intake.bpmn').read_text(encoding='utf-8')
    model = model.replace('xmlns:tns=', 'xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance" xmlns:tns=', 1)
    model = model.replace('<bpmn:operation id="finishOperation"',
                          '<bpmn:operation id="sendLoopOperation" name="sendLoop"><bpmn:inMessageRef>tns:IntakeMessage</bpmn:inMessageRef></bpmn:operation>\n'
                          '    <bpmn:operation id="finishOperation"', 1)
    model = model.replace('<bpmn:messageFlow id="finishMessage"',
                          '<bpmn:messageFlow id="loopMessage" sourceRef="tns:finalize" targetRef="tns:Audit" messageRef="tns:IntakeMessage"/>\n'
                          '    <bpmn:messageFlow id="finishMessage"', 1)
    model = model.replace('<bpmn:task id="finalize" name="Write &amp; audit"/>', '''<bpmn:sendTask id="finalize" name="finalize" operationRef="tns:sendLoopOperation" messageRef="tns:IntakeMessage">
      <bpmn:ioSpecification><bpmn:dataInput id="loopPayload" itemSubjectRef="tns:PayloadItem"/>
        <bpmn:inputSet><bpmn:dataInputRefs>loopPayload</bpmn:dataInputRefs></bpmn:inputSet><bpmn:outputSet/>
      </bpmn:ioSpecification>
      <bpmn:dataInputAssociation><bpmn:sourceRef>localPayload</bpmn:sourceRef><bpmn:targetRef>loopPayload</bpmn:targetRef></bpmn:dataInputAssociation>
      <bpmn:standardLoopCharacteristics testBefore="true" loopMaximum="3">
        <bpmn:loopCondition xsi:type="bpmn:tFormalExpression" language="http://www.w3.org/1999/XPath">getDataObject('Received Payload') = 'north &amp; west &lt;A17&gt;'</bpmn:loopCondition>
      </bpmn:standardLoopCharacteristics>
    </bpmn:sendTask>''')
    contract = (fixture / 'contract.wsdl').read_text(encoding='utf-8')
    contract = contract.replace('<wsdl:operation name="finish">',
                                '<wsdl:operation name="sendLoop"><wsdl:input message="tns:OrderMessage"/></wsdl:operation>\n'
                                '    <wsdl:operation name="finish">', 1)
    contract = contract.replace('<wsdl:operation name="finish">\n',
                                '<wsdl:operation name="sendLoop">\n'
                                '      <soap:operation soapAction="urn:raftdb:bpel:sendLoop"/>\n'
                                '      <wsdl:input><soap:body use="literal"/></wsdl:input>\n'
                                '    </wsdl:operation>\n'
                                '    <wsdl:operation name="finish">\n', 1)
    directory = work / 'standard-loop'
    directory.mkdir()
    source = directory / 'intake.bpmn'
    source.write_text(model, encoding='utf-8')
    (directory / 'contract.wsdl').write_text(contract, encoding='utf-8')
    mapped = convert(mapper, source)
    process = ET.fromstring(mapped)
    loop = process.find(f'.//{BPEL}while')
    assert loop is not None
    assert loop.findtext(BPEL + 'condition') == "$ReceivedPayload = 'north & west <A17>' and $finalizeLoopCounter < 3"
    assert loop.find(f'{BPEL}sequence/{BPEL}invoke').get('name') == 'finalize'
    increments = [node for node in loop.findall(f'{BPEL}sequence/{BPEL}assign/{BPEL}copy/{BPEL}from')
                  if (node.text or '').strip() == '$finalizeLoopCounter + 1']
    assert len(increments) == 1
    assert 'expression' not in increments[0].attrib
    counter = process.find(f'{BPEL}variables/{BPEL}variable[@name="finalizeLoopCounter"]')
    assert counter is not None and counter.get('type').endswith(':integer')
    artifact = directory / 'intake.bpel'
    artifact.write_bytes(mapped)

    invalid = [
        (model.replace(' loopMaximum="3"', ''), 'loopMaximum'),
        (model.replace('loopMaximum="3"', 'loopMaximum="1001"'), 'loopMaximum'),
        (model.replace('<bpmn:loopCondition xsi:type="bpmn:tFormalExpression" language="http://www.w3.org/1999/XPath">getDataObject(\'Received Payload\') = \'north &amp; west &lt;A17&gt;\'</bpmn:loopCondition>', ''), 'Expected one loopCondition'),
    ]
    reject_models(mapper, directory, invalid)
    print('PASS: BPMN pre-test standard loop maps to a capped BPEL while with initialized counter and XPath condition')

    # BPMN's default testBefore is false; omit it to exercise the standard default.
    post_model = model.replace('testBefore="true" loopMaximum="3"', '')
    post_model = post_model.replace('standardLoopCharacteristics >', 'standardLoopCharacteristics>')
    post_directory = work / 'post-test-standard-loop'
    post_directory.mkdir()
    post_source = post_directory / 'intake.bpmn'
    post_source.write_text(post_model, encoding='utf-8')
    (post_directory / 'contract.wsdl').write_text(contract, encoding='utf-8')
    post_mapped = convert(mapper, post_source)
    post_process = ET.fromstring(post_mapped)
    repeat = post_process.find(f'.//{BPEL}repeatUntil')
    assert repeat is not None
    body = list(repeat)
    assert [child.tag for child in body] == [BPEL + 'sequence', BPEL + 'condition']
    invoke = repeat.find(f'{BPEL}sequence/{BPEL}invoke')
    assert invoke is not None
    assert repeat.findtext(BPEL + 'condition') == "not ($ReceivedPayload = 'north & west <A17>')"
    assert invoke.get('name') == 'finalize'
    assert post_process.find(f'{BPEL}variables/{BPEL}variable[@name="finalizeLoopCounter"]') is None
    post_artifact = post_directory / 'intake.bpel'
    post_artifact.write_bytes(post_mapped)
    reject_models(mapper, post_directory, [
        (post_model.replace('<bpmn:standardLoopCharacteristics>',
                            '<bpmn:standardLoopCharacteristics loopMaximum="0">'),
         'A post-test standard loop maximum must be from 1 through 1000'),
        (post_model.replace('<bpmn:standardLoopCharacteristics>',
                            '<bpmn:standardLoopCharacteristics loopMaximum="">'),
         'Expected a non-negative literal loopMaximum no greater than 1000'),
        (post_model.replace('<bpmn:standardLoopCharacteristics>',
                            '<bpmn:standardLoopCharacteristics loopMaximum="1001">'),
         'Expected a non-negative literal loopMaximum no greater than 1000'),
        (post_model.replace('<bpmn:standardLoopCharacteristics>',
                            '<bpmn:standardLoopCharacteristics testBefore="bogus">'),
         'Expected testBefore to be true or false'),
        (post_model.replace('<bpmn:standardLoopCharacteristics>',
                            '<bpmn:standardLoopCharacteristics testBefore="">'),
         'Expected testBefore to be true or false'),
    ])

    limited_model = post_model.replace('<bpmn:standardLoopCharacteristics>',
                                       '<bpmn:standardLoopCharacteristics loopMaximum="2">')
    limited_directory = work / 'post-test-standard-loop-limited'
    limited_directory.mkdir()
    post_source = limited_directory / 'intake.bpmn'
    post_source.write_text(limited_model, encoding='utf-8')
    (limited_directory / 'contract.wsdl').write_text(contract, encoding='utf-8')
    limited_mapped = convert(mapper, post_source)
    limited_process = ET.fromstring(limited_mapped)
    limited_repeat = limited_process.find(f'.//{BPEL}repeatUntil')
    assert limited_repeat is not None
    assert [child.tag for child in list(limited_repeat)] == [BPEL + 'sequence', BPEL + 'condition']
    assert limited_repeat.findtext(BPEL + 'condition') == (
        "not ($ReceivedPayload = 'north & west <A17>') or $finalizeLoopCounter >= 2")
    assert limited_repeat.find(f'{BPEL}sequence/{BPEL}invoke').get('name') == 'finalize'
    increments = [node for node in limited_repeat.findall(f'.//{BPEL}assign/{BPEL}copy/{BPEL}from')
                  if (node.text or '').strip() == '$finalizeLoopCounter + 1']
    assert len(increments) == 1 and 'expression' not in increments[0].attrib
    outer_sequences = [sequence for sequence in limited_process.findall(f'.//{BPEL}sequence')
                       if sequence.find(BPEL + 'repeatUntil') is not None]
    assert len(outer_sequences) == 1
    assert [child.tag for child in list(outer_sequences[0])] == [BPEL + 'assign', BPEL + 'repeatUntil']
    counter = limited_process.find(f'{BPEL}variables/{BPEL}variable[@name="finalizeLoopCounter"]')
    assert counter is not None and counter.get('type').endswith(':integer')
    limited_artifact = limited_directory / 'intake.bpel'
    limited_artifact.write_bytes(limited_mapped)
    print('PASS: BPMN post-test standard loop maps to a capped BPEL repeatUntil with initialized counter')
    return source, artifact, post_source, limited_artifact


def check_multi_instance(mapper, source, work):
    model = source.read_text(encoding='utf-8')
    pattern = r'<bpmn:standardLoopCharacteristics\b[^>]*>.*?</bpmn:standardLoopCharacteristics>'
    loop, count = re.subn(pattern,
        '<bpmn:multiInstanceLoopCharacteristics isSequential="true">'
        '<bpmn:loopCardinality xsi:type="bpmn:tFormalExpression">3</bpmn:loopCardinality>'
        '</bpmn:multiInstanceLoopCharacteristics>', model, count=1, flags=re.S)
    assert count == 1
    directory = work / 'sequential-multi-instance'
    directory.mkdir()
    model_source = directory / 'intake.bpmn'
    model_source.write_text(loop, encoding='utf-8')
    shutil.copyfile(source.parent / 'contract.wsdl', directory / 'contract.wsdl')
    mapped = convert(mapper, model_source)
    process = ET.fromstring(mapped)
    for_each = process.find(f'.//{BPEL}forEach')
    assert for_each is not None
    assert for_each.get('parallel') == 'no'
    assert for_each.get('counterName') == 'finalizeInstanceCounter'
    assert for_each.findtext(BPEL + 'startCounterValue') == '1'
    assert for_each.findtext(BPEL + 'finalCounterValue') == '3'
    assert for_each.find(f'.//{BPEL}invoke').get('name') == 'finalize'
    assert process.find(f'{BPEL}variables/{BPEL}variable[@name="finalizeInstanceCounter"]') is None

    early_loop = loop.replace(
        '</bpmn:multiInstanceLoopCharacteristics>',
        '<bpmn:completionCondition>$numberOfCompletedInstances &gt;= 2</bpmn:completionCondition>'
        '</bpmn:multiInstanceLoopCharacteristics>')
    early_source = directory / 'completion-condition.bpmn'
    early_source.write_text(early_loop, encoding='utf-8')
    early_mapped = convert(mapper, early_source)
    early_process = ET.fromstring(early_mapped)
    early_for_each = early_process.find(f'.//{BPEL}forEach')
    assert early_for_each is not None and early_for_each.get('parallel') == 'no'
    branches = early_for_each.find(f'{BPEL}completionCondition/{BPEL}branches')
    assert branches is not None and (branches.text or '').strip() == '2'
    assert branches.get('successfulBranchesOnly') == 'no'
    assert early_for_each.find(f'.//{BPEL}invoke').get('name') == 'finalize'
    early_artifact = directory / 'completion-condition.bpel'
    early_artifact.write_bytes(early_mapped)

    parallel_loop = loop.replace('isSequential="true"', 'isSequential="false"')
    parallel_source = directory / 'parallel-multi-instance.bpmn'
    parallel_source.write_text(parallel_loop, encoding='utf-8')
    parallel_mapped = convert(mapper, parallel_source)
    parallel_process = ET.fromstring(parallel_mapped)
    parallel_for_each = parallel_process.find(f'.//{BPEL}forEach')
    assert parallel_for_each is not None
    assert parallel_for_each.get('parallel') == 'yes'
    assert parallel_for_each.get('counterName') == 'finalizeInstanceCounter'
    assert parallel_for_each.findtext(BPEL + 'startCounterValue') == '1'
    assert parallel_for_each.findtext(BPEL + 'finalCounterValue') == '3'
    assert parallel_for_each.find(f'{BPEL}completionCondition') is None
    assert parallel_for_each.find(f'.//{BPEL}invoke').get('name') == 'finalize'
    parallel_artifact = directory / 'parallel-multi-instance.bpel'
    parallel_artifact.write_bytes(parallel_mapped)

    zero_model = loop.replace('>3</bpmn:loopCardinality>', '>0</bpmn:loopCardinality>')
    zero_source = directory / 'zero.bpmn'
    zero_source.write_text(zero_model, encoding='utf-8')
    zero_mapped = ET.fromstring(convert(mapper, zero_source))
    assert zero_mapped.find(f'.//{BPEL}forEach') is None
    assert zero_mapped.find(f'.//{BPEL}empty[@name="finalize"]') is not None

    boundary_error = loop.replace(
        '</bpmn:process>',
        '<bpmn:boundaryEvent id="finalizeFailure" attachedToRef="finalize">'
        '<bpmn:errorEventDefinition/></bpmn:boundaryEvent></bpmn:process>')
    invalid = [
        (boundary_error, 'Flow node is outside this BPEL profile'),
        (parallel_loop.replace('</bpmn:multiInstanceLoopCharacteristics>',
                               '<bpmn:completionCondition>$numberOfCompletedInstances &gt;= 2</bpmn:completionCondition>'
                               '</bpmn:multiInstanceLoopCharacteristics>'),
         'Parallel multi-instance completionCondition is unsupported'),
        (loop.replace('isSequential="true"', 'isSequential="invalid"'),
         'Expected an explicit isSequential true or false'),
        (loop.replace('>3</bpmn:loopCardinality>', '>$count</bpmn:loopCardinality>'),
         'Expected a non-negative literal loopCardinality no greater than 1000'),
        (loop.replace('>3</bpmn:loopCardinality>', '>1001</bpmn:loopCardinality>'),
         'Expected a non-negative literal loopCardinality no greater than 1000'),
        (loop.replace('</bpmn:multiInstanceLoopCharacteristics>',
                      '<bpmn:completionCondition>true()</bpmn:completionCondition></bpmn:multiInstanceLoopCharacteristics>'),
         'Expected a sequential completion threshold on $numberOfCompletedInstances'),
        (loop.replace('</bpmn:multiInstanceLoopCharacteristics>',
                      '<bpmn:completionCondition>$numberOfInstances &gt;= 2</bpmn:completionCondition></bpmn:multiInstanceLoopCharacteristics>'),
         'Expected a sequential completion threshold on $numberOfCompletedInstances'),
        (loop.replace('</bpmn:multiInstanceLoopCharacteristics>',
                      '<bpmn:completionCondition>$numberOfCompletedInstances = 2</bpmn:completionCondition></bpmn:multiInstanceLoopCharacteristics>'),
         'Expected a sequential completion threshold on $numberOfCompletedInstances'),
        (loop.replace('</bpmn:multiInstanceLoopCharacteristics>',
                      '<bpmn:completionCondition>$numberOfCompletedInstances &gt;= 0</bpmn:completionCondition></bpmn:multiInstanceLoopCharacteristics>'),
         'Expected a completion threshold from 1 through loopCardinality'),
        (loop.replace('</bpmn:multiInstanceLoopCharacteristics>',
                      '<bpmn:completionCondition>$numberOfCompletedInstances &gt;= 4</bpmn:completionCondition></bpmn:multiInstanceLoopCharacteristics>'),
         'Expected a completion threshold from 1 through loopCardinality'),
        (loop.replace('</bpmn:multiInstanceLoopCharacteristics>',
                      '<bpmn:completionCondition>$numberOfCompletedInstances = 4</bpmn:completionCondition></bpmn:multiInstanceLoopCharacteristics>'),
         'Expected a sequential completion threshold on $numberOfCompletedInstances'),
    ]
    combined = loop.replace(
        '</bpmn:multiInstanceLoopCharacteristics>',
        '</bpmn:multiInstanceLoopCharacteristics><bpmn:standardLoopCharacteristics>'
        '<bpmn:loopCondition>true()</bpmn:loopCondition></bpmn:standardLoopCharacteristics>')
    invalid.append((combined, 'Standard Loop and Multi-Instance characteristics cannot be combined'))
    reject_models(mapper, directory, invalid)
    artifact = directory / 'intake.bpel'
    artifact.write_bytes(mapped)
    print('PASS: sequential and parallel BPMN Multi-Instance map to schema-checked BPEL forEach; completion/refusal cases pass')
    return model_source, artifact, early_source, early_artifact, parallel_source, parallel_artifact


def check_timers(mapper, fixture, work):
    model = (fixture / 'intake.bpmn').read_text(encoding='utf-8')
    model = model.replace('xmlns:tns=', 'xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance" xmlns:tns=', 1)
    def timer(name, kind, value):
        return (f'<bpmn:intermediateCatchEvent id="{name}"><bpmn:timerEventDefinition>'
                f'<bpmn:{kind} xsi:type="bpmn:tFormalExpression">{value}</bpmn:{kind}>'
                '</bpmn:timerEventDefinition></bpmn:intermediateCatchEvent>')

    duration = timer('durationTimer', 'timeDuration', 'PT1S')
    deadline = timer('deadlineTimer', 'timeDate', "'2000-01-01T00:00:00Z'")
    model = model.replace('<bpmn:task id="finalize" name="Write &amp; audit"/>', f'{duration}\n    {deadline}')
    model = model.replace('targetRef="finalize"', 'targetRef="durationTimer"')
    model = model.replace('sourceRef="finalize"', 'sourceRef="deadlineTimer"')
    model = model.replace('<bpmn:sequenceFlow id="notify"',
                          '<bpmn:sequenceFlow id="nextTimer" sourceRef="durationTimer" targetRef="deadlineTimer"/>\n'
                          '    <bpmn:sequenceFlow id="notify"')

    directory = work / 'timers'
    directory.mkdir()
    shutil.copyfile(fixture / 'contract.wsdl', directory / 'contract.wsdl')
    source = directory / 'intake.bpmn'
    source.write_text(model, encoding='utf-8')
    mapped = convert(mapper, source)
    waits = ET.fromstring(mapped).findall(f'{BPEL}sequence/{BPEL}wait')
    assert len(waits) == 2
    assert (waits[0].get('name'), waits[0].findtext(BPEL + 'for')) == ('durationTimer', "'PT1S'")
    assert (waits[1].get('name'), waits[1].findtext(BPEL + 'until')) == ('deadlineTimer', "'2000-01-01T00:00:00Z'")
    reject_models(mapper, directory, [
        (model.replace('PT1S', 'PT'), 'ISO 8601 day/time duration'),
        (model.replace('PT1S', "concat('PT','1S')"), 'ISO 8601 day/time duration'),
        (model.replace('2000-01-01T00:00:00Z', '2000-02-31T00:00:00Z'), 'timezone-qualified ISO 8601 timestamp'),
        (model.replace('2000-01-01T00:00:00Z', '2000-01-01T00:00:00'), 'timezone-qualified ISO 8601 timestamp'),
        (model.replace('timeDuration', 'timeCycle'), 'one literal ISO 8601 cycle'),
        (model.replace('</bpmn:timeDuration>', '</bpmn:timeDuration><bpmn:timeDate>2000-01-01T00:00:00Z</bpmn:timeDate>'),
         'Expected exactly one duration, absolute date, or single cycle timer'),
    ])

    artifact = directory / 'intake.bpel'
    artifact.write_bytes(mapped)
    print('PASS: one-shot duration and deadline activity with calendar, cycle and expression checks')
    return source, artifact


def check_timecycle(mapper, fixture, work):
    model = (fixture / 'intake.bpmn').read_text(encoding='utf-8')
    model = model.replace('xmlns:tns=', 'xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance" xmlns:tns=', 1)
    task = '<bpmn:task id="finalize" name="Write &amp; audit"/>'
    event = '''<bpmn:intermediateCatchEvent id="cycleTimer">
      <bpmn:timerEventDefinition>
        <bpmn:timeCycle xsi:type="bpmn:tFormalExpression">R1/PT1S</bpmn:timeCycle>
      </bpmn:timerEventDefinition>
    </bpmn:intermediateCatchEvent>'''
    assert model.count(task) == 1
    model = model.replace(task, event)
    model = model.replace('targetRef="finalize"', 'targetRef="cycleTimer"')
    model = model.replace('sourceRef="finalize"', 'sourceRef="cycleTimer"')
    directory = work / 'timecycle'
    directory.mkdir()
    shutil.copyfile(fixture / 'contract.wsdl', directory / 'contract.wsdl')
    source = directory / 'intake.bpmn'
    source.write_text(model, encoding='utf-8')
    mapped = convert(mapper, source)
    waits = ET.fromstring(mapped).findall(f'{BPEL}sequence/{BPEL}wait')
    assert len(waits) == 1
    assert (waits[0].get('name'), waits[0].findtext(BPEL + 'for')) == ('cycleTimer', "'PT1S'")
    reject_models(mapper, directory, [
        (model.replace('R1/PT1S', 'R2/PT1S'), 'one literal ISO 8601 cycle'),
        (model.replace('R1/PT1S', 'PT1S'), 'one literal ISO 8601 cycle'),
        (model.replace('R1/PT1S', 'R1/PT'), 'ISO 8601 day/time duration'),
        (model.replace('</bpmn:timeCycle>', '</bpmn:timeCycle><bpmn:timeDuration>PT1S</bpmn:timeDuration>'),
         'exactly one duration, absolute date, or single cycle timer'),
    ])
    artifact = directory / 'intake.bpel'
    artifact.write_bytes(mapped)
    print('PASS: a single-cycle BPMN timer emits the first BPEL wait duration with explicit refusal diagnostics')
    return source, artifact


def check_service(mapper, fixture, work):
    model = (fixture / 'intake.bpmn').read_text(encoding='utf-8')
    model = model.replace('<bpmn:message id="IntakeMessage"',
                          '<bpmn:itemDefinition id="EnrichedItem" structureRef="service:EnrichedOrder"/>\n'
                          '  <bpmn:message id="EnrichedMessage" itemRef="tns:EnrichedItem"/>\n'
                          '  <bpmn:message id="IntakeMessage"')
    model = model.replace('<bpmn:operation id="finishOperation" name="finish"><bpmn:inMessageRef>tns:IntakeMessage',
                          '<bpmn:operation id="enrichOperation" name="enrich">'
                          '<bpmn:inMessageRef>tns:IntakeMessage</bpmn:inMessageRef>'
                          '<bpmn:outMessageRef>tns:EnrichedMessage</bpmn:outMessageRef></bpmn:operation>\n'
                          '    <bpmn:operation id="finishOperation" name="finish"><bpmn:inMessageRef>tns:EnrichedMessage')
    model = model.replace('<bpmn:messageFlow id="finishMessage" sourceRef="tns:complete" targetRef="tns:Audit" messageRef="tns:IntakeMessage"/>',
                          '<bpmn:messageFlow id="enrichRequest" sourceRef="tns:enrich" targetRef="tns:Audit" messageRef="tns:IntakeMessage"/>\n'
                          '    <bpmn:messageFlow id="enrichReply" sourceRef="tns:Audit" targetRef="tns:enrich" messageRef="tns:EnrichedMessage"/>\n'
                          '    <bpmn:messageFlow id="finishMessage" sourceRef="tns:complete" targetRef="tns:Audit" messageRef="tns:EnrichedMessage"/>')
    model = model.replace('<bpmn:task id="finalize" name="Write &amp; audit"/>', '''<bpmn:dataObject id="enriched" itemSubjectRef="tns:EnrichedItem"/>
    <bpmn:serviceTask id="enrich" operationRef="tns:enrichOperation">
      <bpmn:ioSpecification>
        <bpmn:dataInput id="enrichInput" itemSubjectRef="tns:PayloadItem"/>
        <bpmn:dataOutput id="enrichOutput" itemSubjectRef="tns:EnrichedItem"/>
        <bpmn:inputSet><bpmn:dataInputRefs>enrichInput</bpmn:dataInputRefs></bpmn:inputSet>
        <bpmn:outputSet><bpmn:dataOutputRefs>enrichOutput</bpmn:dataOutputRefs></bpmn:outputSet>
      </bpmn:ioSpecification>
      <bpmn:dataInputAssociation><bpmn:sourceRef>localPayload</bpmn:sourceRef><bpmn:targetRef>enrichInput</bpmn:targetRef></bpmn:dataInputAssociation>
      <bpmn:dataOutputAssociation><bpmn:sourceRef>enrichOutput</bpmn:sourceRef><bpmn:targetRef>enriched</bpmn:targetRef></bpmn:dataOutputAssociation>
    </bpmn:serviceTask>''')
    model = model.replace('Ref="finalize"', 'Ref="enrich"')
    model = model.replace('operationRef="tns:finishOperation" messageRef="tns:IntakeMessage"',
                          'operationRef="tns:finishOperation" messageRef="tns:EnrichedMessage"')
    model = model.replace('id="completePayload" itemSubjectRef="tns:PayloadItem"',
                          'id="completePayload" itemSubjectRef="tns:EnrichedItem"')
    model = model.replace('<bpmn:sourceRef>localPayload</bpmn:sourceRef><bpmn:targetRef>completePayload',
                          '<bpmn:sourceRef>enriched</bpmn:sourceRef><bpmn:targetRef>completePayload')

    contract = (fixture / 'contract.wsdl').read_text(encoding='utf-8')
    contract = contract.replace('<xsd:element name="Order"', '<xsd:element name="EnrichedOrder" type="xsd:string"/>\n      <xsd:element name="Order"')
    contract = contract.replace('<wsdl:portType name="IntakePortType">',
                                '<wsdl:message name="EnrichedMessage"><wsdl:part name="reply" element="tns:EnrichedOrder"/></wsdl:message>\n'
                                '  <wsdl:portType name="IntakePortType">')
    contract = contract.replace('<wsdl:operation name="finish"><wsdl:input message="tns:OrderMessage"/>',
                                '<wsdl:operation name="enrich"><wsdl:input message="tns:OrderMessage"/>'
                                '<wsdl:output message="tns:EnrichedMessage"/></wsdl:operation>\n'
                                '    <wsdl:operation name="finish"><wsdl:input message="tns:EnrichedMessage"/>')
    contract = contract.replace('<wsdl:operation name="finish">\n', '''<wsdl:operation name="enrich">
      <soap:operation soapAction="urn:raftdb:bpel:enrich"/>
      <wsdl:input><soap:body use="literal"/></wsdl:input>
      <wsdl:output><soap:body use="literal"/></wsdl:output>
    </wsdl:operation>
    <wsdl:operation name="finish">\n''')

    directory = work / 'service'
    directory.mkdir()
    (directory / 'contract.wsdl').write_text(contract, encoding='utf-8')
    source = directory / 'intake.bpmn'
    source.write_text(model, encoding='utf-8')
    mapped = convert(mapper, source)
    sequence = ET.fromstring(mapped).find(BPEL + 'sequence')
    invoke = sequence.find(f'{BPEL}invoke[@name="enrich"]')
    assert invoke.get('inputVariable') == 'enrich_message' and invoke.get('outputVariable') == 'enrich_response'
    copies = sequence.findall(f'{BPEL}assign/{BPEL}copy')
    assert [(copy.find(BPEL + 'from').get('variable'), copy.find(BPEL + 'to').get('variable')) for copy in copies] == [
        ('receiveOrder_message', 'ReceivedPayload'), ('ReceivedPayload', 'enrich_message'),
        ('enrich_response', 'enriched'), ('enriched', 'complete_message'),
    ]
    assert copies[2].find(BPEL + 'from').get('part') == 'reply'
    branch_service = model.replace('id="joinWest" sourceRef="west"', 'id="joinWest" sourceRef="enrich"')
    branch_service = branch_service.replace('id="finalizeFlow" sourceRef="merge" targetRef="enrich"',
                                            'id="finalizeFlow" sourceRef="merge" targetRef="complete"')
    branch_service = branch_service.replace('id="notify" sourceRef="enrich" targetRef="complete"',
                                            'id="notify" sourceRef="west" targetRef="enrich"')
    reject_models(mapper, directory, [
        (model.replace('sourceRef="tns:Audit" targetRef="tns:enrich"', 'sourceRef="tns:Customer" targetRef="tns:enrich"'),
         'service response must come from the request participant'),
        (model.replace('outMessageRef>tns:EnrichedMessage', 'outMessageRef>tns:IntakeMessage'), 'Message type does not match'),
        (model.replace('id="enrichOutput" itemSubjectRef="tns:EnrichedItem"', 'id="enrichOutput" itemSubjectRef="tns:PayloadItem"'),
         'must match the WSDL message part'),
        (branch_service, 'Service Task response writes require a sequential path'),
    ])

    artifact = directory / 'intake.bpel'
    artifact.write_bytes(mapped)
    print('PASS: request/response service, partner and typed response copies with refusal diagnostics')
    return source, artifact


def check_message_end(mapper, fixture, work):
    model = (fixture / 'intake.bpmn').read_text(encoding='utf-8')
    first = model.index('<bpmn:sendTask id="complete"')
    close = '<bpmn:endEvent id="done" name="Done"/>'
    last = model.index(close, first) + len(close)
    ending = '''<bpmn:endEvent id="complete">
      <bpmn:dataInput id="completePayload" itemSubjectRef="tns:PayloadItem"/>
      <bpmn:dataInputAssociation><bpmn:sourceRef>localPayload</bpmn:sourceRef><bpmn:targetRef>completePayload</bpmn:targetRef></bpmn:dataInputAssociation>
      <bpmn:inputSet><bpmn:dataInputRefs>completePayload</bpmn:dataInputRefs></bpmn:inputSet>
      <bpmn:messageEventDefinition id="terminalMessage" messageRef="tns:IntakeMessage">
        <bpmn:operationRef>tns:finishOperation</bpmn:operationRef>
      </bpmn:messageEventDefinition>
    </bpmn:endEvent>'''
    variant = (model[:first] + ending + model[last:]).replace(
        '<bpmn:sequenceFlow id="end" sourceRef="complete" targetRef="done"/>', '')
    directory = work / 'message-end'
    directory.mkdir()
    shutil.copyfile(fixture / 'contract.wsdl', directory / 'contract.wsdl')
    source = directory / 'intake.bpmn'
    source.write_text(variant, encoding='utf-8')
    mapped = convert(mapper, source)
    sequence = ET.fromstring(mapped).find(BPEL + 'sequence')
    assign, invoke = list(sequence)[-2:]
    assert assign.tag == BPEL + 'assign' and invoke.tag == BPEL + 'invoke'
    assert invoke.attrib == {'name': 'complete', 'partnerLink': 'Audit_AuditPortType',
                             'portType': 'ns1:AuditPortType', 'operation': 'finish', 'inputVariable': 'complete_message'}
    assert assign.find(f'{BPEL}copy/{BPEL}from').get('variable') == 'ReceivedPayload'
    assert assign.find(f'{BPEL}copy/{BPEL}to').attrib == {'variable': 'complete_message', 'part': 'payload'}
    reject_models(mapper, directory, [
        (variant.replace('id="terminalMessage" messageRef="tns:IntakeMessage"', 'id="terminalMessage"'), 'Expected an XML qualified name'),
        (variant.replace('<bpmn:operationRef>tns:finishOperation</bpmn:operationRef>', '<bpmn:operationRef>tns:missing</bpmn:operationRef>'),
         'Unresolved operation'),
        (variant.replace('<bpmn:messageFlow id="finishMessage" sourceRef="tns:complete" targetRef="tns:Audit"',
                         '<bpmn:messageFlow id="finishMessage" sourceRef="tns:complete" targetRef="tns:Customer"'),
         'participant must declare the operation interface'),
        (variant.replace('<bpmn:sourceRef>localPayload</bpmn:sourceRef><bpmn:targetRef>completePayload',
                         '<bpmn:sourceRef>unknownPayload</bpmn:sourceRef><bpmn:targetRef>completePayload'),
         'Unresolved whole-message data object'),
    ])
    artifact = directory / 'intake.bpel'
    artifact.write_bytes(mapped)
    print('PASS: Message End maps to a final one-way invocation with the typed payload')
    return source, artifact


def expand_qname(document, value):
    namespaces = dict(binding for _, binding in ET.iterparse(io.BytesIO(document), events=('start-ns',)))
    prefix, _, name = value.rpartition(':')
    return namespaces.get(prefix, ''), name


def check_intermediate_message_throw(mapper, fixture, work):
    model = (fixture / 'intake.bpmn').read_text(encoding='utf-8')
    first = model.index('<bpmn:sendTask id="complete"')
    last = model.index('</bpmn:sendTask>', first) + len('</bpmn:sendTask>')
    throwing = '''<bpmn:intermediateThrowEvent id="complete">
      <bpmn:dataInput id="completePayload" itemSubjectRef="tns:PayloadItem"/>
      <bpmn:dataInputAssociation><bpmn:sourceRef>localPayload</bpmn:sourceRef><bpmn:targetRef>completePayload</bpmn:targetRef></bpmn:dataInputAssociation>
      <bpmn:inputSet><bpmn:dataInputRefs>completePayload</bpmn:dataInputRefs></bpmn:inputSet>
      <bpmn:messageEventDefinition id="normalFlowMessage" messageRef="tns:IntakeMessage">
        <bpmn:operationRef>tns:finishOperation</bpmn:operationRef>
      </bpmn:messageEventDefinition>
    </bpmn:intermediateThrowEvent>'''
    variant = model[:first] + throwing + model[last:]
    directory = work / 'intermediate-message-throw'
    directory.mkdir()
    shutil.copyfile(fixture / 'contract.wsdl', directory / 'contract.wsdl')
    source = directory / 'intake.bpmn'
    source.write_text(variant, encoding='utf-8')
    mapped = convert(mapper, source)
    root = ET.fromstring(mapped)
    invoke = root.find(f'.//{BPEL}invoke[@name="complete"]')
    assert invoke is not None
    assert invoke.attrib == {'name': 'complete', 'partnerLink': 'Audit_AuditPortType',
                             'portType': 'ns1:AuditPortType', 'operation': 'finish', 'inputVariable': 'complete_message'}
    assignments = root.findall(f'.//{BPEL}assign')
    assert any(copy.find(f'{BPEL}from').get('variable') == 'ReceivedPayload' and
               copy.find(f'{BPEL}to').attrib == {'variable': 'complete_message', 'part': 'payload'}
               for assign in assignments for copy in assign.findall(f'{BPEL}copy'))
    reject_models(mapper, directory, [
        (variant.replace('id="normalFlowMessage" messageRef="tns:IntakeMessage"', 'id="normalFlowMessage"'),
         'Expected an XML qualified name'),
        (variant.replace('<bpmn:operationRef>tns:finishOperation</bpmn:operationRef>',
                         '<bpmn:operationRef>tns:missing</bpmn:operationRef>'), 'Unresolved operation'),
        (variant.replace('<bpmn:messageFlow id="finishMessage" sourceRef="tns:complete" targetRef="tns:Audit"',
                         '<bpmn:messageFlow id="finishMessage" sourceRef="tns:complete" targetRef="tns:Customer"'),
         'participant must declare the operation interface'),
        (variant.replace('<bpmn:sourceRef>localPayload</bpmn:sourceRef><bpmn:targetRef>completePayload',
                         '<bpmn:sourceRef>unknownPayload</bpmn:sourceRef><bpmn:targetRef>completePayload'),
         'Unresolved whole-message data object'),
    ])
    artifact = directory / 'intake.bpel'
    artifact.write_bytes(mapped)
    print('PASS: normal-flow Message Intermediate Throw maps to a typed one-way BPEL invoke')
    return source, artifact


def check_error_end(mapper, fixture, work):
    model = (fixture / 'intake.bpmn').read_text(encoding='utf-8')
    first = model.index('<bpmn:sendTask id="complete"')
    close = '<bpmn:endEvent id="done" name="Done"/>'
    last = model.index(close, first) + len(close)
    error = f'<bpmn:error id="rejection" name="Rejected order" errorCode="{ERROR_END}"/>'
    ending = '''<bpmn:endEvent id="done" name="Reject order">
      <bpmn:errorEventDefinition id="terminalError" errorRef="tns:rejection"/>
    </bpmn:endEvent>'''
    variant = (model[:first] + ending + model[last:]).replace('<bpmn:message id="IntakeMessage"',
                                                             f'{error}\n  <bpmn:message id="IntakeMessage"')
    finish_flow = '<bpmn:messageFlow id="finishMessage" sourceRef="tns:complete" targetRef="tns:Audit" messageRef="tns:IntakeMessage"/>'
    variant = variant.replace(finish_flow, '')
    variant = variant.replace('<bpmn:sequenceFlow id="notify" sourceRef="finalize" targetRef="complete"/>',
                              '<bpmn:sequenceFlow id="notify" sourceRef="finalize" targetRef="done"/>')
    variant = variant.replace('<bpmn:sequenceFlow id="end" sourceRef="complete" targetRef="done"/>', '')
    directory = work / 'error-end'
    directory.mkdir()
    shutil.copyfile(fixture / 'contract.wsdl', directory / 'contract.wsdl')
    source = directory / 'intake.bpmn'
    source.write_text(variant, encoding='utf-8')
    process = convert(mapper, source)
    activity = list(ET.fromstring(process).find(BPEL + 'sequence'))[-1]
    assert activity.tag == BPEL + 'throw' and activity.get('name') == 'Rejectorder'
    assert expand_qname(process, activity.get('faultName')) == (PROCESS, ERROR_END)
    assert not list(activity) and 'faultVariable' not in activity.attrib
    reject_models(mapper, directory, [
        (variant.replace(' errorRef="tns:rejection"', ''), 'Error End requires an explicit Error reference'),
        (variant.replace('errorRef="tns:rejection"', 'errorRef="tns:missing"'), 'Unresolved error'),
        (variant.replace(f' errorCode="{ERROR_END}"', ''), 'Error End requires an Error code that is an XML NCName'),
        (variant.replace(f'errorCode="{ERROR_END}"', 'errorCode="bad code"'), 'Error End requires an Error code that is an XML NCName'),
        (variant.replace(error, error[:-2] + ' structureRef="tns:PayloadItem"/>'), 'Expected one dataInput'),
        (variant.replace('<bpmn:errorEventDefinition id="terminalError"', '<bpmn:dataInput id="details"/><bpmn:errorEventDefinition id="terminalError"'),
         'Unsupported content in endEvent'),
        (variant.replace('</bpmn:collaboration>', finish_flow.replace('tns:complete', 'tns:done') + '</bpmn:collaboration>'),
         'An Error End cannot send or receive a message'),
        (variant.replace('</bpmn:endEvent>', '<bpmn:signalEventDefinition/></bpmn:endEvent>'), 'Unsupported content in endEvent'),
    ])
    artifact = directory / 'intake.bpel'
    artifact.write_bytes(process)
    print('PASS: data-free Error End emits the exact qualified fault and refuses unsupported profiles')
    return source, artifact



def check_intermediate_error_throw(mapper, fixture, work):
    model = (fixture / 'intake.bpmn').read_text(encoding='utf-8')
    first = model.index('<bpmn:sendTask id="complete"')
    close = '</bpmn:sendTask>'
    last = model.index(close, first) + len(close)
    error = f'<bpmn:error id="rejection" name="Rejected order" errorCode="{ERROR_END}"/>'
    throwing = '''<bpmn:intermediateThrowEvent id="raiseFault" name="raiseFault">
      <bpmn:errorEventDefinition id="raisedError" errorRef="tns:rejection"/>
    </bpmn:intermediateThrowEvent>'''
    variant = (model[:first] + throwing + model[last:]).replace('<bpmn:message id="IntakeMessage"',
                                                               f'{error}\\n  <bpmn:message id="IntakeMessage"')
    variant = variant.replace('sourceRef="finalize" targetRef="complete"',
                              'sourceRef="finalize" targetRef="raiseFault"')
    variant = variant.replace('sourceRef="complete" targetRef="done"',
                              'sourceRef="raiseFault" targetRef="done"')
    variant = variant.replace('<bpmn:messageFlow id="finishMessage" sourceRef="tns:complete" targetRef="tns:Audit" messageRef="tns:IntakeMessage"/>', '')
    directory = work / 'intermediate-error-throw'
    directory.mkdir()
    shutil.copyfile(fixture / 'contract.wsdl', directory / 'contract.wsdl')
    source = directory / 'intake.bpmn'
    source.write_text(variant, encoding='utf-8')
    mapped = convert(mapper, source)
    process = ET.fromstring(mapped)
    activity = process.find(f'.//{BPEL}throw[@name="raiseFault"]')
    assert activity is not None
    assert expand_qname(mapped, activity.get('faultName')) == (PROCESS, ERROR_END)
    assert 'faultVariable' not in activity.attrib and not list(activity)

    reject_models(mapper, directory, [
        (variant.replace(' errorRef="tns:rejection"', ''), 'Error Intermediate Throw requires an explicit Error reference'),
        (variant.replace(error, error.replace(f'errorCode="{ERROR_END}"', 'errorCode="bad code"')),
         'Error Intermediate Throw requires an Error code that is an XML NCName'),
        (variant.replace('</bpmn:collaboration>',
                         '<bpmn:messageFlow id="invalid" sourceRef="tns:raiseFault" targetRef="tns:Audit" messageRef="tns:IntakeMessage"/>'
                         '</bpmn:collaboration>'),
         'An Error Intermediate Throw cannot send or receive a message'),
        (variant.replace('<bpmn:errorEventDefinition id="raisedError"',
                         '<bpmn:signalEventDefinition/><bpmn:errorEventDefinition id="raisedError"'),
         'Unsupported content in intermediateThrowEvent'),
    ])
    artifact = directory / 'intake.bpel'
    artifact.write_bytes(mapped)
    print('PASS: normal-flow Error Intermediate Throw maps to a qualified BPEL fault and refuses unsupported profiles')
    return source, artifact



def check_typed_intermediate_error_throw(mapper, untyped_source, fixture, work):
    directory = work / 'typed-intermediate-error-throw'
    directory.mkdir()
    shutil.copyfile(fixture / 'contract.wsdl', directory / 'contract.wsdl')
    model = untyped_source.read_text(encoding='utf-8')
    model = model.replace(f'errorCode="{ERROR_END}"',
                          f'errorCode="{ERROR_END}" structureRef="tns:PayloadItem"')
    event = '<bpmn:errorEventDefinition id="raisedError" errorRef="tns:rejection"/>'
    association = ('<bpmn:dataInputAssociation><bpmn:sourceRef>localPayload</bpmn:sourceRef>'
                   '<bpmn:targetRef>faultPayload</bpmn:targetRef></bpmn:dataInputAssociation>')
    input_port = ('<bpmn:dataInput id="faultPayload" itemSubjectRef="tns:PayloadItem"/>'
                  + association
                  + '<bpmn:inputSet><bpmn:dataInputRefs>faultPayload</bpmn:dataInputRefs></bpmn:inputSet>')
    model = model.replace(event, input_port + event)
    source = directory / 'intake.bpmn'
    source.write_text(model, encoding='utf-8')
    mapped = convert(mapper, source)
    assert convert(mapper, source) == mapped
    process = ET.fromstring(mapped)
    sequence = process.find(BPEL + 'sequence')
    initialized = sequence.find(f'{BPEL}assign/{BPEL}copy/{BPEL}to').get('variable')
    activity = process.find(f'.//{BPEL}throw[@name="raiseFault"]')
    assert activity is not None
    assert expand_qname(mapped, activity.get('faultName')) == (PROCESS, ERROR_END)
    assert activity.get('faultVariable') == initialized == 'ReceivedPayload'
    variable = process.find(f'{BPEL}variables/{BPEL}variable[@name="{initialized}"]')
    assert expand_qname(mapped, variable.get('element')) == (CONTRACT, 'Order') and not list(activity)

    reject_models(mapper, directory, [
        (model.replace(association, ''), 'Expected one dataInputAssociation'),
        (model.replace('structureRef="tns:PayloadItem"', 'structureRef="tns:missing"'),
         'Unresolved itemDefinition'),
        (model.replace('<bpmn:targetRef>faultPayload</bpmn:targetRef>',
                       '<bpmn:targetRef>received</bpmn:targetRef>'),
         'Data association must name the fault input'),
        (model.replace(association, association.replace('localPayload', 'missingPayload')),
         'Unresolved fault data object'),
    ])
    artifact = directory / 'intake.bpel'
    artifact.write_bytes(mapped)
    print('PASS: typed Error Intermediate Throw maps a whole XML payload to a qualified BPEL fault')
    return source, artifact


def check_typed_error_end(mapper, untyped_source, fixture, work):
    directory = work / 'typed-error-end'
    directory.mkdir()
    contract = directory / 'contract.wsdl'
    shutil.copyfile(fixture / 'contract.wsdl', contract)
    model = untyped_source.read_text(encoding='utf-8')
    model = model.replace(f'errorCode="{ERROR_END}"', f'errorCode="{ERROR_END}" structureRef="tns:PayloadItem"')
    end = '<bpmn:errorEventDefinition id="terminalError"'
    association = ('<bpmn:dataInputAssociation><bpmn:sourceRef>localPayload</bpmn:sourceRef>'
                   '<bpmn:targetRef>faultPayload</bpmn:targetRef></bpmn:dataInputAssociation>')
    model = model.replace(end, f'''<bpmn:dataInput id="faultPayload" itemSubjectRef="tns:PayloadItem"/>
      {association}
      <bpmn:inputSet><bpmn:dataInputRefs>faultPayload</bpmn:dataInputRefs></bpmn:inputSet>
      {end}''')
    source = directory / 'intake.bpmn'
    source.write_text(model, encoding='utf-8')
    mapped = convert(mapper, source)
    assert convert(mapper, source) == mapped
    process = ET.fromstring(mapped)
    sequence = process.find(BPEL + 'sequence')
    initialized = sequence.find(f'{BPEL}assign/{BPEL}copy/{BPEL}to').get('variable')
    activity = sequence[-1]
    assert activity.tag == BPEL + 'throw' and activity.get('name') == 'Rejectorder'
    assert expand_qname(mapped, activity.get('faultName')) == (PROCESS, ERROR_END)
    assert activity.get('faultVariable') == initialized == 'ReceivedPayload'
    variable = process.find(f'{BPEL}variables/{BPEL}variable[@name="{initialized}"]')
    assert expand_qname(mapped, variable.get('element')) == (CONTRACT, 'Order') and not list(activity)

    reject_models(mapper, directory, [
        (model.replace(association, ''), 'Expected one dataInputAssociation'),
        (model.replace('structureRef="tns:PayloadItem"', 'structureRef="tns:missing"'), 'Unresolved itemDefinition'),
        (model.replace('structureRef="tns:PayloadItem"', 'structureRef="service:Order"'),
         'Reference must resolve in this BPMN document'),
        (model.replace('<bpmn:targetRef>faultPayload</bpmn:targetRef>',
                       '<bpmn:targetRef>received</bpmn:targetRef>'), 'Data association must name the fault input'),
        (model.replace('<bpmn:sourceRef>localPayload</bpmn:sourceRef><bpmn:targetRef>faultPayload',
                       '<bpmn:sourceRef>localPayload</bpmn:sourceRef><bpmn:sourceRef>payload</bpmn:sourceRef>'
                       '<bpmn:targetRef>faultPayload'), 'Expected one whole-element fault data source'),
        (model.replace('<bpmn:targetRef>faultPayload</bpmn:targetRef>',
                       '<bpmn:targetRef>faultPayload</bpmn:targetRef><bpmn:transformation/>'),
         'Unsupported content in dataInputAssociation'),
        (model.replace('id="faultPayload"', 'id="faultPayload" isCollection="true"'),
         'Collection fault data is outside this BPEL profile'),
        (model.replace('<bpmn:endEvent id="done"',
                       '<bpmn:dataObject id="unusedPayload" itemSubjectRef="tns:PayloadItem"/><bpmn:endEvent id="done"')
              .replace(association, association.replace('localPayload', 'unusedPayload')),
         'A prior activity must initialize the fault input'),
    ])
    mismatched = directory / 'mismatched'
    mismatched.mkdir()
    (mismatched / contract.name).write_text(
        contract.read_text(encoding='utf-8').replace('</xsd:schema>', '<xsd:element name="Other" type="xsd:string"/></xsd:schema>'),
        encoding='utf-8')
    other_item = model.replace('<bpmn:error id="rejection"',
                               '<bpmn:itemDefinition id="OtherItem" structureRef="service:Other"/><bpmn:error id="rejection"')
    reject_models(mapper, mismatched, [
        (other_item.replace('id="faultPayload" itemSubjectRef="tns:PayloadItem"',
                            'id="faultPayload" itemSubjectRef="tns:OtherItem"'),
         "Data object and input types must match the Error's XML element"),
        (other_item.replace('structureRef="tns:PayloadItem"', 'structureRef="tns:OtherItem"'),
         "Data object and input types must match the Error's XML element"),
    ])
    artifact = directory / 'intake.bpel'
    artifact.write_bytes(mapped)
    print('PASS: typed Error End reuses the initialized element variable and rejects unsupported payloads')
    return source, artifact


def fault_observer(artifact, work, directory_name='typed-error-observer'):
    """Instrument the mapped artifact to observe the fault variable accepted by a typed catch."""
    mapped = artifact.read_text(encoding='utf-8')
    root = ET.fromstring(mapped)
    audit = root.find(f'{BPEL}partnerLinks/{BPEL}partnerLink[@partnerRole="audit"]').get('name')
    instrumented = mapped.replace('</variables>', f'''  <variable name="faultAuditMessage" xmlns:c="{CONTRACT}" messageType="c:OrderMessage"/>
  </variables>
  <faultHandlers xmlns:p="{PROCESS}" xmlns:c="{CONTRACT}">
    <catch faultName="p:{ERROR_END}" faultVariable="caughtOrder" faultElement="c:Order">
      <sequence>
        <assign><copy><from variable="caughtOrder"/><to variable="faultAuditMessage" part="payload"/></copy></assign>
        <invoke name="observeFaultPayload" partnerLink="{audit}" portType="c:AuditPortType" operation="finish" inputVariable="faultAuditMessage"/>
        <rethrow name="rethrowObservedFault"/>
      </sequence>
    </catch>
  </faultHandlers>''', 1)
    directory = work / directory_name
    directory.mkdir()
    observed = directory / artifact.name
    observed.write_text(instrumented, encoding='utf-8')
    return observed


def check_terminate_end(mapper, fixture, work):
    model = (fixture / 'intake.bpmn').read_text(encoding='utf-8')
    directory = work / 'terminate-end'
    directory.mkdir()
    shutil.copyfile(fixture / 'contract.wsdl', directory / 'contract.wsdl')
    end = '<bpmn:endEvent id="done" name="Done"/>'
    terminate = '<bpmn:endEvent id="terminate"><bpmn:terminateEventDefinition id="terminateEvent"/></bpmn:endEvent>'
    single = directory / 'single.bpmn'
    single.write_text(model.replace(end, terminate.replace('id="terminate"', 'id="done"')), encoding='utf-8')
    assert list(ET.fromstring(convert(mapper, single)).find(BPEL + 'sequence'))[-1].tag == BPEL + 'exit'

    variant = model.replace('xmlns:tns=', 'xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance" xmlns:tns=', 1)
    timers = '''<bpmn:intermediateCatchEvent id="fastDelay"><bpmn:timerEventDefinition>
      <bpmn:timeDuration xsi:type="bpmn:tFormalExpression">PT2S</bpmn:timeDuration>
    </bpmn:timerEventDefinition></bpmn:intermediateCatchEvent>
    <bpmn:intermediateCatchEvent id="slowDelay"><bpmn:timerEventDefinition>
      <bpmn:timeDuration xsi:type="bpmn:tFormalExpression">PT12S</bpmn:timeDuration>
    </bpmn:timerEventDefinition></bpmn:intermediateCatchEvent>'''
    variant = variant.replace('<bpmn:parallelGateway id="merge" gatewayDirection="Converging"/>', timers)
    variant = variant.replace('<bpmn:task id="finalize" name="Write &amp; audit"/>', terminate)
    variant = variant.replace('sourceRef="west" targetRef="merge"', 'sourceRef="west" targetRef="fastDelay"')
    variant = variant.replace('sourceRef="east" targetRef="merge"', 'sourceRef="east" targetRef="slowDelay"')
    variant = variant.replace('sourceRef="merge" targetRef="finalize"', 'sourceRef="fastDelay" targetRef="terminate"')
    variant = variant.replace('sourceRef="finalize" targetRef="complete"', 'sourceRef="slowDelay" targetRef="complete"')
    fork = '<bpmn:parallelGateway id="fork" gatewayDirection="Diverging"/>'
    variant = variant.replace(fork, '''<bpmn:exclusiveGateway id="selectHold" gatewayDirection="Diverging" default="skipHold"/>
    <bpmn:intermediateCatchEvent id="holdCase"><bpmn:timerEventDefinition>
      <bpmn:timeDuration xsi:type="bpmn:tFormalExpression">PT15S</bpmn:timeDuration>
    </bpmn:timerEventDefinition></bpmn:intermediateCatchEvent>
    <bpmn:exclusiveGateway id="mergeHold" gatewayDirection="Converging"/>
    ''' + fork)
    variant = variant.replace('<bpmn:sequenceFlow id="split" sourceRef="prepare" targetRef="fork"/>', f'''<bpmn:sequenceFlow id="chooseHold" sourceRef="prepare" targetRef="selectHold"/>
    <bpmn:sequenceFlow id="delayCase" sourceRef="selectHold" targetRef="holdCase">
      <bpmn:conditionExpression xsi:type="bpmn:tFormalExpression">getDataObject('Received Payload') = '{HELD_TERMINATE_CASE}'</bpmn:conditionExpression>
    </bpmn:sequenceFlow>
    <bpmn:sequenceFlow id="heldToMerge" sourceRef="holdCase" targetRef="mergeHold"/>
    <bpmn:sequenceFlow id="skipHold" sourceRef="selectHold" targetRef="mergeHold"/>
    <bpmn:sequenceFlow id="split" sourceRef="mergeHold" targetRef="fork"/>''')
    source = directory / 'intake.bpmn'
    source.write_text(variant, encoding='utf-8')
    mapped = convert(mapper, source)
    parallel = list(ET.fromstring(mapped).find(BPEL + 'sequence'))[-1]
    assert parallel.tag == BPEL + 'flow' and len(parallel) == 2
    assert parallel[0].find(f'{BPEL}wait/{BPEL}for').text == "'PT2S'"
    assert parallel[0][-1].tag == BPEL + 'exit' and parallel[0][-1].attrib == {'name': 'terminate'}
    assert parallel[1].find(f'{BPEL}wait/{BPEL}for').text == "'PT12S'"
    assert parallel[1][-2].tag == BPEL + 'invoke' and parallel[1][-2].get('operation') == 'finish'
    assert parallel[1][-1].tag == BPEL + 'empty'
    reject_models(mapper, directory, [
        (variant.replace('<bpmn:terminateEventDefinition id="terminateEvent"/>', ''), 'one end or a terminal parallel fork'),
        (variant.replace(end, end[:-2] + '><bpmn:terminateEventDefinition/></bpmn:endEvent>'), 'one end or a terminal parallel fork'),
        (variant.replace('parallelGateway id="fork"', 'exclusiveGateway id="fork"'), 'matching merge or the supported terminal parallel fork'),
        (variant.replace('id="terminate"><bpmn:terminateEventDefinition', 'id="terminate"><bpmn:dataInput/><bpmn:terminateEventDefinition'),
         'Unsupported content in endEvent'),
        (variant.replace('id="finishMessage" sourceRef="tns:complete"', 'id="finishMessage" sourceRef="tns:terminate"'),
         'A Terminate End cannot send or receive a message'),
    ])
    artifact = directory / 'intake.bpel'
    artifact.write_bytes(mapped)
    print('PASS: Terminate End emits exit, including a bounded terminal parallel fork whose other branch remains cancellable')
    return source, single, artifact


def check_correlation(mapper, fixture, work):
    source = fixture / 'intake.bpmn'
    directory = work / 'correlation'
    directory.mkdir()
    bindings = directory / 'correlation.wsdl'
    mapped = convert(mapper, source, '--bindings', bindings)
    process = ET.fromstring(mapped)
    wdocument = ET.parse(bindings).getroot()
    mapping = process.find(f'{BPEL}import[@location="correlation.wsdl"]')
    assert mapping.get('namespace') == wdocument.get('targetNamespace')
    assert mapping.get('importType') == WSDL[1:-1] and wdocument.find(WSDL + 'import').get('location') == 'contract.wsdl'
    correlation_set = process.find(f'{BPEL}correlationSets/{BPEL}correlationSet')
    assert correlation_set.get('name') == 'intakeKey'
    assert [name.split(':')[-1] for name in correlation_set.get('properties').split()] == ['account', 'orderId']
    receives = process.findall(f'{BPEL}sequence/{BPEL}receive')
    assert [(node.get('operation'), node.get('createInstance')) for node in receives] == [('submit', 'yes'), ('followUp', 'no')]
    attached = [node.find(f'{BPEL}correlations/{BPEL}correlation').attrib for node in receives]
    assert attached == [{'set': 'intakeKey', 'initiate': 'yes'}, {'set': 'intakeKey', 'initiate': 'no'}]
    assert [node.get('name') for node in wdocument.findall(VARPROP + 'property')] == ['account', 'orderId']
    assert [(alias.get('propertyName').split(':')[-1], alias.get('messageType').split(':')[-1], alias.get('part'),
             alias.findtext(VARPROP + 'query').split(':')[-1]) for alias in wdocument.findall(VARPROP + 'propertyAlias')] == [
        ('account', 'OrderMessage', 'request', 'account'), ('orderId', 'OrderMessage', 'request', 'orderId'),
        ('account', 'NoticeMessage', 'followup', 'customer'), ('orderId', 'NoticeMessage', 'followup', 'reference'),
    ]
    original_bindings = bindings.read_bytes()
    existing = subprocess.run([mapper, source, '--bindings', bindings], capture_output=True, check=False)
    assert existing.returncode != 0 and not existing.stdout and b'output already exists' in existing.stderr
    assert bindings.read_bytes() == original_bindings
    assert convert(mapper, source, '--bindings', bindings.with_name('second.wsdl')).replace(b'second.wsdl', b'correlation.wsdl') == mapped
    assert bindings.with_name('second.wsdl').read_bytes() == original_bindings

    shutil.copyfile(fixture / 'contract.wsdl', directory / 'contract.wsdl')
    model = source.read_text(encoding='utf-8')
    reject_models(mapper, directory, [(model, 'via --bindings')])
    invalid_output = directory / 'invalid.wsdl'
    reject_models(mapper, directory, [
        (model.replace('service:customer</bpmn:messagePath>', 'service:missing</bpmn:messagePath>'), 'exactly-one, non-null XML Schema string child'),
        (model.replace('service:customer</bpmn:messagePath>', 'service:customer[1]</bpmn:messagePath>'), 'one named child element'),
        (model.replace('type="xs:string"', 'type="xs:decimal"'), 'Expected an XML Schema string correlation property'),
        (model.replace('<bpmn:correlationPropertyRef>tns:orderId</bpmn:correlationPropertyRef>', ''
                       '<bpmn:correlationPropertyRef>tns:account</bpmn:correlationPropertyRef>'), 'Duplicate correlation property'),
        (model.replace('<bpmn:messageFlowRef>tns:noticeFlow</bpmn:messageFlowRef>', ''), 'Expected the start and one subsequent receive'),
    ], '--bindings', invalid_output)
    assert not invalid_output.exists()
    artifact = directory / 'intake.bpel'
    artifact.write_bytes(mapped)
    print('PASS: composite BPMN correlation maps to WSDL properties/aliases and an initiating and a matching BPEL receive')
    return artifact, bindings


def check_receive_task(mapper, fixture, work, process, bindings):
    model = (fixture / 'intake.bpmn').read_text(encoding='utf-8')
    first = model.index('<bpmn:intermediateCatchEvent id="catchNotice"')
    close = '</bpmn:intermediateCatchEvent>'
    last = model.index(close, first) + len(close)
    task = '''<bpmn:receiveTask id="catchNotice" instantiate="false" operationRef="tns:followUpOperation" messageRef="tns:Notice">
      <bpmn:ioSpecification>
        <bpmn:dataOutput id="noticeOut" itemSubjectRef="tns:NoticeItem"/>
        <bpmn:inputSet/>
        <bpmn:outputSet><bpmn:dataOutputRefs>noticeOut</bpmn:dataOutputRefs></bpmn:outputSet>
      </bpmn:ioSpecification>
      <bpmn:dataOutputAssociation><bpmn:sourceRef>noticeOut</bpmn:sourceRef><bpmn:targetRef>noticeData</bpmn:targetRef></bpmn:dataOutputAssociation>
    </bpmn:receiveTask>'''
    variant = model[:first] + task + model[last:]
    directory = work / 'receive-task'
    directory.mkdir()
    shutil.copyfile(fixture / 'contract.wsdl', directory / 'contract.wsdl')
    source = directory / 'intake.bpmn'
    source.write_text(variant, encoding='utf-8')
    companion = directory / bindings.name
    assert convert(mapper, source, '--bindings', companion) == process.read_bytes()
    assert companion.read_bytes() == bindings.read_bytes()
    reject_models(mapper, directory, [
        (variant.replace('instantiate="false"', 'instantiate="true"'), 'Only non-instantiating Receive Tasks'),
        (variant.replace('instantiate="false"', 'implementation="urn:not-wsdl"'), 'Message tasks require the WSDL implementation'),
        (variant.replace('itemSubjectRef="tns:NoticeItem"/>\n        <bpmn:inputSet',
                         'itemSubjectRef="tns:OrderItem"/>\n        <bpmn:inputSet'), 'must match the WSDL message part'),
    ], '--bindings', directory / 'invalid.wsdl')
    print('PASS: correlated non-instantiating Receive Task produces the same BPEL and WSDL as the Message Catch')
    return source


def check_multiple_message_pick(mapper, fixture, work):
    model = (fixture / 'intake.bpmn').read_text(encoding='utf-8')
    contract = (fixture / 'contract.wsdl').read_text(encoding='utf-8')
    model = model.replace(
        '<bpmn:message id="Notice" itemRef="tns:NoticeItem"/>',
        '<bpmn:message id="Notice" itemRef="tns:NoticeItem"/>\n'
        '  <bpmn:message id="Withdraw" itemRef="tns:NoticeItem"/>')
    model = model.replace(
        '<bpmn:correlationPropertyRetrievalExpression messageRef="tns:Notice"><bpmn:messagePath>service:customer</bpmn:messagePath></bpmn:correlationPropertyRetrievalExpression>',
        '<bpmn:correlationPropertyRetrievalExpression messageRef="tns:Notice"><bpmn:messagePath>service:customer</bpmn:messagePath></bpmn:correlationPropertyRetrievalExpression>\n'
        '    <bpmn:correlationPropertyRetrievalExpression messageRef="tns:Withdraw"><bpmn:messagePath>service:customer</bpmn:messagePath></bpmn:correlationPropertyRetrievalExpression>')
    model = model.replace(
        '<bpmn:correlationPropertyRetrievalExpression messageRef="tns:Notice"><bpmn:messagePath>service:reference</bpmn:messagePath></bpmn:correlationPropertyRetrievalExpression>',
        '<bpmn:correlationPropertyRetrievalExpression messageRef="tns:Notice"><bpmn:messagePath>service:reference</bpmn:messagePath></bpmn:correlationPropertyRetrievalExpression>\n'
        '    <bpmn:correlationPropertyRetrievalExpression messageRef="tns:Withdraw"><bpmn:messagePath>service:reference</bpmn:messagePath></bpmn:correlationPropertyRetrievalExpression>')
    model = model.replace(
        '<bpmn:operation id="followUpOperation" name="followUp"><bpmn:inMessageRef>tns:Notice</bpmn:inMessageRef></bpmn:operation>',
        '<bpmn:operation id="followUpOperation" name="followUp"><bpmn:inMessageRef>tns:Notice</bpmn:inMessageRef></bpmn:operation>\n'
        '    <bpmn:operation id="withdrawOperation" name="withdraw"><bpmn:inMessageRef>tns:Withdraw</bpmn:inMessageRef></bpmn:operation>')
    model = model.replace(
        '<bpmn:messageFlow id="noticeFlow" sourceRef="tns:Customer" targetRef="tns:catchNotice" messageRef="tns:Notice"/>',
        '<bpmn:messageFlow id="noticeFlow" sourceRef="tns:Customer" targetRef="tns:catchNotice" messageRef="tns:Notice"/>\n'
        '    <bpmn:messageFlow id="withdrawFlow" sourceRef="tns:Customer" targetRef="tns:catchWithdraw" messageRef="tns:Withdraw"/>')
    model = model.replace(
        '<bpmn:messageFlow id="finishFlow" sourceRef="tns:complete" targetRef="tns:Audit" messageRef="tns:Notice"/>',
        '<bpmn:messageFlow id="finishFlow" sourceRef="tns:complete" targetRef="tns:Audit" messageRef="tns:Notice"/>\\n'
        '    <bpmn:messageFlow id="withdrawFinishFlow" sourceRef="tns:completeWithdraw" targetRef="tns:Audit" messageRef="tns:Notice"/>')
    model = model.replace(
        '<bpmn:messageFlowRef>tns:noticeFlow</bpmn:messageFlowRef>',
        '<bpmn:messageFlowRef>tns:noticeFlow</bpmn:messageFlowRef>\n'
        '      <bpmn:messageFlowRef>tns:withdrawFlow</bpmn:messageFlowRef>')
    catch_end = '    </bpmn:intermediateCatchEvent>\n    <bpmn:sendTask id="observeOriginal"'
    if model.count(catch_end) != 1:
        raise AssertionError('Expected the correlated fixture catch followed by observeOriginal')
    withdrawal_catch = '''    </bpmn:intermediateCatchEvent>
    <bpmn:intermediateCatchEvent id="catchWithdraw">
      <bpmn:dataOutput id="withdrawOut" itemSubjectRef="tns:NoticeItem"/>
      <bpmn:dataOutputAssociation><bpmn:sourceRef>withdrawOut</bpmn:sourceRef><bpmn:targetRef>noticeData</bpmn:targetRef></bpmn:dataOutputAssociation>
      <bpmn:outputSet><bpmn:dataOutputRefs>withdrawOut</bpmn:dataOutputRefs></bpmn:outputSet>
      <bpmn:messageEventDefinition id="withdrawCatch" messageRef="tns:Withdraw"><bpmn:operationRef>tns:withdrawOperation</bpmn:operationRef></bpmn:messageEventDefinition>
    </bpmn:intermediateCatchEvent>
    <bpmn:sendTask id="observeOriginal"'''
    model = model.replace(catch_end, withdrawal_catch)
    model = model.replace(
        '<bpmn:process id="IntakeProcess" name="Mapped Intake" isExecutable="true">',
        '<bpmn:process id="IntakeProcess" name="Mapped Intake" isExecutable="true">\n'
        '    <bpmn:eventBasedGateway id="waitForEither" gatewayDirection="Diverging"/>\n'
        '    <bpmn:exclusiveGateway id="mergeEither" gatewayDirection="Converging"/>')
    model = model.replace(
        '<bpmn:sendTask id="complete" operationRef="tns:finishOperation" messageRef="tns:Notice">',
        '<bpmn:sendTask id="complete" operationRef="tns:finishOperation" messageRef="tns:Notice">')
    finish_end = '    </bpmn:sendTask>\n    <bpmn:endEvent id="end"/>'
    if model.count(finish_end) != 1:
        raise AssertionError('Expected the Notice send task before the end event')
    finish_withdraw = '''    </bpmn:sendTask>
    <bpmn:sendTask id="completeWithdraw" operationRef="tns:finishOperation" messageRef="tns:Notice">
      <bpmn:ioSpecification>
        <bpmn:dataInput id="finishWithdrawIn" itemSubjectRef="tns:NoticeItem"/>
        <bpmn:inputSet><bpmn:dataInputRefs>finishWithdrawIn</bpmn:dataInputRefs></bpmn:inputSet><bpmn:outputSet/>
      </bpmn:ioSpecification>
      <bpmn:dataInputAssociation><bpmn:sourceRef>noticeData</bpmn:sourceRef><bpmn:targetRef>finishWithdrawIn</bpmn:targetRef></bpmn:dataInputAssociation>
    </bpmn:sendTask>
    <bpmn:endEvent id="end"/>'''
    model = model.replace(finish_end, finish_withdraw)
    model = model.replace(
        '<bpmn:sequenceFlow id="startToCatch" sourceRef="start" targetRef="catchNotice"/>',
        '<bpmn:sequenceFlow id="startToWait" sourceRef="start" targetRef="waitForEither"/>')
    model = model.replace(
        '<bpmn:sequenceFlow id="catchToObserve" sourceRef="catchNotice" targetRef="observeOriginal"/>',
        '<bpmn:sequenceFlow id="catchNoticeToFinish" sourceRef="catchNotice" targetRef="complete"/>')
    model = model.replace(
        '<bpmn:sequenceFlow id="observeToFinish" sourceRef="observeOriginal" targetRef="complete"/>',
        '<bpmn:sequenceFlow id="observeToEnd" sourceRef="observeOriginal" targetRef="end"/>')
    model = model.replace(
        '<bpmn:sequenceFlow id="finishToEnd" sourceRef="complete" targetRef="end"/>',
        '<bpmn:sequenceFlow id="finishToMerge" sourceRef="complete" targetRef="mergeEither"/>')
    model = model.replace(
        '  </bpmn:process>',
        '    <bpmn:sequenceFlow id="waitNotice" sourceRef="waitForEither" targetRef="catchNotice"/>\n'
        '    <bpmn:sequenceFlow id="waitWithdraw" sourceRef="waitForEither" targetRef="catchWithdraw"/>\n'
        '    <bpmn:sequenceFlow id="withdrawToFinish" sourceRef="catchWithdraw" targetRef="completeWithdraw"/>\n'
        '    <bpmn:sequenceFlow id="finishWithdrawToMerge" sourceRef="completeWithdraw" targetRef="mergeEither"/>\n'
        '    <bpmn:sequenceFlow id="mergeToObserve" sourceRef="mergeEither" targetRef="observeOriginal"/>\n'
        '  </bpmn:process>')
    wsdl_message = '<wsdl:message name="NoticeMessage"><wsdl:part name="followup" element="tns:Notice"/></wsdl:message>'
    if contract.count(wsdl_message) != 1:
        raise AssertionError('Expected one Notice WSDL message')
    contract = contract.replace(wsdl_message, wsdl_message + '\n'
        '  <wsdl:message name="WithdrawMessage"><wsdl:part name="withdraw" element="tns:Notice"/></wsdl:message>')
    intake_ops = '<wsdl:operation name="followUp"><wsdl:input message="tns:NoticeMessage"/></wsdl:operation>'
    if contract.count(intake_ops) != 1:
        raise AssertionError('Expected one followUp input operation')
    contract = contract.replace(intake_ops, intake_ops + '\n'
        '    <wsdl:operation name="withdraw"><wsdl:input message="tns:WithdrawMessage"/></wsdl:operation>')
    binding_op = '<wsdl:operation name="followUp"><soap:operation soapAction="urn:raftdb:bpel:followUp"/><wsdl:input><soap:body use="literal"/></wsdl:input></wsdl:operation>'
    if contract.count(binding_op) != 1:
        raise AssertionError('Expected one followUp SOAP binding')
    contract = contract.replace(binding_op, binding_op + '\n'
        '    <wsdl:operation name="withdraw"><soap:operation soapAction="urn:raftdb:bpel:withdraw"/><wsdl:input><soap:body use="literal"/></wsdl:input></wsdl:operation>')
    directory = work / 'multiple-message-pick'
    directory.mkdir()
    source = directory / 'intake.bpmn'
    source.write_text(model, encoding='utf-8')
    (directory / 'contract.wsdl').write_text(contract, encoding='utf-8')
    bindings = directory / 'correlation.wsdl'
    mapped = convert(mapper, source, '--bindings', bindings)
    root = ET.fromstring(mapped)
    pick = root.find(f'.//{BPEL}pick')
    assert pick is not None and pick.get('name') == 'waitForEither'
    message_branches = pick.findall(BPEL + 'onMessage')
    assert len(message_branches) == 2 and not pick.findall(BPEL + 'onAlarm')
    by_operation = {item.get('operation'): item for item in message_branches}
    assert set(by_operation) == {'followUp', 'withdraw'}
    assert by_operation['followUp'].find(f'{BPEL}correlations/{BPEL}correlation').attrib == {
        'set': 'intakeKey', 'initiate': 'no'}
    assert by_operation['withdraw'].find(f'{BPEL}correlations/{BPEL}correlation').attrib == {
        'set': 'intakeKey', 'initiate': 'no'}
    assert by_operation['followUp'].find(f'{BPEL}sequence/{BPEL}sequence/{BPEL}invoke').get('name') == 'complete'
    assert by_operation['withdraw'].find(f'{BPEL}sequence/{BPEL}sequence/{BPEL}invoke').get('name') == 'completeWithdraw'
    assert root.find(f'.//{BPEL}correlationSets/{BPEL}correlationSet').get('name') == 'intakeKey'
    artifact = directory / 'intake.bpel'
    artifact.write_bytes(mapped)
    missing_ref = model.replace('      <bpmn:messageFlowRef>tns:withdrawFlow</bpmn:messageFlowRef>\n', '')
    missing_ref = missing_ref.replace(
        '<bpmn:correlationPropertyRetrievalExpression messageRef="tns:Withdraw"><bpmn:messagePath>service:customer</bpmn:messagePath></bpmn:correlationPropertyRetrievalExpression>', '')
    missing_ref = missing_ref.replace(
        '<bpmn:correlationPropertyRetrievalExpression messageRef="tns:Withdraw"><bpmn:messagePath>service:reference</bpmn:messagePath></bpmn:correlationPropertyRetrievalExpression>', '')
    missing_path = model.replace(
        '    <bpmn:correlationPropertyRetrievalExpression messageRef="tns:Withdraw"><bpmn:messagePath>service:customer</bpmn:messagePath></bpmn:correlationPropertyRetrievalExpression>\n', '')
    reject_models(mapper, directory, [
        (missing_ref, 'An event split Message Catch requires the mapped BPMN correlation conversation'),
        (missing_path, 'Missing correlation path for a conversation message'),
    ], '--bindings', directory / 'invalid.wsdl')
    print('PASS: two distinct correlated Message Catch alternatives map to two BPEL onMessage branches')
    return source, artifact, bindings


def check_multi_message_timer_pick(mapper, message_source, work):
    model = message_source.read_text(encoding='utf-8')
    timer_elements = '''    <bpmn:intermediateCatchEvent id="catchDeadline">
      <bpmn:timerEventDefinition><bpmn:timeDuration>PT2S</bpmn:timeDuration></bpmn:timerEventDefinition>
    </bpmn:intermediateCatchEvent>
    <bpmn:task id="expiredTimer"/>'''
    model = model.replace(
        '  </bpmn:process>',
        timer_elements + '\n'
        '    <bpmn:sequenceFlow id="waitDeadline" sourceRef="waitForEither" targetRef="catchDeadline"/>\n'
        '    <bpmn:sequenceFlow id="deadlineToExpired" sourceRef="catchDeadline" targetRef="expiredTimer"/>\n'
        '    <bpmn:sequenceFlow id="expiredToMerge" sourceRef="expiredTimer" targetRef="mergeEither"/>\n'
        '  </bpmn:process>')
    directory = work / 'multiple-message-timer-pick'
    directory.mkdir()
    shutil.copyfile(message_source.parent / 'contract.wsdl', directory / 'contract.wsdl')
    source = directory / 'intake.bpmn'
    source.write_text(model, encoding='utf-8')
    bindings = directory / 'correlation.wsdl'
    mapped = convert(mapper, source, '--bindings', bindings)
    root = ET.fromstring(mapped)
    pick = root.find(f'.//{BPEL}pick')
    assert pick is not None and pick.get('name') == 'waitForEither'
    message_branches = pick.findall(BPEL + 'onMessage')
    alarms = pick.findall(BPEL + 'onAlarm')
    assert len(message_branches) == 2 and len(alarms) == 1
    assert {branch.get('operation') for branch in message_branches} == {'followUp', 'withdraw'}
    assert alarms[0].findtext(BPEL + 'for') == "'PT2S'"
    assert alarms[0].find(f'{BPEL}sequence/{BPEL}empty').get('name') == 'expiredTimer'
    artifact = directory / 'intake.bpel'
    artifact.write_bytes(mapped)
    return source, artifact, bindings


def check_event_pick(mapper, fixture, work, existing_bindings):
    directory = work / 'event-pick'
    directory.mkdir()
    shutil.copyfile(fixture / 'contract.wsdl', directory / 'contract.wsdl')
    model = (fixture / 'intake.bpmn').read_text(encoding='utf-8')
    marker = '<bpmn:intermediateCatchEvent id="catchNotice">'
    timer = '''<bpmn:intermediateCatchEvent id="noticeDeadline">
      <bpmn:timerEventDefinition><bpmn:timeDuration>PT4S</bpmn:timeDuration></bpmn:timerEventDefinition>
    </bpmn:intermediateCatchEvent>'''
    later_timer = '''<bpmn:intermediateCatchEvent id="noticeDeadlineLater">
      <bpmn:timerEventDefinition><bpmn:timeDuration>PT8S</bpmn:timeDuration></bpmn:timerEventDefinition>
    </bpmn:intermediateCatchEvent>'''
    model = model.replace(marker, f'''<bpmn:eventBasedGateway id="waitForNotice" gatewayDirection="Diverging"/>
    {timer}
    {later_timer}
    <bpmn:task id="expired"/>
    <bpmn:task id="expiredLater"/>
    <bpmn:exclusiveGateway id="mergeNotice" gatewayDirection="Converging"/>
    ''' + marker)
    model = model.replace('sourceRef="start" targetRef="catchNotice"', 'sourceRef="start" targetRef="waitForNotice"')
    model = model.replace('sourceRef="catchNotice" targetRef="observeOriginal"',
                          'sourceRef="catchNotice" targetRef="complete"')
    model = model.replace('sourceRef="observeOriginal" targetRef="complete"',
                          'sourceRef="observeOriginal" targetRef="end"')
    model = model.replace('sourceRef="complete" targetRef="end"', 'sourceRef="complete" targetRef="mergeNotice"')
    model = model.replace('  </bpmn:process>', '''    <bpmn:sequenceFlow id="waitMessage" sourceRef="waitForNotice" targetRef="catchNotice"/>
    <bpmn:sequenceFlow id="waitAlarm" sourceRef="waitForNotice" targetRef="noticeDeadline"/>
    <bpmn:sequenceFlow id="waitAlarmLater" sourceRef="waitForNotice" targetRef="noticeDeadlineLater"/>
    <bpmn:sequenceFlow id="deadlineExpired" sourceRef="noticeDeadline" targetRef="expired"/>
    <bpmn:sequenceFlow id="deadlineLaterExpired" sourceRef="noticeDeadlineLater" targetRef="expiredLater"/>
    <bpmn:sequenceFlow id="expireMerge" sourceRef="expired" targetRef="mergeNotice"/>
    <bpmn:sequenceFlow id="expireLaterMerge" sourceRef="expiredLater" targetRef="mergeNotice"/>
    <bpmn:sequenceFlow id="finishObservation" sourceRef="mergeNotice" targetRef="observeOriginal"/>
  </bpmn:process>''')
    source = directory / 'intake.bpmn'
    source.write_text(model, encoding='utf-8')
    bindings = directory / existing_bindings.name
    mapped = convert(mapper, source, '--bindings', bindings)
    assert existing_bindings.read_bytes() == bindings.read_bytes()
    process = ET.fromstring(mapped)
    sequence = process.find(BPEL + 'sequence')
    pick = sequence.find(BPEL + 'pick')
    assert pick.attrib == {'name': 'waitForNotice'}
    message, alarm, later_alarm = list(pick)
    assert (message.tag, alarm.tag, later_alarm.tag) == (BPEL + 'onMessage', BPEL + 'onAlarm', BPEL + 'onAlarm')
    assert message.get('operation') == 'followUp'
    correlation = message.find(f'{BPEL}correlations/{BPEL}correlation')
    assert correlation.attrib == {'set': 'intakeKey', 'initiate': 'no'}
    assigned = message.find(f'{BPEL}sequence/{BPEL}assign/{BPEL}copy/{BPEL}from')
    assert assigned.attrib == {'variable': message.get('variable'), 'part': 'followup'}
    assert message.find(f'{BPEL}sequence/{BPEL}sequence/{BPEL}invoke').get('operation') == 'finish'
    assert alarm.findtext(BPEL + 'for') == "'PT4S'"
    assert alarm.find(f'{BPEL}sequence/{BPEL}empty').get('name') == 'expired'
    assert later_alarm.findtext(BPEL + 'for') == "'PT8S'"
    assert later_alarm.find(f'{BPEL}sequence/{BPEL}empty').get('name') == 'expiredLater'
    common_send, = sequence.findall(BPEL + 'invoke')
    assert common_send.get('operation') == 'observeOriginal'
    assert list(sequence).index(pick) < list(sequence).index(common_send) and sequence[-1].tag == BPEL + 'empty'

    reordered_model = model.replace(
        '    <bpmn:sequenceFlow id="waitMessage" sourceRef="waitForNotice" targetRef="catchNotice"/>\n'
        '    <bpmn:sequenceFlow id="waitAlarm" sourceRef="waitForNotice" targetRef="noticeDeadline"/>',
        '    <bpmn:sequenceFlow id="waitAlarm" sourceRef="waitForNotice" targetRef="noticeDeadline"/>\n'
        '    <bpmn:sequenceFlow id="waitMessage" sourceRef="waitForNotice" targetRef="catchNotice"/>')
    reordered_source = directory / 'reordered-intake.bpmn'
    reordered_source.write_text(reordered_model, encoding='utf-8')
    reordered_pick = ET.fromstring(convert(mapper, reordered_source, '--bindings', directory / 'reordered.wsdl')).find(f'.//{BPEL}pick')
    reordered_message, reordered_alarm, reordered_later_alarm = list(reordered_pick)
    assert reordered_message.find(f'{BPEL}sequence/{BPEL}sequence/{BPEL}invoke').get('operation') == 'finish'
    assert reordered_alarm.find(f'{BPEL}sequence/{BPEL}empty').get('name') == 'expired'
    assert reordered_later_alarm.find(f'{BPEL}sequence/{BPEL}empty').get('name') == 'expiredLater'

    dated = directory / 'dated-intake.bpmn'
    dated.write_text(model.replace('<bpmn:timeDuration>PT4S</bpmn:timeDuration>',
                                   '<bpmn:timeDate>2000-01-01T00:00:00Z</bpmn:timeDate>'), encoding='utf-8')
    dated_process = ET.fromstring(convert(mapper, dated, '--bindings', directory / 'dated.wsdl'))
    assert dated_process.findtext(f'.//{BPEL}pick/{BPEL}onAlarm/{BPEL}until') == "'2000-01-01T00:00:00Z'"

    conversation_start = model.index('    <bpmn:conversation id="intakeConversation">')
    collaboration_end = model.index('  </bpmn:collaboration>')
    timer_only = model[:conversation_start] + model[collaboration_end:]
    fast_timer = '''<bpmn:intermediateCatchEvent id="noticeDeadlineFast">
      <bpmn:timerEventDefinition><bpmn:timeDuration>PT2S</bpmn:timeDuration></bpmn:timerEventDefinition>
    </bpmn:intermediateCatchEvent>'''
    first_catch = timer_only.index(marker)
    last_catch = timer_only.index('</bpmn:intermediateCatchEvent>', first_catch) + len('</bpmn:intermediateCatchEvent>')
    timer_only = timer_only[:first_catch] + fast_timer + timer_only[last_catch:]
    timer_only = timer_only.replace('sourceRef="waitForNotice" targetRef="catchNotice"',
                                    'sourceRef="waitForNotice" targetRef="noticeDeadlineFast"')
    timer_only = timer_only.replace('sourceRef="catchNotice" targetRef="complete"',
                                    'sourceRef="noticeDeadlineFast" targetRef="expiredFast"')
    timer_only = timer_only.replace('<bpmn:task id="expired"/>',
                                    '<bpmn:task id="expiredFast"/>\n    <bpmn:task id="expired"/>')
    timer_only = timer_only.replace('    <bpmn:sequenceFlow id="finishToEnd" sourceRef="complete" targetRef="mergeNotice"/>\n', '')
    timer_only = timer_only.replace('  </bpmn:process>', '''    <bpmn:sequenceFlow id="expireFastMerge" sourceRef="expiredFast" targetRef="mergeNotice"/>
  </bpmn:process>''')
    complete_start = timer_only.index('    <bpmn:sendTask id="complete"')
    complete_end = timer_only.index('    </bpmn:sendTask>', complete_start) + len('    </bpmn:sendTask>')
    timer_only = timer_only[:complete_start] + timer_only[complete_end:]
    one_branch = model
    for fragment in (
        '    <bpmn:sequenceFlow id="waitAlarm" sourceRef="waitForNotice" targetRef="noticeDeadline"/>\n',
        '    <bpmn:sequenceFlow id="waitAlarmLater" sourceRef="waitForNotice" targetRef="noticeDeadlineLater"/>\n',
        '    <bpmn:sequenceFlow id="deadlineExpired" sourceRef="noticeDeadline" targetRef="expired"/>\n',
        '    <bpmn:sequenceFlow id="deadlineLaterExpired" sourceRef="noticeDeadlineLater" targetRef="expiredLater"/>\n',
        '    <bpmn:sequenceFlow id="expireMerge" sourceRef="expired" targetRef="mergeNotice"/>\n',
        '    <bpmn:sequenceFlow id="expireLaterMerge" sourceRef="expiredLater" targetRef="mergeNotice"/>\n',
        '    <bpmn:sequenceFlow id="finishObservation" sourceRef="mergeNotice" targetRef="observeOriginal"/>\n',
        '    <bpmn:exclusiveGateway id="mergeNotice" gatewayDirection="Converging"/>\n',
        '    <bpmn:task id="expired"/>',
        '    <bpmn:task id="expiredLater"/>',
        timer,
        later_timer,
    ):
        if one_branch.count(fragment) != 1:
            raise AssertionError(f'Expected one event-pick fixture fragment: {fragment}')
        one_branch = one_branch.replace(fragment, '', 1)
    one_branch = one_branch.replace('sourceRef="complete" targetRef="mergeNotice"',
                                    'sourceRef="complete" targetRef="observeOriginal"')
    reject_models(mapper, directory, [
        (one_branch, 'at least two branches'),
        (model.replace('id="waitForNotice"', 'id="waitForNotice" instantiate="true"'),
         'non-instantiating exclusive event split'),
        (model.replace('id="waitForNotice"', 'id="waitForNotice" eventGatewayType="Parallel"'),
         'non-instantiating exclusive event split'),
        (model.replace('<bpmn:exclusiveGateway id="mergeNotice"', '<bpmn:parallelGateway id="mergeNotice"'),
         'a matching exclusive merge'),
        (model.replace(timer, '<bpmn:task id="noticeDeadline"/>'),
         'An event split target must be an exclusive intermediate catch'),
        (model.replace('<bpmn:timerEventDefinition><bpmn:timeDuration>PT4S</bpmn:timeDuration></bpmn:timerEventDefinition>',
                       '<bpmn:timerEventDefinition><bpmn:timeCycle>R/PT4S</bpmn:timeCycle></bpmn:timerEventDefinition>'),
         'one literal ISO 8601 cycle'),
        (model.replace('sourceRef="catchNotice" targetRef="complete"', 'sourceRef="catchNotice" targetRef="mergeNotice"')
              .replace('sourceRef="mergeNotice" targetRef="observeOriginal"', 'sourceRef="mergeNotice" targetRef="complete"')
              .replace('sourceRef="complete" targetRef="mergeNotice"', 'sourceRef="complete" targetRef="observeOriginal"'),
         'A prior activity must initialize the message input'),
    ], '--bindings', directory / 'invalid.wsdl')
    artifact = directory / 'intake.bpel'
    artifact.write_bytes(mapped)

    swapped_model = model.replace('PT4S', 'PT__swap__').replace('PT8S', 'PT4S').replace('PT__swap__', 'PT8S')
    swapped_source = directory / 'second-timer-intake.bpmn'
    swapped_source.write_text(swapped_model, encoding='utf-8')
    swapped_bindings = directory / 'second-timer-bindings.wsdl'
    swapped_mapped = convert(mapper, swapped_source, '--bindings', swapped_bindings)
    swapped_pick = ET.fromstring(swapped_mapped).find(f'.//{BPEL}pick')
    _, swapped_first_alarm, swapped_second_alarm = list(swapped_pick)
    assert swapped_first_alarm.findtext(BPEL + 'for') == "'PT8S'"
    assert swapped_second_alarm.findtext(BPEL + 'for') == "'PT4S'"
    assert swapped_second_alarm.find(f'{BPEL}sequence/{BPEL}empty').get('name') == 'expiredLater'
    swapped_artifact = directory / 'second-timer-intake.bpel'
    swapped_artifact.write_bytes(swapped_mapped)

    timer_only_source = directory / 'timer-only-intake.bpmn'
    timer_only_source.write_text(timer_only, encoding='utf-8')
    timer_only_output = convert(mapper, timer_only_source)
    timer_only_pick = ET.fromstring(timer_only_output).find(f'.//{BPEL}pick')
    alarms = list(timer_only_pick)
    assert timer_only_pick.get('name') == 'waitForNotice'
    assert len(alarms) == 3 and all(alarm.tag == BPEL + 'onAlarm' for alarm in alarms)
    assert [alarm.findtext(BPEL + 'for') for alarm in alarms] == ["'PT2S'", "'PT4S'", "'PT8S'"]
    timer_only_artifact = directory / 'timer-only-intake.bpel'
    timer_only_artifact.write_bytes(timer_only_output)

    print('PASS: correlated message/timer alternatives and timer-only multi-alarm picks map to BPEL')
    return (source, artifact, bindings, swapped_source, swapped_artifact, swapped_bindings,
            timer_only_source, timer_only_artifact)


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


def local_schema(source, digest, xml_schema, work):
    content = source.read_bytes()
    assert sha256(content).hexdigest() == digest
    assert sha256(xml_schema.read_bytes()).hexdigest() == XML_SCHEMA_SHA256
    schema = work / source.name
    schema.write_bytes(content.replace(b'http://www.w3.org/2001/xml.xsd', xml_schema.resolve().as_uri().encode()))
    return schema


def validate_varprops(bindings, properties, work):
    wrapper = work / 'correlation-wsdl.xsd'
    wrapper.write_text(f'''<xs:schema xmlns:xs="http://www.w3.org/2001/XMLSchema"
  xmlns:vprop="{VARPROP[1:-1]}" targetNamespace="{WSDL[1:-1]}" elementFormDefault="qualified">
  <xs:import namespace="{VARPROP[1:-1]}" schemaLocation="{properties.name}"/>
  <xs:element name="definitions"><xs:complexType><xs:sequence>
    <xs:element name="import" type="xs:anyType" minOccurs="1" maxOccurs="unbounded"/>
    <xs:element ref="vprop:property" minOccurs="1" maxOccurs="unbounded"/>
    <xs:element ref="vprop:propertyAlias" minOccurs="1" maxOccurs="unbounded"/>
  </xs:sequence><xs:attribute name="targetNamespace" type="xs:anyURI" use="required"/></xs:complexType></xs:element>
</xs:schema>''', encoding='utf-8')
    validate_schema(bindings, wrapper)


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


def instance_listing(management):
    request = ('<m:listInstances xmlns:m="http://www.apache.org/ode/pmapi">'
               '<filter></filter><order></order><limit>10</limit></m:listInstances>')
    with soap(management, request, '') as response:
        return response.read()


def instance_states(management):
    listing = ET.fromstring(instance_listing(management))
    states = [item.text for item in listing.iter() if item.tag.split('}')[-1] == 'status']
    assert not any(state in ('FAILED', 'TERMINATED', 'ERROR') for state in states), states
    return states


def verify_error_case(endpoint, management, traffic, log, *, observe_payload=False, throw_activity='Rejectorder'):
    body = f'<m:Order xmlns:m="{CONTRACT}">{escape(SAMPLE)}</m:Order>'
    with soap(endpoint, body, 'urn:raftdb:bpel:submit') as accepted:
        assert accepted.status in (200, 202)
    operations = ['sendWest', 'sendEast']
    if observe_payload:
        operations.append('finish')
    trace = {traffic.get(timeout=15)[:4] for _ in operations}
    assert trace == {('/audit', 'urn:raftdb:bpel:' + operation, f'{{{CONTRACT}}}Order', SAMPLE)
                     for operation in operations}, trace

    response, instance = terminal_instance(management, 'FAILED')
    ident = instance.findtext('{*}iid')
    if not instance.findtext('{*}fault-info/{*}name'):
        request = f'<m:getInstanceInfo xmlns:m="http://www.apache.org/ode/pmapi"><iid>{int(ident)}</iid></m:getInstanceInfo>'
        with soap(management, request, '') as info:
            response = info.read()
    fault = ET.fromstring(response).find('.//{*}fault-info')
    assert fault is not None, response
    fault_name = fault.findtext('{*}name')
    assert fault_name and expand_qname(response, fault_name) == (PROCESS, ERROR_END), response
    events = activity_trace(log)
    throw = events.index(('ActivityExecStartEvent', throw_activity, ident))
    for branch in ('west', 'east'):
        assert events.index(('ActivityExecEndEvent', branch, ident)) < throw, events
    assert traffic.empty()
    if observe_payload:
        caught = events.index(('ActivityExecStartEvent', 'observeFaultPayload', ident))
        rethrow = events.index(('ActivityExecStartEvent', 'rethrowObservedFault', ident))
        assert throw < caught < rethrow, events
        print('PASS: Apache ODE caught the exact typed Order element and rethrew the qualified OrderRejected fault')
    else:
        print('PASS: Apache ODE recorded the qualified OrderRejected fault after both branches')


def terminal_instance(management, expected):
    def finished():
        response = instance_listing(management)
        instances = ET.fromstring(response).findall('.//{*}instance-info')
        assert len(instances) <= 1, response
        if instances:
            state = instances[0].findtext('{*}status')
            if state == expected:
                return response, instances[0]
            assert state not in ('COMPLETED', 'TERMINATED', 'FAILED', 'ERROR'), response
        return None

    return wait_until(finished)


def verify_terminate_case(endpoint, management, traffic, log):
    def submit(payload):
        body = f'<m:Order xmlns:m="{CONTRACT}">{escape(payload)}</m:Order>'
        with soap(endpoint, body, 'urn:raftdb:bpel:submit') as accepted:
            assert accepted.status in (200, 202)

    def branch_messages(payload):
        trace = {traffic.get(timeout=20)[:4] for _ in range(2)}
        assert trace == {('/audit', 'urn:raftdb:bpel:' + operation, f'{{{CONTRACT}}}Order', payload)
                         for operation in ('sendWest', 'sendEast')}, trace

    def current_instances():
        response = instance_listing(management)
        instances = ET.fromstring(response).findall('.//{*}instance-info')
        assert len(instances) <= 2 and not any(instance.find('{*}fault-info') is not None for instance in instances), response
        return {instance.findtext('{*}iid'): instance.findtext('{*}status') for instance in instances}

    submit(HELD_TERMINATE_CASE)
    held, = wait_until(lambda: [owner for event, name, owner in activity_trace(log)
                               if (event, name) == ('ActivityExecStartEvent', 'holdCase')])
    submit(SAMPLE)
    branch_messages(SAMPLE)

    def first_termination():
        states = current_instances()
        for owner, state in states.items():
            if owner != held and state == 'TERMINATED':
                assert states.get(held) == 'ACTIVE', states
                return owner
        return None

    first = wait_until(first_termination)
    branch_messages(HELD_TERMINATE_CASE)
    wait_until(lambda: current_instances() == {first: 'TERMINATED', held: 'TERMINATED'})
    events = activity_trace(log)
    assert events.index(('ActivityExecStartEvent', 'terminate', first)) < events.index(('ActivityExecEndEvent', 'holdCase', held))
    for ident in (first, held):
        exit_start = events.index(('ActivityExecStartEvent', 'terminate', ident))
        assert events.index(('ActivityExecEndEvent', 'fastDelay', ident)) < exit_start, events
        assert events.index(('ActivityExecStartEvent', 'slowDelay', ident)) < exit_start, events
        assert ('ActivityExecEndEvent', 'slowDelay', ident) not in events, events
        assert ('ActivityExecStartEvent', 'complete', ident) not in events, events
    assert traffic.empty()
    print('PASS: Apache ODE exit stopped each case’s active sibling branch and left the other process instance running')


def typed_fields(fields):
    return tuple((f'{{{CONTRACT}}}{name}', value) for name, value in fields)


def send_fields(endpoint, action, root, fields):
    value = ''.join(f'<p:{name}>{escape(text)}</p:{name}>' for name, text in fields)
    with soap(endpoint, f'<p:{root} xmlns:p="{CONTRACT}">{value}</p:{root}>', 'urn:raftdb:bpel:' + action) as accepted:
        assert accepted.status in (200, 202)


def verify_correlated_cases(endpoint, management, traffic, log):
    cases = [('north', '42', 'original north & west', 'notice north <N>'),
             ('south', '42', 'original south & east', 'notice south <S>'),
             ('south', '7', 'original seven Ö', 'notice seven & done')]

    def starts_at(activity):
        return [owner for event, name, owner in activity_trace(log)
                if event == 'ActivityExecStartEvent' and name == activity]

    correlated_ids = []
    for count, (account, key, original, _) in enumerate(cases, 1):
        send_fields(endpoint, 'submit', 'Order', [('account', account), ('orderId', key), ('intro', original)])
        wait_until(lambda: len(starts_at('catchNotice')) == count)
        correlated_ids.append(starts_at('catchNotice')[-1])
    assert len(set(correlated_ids)) == len(cases)
    wait_until(lambda: len(instance_states(management)) == len(cases))
    assert 'COMPLETED' not in instance_states(management)

    try:
        send_fields(endpoint, 'followUp', 'Notice', [('customer', 'unknown'), ('reference', '42'), ('notes', 'wrong case')])
    except HTTPError as error:
        assert error.code in (400, 404, 500), error
        error.close()
    assert traffic.empty()
    assert len(instance_states(management)) == len(cases)
    for count, (account, key, original, notice) in enumerate(reversed(cases), 1):
        initial = [('account', account), ('orderId', key), ('intro', original)]
        followup = [('customer', account), ('reference', key), ('notes', notice)]
        send_fields(endpoint, 'followUp', 'Notice', followup)
        actual = {traffic.get(timeout=15)[:4] for _ in range(2)}
        assert actual == {
            ('/audit', 'urn:raftdb:bpel:observeOriginal', f'{{{CONTRACT}}}Order', typed_fields(initial)),
            ('/audit', 'urn:raftdb:bpel:finish', f'{{{CONTRACT}}}Notice', typed_fields(followup)),
        }, actual
        wait_until(lambda: instance_states(management).count('COMPLETED') == count)
        assert starts_at('complete') == list(reversed(correlated_ids))[:count]
        assert traffic.empty()
    assert instance_states(management) == ['COMPLETED'] * len(cases)
    print('PASS: Apache ODE routed reverse-order follow-ups to all three composite-key instances and preserved both XML documents')


def verify_multiple_message_pick(endpoint, management, traffic, log):
    inputs = {
        'north': [('account', 'north'), ('orderId', '42'), ('intro', 'North order')],
        'south': [('account', 'south'), ('orderId', '42'), ('intro', 'South order')],
    }
    starts = []

    def started(activity):
        return [owner for event, name, owner in activity_trace(log)
                if event == 'ActivityExecStartEvent' and name == activity]

    for account in ('north', 'south'):
        fields = inputs[account]
        send_fields(endpoint, 'submit', 'Order', fields)
        wait_until(lambda: len(started('waitForEither')) == len(starts) + 1)
        starts.append(started('waitForEither')[-1])
    assert len(set(starts)) == 2, starts
    wait_until(lambda: len(instance_states(management)) == 2)
    assert 'COMPLETED' not in instance_states(management)

    # Deliver the second BPMN message operation to the south case first. The
    # shared orderId intentionally overlaps, so matching both correlation keys
    # is required before either onMessage branch may win.
    deliveries = [
        ('south', 'withdraw', 'withdraw branch'),
        ('north', 'followUp', 'follow-up branch'),
    ]
    completed = 0
    for account, operation, label in deliveries:
        fields = inputs[account]
        notice = [('customer', account), ('reference', fields[1][1]), ('notes', label)]
        send_fields(endpoint, operation, 'Notice', notice)
        actual = {traffic.get(timeout=15)[:4] for _ in range(2)}
        assert actual == {
            ('/audit', 'urn:raftdb:bpel:observeOriginal', f'{{{CONTRACT}}}Order', typed_fields(fields)),
            ('/audit', 'urn:raftdb:bpel:finish', f'{{{CONTRACT}}}Notice', typed_fields(notice)),
        }, actual
        completed += 1
        wait_until(lambda: instance_states(management).count('COMPLETED') == completed)
        assert traffic.empty()

    events = activity_trace(log)
    north, south = starts
    expected_winners = {north: 'complete', south: 'completeWithdraw'}
    for owner, winner in expected_winners.items():
        loser = 'completeWithdraw' if winner == 'complete' else 'complete'
        assert events.count(('ActivityExecStartEvent', winner, owner)) == 1, events
        assert ('ActivityExecStartEvent', loser, owner) not in events, events
        assert events.count(('ActivityExecStartEvent', 'observeOriginal', owner)) == 1, events
    assert instance_states(management) == ['COMPLETED', 'COMPLETED']
    try:
        send_fields(endpoint, 'followUp', 'Notice', [('customer', 'north'), ('reference', '42'), ('notes', 'late')])
    except HTTPError as error:
        assert error.code in (400, 404, 500), error
        error.close()
    assert traffic.empty()
    print('PASS: Apache ODE selected each correlated Message Catch operation, routed to its own branch and rejoined once')


def verify_multi_message_timer_pick(endpoint, management, traffic, log):
    inputs = {
        'north': [('account', 'north'), ('orderId', '42'), ('intro', 'North order')],
        'south': [('account', 'south'), ('orderId', '42'), ('intro', 'South order')],
        'timer': [('account', 'center'), ('orderId', '99'), ('intro', 'Timer order')],
    }
    starts = []
    submitted = {}

    def started(activity):
        return [owner for event, name, owner in activity_trace(log)
                if event == 'ActivityExecStartEvent' and name == activity]

    for account in ('north', 'south', 'timer'):
        submitted[account] = time.monotonic()
        send_fields(endpoint, 'submit', 'Order', inputs[account])
        wait_until(lambda: len(started('waitForEither')) == len(starts) + 1)
        starts.append(started('waitForEither')[-1])
    assert len(set(starts)) == 3, starts
    wait_until(lambda: len(instance_states(management)) == 3)
    assert 'COMPLETED' not in instance_states(management)

    # The two correlated inputs share an orderId across tenants. The withdrawal
    # operation and follow-up operation must route to different continuations.
    for account, operation, label in (
        ('south', 'withdraw', 'withdraw branch'),
        ('north', 'followUp', 'follow-up branch'),
    ):
        order = inputs[account]
        notice = [('customer', account), ('reference', order[1][1]), ('notes', label)]
        send_fields(endpoint, operation, 'Notice', notice)

    observed = [traffic.get(timeout=15) for _ in range(5)]
    actual = {item[:4] for item in observed}
    expected = {
        ('/audit', 'urn:raftdb:bpel:observeOriginal', f'{{{CONTRACT}}}Order', typed_fields(inputs['north'])),
        ('/audit', 'urn:raftdb:bpel:finish', f'{{{CONTRACT}}}Notice',
         typed_fields([('customer', 'north'), ('reference', '42'), ('notes', 'follow-up branch')])),
        ('/audit', 'urn:raftdb:bpel:observeOriginal', f'{{{CONTRACT}}}Order', typed_fields(inputs['south'])),
        ('/audit', 'urn:raftdb:bpel:finish', f'{{{CONTRACT}}}Notice',
         typed_fields([('customer', 'south'), ('reference', '42'), ('notes', 'withdraw branch')])),
        ('/audit', 'urn:raftdb:bpel:observeOriginal', f'{{{CONTRACT}}}Order', typed_fields(inputs['timer'])),
    }
    assert actual == expected, actual
    timer_observation = next(item for item in observed
                             if item[1] == 'urn:raftdb:bpel:observeOriginal' and
                             item[3] == typed_fields(inputs['timer']))
    assert timer_observation[-1] - submitted['timer'] >= 1.8, timer_observation
    wait_until(lambda: instance_states(management) == ['COMPLETED'] * 3)
    events = activity_trace(log)
    north, south, timer = starts
    expected_winners = {north: 'complete', south: 'completeWithdraw'}
    for owner, winner in expected_winners.items():
        loser = 'completeWithdraw' if winner == 'complete' else 'complete'
        assert events.count(('ActivityExecStartEvent', winner, owner)) == 1, events
        assert ('ActivityExecStartEvent', loser, owner) not in events, events
    assert events.count(('ActivityExecStartEvent', 'expiredTimer', timer)) == 1, events
    assert events.count(('ActivityExecEndEvent', 'expiredTimer', timer)) == 1, events
    for owner in starts:
        assert events.count(('ActivityExecStartEvent', 'observeOriginal', owner)) == 1, events
    assert traffic.empty()
    print('PASS: Apache ODE selected two correlated Message Catch operations and the timer branch in one event pick')


def verify_event_pick(endpoint, management, traffic, log, *, timeout_activity='expired', timeout_floor=3.9):
    def started(activity):
        return [owner for event, name, owner in activity_trace(log)
                if event == 'ActivityExecStartEvent' and name == activity]

    def launch(count, key):
        fields = [('account', 'north'), ('orderId', key), ('intro', f'Order {key}')]
        submitted_at = time.monotonic()
        send_fields(endpoint, 'submit', 'Order', fields)
        wait_until(lambda: len(started('waitForNotice')) == count)
        return fields, started('waitForNotice')[-1], submitted_at

    def sent(action, root, fields):
        return '/audit', 'urn:raftdb:bpel:' + action, f'{{{CONTRACT}}}{root}', typed_fields(fields)

    input_message, message_owner, _ = launch(1, '42')
    notice = [('customer', 'north'), ('reference', '42'), ('notes', 'accepted & routed')]
    send_fields(endpoint, 'followUp', 'Notice', notice)
    assert {traffic.get(timeout=15)[:4] for _ in range(2)} == {
        sent('finish', 'Notice', notice), sent('observeOriginal', 'Order', input_message)}
    wait_until(lambda: instance_states(management) == ['COMPLETED'])
    assert started('complete') == [message_owner] and not started('expired') and not started('expiredLater')

    input_timer, timer_owner, submitted_at = launch(2, '99')
    recorded = traffic.get(timeout=15)
    assert recorded[:4] == sent('observeOriginal', 'Order', input_timer)
    assert recorded[-1] - submitted_at >= timeout_floor
    wait_until(lambda: instance_states(management) == ['COMPLETED', 'COMPLETED'])
    assert started(timeout_activity) == [timer_owner]
    other_timeout = 'expired' if timeout_activity == 'expiredLater' else 'expiredLater'
    assert started(other_timeout) == []
    assert started('complete') == [message_owner]
    assert started('observeOriginal') == [message_owner, timer_owner]

    try:
        send_fields(endpoint, 'followUp', 'Notice', [('customer', 'north'), ('reference', '99'), ('notes', 'late')])
    except HTTPError as error:
        assert error.code in (400, 404, 500), error
        error.close()
    try:
        unexpected = traffic.get(timeout=1)
    except queue.Empty:
        pass
    else:
        raise AssertionError(f'Late reply generated a SOAP delivery: {unexpected}')
    assert instance_states(management) == ['COMPLETED', 'COMPLETED']
    assert started('complete') == [message_owner]
    print(f'PASS: Apache ODE selected the correlated message or {timeout_activity}, rejoined once, and ignored a late reply')


def verify_timer_only_pick(endpoint, management, traffic, log):
    inputs = [('account', 'north'), ('orderId', 'timer-only'), ('intro', 'Timer-only order')]
    submitted_at = time.monotonic()
    send_fields(endpoint, 'submit', 'Order', inputs)
    wait_until(lambda: instance_states(management) == ['COMPLETED'])
    observed = traffic.get(timeout=15)
    expected = ('/audit', 'urn:raftdb:bpel:observeOriginal', f'{{{CONTRACT}}}Order')
    assert observed[:3] == expected and observed[3] is None, observed
    assert observed[-1] - submitted_at >= 1.9, observed
    events = activity_trace(log)
    fast = [owner for event, name, owner in events
            if (event, name) == ('ActivityExecStartEvent', 'expiredFast')]
    assert len(fast) == 1, events
    fast_end = events.index(('ActivityExecEndEvent', 'expiredFast', fast[0]))
    common = [index for index, (event, name, owner) in enumerate(events)
              if owner == fast[0] and event == 'ActivityExecStartEvent' and name == 'observeOriginal']
    assert len(common) == 1 and fast_end < common[0], events
    assert all(not any(event == 'ActivityExecStartEvent' and name == activity and owner == fast[0]
                       for event, name, owner in events)
               for activity in ('expired', 'expiredLater')), events
    assert traffic.empty()
    print('PASS: Apache ODE completes a timer-only event pick on the earliest Timer Catch branch')


def check_dated_event_pick(mapper, event_source, work, bpmn_schema=None, bpel_schema=None, xml_schema=None):
    model = event_source.read_text(encoding='utf-8')
    deadline = (datetime.now(timezone.utc) + timedelta(seconds=30)).replace(microsecond=0)
    timestamp = deadline.isoformat(timespec='seconds').replace('+00:00', 'Z')
    model = model.replace('<bpmn:timeDuration>PT4S</bpmn:timeDuration>',
                          f'<bpmn:timeDate>{timestamp}</bpmn:timeDate>')
    model = model.replace('<bpmn:timeDuration>PT8S</bpmn:timeDuration>',
                          '<bpmn:timeDuration>PT45S</bpmn:timeDuration>')
    directory = work / 'event-pick-absolute-date'
    directory.mkdir()
    shutil.copyfile(event_source.parent / 'contract.wsdl', directory / 'contract.wsdl')
    source = directory / 'dated-intake.bpmn'
    source.write_text(model, encoding='utf-8')
    bindings = directory / 'dated-bindings.wsdl'
    mapped = convert(mapper, source, '--bindings', bindings)
    process = ET.fromstring(mapped)
    pick = process.find(f'.//{BPEL}pick')
    alarms = pick.findall(BPEL + 'onAlarm')
    assert len(alarms) == 2
    absolute, fallback = alarms
    assert absolute.findtext(BPEL + 'until') == f"'{timestamp}'"
    assert fallback.findtext(BPEL + 'for') == "'PT45S'"
    artifact = directory / 'dated-intake.bpel'
    artifact.write_bytes(mapped)
    if bpmn_schema:
        validate_schema(source, bpmn_schema)
    if bpel_schema:
        assert xml_schema
        local = local_schema(bpel_schema, XSD_SHA256, xml_schema, work)
        validate_schema(artifact, local)
    return source, artifact, bindings, deadline


def verify_dated_event_pick(endpoint, management, traffic, log, *, deadline):
    inputs = [('account', 'north'), ('orderId', 'absolute-date'), ('intro', 'Absolute-date order')]
    submitted_at = time.monotonic()
    send_fields(endpoint, 'submit', 'Order', inputs)
    wait_until(lambda: instance_states(management) == ['COMPLETED'])
    observed = traffic.get(timeout=45)
    expected = ('/audit', 'urn:raftdb:bpel:observeOriginal', f'{{{CONTRACT}}}Order', typed_fields(inputs))
    assert observed[:4] == expected, observed
    elapsed = observed[-1] - submitted_at
    assert 20 <= elapsed < 44, observed
    assert datetime.now(timezone.utc) >= deadline
    events = activity_trace(log)
    owners = [owner for event, name, owner in events
              if (event, name) == ('ActivityExecStartEvent', 'waitForNotice')]
    assert len(owners) == 1, events
    owner = owners[0]
    assert events.count(('ActivityExecStartEvent', 'expired', owner)) == 1, events
    assert events.count(('ActivityExecEndEvent', 'expired', owner)) == 1, events
    assert not any(event == 'ActivityExecStartEvent' and name in ('expiredLater', 'complete') and case == owner
                   for event, name, case in events), events
    assert len([1 for event, name, case in events
                if (event, name, case) == ('ActivityExecStartEvent', 'observeOriginal', owner)]) == 1, events
    assert traffic.empty()
    print('PASS: Apache ODE honored the absolute BPMN timeDate, selected its timer branch before the later duration, and rejoined once')


def verify_inclusive_case(endpoint, management, traffic, log):
    inputs = [
        (SAMPLE, ['urn:raftdb:bpel:sendWest', 'urn:raftdb:bpel:finish'], ('west', 'central')),
        ('central-only', ['urn:raftdb:bpel:finish'], ('central',)),
        ('fallback', ['urn:raftdb:bpel:sendEast', 'urn:raftdb:bpel:finish'], ('east',)),
    ]
    completed = 0
    for payload, expected, active in inputs:
        body = f'<m:Order xmlns:m="{CONTRACT}">{escape(payload)}</m:Order>'
        with soap(endpoint, body, 'urn:raftdb:bpel:submit') as accepted:
            assert accepted.status in (200, 202)
        received = [traffic.get(timeout=15) for _ in expected]
        assert sorted(entry[1] for entry in received) == sorted(expected), received
        assert all(entry[0] == '/audit' and entry[2] == f'{{{CONTRACT}}}Order' and entry[3] == payload
                   for entry in received), received
        completed += 1
        wait_until(lambda: instance_states(management).count('COMPLETED') == completed)
        events = activity_trace(log)
        owner = next(owner for event, name, owner in reversed(events)
                     if (event, name) == ('ActivityExecStartEvent', 'complete'))
        names = {name for event, name, event_owner in events if event_owner == owner and
                 event in ('ActivityExecStartEvent', 'ActivityExecEndEvent')}
        for branch in ('west', 'central', 'east'):
            assert (branch in names) == (branch in active), events
    assert traffic.empty()
    print('PASS: Apache ODE runs zero/one/multiple inclusive branches and joins active paths once')


def verify_standard_loop_case(endpoint, management, traffic, log):
    inputs = [(SAMPLE, 3), ('no loop', 0)]
    for count, (payload, expected_loops) in enumerate(inputs, 1):
        body = f'<m:Order xmlns:m="{CONTRACT}">{escape(payload)}</m:Order>'
        with soap(endpoint, body, 'urn:raftdb:bpel:submit') as accepted:
            assert accepted.status in (200, 202)
        expected = ['urn:raftdb:bpel:sendWest', 'urn:raftdb:bpel:sendEast']
        expected.extend(['urn:raftdb:bpel:sendLoop'] * expected_loops)
        expected.append('urn:raftdb:bpel:finish')
        received = [traffic.get(timeout=15) for _ in expected]
        assert sorted(entry[1] for entry in received) == sorted(expected), received
        assert all(entry[0] == '/audit' and entry[2] == f'{{{CONTRACT}}}Order' and entry[3] == payload
                   for entry in received), received
        wait_until(lambda: instance_states(management).count('COMPLETED') == count)
        events = activity_trace(log)
        completes = [(index, owner) for index, (event, name, owner) in enumerate(events)
                     if (event, name) == ('ActivityExecStartEvent', 'complete')]
        assert len(completes) == count, events
        complete_index, instance = completes[-1]
        starts = [(index, name) for index, (event, name, owner) in enumerate(events)
                  if owner == instance and event == 'ActivityExecStartEvent' and name == 'finalize']
        ends = [(index, name) for index, (event, name, owner) in enumerate(events)
                if owner == instance and event == 'ActivityExecEndEvent' and name == 'finalize']
        assert len(starts) == expected_loops and len(ends) == expected_loops, events
        assert all(index < complete_index for index, _ in ends), events
        if starts:
            branch_ends = [index for index, (event, name, owner) in enumerate(events)
                           if owner == instance and event == 'ActivityExecEndEvent' and name in ('west', 'east')]
            assert len(branch_ends) == 2 and max(branch_ends) < starts[0][0], events
        assert traffic.empty()
    print('PASS: Apache ODE executed the BPMN pre-test loop three times at its cap and skipped its false condition')


def verify_multi_instance_case(endpoint, management, traffic, log):
    payload = SAMPLE
    body = f'<m:Order xmlns:m="{CONTRACT}">{escape(payload)}</m:Order>'
    with soap(endpoint, body, 'urn:raftdb:bpel:submit') as accepted:
        assert accepted.status in (200, 202)
    expected = ['urn:raftdb:bpel:sendWest', 'urn:raftdb:bpel:sendEast']
    expected.extend(['urn:raftdb:bpel:sendLoop'] * 3)
    expected.append('urn:raftdb:bpel:finish')
    received = [traffic.get(timeout=15) for _ in expected]
    assert sorted(entry[1] for entry in received) == sorted(expected), received
    assert all(entry[0] == '/audit' and entry[2] == f'{{{CONTRACT}}}Order' and entry[3] == payload
               for entry in received), received
    wait_until(lambda: instance_states(management) == ['COMPLETED'])
    events = activity_trace(log)
    complete_index, instance = next((index, owner) for index, (event, name, owner) in enumerate(events)
                                    if (event, name) == ('ActivityExecStartEvent', 'complete'))
    starts = [(index, name) for index, (event, name, owner) in enumerate(events)
              if owner == instance and event == 'ActivityExecStartEvent' and name == 'finalize']
    ends = [(index, name) for index, (event, name, owner) in enumerate(events)
            if owner == instance and event == 'ActivityExecEndEvent' and name == 'finalize']
    assert len(starts) == len(ends) == 3, events
    branch_ends = [index for index, (event, name, owner) in enumerate(events)
                   if owner == instance and event == 'ActivityExecEndEvent' and name in ('west', 'east')]
    assert len(branch_ends) == 2 and max(branch_ends) < starts[0][0], events
    assert starts[0][0] < ends[0][0] < starts[1][0] < ends[1][0] < starts[2][0] < ends[2][0] < complete_index, events
    assert traffic.empty()
    print('PASS: Apache ODE executes sequential BPMN Multi-Instance three times in counter order')



def verify_parallel_multi_instance_case(endpoint, management, traffic, log):
    payload = SAMPLE
    body = f'<m:Order xmlns:m="{CONTRACT}">{escape(payload)}</m:Order>'
    with soap(endpoint, body, 'urn:raftdb:bpel:submit') as accepted:
        assert accepted.status in (200, 202)
    expected = ['urn:raftdb:bpel:sendWest', 'urn:raftdb:bpel:sendEast']
    expected.extend(['urn:raftdb:bpel:sendLoop'] * 3)
    expected.append('urn:raftdb:bpel:finish')
    received = [traffic.get(timeout=15) for _ in expected]
    assert sorted(entry[1] for entry in received) == sorted(expected), received
    assert all(entry[0] == '/audit' and entry[2] == f'{{{CONTRACT}}}Order' and entry[3] == payload
               for entry in received), received
    wait_until(lambda: instance_states(management) == ['COMPLETED'])
    assert traffic.loop_metrics['max_inflight'] >= 2, traffic.loop_metrics
    events = activity_trace(log)
    complete_index, instance = next((index, owner) for index, (event, name, owner) in enumerate(events)
                                    if (event, name) == ('ActivityExecStartEvent', 'complete'))
    starts = [(index, name) for index, (event, name, owner) in enumerate(events)
              if owner == instance and event == 'ActivityExecStartEvent' and name == 'finalize']
    ends = [(index, name) for index, (event, name, owner) in enumerate(events)
            if owner == instance and event == 'ActivityExecEndEvent' and name == 'finalize']
    assert len(starts) == len(ends) == 3, events
    assert all(index < complete_index for index, _ in ends), events
    assert traffic.empty()
    print('PASS: Apache ODE overlaps three parallel BPMN Multi-Instance sends and takes the outgoing path once')


def verify_multi_instance_completion_case(endpoint, management, traffic, log):
    payload = SAMPLE
    body = f'<m:Order xmlns:m="{CONTRACT}">{escape(payload)}</m:Order>'
    with soap(endpoint, body, 'urn:raftdb:bpel:submit') as accepted:
        assert accepted.status in (200, 202)
    expected = ['urn:raftdb:bpel:sendWest', 'urn:raftdb:bpel:sendEast']
    expected.extend(['urn:raftdb:bpel:sendLoop'] * 2)
    expected.append('urn:raftdb:bpel:finish')
    received = [traffic.get(timeout=15) for _ in expected]
    deadline = time.monotonic() + 30
    states = instance_states(management)
    while states != ['COMPLETED'] and time.monotonic() < deadline:
        time.sleep(0.1)
        states = instance_states(management)
    if states != ['COMPLETED']:
        endpoint_file = log.parent / 'tomcat' / 'webapps' / 'ode' / 'WEB-INF' / 'processes' / 'intake' / 'audit.axis2'
        endpoint_config = endpoint_file.read_text(encoding='utf-8', errors='replace') if endpoint_file.is_file() else '<missing>'
        raise AssertionError(
            f'ODE completion-condition instance states={states}; callbacks={received}; '
            f'activity trace={activity_trace(log)}; audit endpoint={endpoint_config}')
    assert sorted(entry[1] for entry in received) == sorted(expected), received
    assert all(entry[0] == '/audit' and entry[2] == f'{{{CONTRACT}}}Order' and entry[3] == payload
               for entry in received), received
    events = activity_trace(log)
    complete_index, instance = next((index, owner) for index, (event, name, owner) in enumerate(events)
                                    if (event, name) == ('ActivityExecStartEvent', 'complete'))
    starts = [(index, name) for index, (event, name, owner) in enumerate(events)
              if owner == instance and event == 'ActivityExecStartEvent' and name == 'finalize']
    ends = [(index, name) for index, (event, name, owner) in enumerate(events)
            if owner == instance and event == 'ActivityExecEndEvent' and name == 'finalize']
    assert len(starts) == len(ends) == 2, events
    branch_ends = [index for index, (event, name, owner) in enumerate(events)
                   if owner == instance and event == 'ActivityExecEndEvent' and name in ('west', 'east')]
    assert len(branch_ends) == 2 and max(branch_ends) < starts[0][0], events
    assert starts[0][0] < ends[0][0] < starts[1][0] < ends[1][0] < complete_index, events
    assert traffic.empty()
    print('PASS: Apache ODE stops sequential BPMN Multi-Instance after two of three completed branches')



def verify_post_test_loop_case(endpoint, management, traffic, log):
    inputs = [('no loop', 1), (SAMPLE, 2)]
    for completed_instances, (payload, expected_loops) in enumerate(inputs, 1):
        body = f'<m:Order xmlns:m="{CONTRACT}">{escape(payload)}</m:Order>'
        with soap(endpoint, body, 'urn:raftdb:bpel:submit') as accepted:
            assert accepted.status in (200, 202)
        expected = ['urn:raftdb:bpel:sendWest', 'urn:raftdb:bpel:sendEast']
        expected.extend(['urn:raftdb:bpel:sendLoop'] * expected_loops)
        expected.append('urn:raftdb:bpel:finish')
        received = [traffic.get(timeout=15) for _ in expected]
        assert sorted(entry[1] for entry in received) == sorted(expected), received
        assert all(entry[0] == '/audit' and entry[2] == f'{{{CONTRACT}}}Order' and entry[3] == payload
                   for entry in received), received
        wait_until(lambda: instance_states(management).count('COMPLETED') == completed_instances)
        assert traffic.empty()

    events = activity_trace(log)
    completed = [(index, owner) for index, (event, name, owner) in enumerate(events)
                 if (event, name) == ('ActivityExecStartEvent', 'complete')]
    assert len(completed) == 2, events
    by_instance = {}
    for index, (event, name, owner) in enumerate(events):
        if name == 'finalize' and event in ('ActivityExecStartEvent', 'ActivityExecEndEvent'):
            by_instance.setdefault(owner, {'starts': [], 'ends': []})[
                'starts' if event == 'ActivityExecStartEvent' else 'ends'].append(index)
    assert sorted(len(item['starts']) for item in by_instance.values()) == [1, 2], events
    assert {owner for _, owner in completed} == set(by_instance), events
    for completion_index, owner in completed:
        item = by_instance[owner]
        assert len(item['starts']) == len(item['ends'])
        assert item['starts'][0] < item['ends'][-1] < completion_index, events
        branch_ends = [index for index, (event, name, event_owner) in enumerate(events)
                       if event_owner == owner and event == 'ActivityExecEndEvent' and name in ('west', 'east')]
        assert len(branch_ends) == 2 and max(branch_ends) < item['starts'][0], events
    print('PASS: Apache ODE executes post-test once for a false condition and stops a true condition at loopMaximum=2')

def verify_ode(archive, catalina, fixture, artifact, work, cases, final_delay=0, service=False, bindings=None, scenario=None, contract_local=False):
    assert sha256(archive.read_bytes()).hexdigest() == ODE_SHA256
    base = work / 'tomcat'
    base.mkdir(parents=True)
    shutil.copytree(catalina / 'conf', base / 'conf')
    for folder in ('logs', 'temp', 'work'):
        (base / folder).mkdir()
    ode = base / 'webapps' / 'ode'
    ode.mkdir(parents=True)
    with ZipFile(archive) as package:
        if 'WEB-INF/web.xml' in package.namelist():
            package.extractall(ode)
        else:
            with ZipFile(io.BytesIO(package.read('apache-ode-war-1.3.8/ode.war'))) as runtime:
                runtime.extractall(ode)
    with (ode / 'WEB-INF' / 'conf' / 'ode-axis2.properties').open('a', encoding='utf-8') as config:
        config.write('\node-axis2.event.listeners=org.apache.ode.bpel.common.evt.DebugBpelEventListener\n'
                     'debugeventlistener.dumpToStdOut=true\n')
    process = ode / 'WEB-INF' / 'processes' / 'intake'
    process.mkdir(parents=True, exist_ok=True)
    contract = (artifact.parent if service or bindings or contract_local else fixture) / 'contract.wsdl'
    for artifact_file in (artifact, contract, fixture / 'deploy.xml'):
        shutil.copyfile(artifact_file, process / artifact_file.name)
    if bindings:
        shutil.copyfile(bindings, process / bindings.name)

    traffic = queue.Queue()
    audit_path = f'/audit/{uuid.uuid4().hex}'

    traffic.loop_metrics = {'inflight': 0, 'max_inflight': 0, 'lock': threading.Lock()}

    class Audit(BaseHTTPRequestHandler):
        def do_POST(self):
            if self.path != audit_path:
                self.send_error(404)
                return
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
            payload, = list(envelope.find(f'{{{SOAP}}}Body'))
            action = self.headers.get('SOAPAction', '').strip('"')
            content = tuple((child.tag, child.text) for child in payload) if bindings else payload.text
            parallel_instance = action == 'urn:raftdb:bpel:sendLoop'
            if parallel_instance:
                with traffic.loop_metrics['lock']:
                    traffic.loop_metrics['inflight'] += 1
                    traffic.loop_metrics['max_inflight'] = max(
                        traffic.loop_metrics['max_inflight'], traffic.loop_metrics['inflight'])
                time.sleep(0.25)
            traffic.put(('/audit', action, payload.tag, content, time.monotonic()))
            output = b''
            if service and action == 'urn:raftdb:bpel:enrich':
                output = (f'<s:Envelope xmlns:s="{SOAP}"><s:Body><m:EnrichedOrder xmlns:m="{CONTRACT}">'
                          f'{escape("enriched " + payload.text)}</m:EnrichedOrder></s:Body></s:Envelope>').encode()
            self.send_response(200 if output else 202)
            if output:
                self.send_header('Content-Type', 'text/xml; charset=utf-8')
            self.send_header('Content-Length', str(len(output)))
            self.end_headers()
            if output:
                self.wfile.write(output)
            if parallel_instance:
                with traffic.loop_metrics['lock']:
                    traffic.loop_metrics['inflight'] -= 1

        def log_message(self, *_):
            pass

    audit = ThreadingHTTPServer(('127.0.0.1', 0), Audit)
    audit_port = audit.server_address[1]
    deployed_contract = process / contract.name
    contract_text = deployed_contract.read_text(encoding='utf-8')
    old_address = 'http://127.0.0.1:8081/audit'
    if contract_text.count(old_address) != 1:
        raise AssertionError(f'Expected one audit endpoint in {deployed_contract}')
    deployed_contract.write_text(
        contract_text.replace(old_address, f'http://127.0.0.1:{audit_port}{audit_path}'),
        encoding='utf-8')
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
            management = 'http://127.0.0.1:8080/ode/processes/InstanceManagement'
            if scenario:
                scenario(endpoint, management, traffic, log_path)
                return
            if bindings:
                verify_correlated_cases(endpoint, management, traffic, log_path)
                return

            for count, (payload, operations, branches) in enumerate(cases, 1):
                body = f'<m:Order xmlns:m="{CONTRACT}">{escape(payload)}</m:Order>'
                submitted_at = time.monotonic()
                with soap(endpoint, body, 'urn:raftdb:bpel:submit') as accepted:
                    assert accepted.status in (200, 202)
                trace = [traffic.get(timeout=15) for _ in operations]
                # A one-way dispatch can reach the receiving server out of activity order.
                assert sorted(entry[1] for entry in trace) == sorted('urn:raftdb:bpel:' + entry for entry in operations), trace
                for path, action, tag, received, arrived in trace:
                    final = action == 'urn:raftdb:bpel:finish'
                    enriched = service and final
                    assert path == '/audit' and tag == f'{{{CONTRACT}}}' + ('EnrichedOrder' if enriched else 'Order'), trace
                    assert received == ('enriched ' + payload if enriched else payload), trace
                    assert not final or arrived - submitted_at >= final_delay, trace
                wait_until(lambda: instance_states(management) == ['COMPLETED'] * count)
                activity_events = activity_trace(log_path)
                starts = [index for index, (event, name, _) in enumerate(activity_events)
                          if (event, name) == ('ActivityExecStartEvent', 'complete')]
                assert len(starts) == count, activity_events
                instance = activity_events[starts[-1]][2]
                ends = [(index, name) for index, (event, name, owner) in enumerate(activity_events)
                        if event == 'ActivityExecEndEvent' and owner == instance and name in
                        ('west', 'central', 'east', 'durationTimer', 'deadlineTimer', 'cycleTimer', 'enrich')]
                assert sorted(name for _, name in ends) == sorted(branches), activity_events
                assert all(index < starts[-1] for index, _ in ends), activity_events
                if work.name == 'exclusive-routing':
                    # The ODE process log, unlike threaded HTTP receiver arrival times, records
                    # the selected BPMN branch completing before the common-path invoke starts.
                    assert len(ends) == 1 and ends[0][1] == branches[0], activity_events
                    assert ends[0][0] < starts[-1], activity_events
                if final_delay:
                    timer_names = {'durationTimer', 'deadlineTimer', 'cycleTimer'}
                    expected_timers = [name for name in branches if name in timer_names]
                    assert [name for _, name in ends if name in timer_names] == expected_timers, activity_events
                assert traffic.empty()
            print(f'PASS: Apache ODE completed {len(cases)} {work.name} case(s) with exact SOAP payloads and activity traces')
        except Exception:
            print(log_path.read_text(encoding='utf-8', errors='replace')[-16000:])
            if artifact.is_file():
                print(f'BPEL artifact under test: {artifact}')
                print(artifact.read_text(encoding='utf-8', errors='replace'))
            endpoint_file = process / 'audit.axis2'
            if endpoint_file.is_file():
                print(f'ODE resolved audit endpoint configuration: {endpoint_file}')
                print(endpoint_file.read_text(encoding='utf-8', errors='replace'))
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
    parser.add_argument('--varprop-schema', type=Path)
    parser.add_argument('--wsdl-schema', type=Path)
    parser.add_argument('--xml-schema', type=Path)
    parser.add_argument('--bpmn-schema', type=Path)
    parser.add_argument('--ode', type=Path)
    parser.add_argument('--catalina-home', type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix='raftdb-bpel-') as scratch:
        work = Path(scratch)
        output = check_structure(args.mapper, args.fixture, work)
        exclusive_source, exclusive_output = check_exclusive(args.mapper, args.fixture, work)
        inclusive_source, inclusive_output = check_inclusive(args.mapper, exclusive_source, args.fixture, work)
        standard_loop_source, standard_loop_output, post_loop_source, post_loop_output = check_standard_loop(args.mapper, args.fixture, work)
        (multi_instance_source, multi_instance_output, multi_completion_source, multi_completion_output,
         parallel_instance_source, parallel_instance_output) = check_multi_instance(args.mapper, standard_loop_source, work)
        timer_source, timer_output = check_timers(args.mapper, args.fixture, work)
        cycle_source, cycle_output = check_timecycle(args.mapper, args.fixture, work)
        service_source, service_output = check_service(args.mapper, args.fixture, work)
        message_end_source, message_end_output = check_message_end(args.mapper, args.fixture, work)
        throw_source, throw_output = check_intermediate_message_throw(args.mapper, args.fixture, work)
        error_end_source, error_end_output = check_error_end(args.mapper, args.fixture, work)
        error_throw_source, error_throw_output = check_intermediate_error_throw(args.mapper, args.fixture, work)
        typed_error_throw_source, typed_error_throw_output = check_typed_intermediate_error_throw(args.mapper, error_throw_source, args.fixture, work)
        typed_error_source, typed_error_output = check_typed_error_end(args.mapper, error_end_source, args.fixture, work)
        fault_observer_output = fault_observer(typed_error_output, work) if args.schema or args.ode else None
        typed_error_throw_observer_output = fault_observer(typed_error_throw_output, work, 'typed-intermediate-error-observer') if args.schema or args.ode else None
        terminate_source, sole_terminate_source, terminate_output = check_terminate_end(args.mapper, args.fixture, work)
        correlated_fixture = args.fixture / 'correlated'
        correlated_output, bindings = check_correlation(args.mapper, correlated_fixture, work)
        receive_source = check_receive_task(args.mapper, correlated_fixture, work, correlated_output, bindings)
        multiple_message_source, multiple_message_output, multiple_message_bindings = check_multiple_message_pick(
            args.mapper, correlated_fixture, work)
        multi_message_timer_source, multi_message_timer_output, multi_message_timer_bindings = check_multi_message_timer_pick(
            args.mapper, multiple_message_source, work)
        event_source, event_output, event_bindings, second_timer_source, second_timer_output, second_timer_bindings, timer_only_source, timer_only_output = check_event_pick(args.mapper, correlated_fixture, work, bindings)
        if args.bpmn_schema:
            validate_schema(args.fixture / 'intake.bpmn', args.bpmn_schema)
            validate_schema(exclusive_source, args.bpmn_schema)
            validate_schema(inclusive_source, args.bpmn_schema)
            validate_schema(standard_loop_source, args.bpmn_schema)
            validate_schema(post_loop_source, args.bpmn_schema)
            validate_schema(multi_instance_source, args.bpmn_schema)
            validate_schema(multi_completion_source, args.bpmn_schema)
            validate_schema(parallel_instance_source, args.bpmn_schema)
            validate_schema(timer_source, args.bpmn_schema)
            validate_schema(cycle_source, args.bpmn_schema)
            validate_schema(service_source, args.bpmn_schema)
            validate_schema(message_end_source, args.bpmn_schema)
            validate_schema(throw_source, args.bpmn_schema)
            validate_schema(error_end_source, args.bpmn_schema)
            validate_schema(error_throw_source, args.bpmn_schema)
            validate_schema(typed_error_throw_source, args.bpmn_schema)
            validate_schema(typed_error_source, args.bpmn_schema)
            validate_schema(terminate_source, args.bpmn_schema)
            validate_schema(sole_terminate_source, args.bpmn_schema)
            validate_schema(correlated_fixture / 'intake.bpmn', args.bpmn_schema)
            validate_schema(receive_source, args.bpmn_schema)
            validate_schema(multiple_message_source, args.bpmn_schema)
            validate_schema(multi_message_timer_source, args.bpmn_schema)
            validate_schema(event_source, args.bpmn_schema)
            validate_schema(second_timer_source, args.bpmn_schema)
            validate_schema(timer_only_source, args.bpmn_schema)
            print('PASS: all source fixtures conform to the BPMN XML schema')
        if args.schema:
            assert args.xml_schema
            local = local_schema(args.schema, XSD_SHA256, args.xml_schema, work)
            validate_schema(output, local)
            validate_schema(exclusive_output, local)
            validate_schema(inclusive_output, local)
            validate_schema(standard_loop_output, local)
            validate_schema(post_loop_output, local)
            validate_schema(multi_instance_output, local)
            validate_schema(multi_completion_output, local)
            validate_schema(parallel_instance_output, local)
            validate_schema(timer_output, local)
            validate_schema(cycle_output, local)
            validate_schema(service_output, local)
            validate_schema(message_end_output, local)
            validate_schema(throw_output, local)
            validate_schema(error_end_output, local)
            validate_schema(error_throw_output, local)
            validate_schema(typed_error_throw_output, local)
            validate_schema(typed_error_throw_observer_output, local)
            validate_schema(typed_error_output, local)
            validate_schema(fault_observer_output, local)
            validate_schema(terminate_output, local)
            validate_schema(correlated_output, local)
            validate_schema(multiple_message_output, local)
            validate_schema(multi_message_timer_output, local)
            validate_schema(event_output, local)
            validate_schema(second_timer_output, local)
            validate_schema(timer_only_output, local)
            print('PASS: all generated artifacts conform to the OASIS WS-BPEL 2.0 executable schema')
        if args.varprop_schema:
            assert args.xml_schema
            properties = local_schema(args.varprop_schema, VARPROP_SHA256, args.xml_schema, work)
            validate_varprops(bindings, properties, work)
            validate_varprops(multiple_message_bindings, properties, work)
            validate_varprops(multi_message_timer_bindings, properties, work)
            validate_varprops(event_bindings, properties, work)
            validate_varprops(second_timer_bindings, properties, work)
            print('PASS: generated WSDL properties and aliases conform to the OASIS variable-properties schema')
        if args.wsdl_schema:
            assert sha256(args.wsdl_schema.read_bytes()).hexdigest() == WSDL_SCHEMA_SHA256
            validate_schema(typed_error_source.with_name('contract.wsdl'), args.wsdl_schema)
            validate_schema(typed_error_throw_source.with_name('contract.wsdl'), args.wsdl_schema)
            validate_schema(multiple_message_source.with_name('contract.wsdl'), args.wsdl_schema)
            validate_schema(multiple_message_bindings, args.wsdl_schema)
            validate_schema(multi_message_timer_source.with_name('contract.wsdl'), args.wsdl_schema)
            validate_schema(multi_message_timer_bindings, args.wsdl_schema)
            print('PASS: typed fault, multiple-message and mixed timer fixtures conform to the WSDL 1.1 schema')
        if args.ode:
            assert args.catalina_home
            verify_ode(args.ode, args.catalina_home, args.fixture, terminate_output, work / 'terminal-exit', [], scenario=verify_terminate_case)
            verify_ode(args.ode, args.catalina_home, args.fixture, error_end_output, work / 'terminal-error', [], scenario=verify_error_case)
            verify_ode(args.ode, args.catalina_home, args.fixture, error_throw_output, work / 'intermediate-error-throw', [],
                       scenario=lambda *case: verify_error_case(*case, throw_activity='raiseFault'))
            verify_ode(args.ode, args.catalina_home, args.fixture, typed_error_throw_observer_output,
                       work / 'observed-intermediate-error-throw', [],
                       scenario=lambda *case: verify_error_case(*case, observe_payload=True, throw_activity='raiseFault'))
            verify_ode(args.ode, args.catalina_home, args.fixture, typed_error_output, work / 'typed-terminal-error', [],
                       scenario=verify_error_case)
            verify_ode(args.ode, args.catalina_home, args.fixture, fault_observer_output, work / 'observed-terminal-error', [],
                       scenario=lambda *case: verify_error_case(*case, observe_payload=True))
            verify_ode(args.ode, args.catalina_home, args.fixture, standard_loop_output, work / 'standard-loop', [],
                       scenario=verify_standard_loop_case, contract_local=True)
            verify_ode(args.ode, args.catalina_home, args.fixture, post_loop_output, work / 'post-test-standard-loop', [],
                       scenario=verify_post_test_loop_case, contract_local=True)
            verify_ode(args.ode, args.catalina_home, args.fixture, multi_instance_output, work / 'sequential-multi-instance', [],
                       scenario=verify_multi_instance_case, contract_local=True)
            verify_ode(args.ode, args.catalina_home, args.fixture, multi_completion_output, work / 'sequential-multi-instance-completion', [],
                       scenario=verify_multi_instance_completion_case, contract_local=True)
            verify_ode(args.ode, args.catalina_home, args.fixture, parallel_instance_output, work / 'parallel-multi-instance', [],
                       scenario=verify_parallel_multi_instance_case, contract_local=True)
            verify_ode(args.ode, args.catalina_home, args.fixture, output, work / 'parallel', [
                (SAMPLE, ['sendWest', 'sendEast', 'finish'], ['west', 'east']),
            ])
            verify_ode(args.ode, args.catalina_home, args.fixture, exclusive_output, work / 'exclusive-routing', [
                (SAMPLE, ['sendWest', 'finish'], ['west']),
                ('central', ['finish'], ['central']),
                ('fallback', ['sendEast', 'finish'], ['east']),
            ])
            verify_ode(args.ode, args.catalina_home, args.fixture, inclusive_output, work / 'inclusive-routing', [],
                       scenario=verify_inclusive_case)
            verify_ode(args.ode, args.catalina_home, args.fixture, timer_output, work / 'one-shot-timers', [
                (SAMPLE, ['sendWest', 'sendEast', 'finish'], ['west', 'east', 'durationTimer', 'deadlineTimer']),
            ], final_delay=0.95)
            verify_ode(args.ode, args.catalina_home, args.fixture, cycle_output, work / 'single-cycle-timer', [
                (SAMPLE, ['sendWest', 'sendEast', 'finish'], ['west', 'east', 'cycleTimer']),
            ], final_delay=0.95)
            verify_ode(args.ode, args.catalina_home, args.fixture, service_output, work / 'request-response', [
                (SAMPLE, ['sendWest', 'sendEast', 'enrich', 'finish'], ['west', 'east', 'enrich']),
            ], service=True)
            verify_ode(args.ode, args.catalina_home, args.fixture, message_end_output, work / 'terminal-message', [
                (SAMPLE, ['sendWest', 'sendEast', 'finish'], ['west', 'east']),
            ])
            verify_ode(args.ode, args.catalina_home, args.fixture, throw_output, work / 'intermediate-message-throw', [
                (SAMPLE, ['sendWest', 'sendEast', 'finish'], ['west', 'east']),
            ])
            verify_ode(args.ode, args.catalina_home, args.fixture, correlated_output, work / 'correlated-receive', [],
                       bindings=bindings, scenario=verify_correlated_cases)
            verify_ode(args.ode, args.catalina_home, args.fixture, multiple_message_output, work / 'event-pick-multiple-message', [],
                       bindings=multiple_message_bindings, scenario=verify_multiple_message_pick)
            verify_ode(args.ode, args.catalina_home, args.fixture, multi_message_timer_output, work / 'event-pick-multiple-message-timer', [],
                       bindings=multi_message_timer_bindings, scenario=verify_multi_message_timer_pick)
            verify_ode(args.ode, args.catalina_home, args.fixture, event_output, work / 'event-pick-first-timer', [],
                       bindings=event_bindings, scenario=verify_event_pick)
            verify_ode(args.ode, args.catalina_home, args.fixture, second_timer_output, work / 'event-pick-second-timer', [],
                       bindings=second_timer_bindings,
                       scenario=lambda *case: verify_event_pick(*case, timeout_activity='expiredLater', timeout_floor=3.9))
            dated_source, dated_output, dated_bindings, deadline = check_dated_event_pick(
                args.mapper, event_source, work, args.bpmn_schema, args.schema, args.xml_schema)
            verify_ode(args.ode, args.catalina_home, args.fixture, dated_output, work / 'event-pick-absolute-date', [],
                       bindings=dated_bindings,
                       scenario=lambda *case: verify_dated_event_pick(*case, deadline=deadline))
            verify_ode(args.ode, args.catalina_home, args.fixture, timer_only_output, work / 'event-pick-timer-only', [],
                       scenario=verify_timer_only_pick, contract_local=True)


if __name__ == '__main__':
    main()
