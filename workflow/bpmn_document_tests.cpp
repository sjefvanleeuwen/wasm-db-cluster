#include "bpmn_document.hpp"
#include "analytics.hpp"
#include <chrono>
#include <fstream>
#include <iostream>
#include <iterator>

namespace {
using namespace raftdb::workflow;
using namespace raftdb::workflow::xml;
namespace fs=std::filesystem;

void check(bool value,const char* message) {
 if (!value) throw std::runtime_error(message);
}

bool has_issue(const std::vector<BpmnDiagnostic>& issues,const std::string& id,const std::string& code) {
 for (const auto& issue:issues)
  if (issue.element.id==id && issue.code==code && !issue.reason.empty()) return true;
 return false;
}

bool has_issue_reason(const std::vector<BpmnDiagnostic>& issues,const std::string& id,const std::string& code,
                     const std::string& fragment) {
 for (const auto& issue:issues)
  if (issue.element.id==id && issue.code==code && issue.reason.find(fragment)!=std::string::npos) return true;
 return false;
}

bool resolves(const BpmnInspection& draft,const std::string& file,const std::string& id,const std::string& field,
              const std::string& target_file,const std::string& target_id) {
 for (const auto& ref:draft.references)
  if (ref.owner.file==file && ref.owner.id==id && ref.field==field && ref.target &&
      ref.target->file==target_file && ref.target->id==target_id) return true;
 return false;
}

struct Scratch {
 fs::path directory;
 Scratch() {
  const auto name="raftdb-bpmn-document-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
  directory=fs::temp_directory_path()/name;
  if (!fs::create_directory(directory)) throw std::runtime_error("Cannot create BPMN test scratch directory");
 }
 ~Scratch() {
  std::error_code ignored;
  fs::remove_all(directory,ignored);
 }
};
}

int main(int argc,char** argv) {
 try {
  if (argc!=2) throw std::invalid_argument("Expected the BPMN fixture directory");
  const fs::path fixtures=fs::u8path(argv[1]);
  Scratch scratch;
  auto order=BpmnBundle::read(fixtures/"order.bpmn","orders-v1");
  check(order.version()=="orders-v1","Document version was lost");
  const auto initial=order.inspect();
  check(initial.diagnostics.empty(),"The multi-file document should resolve as a draft");
  check(resolves(initial,"order.bpmn","reviewOrder","calledElement","library/review.bpmn","reviewRequest"),
        "Cross-file callActivity QName did not resolve");
  check(resolves(initial,"library/review.bpmn","begin","sourceRef","library/review.bpmn","start"),
        "An imported sequence flow must resolve the ID from its own file");
  check(resolves(initial,"order.bpmn","submit","sourceRef","order.bpmn","start"),
        "An entry sequence flow must resolve the ID from its own file");
  check(resolves(initial,"order.bpmn","reviewShape","bpmnElement","order.bpmn","reviewOrder"),
        "The diagram shape must reference the semantic callActivity");
  check(resolves(initial,"order.bpmn","reviewOrder","incoming","order.bpmn","submit"),
        "The incoming reference was not resolved");
  const auto blocked=order.deployment();
  check(!blocked.definition &&
        has_issue_reason(blocked.diagnostics,"reviewOrder","unsupported-imported-process-target",
                         "library/review.bpmn#reviewRequest"),
        "Deployment must identify an imported Process target and explain why it cannot be inlined");
  order.set_reference("order.bpmn","reviewOrder","calledElement","review:globalReviewer");
  const auto global_target=order.inspect();
  check(global_target.diagnostics.empty() &&
        resolves(global_target,"order.bpmn","reviewOrder","calledElement",
                 "library/review.bpmn","globalReviewer"),
        "The imported global task QName must resolve before deployment preflight");
  const auto global_blocked=order.deployment();
  check(!global_blocked.definition &&
        has_issue_reason(global_blocked.diagnostics,"reviewOrder","unsupported-global-task-target",
                         "library/review.bpmn#globalReviewer"),
        "Deployment must diagnose a resolved global task target without pretending it is executable");
  order.set_reference("order.bpmn","reviewOrder","calledElement","review:missing");
  check(has_issue(order.inspect().diagnostics,"reviewOrder","unresolved-reference"),
        "A missing QName target must be reported on the callActivity");
  order.set_reference("order.bpmn","reviewOrder","calledElement","review:reviewRequest");
  order.set_reference("order.bpmn","release","targetRef","reviewOrder");
  check(has_issue(order.inspect().diagnostics,"end","inconsistent-flow-reference"),
        "A declared incoming flow must reference an edge that targets the node");
  order.set_reference("order.bpmn","release","targetRef","end");
  const auto imported=order.xml_documents();
  order.set_name("order.bpmn","reviewOrder","Review order & notify");
  const auto target=scratch.directory/"exported";
  order.export_to(target);
  bool existing_destination_rejected=false;
  try { order.export_to(target); }
  catch (const std::invalid_argument&) { existing_destination_rejected=true; }
  check(existing_destination_rejected,"An export must refuse to overwrite a saved version");
  auto roundtrip=BpmnBundle::read(target/"order.bpmn","orders-v2");
  const auto edited=roundtrip.xml_documents();
  check(roundtrip.version()=="orders-v2","The exported edit must be loadable as a new model version");
  check(edited.size()==2 && edited.at("library/review.bpmn")==imported.at("library/review.bpmn"),
        "Export should preserve the relative location and untouched imported XML");
  const auto& xml=edited.at("order.bpmn");
  check(xml.find("name=\"Review order &amp; notify\"")!=std::string::npos,"Edited label did not round-trip");
  check(xml.find("location=\"library/review.bpmn\"")!=std::string::npos,"The import location changed");
  check(xml.find("calledElement=\"review:reviewRequest\"")!=std::string::npos,"The QName spelling changed");
  check(xml.find("notes:audience=\"operators\"")!=std::string::npos &&
        xml.find("Review before release</notes:annotation>")!=std::string::npos,"The extension was lost");
  check(xml.find("<dc:Bounds x=\"110\" y=\"40\" width=\"120\" height=\"60\"")!=std::string::npos &&
        xml.find("<di:waypoint x=\"230\" y=\"70\"")!=std::string::npos,"The diagram geometry was lost");
  check(roundtrip.inspect().diagnostics.empty() &&
        resolves(roundtrip.inspect(),"order.bpmn","reviewOrder","calledElement","library/review.bpmn","reviewRequest"),
        "A preserved semantic reference no longer resolves after reimport");

  auto draft=BpmnBundle::read(fixtures/"draft.bpmn","draft-v1");
  check(has_issue(draft.inspect().diagnostics,"finish","unresolved-reference"),"The draft should report a dangling IDREF");
  check(!draft.deployment().definition,"The incomplete draft should be rejected for deployment");
  draft.set_name("draft.bpmn","review","Edited review");
  check(draft.xml_documents().at("draft.bpmn").find("Edited review")!=std::string::npos,
        "An incomplete draft should remain editable");
  draft.set_reference("draft.bpmn","finish","targetRef","end");
  check(draft.inspect().diagnostics.empty(),"The edited reference must resolve");
  const auto repaired=draft.deployment();
  check(repaired.definition && simulate(*repaired.definition,"start",{"begin","finish"}).terminal,
        "The repaired draft and its optional extension should compile to executable graph");
  check(draft.xml_documents().at("draft.bpmn").find("Keep the original draft note")!=std::string::npos,
        "Repair dropped the optional extension payload");

  const auto required=BpmnBundle::read(fixtures/"required-extension.bpmn","required-v1");
  check(required.inspect().diagnostics.empty(),"A required extension should remain available for editing");
  const auto rejected=required.deployment();
  check(!rejected.definition && rejected.diagnostics.size()==1 &&
        rejected.diagnostics.front().code=="required-extension" &&
        rejected.diagnostics.front().element.type=="extension" &&
        rejected.diagnostics.front().reason.find("notes:approvalPolicy")!=std::string::npos,
        "The required extension should produce an identifiable deployment blocker");
  required.export_to(scratch.directory/"required");
  check(BpmnBundle::read(scratch.directory/"required"/"required-extension.bpmn","required-v1")
        .xml_documents().at("required-extension.bpmn").find("Two reviewers")!=std::string::npos,
        "Required extension content was lost on export");

  const auto choreography_path=fixtures.parent_path().parent_path()/"editor"/"fixtures"/"choreography.bpmn";
  const std::string transaction_file="transaction-cancellation.bpmn";
  auto transaction=BpmnBundle::read(choreography_path.parent_path()/transaction_file,"transaction-cancellation");
  const auto transaction_model=transaction.inspect();
  check(transaction_model.diagnostics.empty() &&
        resolves(transaction_model,transaction_file,"Rollback","attachedToRef",transaction_file,"Reservation") &&
        resolves(transaction_model,transaction_file,"Rollback","eventDefinitionRef",transaction_file,"CancelBookingDefinition"),
        "Resolve both the transaction and the referenced Cancel Event definition");
  const auto transaction_source=transaction.source_documents().at(transaction_file);
  transaction.set_reference(transaction_file,"Rollback","attachedToRef","Notify");
  check(has_issue(transaction.inspect().diagnostics,"Rollback","invalid-transaction-cancel-attachment"),
        "A process Cancel Boundary must be attached to a transaction");
  transaction.set_reference(transaction_file,"Rollback","attachedToRef","Reservation");
  transaction.set_reference(transaction_file,"ConfirmBooking","targetRef","Rollback");
  check(has_issue(transaction.inspect().diagnostics,"ConfirmBooking","invalid-transaction-cancel-flow"),
        "A sequence flow cannot enter a Cancel Boundary event");
  transaction.set_reference(transaction_file,"ConfirmBooking","targetRef","CancelReservation");
  check(has_issue(transaction.inspect().diagnostics,"ConfirmBooking","invalid-transaction-cancel-flow"),
        "A sequence flow cannot reach a Cancel End from outside the transaction");
  transaction.set_reference(transaction_file,"NoRoom","sourceRef","CancelReservation");
  check(has_issue(transaction.inspect().diagnostics,"NoRoom","invalid-transaction-cancel-flow"),
        "A sequence flow cannot leave a Cancel End event");
  auto invalid_mode=transaction_source;
  const auto boundary_id=invalid_mode.find("id=\"Rollback\"");
  check(boundary_id!=std::string::npos,"Expected the transaction cancellation boundary");
  invalid_mode.insert(boundary_id,"cancelActivity=\"false\" ");
  check(has_issue(BpmnBundle::from_source(invalid_mode,"cancel-mode").inspect().diagnostics,
                  "Rollback","invalid-transaction-cancel-mode"),"A transaction cancellation is interrupting");
  auto invalid_scope=transaction_source;
  const auto start_transaction=invalid_scope.find("<bpmn:transaction");
  const auto end_transaction=invalid_scope.find("</bpmn:transaction>");
  check(start_transaction!=std::string::npos && end_transaction!=std::string::npos,"Expected the transaction in the fixture");
  invalid_scope.replace(end_transaction,sizeof("</bpmn:transaction>")-1,"</bpmn:subProcess>");
  invalid_scope.replace(start_transaction,sizeof("<bpmn:transaction")-1,"<bpmn:subProcess");
  check(has_issue(BpmnBundle::from_source(invalid_scope,"cancel-scope").inspect().diagnostics,
                  "CancelReservation","invalid-transaction-cancel-placement"),
        "A Cancel End must be contained in a transaction");

  const std::string compensation_file="transaction-compensation.bpmn";
  auto compensation=BpmnBundle::read(choreography_path.parent_path()/compensation_file,"transaction-compensation");
  const auto compensation_model=compensation.inspect();
  check(compensation_model.diagnostics.empty() &&
        resolves(compensation_model,compensation_file,"Compensation","eventDefinitionRef",compensation_file,"UndoDefinition") &&
        resolves(compensation_model,compensation_file,"UndoAssociation","targetRef",compensation_file,"ReleaseRoom"),
        "Resolve the process compensation catch and its marked handler association");
  compensation.set_reference(compensation_file,"Compensation","attachedToRef","CancelReservation");
  check(has_issue(compensation.inspect().diagnostics,"Compensation","invalid-process-compensation-attachment"),
        "A Compensation Boundary must be attached to a process activity");
  compensation.set_reference(compensation_file,"Compensation","attachedToRef","ReserveRoom");
  compensation.set_reference(compensation_file,"UndoAssociation","targetRef","ReserveRoom");
  check(has_issue(compensation.inspect().diagnostics,"UndoAssociation","invalid-process-compensation-association"),
        "A compensation association must target a marked handler");
  compensation.set_reference(compensation_file,"UndoAssociation","sourceRef","ReleaseRoom");
  compensation.set_reference(compensation_file,"UndoAssociation","targetRef","Compensation");
  check(has_issue(compensation.inspect().diagnostics,"UndoAssociation","invalid-process-compensation-association"),
        "A compensation association must lead from the boundary event");
  compensation.set_reference(compensation_file,"RejectBooking","sourceRef","Compensation");
  check(has_issue(compensation.inspect().diagnostics,"RejectBooking","invalid-process-compensation-flow"),
        "The compensation catch cannot start a sequence flow");
  compensation.set_reference(compensation_file,"RejectBooking","sourceRef","ReserveRoom");
  compensation.set_reference(compensation_file,"RejectBooking","targetRef","ReleaseRoom");
  check(has_issue(compensation.inspect().diagnostics,"RejectBooking","invalid-process-compensation-flow"),
        "A handler cannot enter normal sequence flow");

  auto choreography=BpmnBundle::read(choreography_path,"shipment-v1");
  const auto choreography_model=choreography.inspect();
  check(choreography_model.diagnostics.empty(),"The choreography fixture must resolve participants, flows, and DI");
  check(resolves(choreography_model,"choreography.bpmn","QuoteTask","initiatingParticipantRef","choreography.bpmn","Customer") &&
        resolves(choreography_model,"choreography.bpmn","QuoteTask","messageFlowRef","choreography.bpmn","ReturnFlow") &&
        resolves(choreography_model,"choreography.bpmn","QuoteCustomerBand","choreographyActivityShape","choreography.bpmn","QuoteShape") &&
        resolves(choreography_model,"choreography.bpmn","ConfirmCarrierBand","bpmnElement","choreography.bpmn","Carrier"),
        "Choreography semantics and participant diagram references did not resolve");
  choreography.set_reference("choreography.bpmn","QuoteTask","initiatingParticipantRef","exchange:Carrier");
  check(has_issue(choreography.inspect().diagnostics,"QuoteCustomerBand","invalid-choreography-band"),
        "A choreography band whose role disagrees with the model must be diagnosed");
  choreography.set_reference("choreography.bpmn","QuoteTask","initiatingParticipantRef","exchange:Customer");
  choreography.set_name("choreography.bpmn","QuoteTask","Quote international shipment");
  choreography.export_to(scratch.directory/"choreography");
  const auto exported_choreography=BpmnBundle::read(scratch.directory/"choreography"/"choreography.bpmn","shipment-v2");
  const auto exported_xml=exported_choreography.xml_documents().at("choreography.bpmn");
  check(exported_choreography.inspect().diagnostics.empty() && !exported_choreography.deployment().definition &&
        exported_xml.find("exchange:Customer")!=std::string::npos && exported_xml.find("notes:audit=\"retain\"")!=std::string::npos &&
        exported_xml.find("Quote international shipment")!=std::string::npos,
        "Choreography draft interchange must retain QNames, labels, and opaque XML");

  const auto calls_path=choreography_path.parent_path()/"choreography-calls"/"booking.bpmn";
  auto choreography_calls=BpmnBundle::read(calls_path,"choreography-calls-v1");
  const auto calls_model=choreography_calls.inspect();
  check(calls_model.diagnostics.empty() &&
        resolves(calls_model,"booking.bpmn","CallReserve","calledChoreographyRef","library.bpmn","Reservation") &&
        resolves(calls_model,"booking.bpmn","MapBuyer","innerParticipantRef","library.bpmn","Buyer") &&
        resolves(calls_model,"booking.bpmn","MapBuyer","outerParticipantRef","booking.bpmn","Sender") &&
        resolves(calls_model,"library.bpmn","Reservation","initiatingParticipantRef","library.bpmn","Buyer"),
        "Call targets and their participant mappings must resolve across a local import");
  choreography_calls.set_reference("booking.bpmn","CallReserve","initiatingParticipantRef","Courier");
  check(has_issue(choreography_calls.inspect().diagnostics,"CallReserve","invalid-choreography-participant-mapping"),
        "A call and its referenced reusable task must agree on their mapped initiator");
  choreography_calls.set_reference("booking.bpmn","CallReserve","initiatingParticipantRef","Sender");
  choreography_calls.set_reference("booking.bpmn","CallReserve","calledChoreographyRef","library:RequestMessage");
  check(has_issue(choreography_calls.inspect().diagnostics,"CallReserve","invalid-called-choreography"),
        "A call target must resolve to a choreography or reusable choreography task");
  choreography_calls.set_reference("booking.bpmn","CallReserve","calledChoreographyRef","library:Reservation");
  choreography_calls.set_reference("booking.bpmn","MapBuyer","outerParticipantRef","Courier");
  check(has_issue(choreography_calls.inspect().diagnostics,"CallReserve","invalid-choreography-participant-mapping"),
        "Editing a mapping child must validate its new participant reference");
  choreography_calls.set_reference("booking.bpmn","MapBuyer","outerParticipantRef","Sender");
  choreography_calls.export_to(scratch.directory/"choreography-calls");
  const auto exported_calls=BpmnBundle::read(scratch.directory/"choreography-calls"/"booking.bpmn","choreography-calls-v2");
  check(exported_calls.inspect().diagnostics.empty() && exported_calls.xml_documents().at("booking.bpmn").find("Retain participant contract")!=std::string::npos,
        "Call interchange must preserve the library import and opaque content on a participant mapping");

  auto combined=BpmnBundle::read(choreography_path.parent_path()/"combined-choreography.bpmn","combined-v1");
  const auto combined_model=combined.inspect();
  const std::string combined_file="combined-choreography.bpmn";
  check(combined_model.diagnostics.empty() &&
        resolves(combined_model,combined_file,"DeliveryCollaboration","choreographyRef",combined_file,"Delivery") &&
        resolves(combined_model,combined_file,"SenderMapping","innerParticipantRef",combined_file,"SenderRole") &&
        resolves(combined_model,combined_file,"RequestMapping","outerMessageFlowRef",combined_file,"OuterRequest"),
        "A combined view must link its choreography, participant mappings and message-flow mappings");
  combined.set_reference(combined_file,"OuterRequest","sourceRef","CarrierPool");
  combined.set_reference(combined_file,"OuterRequest","targetRef","SenderPool");
  check(has_issue(combined.inspect().diagnostics,"DeliveryCollaboration","invalid-collaboration-message-mapping"),
        "A mapped message may not reverse the direction of its choreography exchange");
  auto invalid_multiplicity=combined.xml_documents().at(combined_file);
  const std::string finite="maximum=\"5\"";
  const auto limit=invalid_multiplicity.find(finite);
  check(limit!=std::string::npos,"Expected the finite multiplicity from the combined choreography fixture");
  invalid_multiplicity.replace(limit,finite.size(),"maximum=\"1\"");
  const auto multiplicity_file=scratch.directory/"invalid-multiplicity.bpmn";
  std::ofstream(multiplicity_file,std::ios::binary)<<invalid_multiplicity;
  const auto incorrect=BpmnBundle::read(multiplicity_file,"participant-multiplicity-draft");
  check(has_issue(incorrect.inspect().diagnostics,"Senders","invalid-participant-multiplicity"),
        "A participant maximum below the minimum must be diagnosed");

  const std::string timer_file="choreography-timer.bpmn";
  const auto dated=BpmnBundle::read(choreography_path.parent_path()/timer_file,"choreography-absolute-timer");
  check(dated.inspect().diagnostics.empty(),"An absolute timer can precede a task whose initiator was absent from the previous exchange");
  auto relative_xml=dated.xml_documents().at(timer_file);
  const std::string fixed_time="<bpmn:timeDate xsi:type=\"bpmn:tFormalExpression\">2027-01-01T10:00:00Z</bpmn:timeDate>";
  const auto clock=relative_xml.find(fixed_time);
  check(clock!=std::string::npos,"Expected the absolute timer in the choreography timer fixture");
  relative_xml.replace(clock,fixed_time.size(),"<bpmn:timeDuration xsi:type=\"bpmn:tFormalExpression\">PT5M</bpmn:timeDuration>");
  const auto relative_file=scratch.directory/"choreography-relative-timer.bpmn";
  std::ofstream(relative_file,std::ios::binary)<<relative_xml;
  const auto relative=BpmnBundle::read(relative_file,"choreography-relative-timer");
  check(has_issue(relative.inspect().diagnostics,"InspectionTime","invalid-relative-choreography-timer"),
        "A relative timer must diagnose an initiator who did not participate in the preceding exchange");

  const std::string gateway_file="choreography-event-gateway.bpmn";
  auto choreography_gateway=BpmnBundle::read(choreography_path.parent_path()/gateway_file,"choreography-event-gateway");
  check(choreography_gateway.inspect().diagnostics.empty(),"A choreography event gateway should accept compatible tasks and a timer");
  choreography_gateway.set_reference(gateway_file,"CancelShipment","initiatingParticipantRef","Carrier");
  check(has_issue(choreography_gateway.inspect().diagnostics,"QuoteOutcome","invalid-choreography-event-gateway-roles"),
        "Task branches that share neither sender nor receiver must be diagnosed");
  choreography_gateway.set_reference(gateway_file,"CancelShipment","initiatingParticipantRef","Sender");
  choreography_gateway.set_reference(gateway_file,"Timeout","targetRef","ConditionalWait");
  check(has_issue(choreography_gateway.inspect().diagnostics,"QuoteOutcome","invalid-choreography-event-gateway-target"),
        "Conditional events must be diagnosed when reached directly from a choreography event gateway");
  choreography_gateway.set_reference(gateway_file,"Timeout","targetRef","QuoteTimeout");
  choreography_gateway.set_reference(gateway_file,"Cancellation","targetRef","Broker");
  auto unshared_parties=choreography_gateway.xml_documents().at(gateway_file);
  const auto cancel_task=unshared_parties.find("id=\"CancelShipment\"");
  const auto recipient=unshared_parties.find("<bpmn:participantRef>Carrier</bpmn:participantRef>",cancel_task);
  check(recipient!=std::string::npos,"Expected the cancellation participant in the event gateway fixture");
  unshared_parties.replace(recipient,std::string("<bpmn:participantRef>Carrier</bpmn:participantRef>").size(),
                           "<bpmn:participantRef>Broker</bpmn:participantRef>");
  const auto event_fixture=scratch.directory/"choreography-event-gateway-incompatible.bpmn";
  std::ofstream(event_fixture,std::ios::binary)<<unshared_parties;
  const auto unshared=BpmnBundle::read(event_fixture,"choreography-event-gateway-unshared");
  check(has_issue(unshared.inspect().diagnostics,"QuoteOutcome","invalid-choreography-event-gateway-timer"),
        "An event gateway with a timer must diagnose branch participants absent from the preceding activity");

  const std::string parallel_gateway_file="choreography-parallel-gateways.bpmn";
  auto parallel_gateway=BpmnBundle::read(choreography_path.parent_path()/parallel_gateway_file,"choreography-parallel-gateways");
  check(parallel_gateway.inspect().diagnostics.empty(),"A parallel fork and join can use different senders and receivers on their branches");
  parallel_gateway.set_reference(parallel_gateway_file,"ReviewShipment","initiatingParticipantRef","Broker");
  parallel_gateway.set_reference(parallel_gateway_file,"Review","sourceRef","Broker");
  parallel_gateway.set_reference(parallel_gateway_file,"Review","targetRef","Carrier");
  check(has_issue(parallel_gateway.inspect().diagnostics,"Fork","invalid-choreography-parallel-gateway-participation"),
        "A gateway chain must preserve the preceding participation rule for a parallel fork");
  parallel_gateway.set_reference(parallel_gateway_file,"ReviewShipment","initiatingParticipantRef","Carrier");
  parallel_gateway.set_reference(parallel_gateway_file,"Review","sourceRef","Carrier");
  parallel_gateway.set_reference(parallel_gateway_file,"Review","targetRef","Broker");
  parallel_gateway.set_reference(parallel_gateway_file,"ConfirmShipment","initiatingParticipantRef","Sender");
  parallel_gateway.set_reference(parallel_gateway_file,"Confirm","sourceRef","Sender");
  parallel_gateway.set_reference(parallel_gateway_file,"Confirm","targetRef","Broker");
  check(has_issue(parallel_gateway.inspect().diagnostics,"Join","invalid-choreography-parallel-gateway-participation"),
        "After a parallel join the initiator must have participated in every incoming branch activity");

  const std::string inclusive_gateway_file="choreography-inclusive-gateways.bpmn";
  auto inclusive_gateway=BpmnBundle::read(choreography_path.parent_path()/inclusive_gateway_file,"choreography-inclusive-gateways");
  const auto inclusive_model=inclusive_gateway.inspect();
  check(inclusive_model.diagnostics.empty() &&
        resolves(inclusive_model,inclusive_gateway_file,"Choose","default",inclusive_gateway_file,"Standard"),
        "An inclusive split and merge should accept a common initiator with conditional and default flows");
  inclusive_gateway.set_reference(inclusive_gateway_file,"Reserve","initiatingParticipantRef","Carrier");
  inclusive_gateway.set_reference(inclusive_gateway_file,"ReserveMessage","sourceRef","Carrier");
  inclusive_gateway.set_reference(inclusive_gateway_file,"ReserveMessage","targetRef","Sender");
  check(has_issue(inclusive_gateway.inspect().diagnostics,"Choose","invalid-choreography-inclusive-split-initiators"),
        "An inclusive split must use the same initiator on every branch, including across chained gateways");
  inclusive_gateway.set_reference(inclusive_gateway_file,"Reserve","initiatingParticipantRef","Sender");
  inclusive_gateway.set_reference(inclusive_gateway_file,"ReserveMessage","sourceRef","Sender");
  inclusive_gateway.set_reference(inclusive_gateway_file,"ReserveMessage","targetRef","Carrier");
  inclusive_gateway.set_reference(inclusive_gateway_file,"Confirm","initiatingParticipantRef","Carrier");
  inclusive_gateway.set_reference(inclusive_gateway_file,"ConfirmMessage","sourceRef","Carrier");
  inclusive_gateway.set_reference(inclusive_gateway_file,"ConfirmMessage","targetRef","Sender");
  check(has_issue(inclusive_gateway.inspect().diagnostics,"Join","invalid-choreography-inclusive-gateway-participation"),
        "After an inclusive merge the initiator must have participated in every preceding branch activity");

  const std::string inclusive_split_roles_file="choreography-inclusive-split-roles.bpmn";
  auto inclusive_split_roles=BpmnBundle::read(choreography_path.parent_path()/inclusive_split_roles_file,
                                               "choreography-inclusive-split-roles");
  check(inclusive_split_roles.inspect().diagnostics.empty(),
        "An inclusive split accepts a common prior receiver and all downstream task and call senders in prior participants");
  auto inclusive_split_import=BpmnBundle::read(choreography_path.parent_path()/"choreography-inclusive-split-import"/"booking.bpmn",
                                                "choreography-inclusive-split-import");
  const auto inclusive_split_import_model=inclusive_split_import.inspect();
  check(inclusive_split_import_model.diagnostics.empty() &&
        resolves(inclusive_split_import_model,"booking.bpmn","CallReserve","calledChoreographyRef","library.bpmn","Reusable") &&
        resolves(inclusive_split_import_model,"booking.bpmn","MapCarrier","innerParticipantRef","library.bpmn","InnerCarrier"),
        "An inclusive split must resolve sender roles through an imported called choreography");
  auto role_mismatch_xml=inclusive_split_roles.xml_documents().at(inclusive_split_roles_file);
  const auto replace_once=[&](const std::string& before,const std::string& after) {
   const auto at=role_mismatch_xml.find(before);
   const auto message="Expected inclusive split role fixture text: "+before;
   check(at!=std::string::npos,message.c_str());
   if (at!=std::string::npos) role_mismatch_xml.replace(at,before.size(),after);
  };
  replace_once("id=\"Reserve\" initiatingParticipantRef=\"Broker\"",
               "id=\"Reserve\" initiatingParticipantRef=\"Carrier\"");
  replace_once("id=\"CallReserve\" calledChoreographyRef=\"Reusable\" initiatingParticipantRef=\"Broker\"",
               "id=\"CallReserve\" calledChoreographyRef=\"Reusable\" initiatingParticipantRef=\"Carrier\"");
  replace_once("id=\"ReserveMessage\" sourceRef=\"Broker\" targetRef=\"Carrier\"",
               "id=\"ReserveMessage\" sourceRef=\"Carrier\" targetRef=\"Broker\"");
  replace_once("id=\"ReserveReply\" sourceRef=\"Carrier\" targetRef=\"Broker\"",
               "id=\"ReserveReply\" sourceRef=\"Broker\" targetRef=\"Carrier\"");
  replace_once("id=\"ReserveAlternate\" initiatingParticipantRef=\"Broker\"",
               "id=\"ReserveAlternate\" initiatingParticipantRef=\"Carrier\"");
  replace_once("id=\"AlternateMessage\" sourceRef=\"Broker\" targetRef=\"Carrier\"",
               "id=\"AlternateMessage\" sourceRef=\"Carrier\" targetRef=\"Broker\"");
  replace_once("id=\"AlternateReply\" sourceRef=\"Carrier\" targetRef=\"Broker\"",
               "id=\"AlternateReply\" sourceRef=\"Broker\" targetRef=\"Carrier\"");
  replace_once("<bpmn:innerParticipantRef>InnerBroker</bpmn:innerParticipantRef>\n        <bpmn:outerParticipantRef>Broker</bpmn:outerParticipantRef>",
               "<bpmn:innerParticipantRef>InnerBroker</bpmn:innerParticipantRef>\n        <bpmn:outerParticipantRef>Carrier</bpmn:outerParticipantRef>");
  replace_once("<bpmn:innerParticipantRef>InnerCarrier</bpmn:innerParticipantRef>\n        <bpmn:outerParticipantRef>Carrier</bpmn:outerParticipantRef>",
               "<bpmn:innerParticipantRef>InnerCarrier</bpmn:innerParticipantRef>\n        <bpmn:outerParticipantRef>Broker</bpmn:outerParticipantRef>");
  const auto role_mismatch_path=scratch.directory/"choreography-inclusive-split-role-mismatch.bpmn";
  std::ofstream(role_mismatch_path,std::ios::binary)<<role_mismatch_xml;
  const auto role_mismatch=BpmnBundle::read(role_mismatch_path,"choreography-inclusive-split-role-mismatch").inspect();
  check(has_issue(role_mismatch.diagnostics,"Choose","invalid-choreography-inclusive-split-role"),
        "An inclusive split rejects a shared initiator who is neither the preceding activities' common sender nor receiver");

  auto sender_mismatch_xml=inclusive_split_roles.xml_documents().at(inclusive_split_roles_file);
  const auto offer_start=sender_mismatch_xml.find("<bpmn:subChoreography id=\"Offer\"");
  const auto offer_end=offer_start==std::string::npos ? std::string::npos :
   sender_mismatch_xml.find("</bpmn:subChoreography>",offer_start);
  const std::string carrier_participant="<bpmn:participantRef>Carrier</bpmn:participantRef>";
  const auto carrier_in_offer=offer_start==std::string::npos ? std::string::npos :
   sender_mismatch_xml.find(carrier_participant,offer_start);
  check(offer_end!=std::string::npos && carrier_in_offer<offer_end,
        "Expected the downstream sender participant inside the second preceding sub-choreography");
  if (offer_end!=std::string::npos && carrier_in_offer<offer_end)
   sender_mismatch_xml.erase(carrier_in_offer,carrier_participant.size());
  const auto sender_mismatch_path=scratch.directory/"choreography-inclusive-split-sender-mismatch.bpmn";
  std::ofstream(sender_mismatch_path,std::ios::binary)<<sender_mismatch_xml;
  const auto sender_mismatch=BpmnBundle::read(sender_mismatch_path,"choreography-inclusive-split-sender-mismatch").inspect();
  check(has_issue(sender_mismatch.diagnostics,"Choose","invalid-choreography-inclusive-split-senders"),
        "An inclusive split rejects every downstream sender who is missing from any preceding activity");
  auto loopback_sender_xml=inclusive_split_roles.xml_documents().at(inclusive_split_roles_file);
  const auto replace_loopback_once=[&](const std::string& before,const std::string& after) {
   const auto at=loopback_sender_xml.find(before);
   check(at!=std::string::npos,"Expected inclusive split loopback fixture text");
   if (at!=std::string::npos) loopback_sender_xml.replace(at,before.size(),after);
  };
  replace_loopback_once("<bpmn:choreographyTask id=\"FollowUp\" initiatingParticipantRef=\"Carrier\">\n      <bpmn:participantRef>Carrier</bpmn:participantRef><bpmn:participantRef>Broker</bpmn:participantRef>",
                        "<bpmn:choreographyTask id=\"FollowUp\" initiatingParticipantRef=\"Broker\">\n      <bpmn:participantRef>Broker</bpmn:participantRef><bpmn:participantRef>Seller</bpmn:participantRef>");
  replace_loopback_once("<bpmn:messageFlow id=\"FollowMessage\" sourceRef=\"Carrier\" targetRef=\"Broker\"/>",
                        "<bpmn:messageFlow id=\"FollowMessage\" sourceRef=\"Broker\" targetRef=\"Seller\"/>");
  replace_loopback_once("<bpmn:messageFlow id=\"FollowReply\" sourceRef=\"Broker\" targetRef=\"Carrier\"/>",
                        "<bpmn:messageFlow id=\"FollowReply\" sourceRef=\"Seller\" targetRef=\"Broker\"/>");
  replace_loopback_once("<bpmn:sequenceFlow id=\"Finish\" sourceRef=\"Join\" targetRef=\"Confirm\"/>",
                        "<bpmn:sequenceFlow id=\"Finish\" sourceRef=\"Join\" targetRef=\"Reserve\"/>");
  const auto loopback_sender_path=scratch.directory/"choreography-inclusive-split-loopback-sender.bpmn";
  std::ofstream(loopback_sender_path,std::ios::binary)<<loopback_sender_xml;
  const auto loopback_sender=BpmnBundle::read(loopback_sender_path,"choreography-inclusive-split-loopback-sender").inspect();
  check(has_issue(loopback_sender.diagnostics,"Choose","invalid-choreography-inclusive-split-senders"),
        "A loopback from the inclusive merge must not hide a branch-only downstream sender before that merge");
  auto unmapped_call_xml=inclusive_split_roles.xml_documents().at(inclusive_split_roles_file);
  const std::string carrier_mapping="<bpmn:participantAssociation>\n        <bpmn:innerParticipantRef>InnerCarrier</bpmn:innerParticipantRef>\n        <bpmn:outerParticipantRef>Carrier</bpmn:outerParticipantRef>\n      </bpmn:participantAssociation>";
  const auto carrier_mapping_at=unmapped_call_xml.find(carrier_mapping);
  check(carrier_mapping_at!=std::string::npos,"Expected the call's mapping for the reusable sender participant");
  if (carrier_mapping_at!=std::string::npos) unmapped_call_xml.erase(carrier_mapping_at,carrier_mapping.size());
  const auto unmapped_call_path=scratch.directory/"choreography-inclusive-split-unmapped-call.bpmn";
  std::ofstream(unmapped_call_path,std::ios::binary)<<unmapped_call_xml;
  const auto unmapped_call=BpmnBundle::read(unmapped_call_path,"choreography-inclusive-split-unmapped-call").inspect();
  check(has_issue(unmapped_call.diagnostics,"Choose","invalid-choreography-inclusive-split-senders"),
        "A call branch with an unresolved participant association cannot prove its downstream senders participated upstream");

  const std::string visibility_file="choreography-inclusive-visibility.bpmn";
  auto visible_gateway=BpmnBundle::read(choreography_path.parent_path()/visibility_file,"choreography-inclusive-visibility");
  check(visible_gateway.inspect().diagnostics.empty(),
        "A conditional inclusive gateway accepts participants who received prior messages in its expanded sub-choreography");
  auto hidden_data_xml=visible_gateway.xml_documents().at(visibility_file);
  const std::string broker_message_ref="<bpmn:messageFlowRef>PlanBrokerMessage</bpmn:messageFlowRef>";
  const auto broker_reference=hidden_data_xml.find(broker_message_ref);
  check(broker_reference!=std::string::npos,"Expected the sub-choreography message sent to the broker");
  hidden_data_xml.erase(broker_reference,broker_message_ref.size());
  const auto hidden_data_path=scratch.directory/"choreography-inclusive-hidden-data.bpmn";
  std::ofstream(hidden_data_path,std::ios::binary)<<hidden_data_xml;
  auto hidden_gateway=BpmnBundle::read(hidden_data_path,"choreography-inclusive-hidden-data");
  check(has_issue(hidden_gateway.inspect().diagnostics,"Choose","invalid-choreography-inclusive-gateway-data-visibility"),
        "A conditional inclusive branch must not depend on participants who were not endpoints of any upstream message");
  auto loopback_xml=hidden_data_xml;
  const std::string loopback_flow="<bpmn:sequenceFlow id=\"EscalateJoin\" sourceRef=\"Escalate\" targetRef=\"Join\"/>";
  const auto loopback_position=loopback_xml.find(loopback_flow);
  check(loopback_position!=std::string::npos,"Expected the downstream broker exchange before the inclusive merge");
  loopback_xml.replace(loopback_position,loopback_flow.size(),
                       "<bpmn:sequenceFlow id=\"EscalateJoin\" sourceRef=\"Escalate\" targetRef=\"Choose\"/>");
  const std::string diverging_gateway="<bpmn:inclusiveGateway id=\"Choose\" default=\"Standard\" gatewayDirection=\"Diverging\"/>";
  const auto gateway_direction=loopback_xml.find(diverging_gateway);
  check(gateway_direction!=std::string::npos,"Expected the loopback gateway direction");
  loopback_xml.replace(gateway_direction,diverging_gateway.size(),
                       "<bpmn:inclusiveGateway id=\"Choose\" default=\"Standard\" gatewayDirection=\"Mixed\"/>");
  const std::string finish_flow="<bpmn:sequenceFlow id=\"Finish\" sourceRef=\"Join\" targetRef=\"Confirm\"/>";
  const auto finish_position=loopback_xml.find(finish_flow);
  check(finish_position!=std::string::npos,"Expected the post-merge flow");
  loopback_xml.replace(finish_position,finish_flow.size(),
                       "<bpmn:sequenceFlow id=\"Finish\" sourceRef=\"Confirm\" targetRef=\"Join\"/>");
  const auto loopback_path=scratch.directory/"choreography-inclusive-loopback.bpmn";
  std::ofstream(loopback_path,std::ios::binary)<<loopback_xml;
  auto loopback_gateway=BpmnBundle::read(loopback_path,"choreography-inclusive-loopback");
  const auto loopback_diagnostics=loopback_gateway.inspect().diagnostics;
  std::string loopback_report;
  for (const auto& issue:loopback_diagnostics) loopback_report+=issue.code+":"+issue.reason+"; ";
  const auto loopback_message="A downstream message reached through a loop-back cannot prove visibility before the gateway's first evaluation; diagnostics: "+loopback_report;
  check(has_issue(loopback_diagnostics,"Choose","invalid-choreography-inclusive-gateway-data-visibility"),
        loopback_message.c_str());
  const std::string nested_visibility_file="choreography-inclusive-nested-visibility.bpmn";
  auto nested_visible=BpmnBundle::read(choreography_path.parent_path()/nested_visibility_file,"choreography-inclusive-nested-visibility");
  check(nested_visible.inspect().diagnostics.empty(),
        "A nested conditional gateway inherits participants visible in its enclosing choreography");
  auto nested_hidden_xml=nested_visible.xml_documents().at(nested_visibility_file);
  const std::string broker_upstream_ref="<bpmn:messageFlowRef>StartBrokerMessage</bpmn:messageFlowRef>";
  const auto broker_upstream=nested_hidden_xml.find(broker_upstream_ref);
  check(broker_upstream!=std::string::npos,"Expected the enclosing choreography's broker message reference");
  nested_hidden_xml.erase(broker_upstream,broker_upstream_ref.size());
  const auto nested_hidden_path=scratch.directory/"choreography-inclusive-nested-hidden.bpmn";
  std::ofstream(nested_hidden_path,std::ios::binary)<<nested_hidden_xml;
  auto nested_hidden=BpmnBundle::read(nested_hidden_path,"choreography-inclusive-nested-hidden");
  check(has_issue(nested_hidden.inspect().diagnostics,"InnerChoose","invalid-choreography-inclusive-gateway-data-visibility"),
        "A nested conditional gateway rejects a broker who received no upstream message in its enclosing choreography");

  const auto call_visibility_dir=choreography_path.parent_path()/"choreography-inclusive-call-visibility";
  const auto call_visibility_path=call_visibility_dir/"booking.bpmn";
  auto call_visible=BpmnBundle::read(call_visibility_path,"choreography-inclusive-call-visibility");
  const auto call_visibility_diagnostics=call_visible.inspect().diagnostics;
  std::string call_visibility_report;
  for (const auto& issue:call_visibility_diagnostics)
   call_visibility_report+=issue.element.id+":"+issue.code+":"+issue.reason+"; ";
  const auto call_visibility_message="A mapped imported call exposes its message endpoints to a conditional inclusive split; diagnostics: "+call_visibility_report;
  check(call_visibility_diagnostics.empty(),call_visibility_message.c_str());
  const auto call_visibility_source=call_visible.source_documents().at("booking.bpmn");
  const std::string carrier_call_mapping="<bpmn:participantAssociation id=\"VisibilityMapCarrier\">\n        <bpmn:innerParticipantRef>library:InnerCarrier</bpmn:innerParticipantRef>\n        <bpmn:outerParticipantRef>Broker</bpmn:outerParticipantRef>\n      </bpmn:participantAssociation>";
  const auto carrier_call_mapping_at=call_visibility_source.find(carrier_call_mapping);
  check(carrier_call_mapping_at!=std::string::npos,"Expected the imported call's receiver participant mapping");
  auto unresolved_call_source=call_visibility_source;
  if (carrier_call_mapping_at!=std::string::npos)
   unresolved_call_source.erase(carrier_call_mapping_at,carrier_call_mapping.size());
  const std::string visible_relay="<bpmn:subChoreography id=\"VisibilityRelay\" initiatingParticipantRef=\"Sender\">\n      <bpmn:participantRef>Sender</bpmn:participantRef><bpmn:participantRef>Broker</bpmn:participantRef><bpmn:participantRef>Carrier</bpmn:participantRef>\n      <bpmn:choreographyTask id=\"VisibilityRelayExchange\" initiatingParticipantRef=\"Sender\">\n        <bpmn:participantRef>Sender</bpmn:participantRef><bpmn:participantRef>Broker</bpmn:participantRef>\n        <bpmn:messageFlowRef>PlanMessage</bpmn:messageFlowRef>\n      </bpmn:choreographyTask>\n    </bpmn:subChoreography>";
  const std::string relay_covering_participants="<bpmn:subChoreography id=\"VisibilityRelay\" initiatingParticipantRef=\"Carrier\">\n      <bpmn:participantRef>Sender</bpmn:participantRef><bpmn:participantRef>Broker</bpmn:participantRef><bpmn:participantRef>Carrier</bpmn:participantRef>\n      <bpmn:choreographyTask id=\"VisibilityRelayExchange\" initiatingParticipantRef=\"Carrier\">\n        <bpmn:participantRef>Carrier</bpmn:participantRef><bpmn:participantRef>Broker</bpmn:participantRef>\n        <bpmn:messageFlowRef>PrecedingMessage</bpmn:messageFlowRef>\n      </bpmn:choreographyTask>\n    </bpmn:subChoreography>";
  const auto visible_relay_at=unresolved_call_source.find(visible_relay);
  check(visible_relay_at!=std::string::npos,"Expected the role-resolvable activity between the call and inclusive split");
  if (visible_relay_at!=std::string::npos)
   unresolved_call_source.replace(visible_relay_at,visible_relay.size(),relay_covering_participants);
  const auto unresolved_call_dir=scratch.directory/"inclusive-call-visibility-unresolved";
  fs::create_directory(unresolved_call_dir);
  std::ofstream(unresolved_call_dir/"booking.bpmn",std::ios::binary)<<unresolved_call_source;
  fs::copy_file(call_visibility_dir/"library.bpmn",unresolved_call_dir/"library.bpmn");
  auto unresolved_visibility=BpmnBundle::read(unresolved_call_dir/"booking.bpmn","inclusive-call-visibility-unresolved");
  check(has_issue_reason(unresolved_visibility.inspect().diagnostics,"Choose",
                         "invalid-choreography-inclusive-gateway-data-visibility","participant mapping is unresolved"),
        "An unmapped imported call must fail closed instead of being treated as proof of data visibility");

  auto descriptive_xml=hidden_gateway.xml_documents().at(hidden_data_path.filename().string());
  const std::string condition="<bpmn:conditionExpression xsi:type=\"bpmn:tFormalExpression\">$capacity &gt; 0</bpmn:conditionExpression>";
  const auto condition_start=descriptive_xml.find(condition);
  check(condition_start!=std::string::npos,"Expected the inclusive gateway condition in the hidden-data model");
  descriptive_xml.erase(condition_start,condition.size());
  const auto descriptive_path=scratch.directory/"choreography-inclusive-no-condition.bpmn";
  std::ofstream(descriptive_path,std::ios::binary)<<descriptive_xml;
  auto descriptive_gateway=BpmnBundle::read(descriptive_path,"choreography-inclusive-no-condition");
  const auto descriptive_model=descriptive_gateway.inspect();
  check(!has_issue(descriptive_model.diagnostics,"Choose","invalid-choreography-inclusive-gateway-data-visibility"),
        "A gateway without condition expressions does not require condition-data visibility evidence");

  const std::string conditional_visibility_file="choreography-conditional-event-visibility.bpmn";
  auto visible_conditional=BpmnBundle::read(choreography_path.parent_path()/conditional_visibility_file,
                                             "choreography-conditional-event-visibility");
  check(!has_issue(visible_conditional.inspect().diagnostics,"WaitForUpdate",
                   "invalid-choreography-conditional-event-data-visibility"),
        "A normal-flow conditional event accepts data previously sent to every choreography participant");
  const std::string hidden_conditional_file="choreography-conditional-event-hidden.bpmn";
  auto hidden_conditional=BpmnBundle::read(choreography_path.parent_path()/hidden_conditional_file,
                                            "choreography-conditional-event-hidden");
  check(has_issue(hidden_conditional.inspect().diagnostics,"WaitForUpdate",
                  "invalid-choreography-conditional-event-data-visibility"),
        "A normal-flow conditional event rejects data that was not previously sent to every participant");
  const std::string loop_conditional_file="choreography-conditional-event-loop.bpmn";
  auto loop_conditional=BpmnBundle::read(choreography_path.parent_path()/loop_conditional_file,
                                         "choreography-conditional-event-loop");
  check(!has_issue(loop_conditional.inspect().diagnostics,"WaitForUpdate",
                   "invalid-choreography-conditional-event-data-visibility"),
        "A loopback after a conditional catch preserves messages visible before its first evaluation");
  const std::string call_inheritance_file="choreography-conditional-event-call-inheritance.bpmn";
  auto call_inheritance=BpmnBundle::read(choreography_path.parent_path()/call_inheritance_file,
                                          "choreography-conditional-event-call-inheritance");
  check(!has_issue(call_inheritance.inspect().diagnostics,"WaitForCondition",
                   "invalid-choreography-conditional-event-data-visibility"),
        "A call before a nested choreography preserves call visibility context for conditional events");

  const std::string complex_gateway_file="choreography-complex-gateway.bpmn";
  auto complex_gateway=BpmnBundle::read(choreography_path.parent_path()/complex_gateway_file,"choreography-complex-gateway");
  const auto complex_model=complex_gateway.inspect();
  check(complex_model.diagnostics.empty() &&
        resolves(complex_model,complex_gateway_file,"AssessThreshold","default",complex_gateway_file,"LateArrival"),
        "A choreography Complex Gateway accepts a threshold activation condition and an outgoing default flow");
  complex_gateway.set_reference(complex_gateway_file,"AssessThreshold","default","QuoteOne");
  check(has_issue(complex_gateway.inspect().diagnostics,"AssessThreshold","invalid-choreography-complex-default"),
        "A choreography Complex Gateway must not select an incoming flow as its default");
  complex_gateway.set_reference(complex_gateway_file,"AssessThreshold","default","ReviewQuotes");
  check(has_issue(complex_gateway.inspect().diagnostics,"AssessThreshold","invalid-choreography-complex-default"),
        "A choreography Complex Gateway default reference must be a sequence flow");

  const std::string links_file="choreography-links.bpmn";
  auto linked=BpmnBundle::read(choreography_path.parent_path()/links_file,"choreography-links");
  const auto linked_model=linked.inspect();
  check(linked_model.diagnostics.empty() &&
        resolves(linked_model,links_file,"ReleaseSource","target",links_file,"ReleaseTarget") &&
        resolves(linked_model,links_file,"ReleaseTarget","source",links_file,"ReleaseSource"),
        "A choreography link must resolve its pair's named definition references");
  linked.set_reference(links_file,"AfterJump","sourceRef","JumpToRelease");
  check(has_issue(linked.inspect().diagnostics,"LinkedExchange","invalid-choreography-link-direction"),
        "A throw link with a direct outgoing sequence flow must be diagnosed");
  linked.set_reference(links_file,"AfterJump","sourceRef","AtRelease");
  linked.set_reference(links_file,"ReleaseShipment","initiatingParticipantRef","Broker");
  linked.set_reference(links_file,"Release","sourceRef","Broker");
  auto linked_actors=linked.xml_documents().at(links_file);
  const auto release_task=linked_actors.find("id=\"ReleaseShipment\"");
  const std::string sender="<bpmn:participantRef>Sender</bpmn:participantRef>";
  const auto release_sender=linked_actors.find(sender,release_task);
  check(release_sender!=std::string::npos,"Expected the linked release initiator in the choreography fixture");
  linked_actors.replace(release_sender,sender.size(),"<bpmn:participantRef>Broker</bpmn:participantRef>");
  const auto different_sender=scratch.directory/"choreography-link-different-sender.bpmn";
  std::ofstream(different_sender,std::ios::binary)<<linked_actors;
  const auto invalid_link=BpmnBundle::read(different_sender,"choreography-linked-different-sender");
  check(has_issue(invalid_link.inspect().diagnostics,"LinkedExchange","invalid-choreography-link-sequence"),
        "The equivalent activity sequence through a pair of links must retain the next initiator's participation");

  const std::string boundary_file="choreography-boundary.bpmn";
  auto boundaries=BpmnBundle::read(choreography_path.parent_path()/boundary_file,"choreography-boundary");
  const auto boundaries_model=boundaries.inspect();
  check(boundaries_model.diagnostics.empty() &&
        resolves(boundaries_model,boundary_file,"ExtraInformation","attachedToRef",boundary_file,"BookShipment") &&
        resolves(boundaries_model,boundary_file,"WaitForLoading","attachedToRef",boundary_file,"LoadShipment"),
        "A choreography boundary catch should resolve its activity attachment");
  boundaries.set_reference(boundary_file,"ExtraInformation","attachedToRef","Carrier");
  check(has_issue(boundaries.inspect().diagnostics,"ExtraInformation","invalid-choreography-boundary-attachment"),
        "The message boundary must attach to a choreography task");
  boundaries.set_reference(boundary_file,"ExtraInformation","attachedToRef","BookShipment");
  boundaries.set_reference(boundary_file,"ContinueToLoad","sourceRef","CompensateLoading");
  check(has_issue(boundaries.inspect().diagnostics,"CompensateLoading","invalid-choreography-compensation-flow"),
        "A compensation handler must be associated rather than wired into normal sequence flow");
  boundaries.set_reference(boundary_file,"ContinueToLoad","sourceRef","BookShipment");
  boundaries.set_reference(boundary_file,"LoadingRequest","targetRef","Broker");
  auto new_recipient=boundaries.xml_documents().at(boundary_file);
  const std::string direct_loading_flow="sourceRef=\"BookShipment\" targetRef=\"LoadShipment\"";
  const auto direct_flow=new_recipient.find(direct_loading_flow);
  check(direct_flow!=std::string::npos,"Expected the direct loading flow in the boundary fixture");
  new_recipient.replace(direct_flow,direct_loading_flow.size(),
                        "sourceRef=\"BookShipment\" targetRef=\"RouteLoading\"");
  const auto boundary_event_position=new_recipient.find("<bpmn:boundaryEvent");
  check(boundary_event_position!=std::string::npos,"Expected boundary events in the fixture");
  new_recipient.insert(boundary_event_position,
      "<bpmn:exclusiveGateway id=\"RouteLoading\"/><bpmn:endEvent id=\"LoadingBypass\"/>");
  const auto choreography_end=new_recipient.find("</bpmn:choreography>");
  check(choreography_end!=std::string::npos,"Expected the choreography scope end");
  new_recipient.insert(choreography_end,
      "<bpmn:sequenceFlow id=\"RouteToLoad\" sourceRef=\"RouteLoading\" targetRef=\"LoadShipment\"/>"
      "<bpmn:sequenceFlow id=\"RouteToBypass\" sourceRef=\"RouteLoading\" targetRef=\"LoadingBypass\"/>");
  const auto gateway_fixture=scratch.directory/"choreography-boundary-gateway-path.bpmn";
  std::ofstream(gateway_fixture,std::ios::binary)<<new_recipient;
  const auto gateway_boundary=BpmnBundle::read(gateway_fixture,"choreography-boundary-gateway-path");
  check(!has_issue(gateway_boundary.inspect().diagnostics,"WaitForLoading","invalid-choreography-boundary-timer"),
        "A gateway-only path must preserve the preceding choreography activity for timer visibility");
  const auto loading_task=new_recipient.find("id=\"LoadShipment\"");
  const std::string carrier="<bpmn:participantRef>Carrier</bpmn:participantRef>";
  const auto loading_recipient=new_recipient.find(carrier,loading_task);
  check(loading_recipient!=std::string::npos,"Expected the loading recipient in the boundary fixture");
  new_recipient.replace(loading_recipient,carrier.size(),"<bpmn:participantRef>Broker</bpmn:participantRef>");
  const auto boundary_fixture=scratch.directory/"choreography-boundary-incompatible.bpmn";
  std::ofstream(boundary_fixture,std::ios::binary)<<new_recipient;
  const auto incompatible_boundary=BpmnBundle::read(boundary_fixture,"choreography-boundary-incompatible");
  check(has_issue(incompatible_boundary.inspect().diagnostics,"WaitForLoading","invalid-choreography-boundary-timer"),
        "A timed activity cannot add a participant unavailable in its preceding exchange");
  const auto cancel_event=new_recipient.find("id=\"CancelBooking\"");
  check(cancel_event!=std::string::npos,"Expected the cancellation boundary in the fixture");
  new_recipient.insert(cancel_event,"cancelActivity=\"false\" ");
  const auto cancel_fixture=scratch.directory/"choreography-noninterrupting-cancel.bpmn";
  std::ofstream(cancel_fixture,std::ios::binary)<<new_recipient;
  const auto false_cancel=BpmnBundle::read(cancel_fixture,"noninterrupting-cancel");
  check(has_issue(false_cancel.inspect().diagnostics,"CancelBooking","invalid-choreography-cancel-mode"),
        "A choreography cancellation must interrupt its attached activity");

  const std::string multiple_start_file="choreography-multiple-start.bpmn";
  const auto multiple=BpmnBundle::read(choreography_path.parent_path()/multiple_start_file,"choreography-multiple-start");
  const auto multiple_model=multiple.inspect();
  check(multiple_model.diagnostics.empty() &&
        resolves(multiple_model,multiple_start_file,"QuoteSignal","signalRef",multiple_start_file,"QuoteReady") &&
        resolves(multiple_model,multiple_start_file,"OrderSignal","signalRef",multiple_start_file,"OrderReady"),
        "A multiple choreography start should accept independent timer or signal alternatives");
  auto parallel_start=multiple.xml_documents().at(multiple_start_file);
  const auto start=parallel_start.find("id=\"ScheduledStart\"");
  check(start!=std::string::npos,"Expected the scheduled alternatives in the multiple-start fixture");
  parallel_start.insert(start,"parallelMultiple=\"true\" ");
  const auto parallel_file=scratch.directory/"choreography-multiple-start-parallel.bpmn";
  std::ofstream(parallel_file,std::ios::binary)<<parallel_start;
  const auto rejected_parallel=BpmnBundle::read(parallel_file,"choreography-multiple-start-parallel");
  check(has_issue(rejected_parallel.inspect().diagnostics,"ScheduledStart","invalid-choreography-multiple-start"),
        "A multiple choreography start must accept any one of its triggers instead of waiting for all of them");

  std::cout<<"PASS: native BPMN document export, local imports, ID and QName resolution, DI and extensions, and draft versus deployment\n";
 } catch (const std::exception& e) {
  std::cerr<<e.what()<<'\n';
  return 1;
 }
}
