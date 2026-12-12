# BPMN reference fixture

`A.1.0.bpmn` is the **A.1.0 Depict Abstract Elements on a Single Sequential Flow** reference model from the OMG BPMN Model Interchange Working Group test suite at revision `4d7d9ffd33387613bf865d791c84c0c67ced03a3`. The copy omits the final blank line. The BPMN MIWG distributes its suite under CC BY 3.0 Unported. [Upstream reference](https://github.com/bpmn-miwg/bpmn-miwg-test-suite/blob/4d7d9ffd33387613bf865d791c84c0c67ced03a3/Reference/A.1.0.bpmn) · [Upstream attribution and license](https://github.com/bpmn-miwg/bpmn-miwg-test-suite/tree/4d7d9ffd33387613bf865d791c84c0c67ced03a3#license) · [CC BY 3.0](https://creativecommons.org/licenses/by/3.0/)

`A.3.0.bpmn` is the **A.3.0 Depict Exception Flows associated to boundary attachments** reference from the same revision and license. The copy omits the final blank line. [Upstream reference](https://github.com/bpmn-miwg/bpmn-miwg-test-suite/blob/4d7d9ffd33387613bf865d791c84c0c67ced03a3/Reference/A.3.0.bpmn)

`A.4.1.bpmn` is the **A.4.1 Vertical Modeling Direction** reference from the same revision and license. [Upstream reference](https://github.com/bpmn-miwg/bpmn-miwg-test-suite/blob/4d7d9ffd33387613bf865d791c84c0c67ced03a3/Reference/A.4.1.bpmn)

`transaction-cancellation.bpmn` models a room reservation with a successful booking path and a cancellation path that offers another date. The Cancel End is inside the transaction. The Cancel Boundary refers to a root-level Cancel Event definition. The fixture includes the attachment and both paths in BPMN DI. [BPMN transaction subprocesses](https://www.omg.org/spec/BPMN/2.0.2/PDF#page=208)

`transaction-compensation.bpmn` models releasing a room after its booking transaction is canceled. The Compensation Boundary is on the reservation task, and its association leads to the marked release task. Native tests mutate the association and its sequence-flow endpoints to check the modeling rules. [BPMN compensation handlers](https://www.omg.org/spec/BPMN/2.0.2/PDF#page=332)

`choreography.bpmn` is a RaftDB fixture with one-way and two-way shipment exchanges, two tasks that share participants, explicit band and label bounds, and an extension. The two tasks place the initiator in opposite positions.

`choreography-calls/booking.bpmn` calls a reusable task in a separate `library.bpmn`. The bundle uses qualified references to the callee and its participants, and includes a second full choreography as an alternate target. The caller has explicit band and label bounds and an extension on one participant mapping.

`combined-choreography.bpmn` shows the same delivery task in a standalone choreography and in a collaboration between two pools. It includes participant and message-flow associations and a four-waypoint route through the activity. A third diagram provides an empty collaboration for copying the standalone notation.

`choreography-timer.bpmn` models a scheduled inspection with an absolute date between two exchanges. The inspection initiator did not participate in the preceding booking. The native regression verifies that changing the event to a relative timer diagnoses the sequence.

`choreography-event-gateway.bpmn` models a quote with alternatives to book, cancel or time out. The native tests edit the model to check diagnostics for mismatched sender and receiver roles, an incompatible catch event, and a timed branch that involves a participant absent from the preceding activity.

`choreography-parallel-gateways.bpmn` forks a shared shipment into separate exchanges and rejoins before confirmation. Its fork uses gateway chains on both sides. The native tests check both the chain's participation rule and the requirement that the initiator after a join took part in every preceding activity.

`choreography-inclusive-gateways.bpmn` has a formal condition and a default path through a gateway chain. The native tests check that both branches of a split use the same initiator, and that the initiator after a merge has participated in every preceding branch activity.

`choreography-inclusive-split-roles.bpmn` checks the §11.7.3 split rule with upstream sub-choreographies, gateway-only predecessor/successor paths, a direct task branch with a later exchange, and a call to a reusable choreography task with mapped participants. Native and Chromium regressions reject an initiator outside the common prior sender/receiver roles, a downstream sender missing from one prior activity, and an unresolved call mapping.

`choreography-complex-gateway.bpmn` models a tender with three suppliers and a two-of-three quote threshold. The native regression checks the reference to the outgoing default flow and diagnoses a default that points to an incoming flow or an activity. [BPMN 2.0.2 Figure 11.48](https://www.omg.org/spec/BPMN/2.0.2/PDF#page=390)

`expanded-call.bpmn` has two calls to the same stock choreography and a separate diagram for the called exchange. Chromium expands one call and checks copied participant bands, labels, and waypoints. The second call exercises the single depiction rule of BPMN DI.

`choreography-links.bpmn` connects a booking step and a release step through named Link Event definitions. Native tests resolve both directions and check the same remaining participant constraint as a direct sequence flow.

`choreography-boundary.bpmn` includes message, signal and timed attachments on two consecutive choreography activities. The native regression checks the attachment scope and verifies that the timed activity uses participants from the preceding activity.

`choreography-multiple-start.bpmn` provides date and cycle alternatives in one start and two signal alternatives in another. The native tests resolve the signal references and diagnose a start that would wait for all alternatives.

`choreography-inclusive-split-import/` exercises Inclusive Gateway sender checks through an imported called choreography. The editor acceptance corrects a proposed participant mapping and connects another split branch while preserving imported definitions.

`choreography-inclusive-call-visibility/` checks upstream message visibility at a conditional Inclusive Gateway through a QName-imported global choreography task. Its caller maps both message endpoints; native and Chromium regressions remove one mapping and require a fail-closed export diagnostic.

`chor-js/oneTask.bpmn` is copied byte for byte from the chor-js 0.7.1 test resources at revision `0de67c1f5fd53ff1a34b0491dc6b0b4bcd75f111`. It includes a two-message exchange whose return flow is listed first in XML. [Upstream fixture](https://github.com/bptlab/chor-js/blob/0de67c1f5fd53ff1a34b0491dc6b0b4bcd75f111/test/resources/oneTask.bpmn) · [MIT license](chor-js/LICENSE)
