# RaftDB BPMN Editor

For standalone BPMN authoring without product access, serve the editor on loopback.

```sh
python -m http.server 8000 --bind 127.0.0.1 --directory workflow/editor
```

Open [RaftDB BPMN Editor](http://127.0.0.1:8000/editor.html) in Chromium. The page reads models through the browser's file picker. The renderer and editing controls run in the browser.

For authenticated RaftDB catalog reads and immutable workflow publication, run the same-origin editor gateway described in [`interfaces/workflow-editor/README.md`](../../interfaces/workflow-editor/README.md). In the **RaftDB workflow publication** panel, enter the tenant, catalog, exact published ontology version, workflow definition/version, and bearer token. Load the ontology to bind a supported BPMN task to a rule and typed properties. The token is cleared before each request and is not included in the saved project. **Save project package** and **Open project package** preserve the BPMN source bundle and binding metadata. **Publish workflow version** creates the immutable version; changing the workflow version is required to publish edits.

Switching ontology versions compares the project's recorded task bindings with the selected published rules and properties. This check is limited to those pinned definitions. It does not report impact on running cases. The native workflow publisher still determines whether the BPMN model is in its supported linear execution profile and validates all binding IDs and types at deploy.

1. Use **Open BPMN** for one document or **Open folder** for locally imported `.bpmn` and `.bpmn20.xml` documents. Choose **Create BPMN** to start a model. Switch between documents and their diagrams using the selectors.
2. Use **Add element** to create a node. In a collaboration, create a pool and use its **Pool process** property to create or link a process for that pool. A pool can also stay a black box. Use **Connect elements** to add a sequence flow within a process or a message flow between pools and their activities.
3. Select a shape or flow on the canvas or in **Element**. Edit its label, shape bounds, label bounds, or route coordinates in **Properties**, then choose **Apply changes**. Drag a shape to move it and its connected flow endpoints. Select a route to drag its intermediate waypoints. **Add bend** and **Remove point** edit a route before applying the changes. **Delete element** removes the selected element and its attached flows.
4. Use **Save BPMN** to download the open document, or **Export folder** to save the complete bundle to an empty directory on Chromium. Reopen that directory to continue editing. Export keeps relative paths and copies unedited files byte for byte.

The palette includes none start and end events, tasks, user and service tasks, call activities, expanded and collapsed subprocesses, exclusive and parallel gateways, pools, nested lanes, text annotations, and data objects and stores. The connection form includes associations, data input/output associations, unconditional sequence flows and message flows. Select a lane or an expanded subprocess in the **In** field to author its children. Open a collapsed subprocess through **Diagram**. Set **Called element** to a process or global task ID or QName available in the bundle. The editor retains unsupported elements, additional diagrams, extensions and imports in the XML. Edits write geometry to BPMNDI and keep the semantic IDs and references. Use the existing native CLI for draft reference and deployment diagnostics. [Modeling coverage](MODELING-COVERAGE.md) · [W8.1 document commands](../BPMN-CONFORMANCE.md#w81-versioned-bpmn-documents)

Select an embedded Sub-Process and use **Show contents in this diagram** to move its existing child shapes and flows between the parent diagram and its separate subprocess diagram. The editor preserves BPMN element IDs and flow references, translates the existing geometry into the expanded shape, grows any already-expanded subprocess ancestors to contain it, and restores a separate child plane when collapsed. This toggle is a bounded diagram-editing profile; it does not claim complete BPMN modeling or interchange conformance.

Set a pool or lane's orientation in **Properties**. New lanes inherit their containing pool's orientation. Assign an existing flow node to a different lane using **Lane membership**. The same panel controls the optional exclusive gateway marker.

A Data Store Reference can select a store declared in the current BPMN file or a uniquely resolved DataStore in an explicitly imported BPMN file. The properties panel displays its imported ItemDefinition structure QName, and folder export retains both references.

The Analytic palette adds send and receive tasks, inclusive and event-based gateways, event triggers, boundary attachments, groups, loop markers, and conditional and default gateway flows. To add a boundary event, choose its type and select an activity under **Attach to**. Select a message flow to create or link its named message definition. Selected diagram elements can carry BPMN documentation. These controls author model data and notation. [Analytic modeling coverage](MODELING-COVERAGE.md#w84-analytic-modeling)

For transaction cancellation, add a **Cancel end event** inside a **Transaction subprocess**. Add a **Boundary cancel event** and select that transaction under **Attach to**. Connect the cancellation path from the boundary event and the normal completion path from the transaction. [BPMN transaction subprocesses](https://www.omg.org/spec/BPMN/2.0.2/PDF#page=208)

To model a boundary compensation handler, attach a **Boundary compensation event** to the activity being compensated. Select the handler activity, check **Compensation only**, and apply the change. Add an **Association** from the boundary event to the handler in the same scope. The handler stays outside normal sequence flow. [BPMN compensation handlers](https://www.omg.org/spec/BPMN/2.0.2/PDF#page=332)

**Open folder** also loads `.xsd`, `.wsdl` and `.wsdl2` assets. The service task inspector shows the resolved WSDL binding and accepts an existing BPMN operation by ID or QName. **Bind from local WSDL 2.0** creates the BPMN declarations and initial task I/O for a selected operation. Data object and store reference properties accept XML Schema type QNames. **XPath data mapping** edits the transformation and ordered assignments on data associations. Message catch events can produce data associations and message throw events can receive them. Gateway direction, task implementation and XPath loop expressions are also editable. Folder export keeps external files and their relative paths. [Common Executable modeling coverage](MODELING-COVERAGE.md#w85-common-executable-modeling)

In a collaboration, create a **Conversation**, **Sub-conversation** or **Call conversation** and use **Conversation link** to connect it to participating pools or their interaction nodes. Select and apply message flows to group within an atomic or sub-conversation. For grouped named messages, **Add correlation key** defines a shared XPath extraction. A call conversation can name another collaboration or a global conversation by ID or QName, then associate its participants using **Participant mappings**. [Conversation modeling coverage](MODELING-COVERAGE.md#w86-full-process-modeling)

For richer process models, the palette includes manual, script and business-rule tasks, complex gateways, and transaction, ad-hoc and event subprocesses. Select a subprocess in **In** to author its children. The editor stores script bodies, gateway activation and subprocess completion expressions in the BPMN XML. [Process element coverage](MODELING-COVERAGE.md#w86-full-process-modeling)

Choose **Choreography** to author a standalone exchange. Add a choreography task, choose or create the participants for the top and bottom bands, and select which participant initiates. Name the initiating message and add an optional return message. Each message can be shown at its sender's band. Editing a shared participant name updates that participant's other bands. Task moves and resizes update the attached bands and their explicit label bounds. [Choreography modeling coverage](MODELING-COVERAGE.md#w89-choreography-modeling)

Use **Participant multiplicity** on a choreography activity to set how many parties can fill a participant role. Leave the maximum blank for an unbounded role. Multiplicity follows the participant across its bands.

A choreography can include timer, signal and conditional start or catch events. Set **Timer kind** and **Trigger expression**. With a duration or cycle between two activities, the next initiator must have taken part in the preceding activity. A date represents an absolute time.

A **Multiple start event** can start on any one of its timer or signal alternatives. Choose **Timers** or **Signals**, then edit or add at least two alternatives.

A **Throw link event** and **Catch link event** with the same **Link name** connect two points in the same choreography or sub-choreography. Connect the incoming sequence flow to a throw link and continue from its catch. Multiple throw links can lead to the same catch.

Use an **Event-based gateway** for alternative exchanges. Its directly connected tasks must share a sender or a receiver. A timer or signal catch can provide another branch. With a timer branch, the participants on the outgoing branches must also have taken part in the preceding activity.

For a **Parallel gateway**, the initiator of each following activity must have taken part in every preceding choreography activity. This also applies when other gateways connect those activities to the parallel gateway.

Use an **Inclusive gateway** to choose one or more exchanges. Edit a sequence flow to set its condition or mark it as the default. At a split, first activities reached through gateway-only paths use the common sender or receiver from the preceding choreography activities as their initiator. Every sender in the downstream branch activities through reconvergence must participate in each preceding activity. The editor checks these role rules before export or publication while allowing draft edits to continue.

Use a **Complex gateway** for an activation rule such as waiting for two of three quote responses. Enter an XPath expression in **XPath gateway activation** using the incoming sequence flow IDs. Edit the outgoing flows to add a condition or choose a default. [BPMN 2.0.2 Complex Gateway](https://www.omg.org/spec/BPMN/2.0.2/PDF#page=390)

For a choreography boundary event, use **Attach to** to choose its activity. A boundary message, cancellation or compensation uses a receiving participant band. Link a compensation handler by association. The editor keeps the event attached when the activity moves. A boundary timer requires all of the timed activity's participants to have taken part in the preceding choreography activity.

Add a sub-choreography to group interactions. Use **Expand in this diagram** to show its contents, then choose the sub-choreography in **In** when adding a child. **Add participant band** extends the group's roster. Nested activities choose participants from that roster. Collapsing the group hides its children and preserves their diagram geometry.

Add a **Call choreography** to reference a reusable task or a full choreography. Choose an existing definition in the document or one referenced by a QName in a local BPMN import. For a new **Reusable choreography task**, enter its name and initiating message. An optional return message follows the opposite direction. Map the called roles to the caller's participants. A local reusable task definition is shared by all calls that reference it. Use the same call inspector to edit its messages.

For a full choreography with its own diagram in the same document, use **Expand called choreography** to display the called activities inside the call. A choreography gets one expanded view per diagram. The standalone diagram and its geometry remain available in **Diagram**.

In a collaboration diagram, open **Choreography in collaboration** to include a choreography from the document or create one. Choose the choreography in **In** when adding a task. Use **Mapping** to associate choreography participants with pools and choreography messages with collaboration message flows. When you map a newly drawn message flow to an atomic choreography task in the diagram, the editor routes it through that task. [Combined choreography modeling](MODELING-COVERAGE.md#w89-choreography-modeling)

## Browser and interchange tests

```sh
cd workflow/editor
npm ci
npx playwright install chromium
npm test
```

An existing Chromium binary can be selected with `PLAYWRIGHT_CHROMIUM_EXECUTABLE`. The tests use the published OMG BPMN MIWG A.1.0 model and the separate bpmn-js viewer to check the original and edited diagrams. They compare semantic IDs, shape and label bounds, edge endpoints and waypoints, and rendered labels. The editor then opens XML written by bpmn-js. Folder tests use Chromium's origin-private filesystem through the same file-handle API as **Export folder**, with a substitute for the OS directory picker. bpmn-js is a test dependency, and its visible watermark is retained in the independent viewer. [Fixture attribution](fixtures/README.md) · [bpmn-js license](https://github.com/bpmn-io/bpmn-js/blob/v18.13.2/LICENSE)
