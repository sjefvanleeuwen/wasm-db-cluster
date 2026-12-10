# BPMN Process Modeling coverage

The target is OMG BPMN 2.0.2. The Descriptive, Analytic, and Common Executable checkpoints each require every listed element and attribute. The full Process Modeling class also covers process, collaboration and conversation modeling beyond the subclass tables. This matrix records implementation and evidence separately for each requirement. [BPMN 2.0.2 clauses 2.2, 7.6, and 12](https://www.omg.org/spec/BPMN/2.0.2/PDF)

## W8.3 Descriptive modeling

Covered attributes refer to XML authoring or editing through the browser, plus interchange evidence where listed. The editor assigns unique IDs when adding an element. It retains IDs and namespaces from imported models.

| Table 2.1 elements | Implementation and evidence | Remaining coverage |
|---|---|---|
| Pool participant | Create and delete a black-box pool. Set the label and connect it to a new or existing local process using `processRef`. Chromium authors two white-box pools and a black-box pool, verifies them in bpmn-js and imports the independent export. | Broader evidence for changing existing pool references and DI variants. |
| Lane set and nested lanes | Author lane sets and named nested lanes. A flow node added in a lane receives a `flowNodeRef` and keeps its process/subprocess parent. Chromium verifies the named hierarchy, member deletion and sequence flow across horizontal lanes with bpmn-js, then opens the independent export. | Independent authored vertical lane evidence and editing membership of an existing flow node. |
| Unconditional sequence flow | Author and delete by source and target. Set the name through Properties. Chromium rejects cross-process links and outgoing links from end events, and verifies edited refs with bpmn-js. | Test incoming links to start events and process/subprocess boundary combinations. |
| Message flow | Author and delete pool-to-pool and activity-to-activity flows with name, source and target. Chromium rejects same-pool connections and checks dashed rendering and two cross-pool links in bpmn-js, then imports the independent export. | Evidence for source/target combinations and message event rules outside this profile. |
| Exclusive and parallel gateways | Both appear in the palette with IDs and editable names. Their DI shows the exclusive marker when requested by an imported diagram and the parallel marker by default. Chromium authors and exchanges both types. | Exclusive marker controls. |
| Task, user task, service task | Palette creation, generated IDs, names, selection and deletion. Chromium exercises all three types and verifies task and flow removal and collaboration interchange. | Independent comparison for each task's marker and a remaining ordinary task. |
| Expanded and collapsed subprocess | Author both versions and their child flow elements. A collapsed subprocess has a separate diagram. Chromium rejects a boundary-crossing sequence flow and verifies both nested scopes, expansion flags, and the second DI plane in bpmn-js, then imports the independent export. | Test additional nesting depths and expand existing collapsed DI in place. |
| Call activity | Palette, label, generated ID and collapsed-activity notation. The editor validates edited call targets against local processes and global tasks or explicit local imports. Chromium checks an authored target with bpmn-js. The W8.1 fixture preserves its imported QName across a browser folder round trip. | Independent authored cross-file and global task evidence. |
| Data object | Author a declaration and a visible reference. Both names are editable. Chromium checks the object name, reference name, declared IDs and data-object drawing against independent bpmn-js serialization. | Test multiple references to the same declaration. |
| Text annotation | Author multiline text and render the annotation bracket. Chromium verifies text with bpmn-js and reopens the independent XML. | Broader notation evidence across source tools. |
| Association and data association | Author association endpoints and direction. Chromium checks a bidirectional link between an annotation and an activity. Data input/output associations author activity data items, sets and their member references, and the required endpoints. Chromium exchanges both association kinds and checks data-association cleanup when deleting a referenced object. | Sample coverage currently uses activities. Editing a data association name needs a standards decision because the XML type exposes no standard name attribute. |
| Data store reference | Author named references, select an existing local store or create a new definition. Chromium verifies the reference's target and data-store geometry through bpmn-js. | Independent evidence for an imported store QName. |
| None start and end events | Palette, editable names, solid circle notation and scoped sequences. The collaboration test authors both. The MIWG A.1.0 browser test exchanges geometry and an edited start label with the independent viewer. | Independent comparison of authored end-event outline and opposing connection rejection. |

[Table 2.1 and footnotes](https://www.omg.org/spec/BPMN/2.0.2/PDF#page=33) · [Chromium authoring and interchange tests](editor.test.cjs)

## W8.4 Analytic modeling

| Table 2.2 additions | Implementation and evidence | Remaining coverage |
|---|---|---|
| Conditional/default sequence flows and exclusive gateway defaults | Edit conditions on exclusive and inclusive gateway branches as formal expressions. Choose the gateway's default branch. Chromium verifies the expression type and body, gateway default reference, and rendered default marker after independent reimport. | Broader default/condition combinations and gateway constraint coverage. |
| Send and receive tasks | Author, edit and render send and receive tasks with distinct envelope markers. Chromium exchanges both task types. | Message references and imported task variants. |
| Standard loop and multi-instance activities | Edit standard, parallel multi-instance and sequential multi-instance markers through the selected activity. Chromium exchanges the standard and sequential marker models. | Independent parallel evidence and detailed loop expressions for Common Executable. |
| Inclusive and event-based gateways | Author both gateway types. Set the event-based gateway type and instantiation. Chromium checks the parallel settings and rejects incoming flows for an instantiating gateway and a second incoming flow to its targets. Authoring recognizes compatible intermediate catch targets and rejects mixtures of message catches with receive tasks. | Independent evidence for intermediate-event target combinations and checks for complete gateway configurations. The normative XML schema places `eventGatewayType` on the event-based gateway. |
| Documentation | Edit the BPMN documentation text of selected diagram elements. Chromium verifies the embedded text after independent serialization. | Support multiple documentation entries and documentation outside displayed elements. |
| Start and end event definitions | Palette authors message, timer, signal and conditional starts and message, terminate, signal, error and escalation ends. Edits local event expressions and optional declaration references. Chromium exchanges message start/end and terminate markers and definitions. | Independent authored evidence for the other start/end variants and shared event definitions. |
| Intermediate catch/throw and boundary events | Palette authors link catch/throw, message catch/throw and both boundary forms, timer catch and both boundary forms, error boundary, escalation throw and non-interrupting boundary, signal catch/throw and both boundary forms, and conditional catch and both boundary forms. Chromium checks the timer boundary attachment and duration, links, signal and conditional catches, and the original MIWG A.3.0 boundary exception-flow reference in both directions. | Independent authored evidence for each remaining variant, additional combinations, and more event constraint coverage. |
| Group and message definition | Groups use the standard category value reference. Message flows can reference new or existing named messages. Chromium creates both constructs and verifies the group's category, message flow, and message start/end references in bpmn-js, then opens the independent export. | Broader imported category/message reference evidence. |

[Table 2.2](https://www.omg.org/spec/BPMN/2.0.2/PDF#page=34) · [Chromium authoring and interchange tests](editor.test.cjs)

## W8.5 Common Executable modeling

| Tables 2.3–2.4 requirement | Implementation and evidence | Remaining coverage |
|---|---|---|
| XML Schema types and item definitions | Open and export a local BPMN bundle with explicitly imported XML Schemas. Resolve declared types and element QNames and set a data object's or store reference's item definition through the editor. Chromium checks an edited type in a WSDL-backed model exchanged through bpmn-js, and verifies unchanged schema bytes and paths. | Schema includes, transitive type resolution, type projection to all I/O and process declarations, and collection checks. |
| WSDL service interfaces and operations | The service task inspector resolves a BPMN operation through its interface and input message to an explicitly imported local WSDL interface and operation. It changes the task binding to another resolved operation. Chromium exercises WSDL 2.0 with a handwritten service bundle, edits the binding, and tests both missing and invalid references. | Author interface and operation declarations from WSDL; separate WSDL 1.1 evidence; additional descriptors, bindings and message typing. |
| XPath data access and assignments | Edit the first `from` and `to` XPath assignment for a data association. Chromium exchanges both expressions, their language, and their data endpoints via bpmn-js. | Multiple assignment authoring, transformations, and XPath-specific support across all applicable expression fields. Runtime evaluation belongs to the execution milestones. |
| Process elements and supporting classes | Prior Descriptive and Analytic increments cover an initial subset of tasks, subprocesses, gateways, events and I/O structures. | Process-specific constraints, gateway directions, user-task rendering and resources, executable loop details, event I/O, and complete matrix evidence. |

[Tables 2.3–2.4, BPMN imports, and data access](https://www.omg.org/spec/BPMN/2.0.2/PDF#page=36) · [Chromium tests](editor.test.cjs) · [Typed service fixture](fixtures/typed-service)

## Following checkpoints

| Checkpoint | Coverage status |
|---|---|
| W8.6 Full Process Modeling | Clause 2.2.1 and corresponding model and DI clauses remain open. Track processes, advanced collaboration and conversation elements, and independent exchange. |

[Tables 2.2–2.4](https://www.omg.org/spec/BPMN/2.0.2/PDF#page=34) · [Process Modeling conformance](https://www.omg.org/spec/BPMN/2.0.2/PDF#page=32)
