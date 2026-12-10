# BPMN Process Modeling coverage

The target is OMG BPMN 2.0.2. The Descriptive, Analytic, and Common Executable checkpoints each require every listed element and attribute. The full Process Modeling class also covers process, collaboration and conversation modeling beyond the subclass tables. This matrix records implementation and evidence separately for each requirement. [BPMN 2.0.2 clauses 2.2, 7.6, and 12](https://www.omg.org/spec/BPMN/2.0.2/PDF)

## W8.3 Descriptive modeling

Covered attributes refer to XML authoring or editing through the browser, plus interchange evidence where listed. The editor assigns unique IDs when adding an element. It retains IDs and namespaces from imported models.

| Table 2.1 elements | Implementation and evidence | Remaining coverage |
|---|---|---|
| Pool participant | Create and delete a black-box pool. Set the label and connect it to a new or existing local process using `processRef`. Chromium authors two white-box pools and a black-box pool, verifies them in bpmn-js and imports the independent export. | Broader evidence for changing existing pool references and DI variants. |
| Lane set and nested lanes | Retained on XML import/export. | Author lane sets and named nested lanes, assign flow nodes via their lane references, render and exchange both lane orientations. |
| Unconditional sequence flow | Author and delete by source and target. Set the name through Properties. Chromium rejects cross-process links and outgoing links from end events, and verifies edited refs with bpmn-js. | Test incoming links to start events and process/subprocess boundary combinations. |
| Message flow | Author and delete pool-to-pool and activity-to-activity flows with name, source and target. Chromium rejects same-pool connections and checks dashed rendering and two cross-pool links in bpmn-js, then imports the independent export. | Evidence for source/target combinations and message event rules outside this profile. |
| Exclusive and parallel gateways | Both appear in the palette with IDs and editable names. Their DI shows the exclusive marker when requested by an imported diagram and the parallel marker by default. Chromium authors and exchanges a parallel gateway. | Exclusive authoring evidence and marker controls. |
| Task, user task, service task | Palette creation, generated IDs, names, selection and deletion. Chromium exercises all three types and verifies task and flow removal and collaboration interchange. | Independent comparison for each task's marker and a remaining ordinary task. |
| Expanded and collapsed subprocess | Retained on XML import/export. | Author subprocesses and their child flow elements, enforce flow scope, set expansion and exchange their DI. |
| Call activity | Palette, label, generated ID and collapsed-activity notation. The W8.1 fixture preserves `calledElement` across a browser folder round trip. | Set and validate the called process or global task from the palette and exchange the authored reference. |
| Data object | Retained on XML import/export. | Author objects and visible data-object references with IDs/names and exchange DI. |
| Text annotation | Retained on XML import/export. | Author and edit text and render its standard notation. |
| Association and data association | Retained on XML import/export. | Author association direction and both endpoint refs. Author data input/output association and the required input/output and set structures. |
| Data store reference | Retained on XML import/export. | Select or create a data store, author the named reference and exchange its shape and `dataStoreRef`. |
| None start and end events | Palette, editable names, solid circle notation and scoped sequences. The collaboration test authors both. The MIWG A.1.0 browser test exchanges geometry and an edited start label with the independent viewer. | Independent comparison of authored end-event outline and opposing connection rejection. |

[Table 2.1 and footnotes](https://www.omg.org/spec/BPMN/2.0.2/PDF#page=33) · [Chromium authoring and interchange tests](editor.test.cjs)

## Following checkpoints

| Checkpoint | Coverage status |
|---|---|
| W8.4 Analytic | Table 2.2 remains open. Track conditional/default flow, send/receive, loop and multi-instance markers, analytic gateways, event types and definitions, boundary attachments, grouping and documentation, and message definitions. |
| W8.5 Common Executable | Tables 2.3 and 2.4 remain open. Track process structure, event and activity attributes, input/output and assignments, service bindings via WSDL, XML Schema types and XPath data access. |
| W8.6 Full Process Modeling | Clause 2.2.1 and corresponding model and DI clauses remain open. Track processes, advanced collaboration and conversation elements, and independent exchange. |

[Tables 2.2–2.4](https://www.omg.org/spec/BPMN/2.0.2/PDF#page=34) · [Process Modeling conformance](https://www.omg.org/spec/BPMN/2.0.2/PDF#page=32)
