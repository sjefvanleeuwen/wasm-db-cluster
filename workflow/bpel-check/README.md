# BPMN to WS-BPEL fixture verification

Run the portable mapping test from the repository root with CMake, Python 3 and the native libxml2 development package.

```sh
cmake -S workflow -B build/workflow -DWORKFLOW_LOCAL_SQLITE=OFF -DWORKFLOW_REPLICATED=OFF
cmake --build build/workflow --target workflow_bpmn_bpel
ctest --test-dir build/workflow --output-on-failure -R workflow_bpmn_bpel_mapping
```

For schema and execution evidence, run the command below in a Linux container with only loopback networking. It uses Python's standard library, the local libxml2 shared library, Apache Tomcat 9.0.124 and Java 8. Provision the local inputs before starting the container. `BPMN20.xsd` needs the companion schemas from the same OMG release in its directory. The runner checks SHA-256 for the OASIS, W3C and WSDL schemas and the Apache ODE 1.3.8 WAR. [OMG machine-readable schemas](https://www.omg.org/spec/BPMN/machine-readable) · [OASIS executable schema](https://docs.oasis-open.org/wsbpel/2.0/OS/process/executable/ws-bpel_executable.xsd) · [OASIS variable-properties schema](https://docs.oasis-open.org/wsbpel/2.0/OS/varprop/ws-bpel_varprop.xsd) · [W3C XML namespace schema](https://www.w3.org/2001/xml.xsd) · [WSDL 1.1 schema](https://schemas.xmlsoap.org/wsdl/2003-02-11.xsd) · [Apache ODE Axis2 WAR 1.3.8 on Maven Central](https://repo.maven.apache.org/maven2/org/apache/ode/ode-axis2-war/1.3.8/ode-axis2-war-1.3.8.war)

```sh
python3 workflow/bpel-check/verify.py build/workflow/workflow_bpmn_bpel workflow/fixtures/bpel \
  --bpmn-schema /inputs/bpmn/BPMN20.xsd \
  --schema /inputs/ws-bpel_executable.xsd --xml-schema /inputs/xml.xsd \
  --varprop-schema /inputs/ws-bpel_varprop.xsd \
  --wsdl-schema /inputs/wsdl11.xsd \
  --ode /inputs/ode-axis2-war-1.3.8.war --catalina-home /usr/local/tomcat
```

The fixture uses isolated Tomcat and Derby storage in a temporary directory, with Tomcat on port 8080 and a per-run ephemeral loopback port for the SOAP receiver. The checked-in `deploy.xml` binds services only for the test runtime. The generated BPEL process and its WSDL remain independent of that descriptor format. [Apache ODE deployment](https://ode.apache.org/war-deployment.html) · [Apache ODE execution events](https://ode.apache.org/ode-execution-events.html)

The correlation fixture emits the process and a separate `correlation.wsdl`. Keep both beside `contract.wsdl` when deploying the process. The key maps `account` and `orderId` in the start payload to `customer` and `reference` in the notice payload. The test reorders responses across three active cases and verifies the completing instance ID and both payloads. [Correlation fixture](../fixtures/bpel/correlated/intake.bpmn)

The event-decision fixture uses the same WSDL with a Message Catch and a Timer Catch in a `pick`. The reference run sends a notice before one instance's deadline, lets the other instance time out, and posts a late notice after that instance has completed. It checks which branch runs, the exact outbound XML, and the common path after the merge. [Event-decision regression](verify.py)

The typed Error End fixture passes the received Order element to `throw` through the initialized Data Object. The reference run checks the fault name in Apache ODE's instance management API. A separate test artifact catches the typed fault, forwards its XML to the SOAP receiver, and rethrows it. The data-free fixture checks the same terminal fault without a payload. [Error End regression](verify.py) · [Apache ODE management API](https://ode.apache.org/management-api.html)


The BPEL mapper also exercises a bounded parallel Multi-Instance profile: an explicitly parallel abstract Task or one-way Send Task with literal cardinality 1–1,000. Its OASIS-schema-validated BPEL runs in Apache ODE. The loopback SOAP receiver delays each repeated invoke and asserts overlapping requests, all instance completions, and the single path after the join. Parallel completion conditions and data-item iteration remain unsupported.


The BPEL mapper includes a bounded inclusive-gateway profile. It emits a matched split/merge as a BPEL flow of conditional branches and evaluates the explicit default only when all other conditions are false. Branches may contain only abstract Tasks and one-way Send Tasks on single paths to the merge, so they cannot write data that would change another branch condition. Apache ODE verifies zero, one and multiple matching conditions, branch joins and single execution of the path after the merge. Other inclusive structures remain unsupported.
