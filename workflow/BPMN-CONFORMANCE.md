# BPMN conformance plan

The workflow branch targets **Complete BPMN Conformance** against OMG BPMN 2.0.2, the latest formal version listed by OMG on 10 December 2026. OMG defines four conformance classes. Each needs its own evidence on the release that makes the claim. The W8 steps below can start alongside the RaftDB ontology work. [OMG version history](https://www.omg.org/spec/BPMN/) · [Normative specification, clause 2](https://www.omg.org/spec/BPMN/2.0.2/PDF)

| OMG conformance class | Evidence on this branch today | Completion step |
|---|---|---|
| Process Modeling | Native and Chromium tests cover diagram editing, collaboration and conversation modeling, selected executable data mappings and local WSDL and schema references. The modeling matrix tracks the remaining elements, attributes and interchange evidence. | W8.6 |
| Process Execution | The standalone BPMN executor has native traces for all five gateway types within its current profile. Native Raft tests recover parallel joins, event races, duration timers, case-scoped correlation and interrupting and non-interrupting boundary events. | W8.8 |
| BPEL Process Execution | The native mapper covers Message Start and Message End, correlated receives, one-way Send Tasks, sequential request/response services, typed whole-message copies, structured sequence, parallel and exclusive routing, and one-shot intermediate timers. The remaining mappings and full Process Execution evidence are open. | W8.10 |
| Choreography Modeling | The editor authors standalone choreography tasks, sub-choreographies, calls and local collaboration diagrams with participant bands and mapped messages. Native draft validation and Chromium exchange cover the documented profile. | W8.9 |

The W1–W7 baseline exercised the native adapters and native XML importer. Chromium and Wasmer exercised the portable kernel and extensions. The approval fixture adds a native CLI regression for one document. It represents a request reaching a review task and ending on approval. The test compares the imported process ID, version, initial node, transitions and terminal node. The same document passed local validation against the five OMG schemas. [Baseline CI](https://github.com/sjefvanleeuwen/wasm-db-cluster/actions/runs/48235690719) · [Approval fixture](fixtures/approval.bpmn) · [CLI regression](bpmn_approval_test.cmake) · [OMG schema files](https://www.omg.org/spec/BPMN/machine-readable)

## Implementation steps

The Descriptive, Analytic and Common Executable subclasses are checkpoints within Process Modeling. Their tables in clause 2 specify different coverage. The execution track can start as soon as the document model can express its test cases.

| Step | Requires | Build | Acceptance check |
|---|---|---|---|
| W8.0 | W1–W7 baseline | Pin the specification, list the four open classes and add the first standard XML fixture. | Validate the approval document against the published XSDs. Run the existing importer through its CLI and compare the resulting graph. |
| W8.1 | W8.0 | Introduce a versioned BPMN document model with XML import and export. Resolve IDs, QNames and multi-file imports. Keep semantic references, extensions and diagram data across edits. Give draft import and executable deployment separate validation results. | Round-trip a multi-file fixture. Test optional and required extensions, an unresolved reference and an editable incomplete draft. Identify the element and reason when deployment cannot preserve its behavior. |
| W8.2 | W8.1 | Add diagram interchange and a standalone editor for the first supported elements. Bind shapes, labels, bounds, edges and waypoints to their semantic elements. | Import a reference diagram, edit a label and a route, then export. Open it in an independent tool. Check element references, geometry and rendered notation in both directions. |
| W8.3 | W8.2 | Implement the Descriptive modeling subclass, including its palette, attributes, connections and notation. | Map every entry in table 2.1 to an authoring and interchange test. Check a collaboration with pools and message flow. |
| W8.4 | W8.3 | Implement the additional Analytic modeling elements and attributes. | Cover table 2.2. Edit and exchange a model with a boundary event, a gateway and the required markers. Verify the markers and attachments survive. |
| W8.5 | W8.1, W8.2 | Implement Common Executable modeling, including its required attributes, XML Schema data types, WSDL service interfaces and XPath data access. | Cover tables 2.3 and 2.4. Resolve service and data references in an independently authored model, edit its mapping and reimport it in another tool. |
| W8.6 | W8.4, W8.5 | Finish full Process Modeling for processes, collaborations and conversations. Cover the remaining elements, attributes, connection rules, diagrams and model interchange required by the class. | Trace every mandatory requirement of this class to a test. Exchange representative models in both directions with another tool, including a conversation and a collaboration with multiple processes. |
| W8.7 | W8.1 | Build executable process loading, activity lifecycles, data mappings, conditions, gateway routing and token creation, synchronization and completion. | Check expected traces for default and conditional flows, parallel joins, inclusive joins and event-based and complex gateways. Test data outputs and the tokens active at each step. |
| W8.8 | W8.5, W8.7 | Complete Process Execution under clause 13. Cover subprocesses, calls, loops, multi-instance work, messages and correlation, timers, boundaries, errors, escalation, cancellation, compensation and transactions. Import the executable processes and supporting collaborations the class requires. | Compare observable events and state with clause-specific expectations. Exercise interrupting and non-interrupting paths and compensation order. Repeat representative in-flight cases across host restart and Raft leadership change. |
| W8.9 | W8.2 | Implement Choreography Modeling under clause 11, including global, call and sub-choreography, participant bands, messages and choreography inside a collaboration. | Author, render, export and reimport multi-participant interactions. Check initiating participants, sequence and message references, notation and the applicable constraints in an independent tool. |
| W8.10 | W8.8 | Implement the basic and extended BPMN to WS-BPEL 2.0 mappings in clause 14 for the applicable process patterns. Execute the mapped definitions. | Validate the generated BPEL. Run mapped models with an independent BPEL runtime and compare observable messages, ordering, completion, faults and compensation with the BPMN process. Record mapping scope for each case. |
| W8.11 | W8.6, W8.8, W8.9, W8.10 | Audit all four classes against one release. Publish the clause-by-clause results, target versions, interchange partners and reproducible test artifacts. | Every mandatory requirement has passing evidence on its claimed target. Rerun the release corpus and relevant BPMN Model Interchange Working Group examples. An unsupported, failed or unverified requirement keeps its class open. |

## W8.1 versioned BPMN documents

`workflow_model --inspect BPMN_FILE VERSION` loads a draft and reports known ID and QName references, draft diagnostics, and separate deployment diagnostics. Each issue includes the file, element type, element ID when available, and reason. A well-formed draft can be opened and exported with missing references. The two-argument `workflow_model BPMN_FILE VERSION` emits the compact graph only when the single entry process can be mapped to the existing execution profile.

```sh
workflow_model --inspect workflow/fixtures/document/order.bpmn orders-v1
workflow_model --set-name workflow/fixtures/document/order.bpmn orders-v2 edited-order order.bpmn reviewOrder "Review order"
workflow_model --set-reference workflow/fixtures/document/draft.bpmn draft-v2 repaired-draft draft.bpmn finish targetRef end
workflow_model repaired-draft/draft.bpmn draft-v2
```

`--export BPMN_FILE VERSION OUTPUT_DIR` copies the bundle without an edit. Each export writes to a new directory. Edit commands address elements by bundle-relative file and XML ID. `VERSION` is the caller's workflow version and becomes the compiled graph version. Assign a new version when opening a changed draft for deployment. BPMN files keep their standard XML and carry no added RaftDB version attribute.

The bundle follows local BPMN imports within the entry directory and retains their relative locations. IDREFs resolve within their file. Supported QName fields resolve through their namespace bindings against the entry or explicitly imported document visible from the reference. Export preserves the XML tree, including diagram and extension payloads, and writes UTF-8. Optional extension payloads survive edits. A declaration requiring an unsupported extension leaves the draft editable and blocks deployment. W8.5 covers references to XML Schema and WSDL.

The native `workflow_bpmn_documents` regression edits and reimports a two-file order review bundle, checks the call target and diagram links, preserves optional and required extension payloads, and repairs an incomplete draft into an executable graph. The original approval CLI regression still checks the exact graph. [Native regression](bpmn_document_tests.cpp) · [Document fixtures](fixtures/document)

## W8.2 diagram editor and interchange

The standalone browser editor loads the diagram's shapes and edges through their BPMN DI references. It supports label edits, shape and label bounds, and adding, removing or dragging intermediate edge waypoints. It exports standard BPMN XML and preserves the document structure, unsupported content, extensions and local import paths. [Editor usage and supported elements](editor/README.md)

The local Chromium test opens the OMG BPMN MIWG A.1.0 reference diagram in both the editor and bpmn-js. It edits a start-event label and its bounds, moves the source shape, and reroutes its outgoing sequence flow. bpmn-js reads and renders the edited XML with the same semantic references and updated coordinates. The editor then reopens XML exported by bpmn-js. A second browser test exercises directory import and export with W8.1's multiple documents and opaque extensions. [Chromium regression](editor/editor.test.cjs) · [MIWG reference attribution](editor/fixtures/README.md)

## W8.7 token execution

`workflow_bpmn_execute` loads a versioned BPMN document with one executable process, a None start, and one or more None end events. The CLI emits JSON Lines with lifecycle events, tokens parked on sequence flows, pending work, and scalar process data. Generic tasks advance automatically. User, manual, and unbound service tasks hold a token until the host completes their activation ID. An invalid completion leaves the marking and data intact.

```sh
cmake -S workflow -B build/workflow
cmake --build build/workflow
build/workflow/workflow_bpmn_execute workflow/fixtures/execution/routing.bpmn approval-v1 amount=125.5
```

In the example, use the activation number reported for `review` in the next input line, such as `complete 2 reviewScore=91`. Values accept booleans, finite numbers, and strings with the `s:` prefix. Quote an entire `NAME=s:TEXT` binding when it contains spaces. The routing example maps a process data object to an input port and a task output port to a second object. XPath 1.0 conditions can refer to scalar variables and data-object references by ID. The executor uses explicit scalar output values from the host.

For an in-process message or signal catch, send `trigger ACTIVATION REF` using the expected reference from the pending work. An event-based gateway arms its alternatives together and withdraws the other activations after the first matching trigger. The complex gateway accepts an XPath activation condition and exposes incoming token counts as variables named after their sequence flow IDs. Its outgoing expressions can use `$waitingForStart`. `complexWaitingForReset` lists the incoming flows consumed during activation while the gateway waits to reset.

| Requirement | Evidence |
|---|---|
| 13.4.1 parallel split and join | Both activities start. Completing either one leaves its token parked on the join's input until the other completes. |
| 13.4.2 exclusive choice, document order and default | Output scores drive the branch. A score matching two conditions takes the first. A score below both thresholds takes the default. |
| 13.4.3 inclusive split and join | All four combinations of branch conditions are checked. The join waits for the other branch if it has live work and proceeds if the other branch was skipped. |
| 13.4.4 in-process exclusive event choice | Signal and message catches both wait, either can win, and the losing activation is withdrawn. An unrelated or withdrawn trigger cannot route a token. |
| 13.4.5 complex activation and reset | A two-of-three gateway holds its first token and activates on its second. The third arrival resets it, evaluating phase-specific routing. A second token on an already consumed input survives reset. |

`workflow_bpmn_execution` checks internal token markings, activity lifecycle order, data mapping, and failed actions. The independent suite compares traces with bpmn-engine 26.0.6 through taken flows, external waits, I/O values and completion. A reference expression adapter evaluates the four fixture conditions. The native tests cover XPath and precise token markings. The execution fixtures also pass XML Schema validation with the BPMN schemas distributed by bpmn-moddle. [Native tests](bpmn_execution_tests.cpp) · [Trace comparison](execution-check/trace.test.js) · [bpmn-engine API](https://github.com/paed01/bpmn-engine/blob/master/docs/API.md) · [Schema source](https://github.com/bpmn-io/bpmn-moddle/tree/main/resources/bpmn/xsd)

```sh
cd workflow/execution-check
npm ci --ignore-scripts
WORKFLOW_EXECUTE_COMMAND='["../../build/workflow/workflow_bpmn_execute"]' npm test
```

The independent Complex Gateway check uses GoBPM commit `475a5553644bc0b87552b20dc4cb1cf015d35a9a` with Go 1.27.4. The comparison builds the two-of-three fixture through GoBPM's public API and observes its first parked token, its second-arrival route, and completion after the third arrival. The native XML trace covers reset-specific outputs and the repeated incoming token case. Run `go run -mod=readonly /path/to/raftdb/workflow/execution-check/complex-reference.go` from the pinned GoBPM checkout. [Independent threshold test](execution-check/complex-reference.go) · [GoBPM reference commit](https://github.com/dr-dobermann/gobpm/tree/475a5553644bc0b87552b20dc4cb1cf015d35a9a) · [BPMN tables 13.1–13.5](https://www.omg.org/spec/BPMN/2.0.2/PDF)

The execution profile reports an error for unsupported executable constructs such as typed mappings, transformations, and required extension semantics.

## W8.8 durable token state

A compiled `Program` is immutable. It can be opened from a BPMN file or compiled from stored XML text without reading local imports. Its fingerprint binds the execution format, workflow version, and UTF-8 source. Instances opened from the same program have separate state.

The versioned checkpoint carries active sequence-flow tokens, captured task inputs, pending activation IDs, event races, process data and complex gateway reset state. Reopening checks the program fingerprint and the validity of the stable marking. The native regression recreates the executor between activities, during an event race, and on both sides of complex gateway activation. [Program and checkpoint API](bpmn_execution.hpp) · [Restart tests](bpmn_execution_tests.cpp)

The CMake native workflow build accepts single-file token programs through the existing authenticated `workflowDraft`, `workflowPart`, and `workflowDeploy` commands. Generate an upload body with `workflow_bpmn_execute --package BPMN_FILE VERSION`. This package format is `raftdb-bpmn-token-bundle-v1`. Deployment compiles the source in the Raft apply transaction and pins the fingerprint to the tenant, definition, and version.

`workflowTokenStart` takes the definition, version, case instance, effective time, and initial scalar `values`. `workflowTokenComplete` advances the expected case revision and activation with output `values`. `workflowTokenTrigger` delivers a matching message or signal reference through `ref`. Each command uses the existing authenticated tenant and idempotency fields. The committed event and checkpoint share the same Raft transaction as the receipt. A fenced `workflowState` query reports pending work, parked tokens and the trace for the selected revision. The same build and BPMN runtime profile are required on all voters.

Intermediate duration timers accept literal ISO 8601 days, hours, minutes, and seconds with millisecond precision. The checkpoint stores the absolute `due` time calculated when the event becomes active. An authenticated scheduler submits `workflowTokenFire` with the activation, expected case revision, and `at` time. The committed fire checks both effective time and authoritative recorded time against the deadline. The winner of an event race withdraws the other waits and their deadlines. The independent trace suite checks both winners of a timer and signal race.

Case-scoped message correlation accepts a collaboration key and its process subscription. Each property can declare a scalar XML Schema type. The property retrieval and binding expressions address a single XPath variable in the incoming payload and current process data objects, respectively. `workflowTokenDeliver` matches all typed components against the authenticated case's current data before advancing its waiting receive activity. The caller supplies the case and expected revision. A direct activation trigger cannot deliver a correlated message. [BPMN 2.0.2 §8.4.2](https://www.omg.org/spec/BPMN/2.0.2/PDF#page=102)

Supported waiting tasks arm attached duration timers, messages and signals when an activity instance starts. Each wait reports its owning activation as `attachedTo`. A boundary event with `cancelActivity` omitted or enabled cancels that instance and its remaining waits before taking the exception flow. A non-interrupting event starts its outgoing paths while the activity continues. A literal duration fires once per activity activation. A non-interrupting message or signal can be triggered again using the new listening activation. Normal completion withdraws the listeners while already-started handler paths continue. [BPMN 2.0.2 §§10.5.4 and 13.5.3](https://www.omg.org/spec/BPMN/2.0.2/PDF)

An ordinary Receive Task can race its incoming message against an attached deadline. The journal and independent engine checks exercise both outcomes. Publication rejects a boundary attached to a Receive Task used as an event-based gateway alternative. [BPMN 2.0.2 §10.6.6](https://www.omg.org/spec/BPMN/2.0.2/PDF#page=326)

The three-voter HTTPS test compacts with a parked join token, a boundary timer already fired, and other timed and correlated waits still active. A lagging voter installs the snapshot before leadership moves. The test verifies the original receipts and activation IDs, fires an interrupting timer, handles a matching cancellation message, and completes a separate activity along its normal path. It checks both early-fire coordinates and rejects stale or wrong-type correlation values. [Native Raft journal regression](token_journal_tests.py)

bpmn-engine 26.0.6 independently checks the taken flows, waits and completion for a non-interrupting reminder, an interrupting deadline with an active handler, an interrupting message and normal completion. The boundary fixtures pass the BPMN XML schemas distributed with bpmn-moddle 10.4.0. [Independent traces](execution-check/trace.test.js) · [Schema source](https://github.com/bpmn-io/bpmn-moddle/tree/main/resources/bpmn/xsd)

Timer discovery across cases, recurring timers, cross-case message routing by correlation key, signal broadcast, event-based instantiation, subprocess scopes, other boundary triggers, BPMN error handling and compensation remain open for the full execution class.

## W8.9 choreography modeling

The standalone editor authors two-participant choreography tasks, initiating and return messages, participant bands, loop markers, and sequence flows within the choreography. The editor authors expanded and collapsed sub-choreographies with scoped participant rosters and nested activities. Calls can reference reusable tasks and full choreographies by ID or QName and map the callee's participants to the caller's participants. A combined collaboration diagram includes pools and choreography activities and maps their participants and message flows. The native document model resolves the semantic and DI references and checks the mappings, exchanges, band roles and direct sequencing rule. Chromium exchanges standalone forms with chor-js 0.7.1. Combined XML and DI pass separate schema and bpmn-moddle checks. [Choreography modeling evidence](editor/MODELING-COVERAGE.md#w89-choreography-modeling)

## W8.10 WS-BPEL mapping

`workflow_bpmn_bpel BPMN_FILE` emits one WS-BPEL 2.0 executable process to standard output. For a correlated process, supply `--bindings CORRELATION.wsdl` to write the generated variable-properties companion to a new file beside the process output. Keep the WSDL 1.1 documents at their declared relative import locations. The mapper preserves the standard input XML. An unsupported construct produces a diagnostic with the BPMN element ID when available.

| Mapping | Current scope |
|---|---|
| 14.2.1 process and partner links | One executable process in a collaboration. Resolve the participant and BPMN interface to a WSDL port type, operation and partner-link role from direct local WSDL 1.1 imports. The start uses `myRole`; outbound messages use the addressed participant's `partnerRole`. Deployment endpoints come from the reference engine's deployment descriptor. |
| 14.2.2 tasks and 14.2.3 events | Message Start becomes an instantiating `receive`. A one-way Send Task becomes `invoke`. The sole Message End uses explicit message and operation references, an addressed participant, and a typed whole-message input to emit the final one-way `invoke`. A sequential Service Task uses distinct typed request and response variables. An abstract task and a None End become `empty`. A timer catch in normal flow uses `wait` with `for` for a literal day/time duration or `until` for a timezone-qualified absolute timestamp. |
| 8.4.2 and 14.2.2 key-based correlation | One local two-party Conversation binds the start and one sequential Message Catch or non-instantiating Receive Task. One key has up to eight XML Schema string properties. Each property names one required, non-null XML child in each message's single document-style part, with separate paths for the two message types. The generated WSDL defines properties and message-specific aliases. The BPEL start initializes the set and the subsequent receive requires that set on an existing instance. |
| 14.2.4 structured flow | Unconditional paths become `sequence`. A matched Parallel split and merge becomes `flow`. A matched data-based Exclusive split and merge with an explicit default uses `if`, `elseif` and `else`. Conditional branches are evaluated in source sequence-flow order. Both gateway types require each branch to enter the matched merge without leaving or sharing another branch. |
| 14.2.5 data | Each message has a single document-style WSDL part. A typed whole-message data association copies it between the message and a process data object, including both directions for a Service Task. A data-object reference resolves to its original object. The XPath 1.0 decision profile rewrites `getDataObject('name')` to the initialized BPEL variable for equality or inequality with one string literal. |

Coverage remains open for branch-local service results, multipart messages, in-process service replies, additional start, catch and end patterns, recurring and boundary timers, event handlers, fault and compensation scopes, transactions, subprocesses, broader XPath expressions, inclusive routing, loops, context-based and broader conversation correlation, extended mappings and full Process Execution. [OMG §14](https://www.omg.org/spec/BPMN/2.0.2/PDF#page=475) · [OASIS WS-BPEL 2.0 executable process standard](https://docs.oasis-open.org/wsbpel/2.0/OS/wsbpel-v2.0-OS.html)

The `workflow_bpmn_bpel_mapping` CTest checks deterministic output, exact data bindings, matched splits and merges, ordered conditions, valid timer literals, and refusal diagnostics for invalid imports, references and flow nodes. An optional Linux reference run validates the original XML against the BPMN XSD and the generated XML against the OASIS executable XSD. Apache ODE 1.3.8 deploys the generated artifacts, receives SOAP requests and reports completed instances. Its activity traces check parallel joining, exclusive first-match and default selection, and resumption after a one-second duration and an already-past deadline in sequence. An independent SOAP receiver checks the original request payloads and confirms that the sequential service response and the Message End notification deliver their expected typed XML payloads. [Mapper fixture](fixtures/bpel/intake.bpmn) · [Reference runner and inputs](bpel-check/README.md)

The correlation fixture checks a two-property set and four typed aliases against the OASIS variable-properties schema. The reference run starts three instances with overlapping key components and sends follow-ups in reverse order. For each match, it compares the completing engine instance ID and both the original and follow-up XML documents. A second schema-valid BPMN fixture uses a Receive Task and generates identical BPEL and WSDL bytes. [Correlated BPMN fixture](fixtures/bpel/correlated/intake.bpmn) · [WSDL contract](fixtures/bpel/correlated/contract.wsdl)

## Evidence and integration

The Process Modeling coverage matrix tracks the first Descriptive authoring release and its remaining requirements. It also tracks the Analytic, Common Executable and full class checkpoints. [Modeling coverage](editor/MODELING-COVERAGE.md)

For each requirement record the specification clause, class, applicable modeling subclass, implementation, fixture, expected result and tested target. Keep XML validation, edited diagram interchange and execution traces as separate results. Track optional features explicitly. Before a release, check OMG's formal version index and publish the version matched by the evidence. A new formal revision gets its own coverage comparison. [OMG normative artifacts](https://www.omg.org/spec/BPMN/2.0.2/) · [BPMN Model Interchange Working Group examples](https://github.com/bpmn-miwg/bpmn-miwg-test-suite)

The RaftDB integration can start with the existing kernel. Phase 6 binds process tasks to versioned ontology terms and authorized operations, connects the designer to the catalog, and checks the four-class result on the integrated product. Standard models must retain their behavior when these optional product bindings are absent. DMN has its own OMG specification. The current decision table supports a limited profile. Any broader DMN or FEEL claim needs its own version, coverage and execution tests. [Workflow implementation](README.md) · [OMG DMN](https://www.omg.org/spec/DMN/)
