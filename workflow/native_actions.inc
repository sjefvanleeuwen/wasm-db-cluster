#pragma once

// A governed transition and its proposal outcome use the same Raft transaction.
namespace workflow_actions {
using native_query::J;
using native_query::require;
using native_domain::Policy;
using native_domain::sec_name;

constexpr int security_operation = 35;
constexpr const char* wire_operation = "wact";
constexpr const char* proposals = "@workflow/action-proposals";
constexpr const char* proposal_policy = "WorkflowActionProposal";
constexpr const char* approval_policy = "WorkflowActionApproval";
constexpr const char* execution_policy = "WorkflowActionExecution";
constexpr const char* case_policy = "WorkflowActionCase";
constexpr const char* denied = "rejected: authorization denied";
constexpr const char* conflict = "workflow-conflict";

static bool mutation(const std::string& op) {
 return op=="workflowActionPropose" || op=="workflowActionReview" || op=="workflowActionExecute";
}
static bool lookup(const std::string& op) { return op=="workflowActionGet"; }

static I positive_revision(const J& value) {
 const I revision=native_ontology_schema::revision(value);
 require(revision>0,"Invalid workflow action revision");
 return revision;
}

static J action_body(const J& input) {
 require(input.is_object(),"Invalid workflow action");
 const auto kind=input.value("kind",std::string());
 if(kind=="signal"){
  require(input.size()==2,"Invalid workflow signal proposal");
  return {{"kind","signal"},{"event",sec_name(input.at("event"))}};
 }
 require(kind=="advance"&&
         secured_workflow::decision_operation_supported(input.value("operation",std::string())),
         "Invalid workflow decision action");
 if(input.contains("input")||input.contains("value")){
  require(input.size()==(input.contains("literalAllowed")?5u:4u),
          "Invalid workflow decision action");
  if(input.contains("literalAllowed"))
   require(input.at("literalAllowed")==true,"Invalid workflow literal option");
  const auto input_name=sec_name(input.at("input"));
  const auto& value=input.at("value");
  require(value.is_object()&&value.size()==1&&(value.contains("entity")||value.contains("literal")),
          "Invalid workflow decision input");
  if(value.contains("entity"))sec_name(value.at("entity"));
  else {
   const auto& literal=value.at("literal");
   require(literal.is_string()&&!literal.get_ref<const std::string&>().empty()&&
           J(literal).dump().size()<=256,"Invalid workflow literal input");
  }
  return {{"kind","advance"},{"operation",input.at("operation")},
          {"input",input_name},{"value",value}};
 }
 require(input.size()==5&&input.contains("inputNames")&&input.contains("literalInputs")&&
         input.contains("values")&&!input.contains("literalAllowed"),
         "Invalid workflow decision action");
 const auto& inputNames=input.at("inputNames");
 const auto& literalInputs=input.at("literalInputs");
 const auto& values=input.at("values");
 require(inputNames.is_array()&&inputNames.size()>=2&&inputNames.size()<=32&&
         literalInputs.is_array()&&literalInputs.size()<=inputNames.size()&&
         values.is_object()&&values.size()==inputNames.size(),
         "Invalid workflow decision inputs");
 std::string previous;
 for(const auto& rawName:inputNames){
  const auto name=sec_name(rawName);
  require(previous.empty()||previous<name,"Invalid workflow decision input names");
  previous=name;
  require(values.contains(name),"Invalid workflow decision inputs");
 }
 previous.clear();
 for(const auto& rawName:literalInputs){
  const auto name=sec_name(rawName);
  require(previous.empty()||previous<name,"Invalid workflow literal input names");
  previous=name;
  require(std::find(inputNames.begin(),inputNames.end(),rawName)!=inputNames.end(),
          "Invalid workflow literal input names");
 }
 for(const auto& item:values.items()){
  sec_name(item.key());
  const auto& value=item.value();
  require(value.is_object()&&value.size()==1&&(value.contains("entity")||value.contains("literal")),
          "Invalid workflow decision input");
  if(value.contains("entity"))sec_name(value.at("entity"));
  else{
   const auto& literal=value.at("literal");
   require(std::find(literalInputs.begin(),literalInputs.end(),item.key())!=literalInputs.end()&&
           literal.is_string()&&!literal.get_ref<const std::string&>().empty()&&
           J(literal).dump().size()<=256,"Invalid workflow literal input");
  }
 }
 return {{"kind","advance"},{"operation",input.at("operation")},
         {"inputNames",inputNames},{"literalInputs",literalInputs},{"values",values}};
}
static J mutation_body(const J& input) {
 const auto& op = input.at("op");
 const auto ik = native_domain::client_key(input.at("ik"));
 J body={{"op",op},{"actor",sec_name(input.at("actor"))},{"tenant",sec_name(input.at("tenant"))},{"ik",ik}};
 native_query::instant(input.at("ts"));
 body["expected"]=positive_revision(input.at("expected"));
 if(op=="workflowActionPropose"){
  require(input.size()==10,"Invalid workflow action proposal");
  body["proposal"]=ik;
  body["instance"]=sec_name(input.at("instance"));
  body["delegate"]=sec_name(input.at("delegate"));
  body["stepToken"]=positive_revision(input.at("stepToken"));
  body["action"]=action_body(input.at("action"));
 }else{
  const bool review=op=="workflowActionReview";
  require((review||op=="workflowActionExecute") && input.size()==7+review,"Invalid workflow action command");
  body["proposal"]=native_domain::client_key(input.at("proposal"));
  if(review){
   const auto& decision=input.at("decision");
   require(decision=="approve"||decision=="reject","Invalid workflow action review");
   body["decision"]=decision;
  }
 }
 return body;
}

static J wire_command(const J& input) {
 const auto body=mutation_body(input);
 const auto& op=body.at("op");
 J data;
 if(op=="workflowActionPropose"){
  const auto& action=body.at("action");
  const bool extended=action.contains("operation")&&
                      action.at("operation")!=secured_workflow::decision_operation_id;
  const auto encoded=action.at("kind")=="signal"?
   action.at("event"):
   action.contains("input")?(extended?
    J::array({3,action.at("operation"),action.at("input"),action.at("value")}):
    J::array({1,action.at("input"),action.at("value")})):
    extended?J::array({4,action.at("operation"),action.at("inputNames"),action.at("literalInputs"),action.at("values")}):
    J::array({2,action.at("inputNames"),action.at("literalInputs"),action.at("values")});
  data=J::array({0,body.at("tenant"),body.at("instance"),body.at("delegate"),
                 body.at("expected"),body.at("stepToken"),encoded});
 }else{
  const bool review=op=="workflowActionReview";
  data=J::array({review?1:2,body.at("tenant"),body.at("proposal"),body.at("expected")});
  if(review)data.push_back(body.at("decision")=="approve"?1:0);
 }
 J command={{"op",wire_operation},{"actor",body.at("actor")},{"ik",body.at("ik")},
            {"ts",input.at("ts")},{"d",std::move(data)}};
 require(command.dump().size()<=512,"Workflow action exceeds replicated command limit");
 return command;
}

static J decode_command(const J& command) {
 const auto& data=command.at("d");
 require(command.size()==5 && data.is_array(),"Invalid workflow action log command");
 const auto mode=native_query::count(data.at(0),0,2);
 J input={{"actor",command.at("actor")},{"ik",command.at("ik")},{"ts",command.at("ts")},{"tenant",data.at(1)}};
 if(mode==0){
  require(data.size()==7,"Invalid workflow action log proposal");
  J decoded;
  if(data.at(6).is_string()){
   decoded={{"kind","signal"},{"event",data.at(6)}};
  }else{
   const auto& action=data.at(6);
   require(action.is_array(),"Invalid workflow action log coordinates");
   const auto format=native_query::count(action.at(0),1,4);
   if(format==1){
    require(action.size()==3,"Invalid workflow action log coordinates");
    decoded={{"kind","advance"},{"operation",secured_workflow::decision_operation_id},
             {"input",action.at(1)},{"value",action.at(2)}};
   }else if(format==2){
    require(action.size()==4,"Invalid workflow action log coordinates");
    decoded={{"kind","advance"},{"operation",secured_workflow::decision_operation_id},
             {"inputNames",action.at(1)},{"literalInputs",action.at(2)},{"values",action.at(3)}};
   }else if(format==3){
    require(action.size()==4&&secured_workflow::decision_operation_supported(
              action.at(1).get<std::string>()),"Invalid workflow action log coordinates");
    decoded={{"kind","advance"},{"operation",action.at(1)},
             {"input",action.at(2)},{"value",action.at(3)}};
   }else{
    require(action.size()==5&&secured_workflow::decision_operation_supported(
              action.at(1).get<std::string>()),"Invalid workflow action log coordinates");
    decoded={{"kind","advance"},{"operation",action.at(1)},
             {"inputNames",action.at(2)},{"literalInputs",action.at(3)},{"values",action.at(4)}};
   }
  }
  input.update({{"op","workflowActionPropose"},{"instance",data.at(2)},{"delegate",data.at(3)},
                {"expected",data.at(4)},{"stepToken",data.at(5)},{"action",std::move(decoded)}});
 }else{
  require(data.size()==(mode==1?5:4),"Invalid workflow action log decision");
  input.update({{"op",mode==1?"workflowActionReview":"workflowActionExecute"},
                {"proposal",data.at(2)},{"expected",data.at(3)}});
  if(mode==1)input["decision"]=native_query::count(data.at(4),0,1)==1?"approve":"reject";
 }
 return mutation_body(input);
}

static J lookup_body(const J& input) {
 require(input.size()==3+input.contains("revision"),"Invalid workflow action lookup");
 J body={{"op","workflowActionGet"},{"tenant",sec_name(input.at("tenant"))},
         {"proposal",native_domain::client_key(input.at("proposal"))}};
 if(input.contains("revision"))body["revision"]=native_ontology_schema::revision(input.at("revision"));
 return body;
}

static std::string key(const J& body) {
 return body.at("tenant").get<std::string>()+"/"+body.at("proposal").get<std::string>();
}

static bool visible_pin(const Policy& policy,const J& current,bool historical=false) {
 if(!current.is_object())return false;
 const auto visible=policy.read("WorkflowCase",current,historical);
 for(const char* field:{"tenant","instance","definition","version","state","instanceRevision","dataRevision","terminal","validFrom"})
  if(!visible.contains(field))return false;
 return true;
}

static J view(Db& db,const J& query,const Policy& policy,I revision,I fence,I at) {
 const auto proposal=secured_workflow::record(db,proposals,key(query),revision);
 if(proposal.is_null() || !visible_pin(policy,secured_workflow::case_state(db,proposal,fence,at)))return nullptr;
 const bool historical=query.contains("revision");
 if(historical && !visible_pin(policy,secured_workflow::case_state(db,proposal,revision,at),true))return nullptr;
 auto visible=policy.read(proposal_policy,proposal,historical);
 for(const char* field:{"tenant","proposal","instance","definition","version","step","kind","delegate","proposedBy",
                        "expected","stepToken","proposalRevision","state"})
  if(!visible.contains(field))return nullptr;
 if(visible.at("kind")=="signal")return visible.contains("event")?visible:J();
 if(visible.at("kind")=="advance"){
  if(visible.contains("operation")&&visible.contains("input")&&visible.contains("value"))return visible;
  if(visible.contains("operation")&&visible.contains("inputNames")&&
     visible.contains("literalInputs")&&visible.contains("values"))return visible;
  return J();
 }
 return nullptr;
}

static J task_proposal_options(Db& db,const J& state,const Policy& policy,const std::string& actor,I revision) {
 J actions=J::array();
 if(!state.is_object()||!state.contains("tenant")||!state.contains("instance")||
    !state.contains("definition")||!state.contains("version")||!state.contains("state")||
    !state.contains("instanceRevision")||!state.contains("terminal")||state.at("terminal").get<bool>())return actions;
 if(!visible_pin(policy,state))return actions;
 auto scope=secured_workflow::definition_scope(state);scope["instance"]=state.at("instance");
 auto model=secured_workflow::publication(db,state,revision);
 if(model.is_null())return actions;
 auto definition=policy.read("WorkflowDefinition",model,false);
 if(!definition.contains("graph")||!definition.at("graph").contains("steps")||
    !definition.at("graph").at("steps").is_object())return actions;
 const auto step=state.at("state").get<std::string>();
 if(!definition.at("graph").at("steps").contains(step))return actions;
 const J* raw_binding=nullptr;
 const J* binding=nullptr;
 auto find_binding=[&](const J& candidate)->const J* {
  if(candidate.contains("bindings")&&candidate.at("bindings").is_object()&&
     candidate.at("bindings").contains("tasks")&&candidate.at("bindings").at("tasks").is_array()){
   for(const auto& task:candidate.at("bindings").at("tasks"))
    if(task.is_object()&&task.value("element",J())==state.at("state")&&task.contains("operation"))return &task;
  }
  return nullptr;
 };
 raw_binding=find_binding(model);
 binding=find_binding(definition);
 if(raw_binding&&!binding)return actions;
 if(binding){
  if(!binding->at("operation").is_object()||
     !secured_workflow::decision_operation_supported(
       binding->at("operation").value("id",std::string()))||
     !binding->contains("inputs")||!binding->at("inputs").is_object()||
     binding->at("inputs").empty()||binding->at("inputs").size()>32)return actions;
  J inputNames=J::array(),literalInputs=J::array();
  for(auto item=binding->at("inputs").begin();item!=binding->at("inputs").end();++item){
   const auto& mapped=item.value();
   const bool literal=mapped.value("allowProposedLiteral",false);
   if(mapped.value("type",std::string())!="string"||
      (!mapped.contains("sourceOperation")&&!literal))return actions;
   inputNames.push_back(item.key());
   if(literal)literalInputs.push_back(item.key());
  }
  auto row=scope;
  row.update({{"proposal","@proposal-options"},{"delegate",actor},{"proposedBy",actor},
              {"step",state.at("state")},{"kind","advance"},
              {"operation",binding->at("operation").at("id")},
              {"expected",state.at("instanceRevision")},{"stepToken",state.at("instanceRevision")}});
  J action={{"kind","advance"},{"operation",binding->at("operation").at("id")}};
  if(inputNames.size()==1){
   const auto input=inputNames.at(0).get<std::string>();
   row["input"]=input;
   action["input"]=input;
   if(!literalInputs.empty())action["literalAllowed"]=true;
  }else{
   row["inputNames"]=inputNames;row["literalInputs"]=literalInputs;
   action["inputNames"]=inputNames;action["literalInputs"]=literalInputs;
  }
  if(policy.write(proposal_policy,row))actions.push_back(std::move(action));
  return actions;
 }
 for(auto edge=definition.at("graph").at("steps").at(step).begin();
     edge!=definition.at("graph").at("steps").at(step).end();++edge){
  auto row=scope;
  row.update({{"proposal","@proposal-options"},{"delegate",actor},{"proposedBy",actor},
              {"step",state.at("state")},{"kind","signal"},{"event",edge.key()},
              {"expected",state.at("instanceRevision")},{"stepToken",state.at("instanceRevision")}});
  if(policy.write(proposal_policy,row))actions.push_back({{"kind","signal"},{"event",edge.key()}});
 }
 return actions;
}

static J approval_values(const J& proposal,const J& reviewer,const J& decision) {
 J row={{"reviewer",reviewer},{"decision",decision}};
 for(const char* field:{"tenant","proposal","instance","definition","version","step","kind","delegate","proposedBy",
                        "proposalRevision","expected","stepToken","operation","input","value",
                        "inputNames","literalInputs","values"}){
  if(proposal.contains(field))row[field]=proposal.at(field);
 }
 if(proposal.contains("event"))row["event"]=proposal.at("event");
 if(proposal.contains("entity"))row["entity"]=proposal.at("entity");
 return row;
}

static bool approval_allowed(const Policy& policy,const J& proposal,const J& reviewer,const J& decision) {
 return reviewer!=proposal.at("proposedBy") && reviewer!=proposal.at("delegate") &&
        policy.tenant_is(proposal.at("tenant").get<std::string>()) &&
        policy.write(approval_policy,approval_values(proposal,reviewer,decision));
}

static J action_command(const J& proposal,I at,const std::string& ik) {
 auto command=secured_workflow::definition_scope(proposal);
 command.update({{"instance",proposal.at("instance")},{"actor",proposal.at("delegate")},
                 {"expected",proposal.at("expected")},{"at",at},{"ik",ik}});
 if(proposal.at("kind")=="signal"){
  command.update({{"op","workflowSignal"},{"stepToken",proposal.at("stepToken")},
                  {"event",proposal.at("event")}});
 }else{
  J values=J::object();
  if(proposal.contains("input")){
   const auto& value=proposal.at("value");
   const auto input=value.contains("literal")?value.at("literal"):value;
   values[proposal.at("input").get<std::string>()]=input;
  }else{
   for(auto item=proposal.at("values").begin();item!=proposal.at("values").end();++item){
    const auto& value=item.value();
    values[item.key()]=value.contains("literal")?value.at("literal"):value;
   }
  }
  command.update({{"op","workflowDecision"},{"values",std::move(values)}});
 }
 return command;
}

static bool execution_allowed(const Policy& policy,const J& proposal,const J& current) {
 if(!visible_pin(policy,current))return false;
 auto scope=secured_workflow::definition_scope(current);
 scope["instance"]=current.at("instance");
 if(!policy.write(case_policy,scope))return false;
 auto row=scope;
 for(const char* field:{"proposal","step","kind","delegate","proposedBy","expected","stepToken","proposalRevision",
                        "operation","input","value","inputNames","literalInputs","values"}){
  if(proposal.contains(field))row[field]=proposal.at(field);
 }
 if(proposal.contains("event"))row["event"]=proposal.at("event");
 if(proposal.contains("entity"))row["entity"]=proposal.at("entity");
 return policy.write(execution_policy,row);
}

static const char* check_action(Host& host,const J& proposal,const J& current,const Policy& delegate) {
 if(!execution_allowed(delegate,proposal,current))return "authorization-denied";
 if(current.at("definition")!=proposal.at("definition")||current.at("version")!=proposal.at("version")||
    current.at("state")!=proposal.at("step")||current.at("instanceRevision")!=proposal.at("expected")||
    current.at("instanceRevision")!=proposal.at("stepToken")||current.at("terminal").get<bool>()||
    current.at("validFrom").get<I>()>host.at)return "stale-task";
 const auto model=secured_workflow::publication(host.db,proposal,host.previous);
 const auto visible=delegate.read("WorkflowDefinition",model,false);
 if(!visible.contains("graph")||!visible.at("graph").contains("steps")||
    !visible.at("graph").at("steps").contains(proposal.at("step").get_ref<const std::string&>()))
  return "authorization-denied";
 // Determine whether the pinned task is bound from the raw publication. A policy
 // that masks bindings must never turn a governed task into a signal task.
 const J* raw_binding=nullptr;
 const J* binding=nullptr;
 auto find_binding=[&](const J& definition)->const J* {
  if(definition.contains("bindings")&&definition.at("bindings").is_object()&&
     definition.at("bindings").contains("tasks")&&definition.at("bindings").at("tasks").is_array()){
   for(const auto& task:definition.at("bindings").at("tasks"))
    if(task.is_object()&&task.value("element",J())==proposal.at("step")&&task.contains("operation"))return &task;
  }
  return nullptr;
 };
 raw_binding=find_binding(model);
 binding=find_binding(visible);
 if(proposal.at("kind")=="signal"){
  if(raw_binding||!visible.at("graph").at("steps").at(proposal.at("step").get_ref<const std::string&>())
      .contains(proposal.at("event").get_ref<const std::string&>()))return "action-unavailable";
  return nullptr;
 }
 if(raw_binding&&!binding)return "authorization-denied";
 if(!binding||!binding->at("operation").is_object()||
    !secured_workflow::decision_operation_supported(
       binding->at("operation").value("id",std::string()))||
    proposal.value("operation",std::string())!=binding->at("operation").value("id",std::string())||
    !binding->contains("inputs")||!binding->at("inputs").is_object()||
    binding->at("inputs").empty()||binding->at("inputs").size()>32)return "action-unavailable";
 const auto& input_map=binding->at("inputs");
 const auto& pin=visible.at("bindings").at("ontology");
 J ontology=pin;ontology["tenant"]=proposal.at("tenant");
 auto check_entity=[&](const J& mapped,const J& value)->const char*{
  if(!value.is_object()||value.size()!=1||!value.contains("entity")||
     !mapped.contains("sourceOperation"))return "action-unavailable";
  sec_name(value.at("entity"));
  const auto registered=secured_workflow::workflow_operation_registry::resolve(
   host.db,mapped.at("sourceOperation"),ontology,host.previous,&delegate);
  if(registered.is_null())return "authorization-denied";
  const auto relation=registered.at("relation").get<std::string>();
  const auto field=registered.at("field").get<std::string>();
  const auto visible_source=delegate.read(relation,J{{"tenant",proposal.at("tenant")},{field,""}},true);
  if(!visible_source.is_object()||!visible_source.contains(field))return "authorization-denied";
  return nullptr;
 };
 auto check_value=[&](const J& mapped,const J& value,bool literal_declared)->const char*{
  if(mapped.value("type",std::string())!="string"||!value.is_object()||value.size()!=1)
   return "action-unavailable";
  if(value.contains("literal")){
   const auto& literal=value.at("literal");
   if(!literal_declared||!mapped.value("allowProposedLiteral",false)||!literal.is_string()||
      literal.get_ref<const std::string&>().empty()||J(literal).dump().size()>256)
    return "action-unavailable";
   return nullptr;
  }
  return check_entity(mapped,value);
 };
 if(proposal.contains("input")){
  if(input_map.size()!=1||!input_map.contains(proposal.at("input").get_ref<const std::string&>())||
     !proposal.contains("value"))return "action-unavailable";
  const auto& mapped=input_map.at(proposal.at("input").get_ref<const std::string&>());
  if(mapped.value("type",std::string())!="string")return "action-unavailable";
  const auto& value=proposal.at("value");
  if(value.is_object()&&value.contains("literal"))
   return check_value(mapped,value,true);
  return check_entity(mapped,value);
 }
 if(!proposal.contains("inputNames")||!proposal.contains("literalInputs")||
    !proposal.contains("values")||!proposal.at("inputNames").is_array()||
    !proposal.at("literalInputs").is_array()||!proposal.at("values").is_object())
  return "action-unavailable";
 J expected_names=J::array(),expected_literals=J::array();
 for(auto item=input_map.begin();item!=input_map.end();++item){
  expected_names.push_back(item.key());
  if(item.value().value("allowProposedLiteral",false))expected_literals.push_back(item.key());
 }
 if(input_map.size()<2||proposal.at("inputNames")!=expected_names||
    proposal.at("literalInputs")!=expected_literals||
    proposal.at("values").size()!=input_map.size())return "action-unavailable";
 for(auto item=input_map.begin();item!=input_map.end();++item){
  if(!proposal.at("values").contains(item.key()))return "action-unavailable";
  const auto& value=proposal.at("values").at(item.key());
  const bool literal_declared=std::find(expected_literals.begin(),expected_literals.end(),item.key())!=expected_literals.end();
  if(const auto problem=check_value(item.value(),value,literal_declared))return problem;
 }
 return nullptr;
}

static void record(Host& host,const J& proposal) {
 secured_workflow::store(host,proposals,key(proposal),proposal);
}

class CommandScope {
 Host& host;
 J original;
 bool previousGovernedAction;
public:
 CommandScope(Host& target,J command)
  : host(target),original(std::move(target.body)),previousGovernedAction(target.governedWorkflowAction) {
  host.body=std::move(command);
  host.governedWorkflowAction=true;
 }
 ~CommandScope() {
  host.body=std::move(original);
  host.governedWorkflowAction=previousGovernedAction;
 }
};

static int transition(Host& host,const J& proposal) {
 // Any action-level rejection rolls back before the proposal's rejected outcome is written.
 const auto touched=host.touched;
 host.db.exec("SAVEPOINT governed_workflow_action");
 try{
  CommandScope scoped(host,action_command(proposal,host.at,host.body.at("ik").get<std::string>()));
  const auto result=secured_workflow::execute(host,case_policy);
  if(result!=0){
   host.db.exec("ROLLBACK TO governed_workflow_action");
   host.touched=touched;
  }
  host.db.exec("RELEASE governed_workflow_action");
  return result;
 }catch(...){
  host.db.exec("ROLLBACK TO governed_workflow_action");
  host.db.exec("RELEASE governed_workflow_action");
  throw;
 }
}

static int execute(Host& host) {
 const auto& body=host.body;
 const auto actor=body.at("actor").get<std::string>();
 const Policy policy(host.db,host.previous,host.at,actor);
 if(!policy.tenant_is(body.at("tenant").get<std::string>()))return secured_workflow::reject(host,denied);
 const auto& op=body.at("op");
 auto proposal=secured_workflow::record(host.db,proposals,key(body),host.previous);
 if(op=="workflowActionPropose"){
  const auto current=secured_workflow::case_state(host.db,body,host.previous,host.at);
  if(!visible_pin(policy,current))return secured_workflow::reject(host,denied);
  J pending=secured_workflow::definition_scope(current);
  for(const char* field:{"proposal","instance","delegate","expected","stepToken"})pending[field]=body.at(field);
  pending.update({{"state","pending"},{"proposedBy",actor},{"proposalRevision",host.revision},
                  {"step",current.at("state")},{"kind",body.at("action").at("kind")}});
  if(body.at("action").contains("event"))pending["event"]=body.at("action").at("event");
  for(const char* field:{"operation","input","value","inputNames","literalInputs","values"})
   if(body.at("action").contains(field))pending[field]=body.at("action").at(field);
  if(!policy.write(proposal_policy,pending))return secured_workflow::reject(host,denied);
  if(!proposal.is_null())return secured_workflow::reject(host,conflict);
  const Policy delegate(host.db,host.previous,host.at,pending.at("delegate").get<std::string>());
  if(const auto problem=check_action(host,pending,current,delegate)){
   return secured_workflow::reject(host,std::string_view(problem)=="authorization-denied"?denied:conflict);
  }
  record(host,pending);
  return 0;
 }

 if(proposal.is_null() || policy.read(proposal_policy,proposal,false).is_null())return secured_workflow::reject(host,denied);
 if(op=="workflowActionReview"){
  const auto current=secured_workflow::case_state(host.db,proposal,host.previous,host.at);
  const auto& decision=body.at("decision");
  if(!visible_pin(policy,current) || !approval_allowed(policy,proposal,actor,decision))return secured_workflow::reject(host,denied);
  if(proposal.at("state")!="pending" || proposal.at("proposalRevision")!=body.at("expected"))
   return secured_workflow::reject(host,conflict);
  if(decision=="approve"){
   const Policy delegate(host.db,host.previous,host.at,proposal.at("delegate").get<std::string>());
   const char* problem=check_action(host,proposal,current,delegate);
   if(problem)return secured_workflow::reject(host,std::string_view(problem)=="authorization-denied"?denied:conflict);
  }
  proposal.update({{"state",decision=="approve"?"approved":"rejected"},
                   {"reviewer",actor},{"approvalRevision",host.revision},{"reviewDecision",decision}});
  if(decision=="reject")proposal["reason"]="review-rejected";
  record(host,proposal);
  return 0;
 }

 if(proposal.at("delegate")!=actor)return secured_workflow::reject(host,denied);
 if(proposal.at("state")!="approved" || proposal.at("approvalRevision")!=body.at("expected"))
  return secured_workflow::reject(host,conflict);
 const Policy reviewer(host.db,host.previous,host.at,proposal.at("reviewer").get<std::string>());
 const auto current=secured_workflow::case_state(host.db,proposal,host.previous,host.at);
 if(!execution_allowed(policy,proposal,current))return secured_workflow::reject(host,denied);
 const char* problem=approval_allowed(reviewer,proposal,proposal.at("reviewer"),"approve")?
  check_action(host,proposal,current,policy):"approval-unavailable";
 if(problem&&std::string_view(problem)=="authorization-denied")
  return secured_workflow::reject(host,denied);
 if(!problem&&transition(host,proposal)!=0){
  if(host.outcome==denied)return secured_workflow::reject(host,denied);
  problem="action-unavailable";
 }
 proposal.update({{"state",problem?"rejected":"committed"},{"executionRevision",host.revision}});
 if(problem)proposal["reason"]=problem;
 else {
  const auto transitioned=secured_workflow::case_state(host.db,proposal,host.revision,host.at);
  require(!transitioned.is_null()&&transitioned.contains("instanceRevision"),
          "Missing committed workflow action transition");
  proposal["caseRevision"]=transitioned.at("instanceRevision");
 }
 record(host,proposal);
 host.outcome="applied";
 return 0;
}

static bool replay_allowed(Host& host,const Policy& policy,I original_revision) {
 const auto& body=host.body;
 const auto& actor=body.at("actor");
 if(!policy.tenant_is(body.at("tenant").get<std::string>()))return false;
 const auto proposal=secured_workflow::record(host.db,proposals,key(body),original_revision);
 if(proposal.is_null())return false;
 if(view(host.db,body,policy,host.previous,host.previous,host.at).is_null() ||
    policy.read(proposal_policy,proposal,false).is_null())return false;
 const auto& op=body.at("op");
 if(op=="workflowActionPropose")return actor==proposal.at("proposedBy");
 if(op=="workflowActionReview")return actor==proposal.value("reviewer",J()) &&
  approval_allowed(policy,proposal,actor,body.at("decision"));
 if(actor!=proposal.at("delegate"))return false;
 const auto current=secured_workflow::case_state(host.db,proposal,host.previous,host.at);
 return execution_allowed(policy,proposal,current);
}

static J receipt(Db& db,const J& body,const std::string& actor) {
 Statement read(db.db,"SELECT request_id,log_index FROM local_receipts WHERE json_extract(command,'$.actor')=? "
  "AND json_extract(command,'$.ik')=? ORDER BY log_index LIMIT 1");
 read.text(1,actor);read.text(2,body.at("ik"));
 require(read.row(),"Missing workflow action receipt");
 const auto revision=read.number(1);
 J identity={{"tenant",body.at("tenant")},{"proposal",body.value("proposal",body.at("ik"))}};
 const auto proposal=secured_workflow::record(db,proposals,key(identity),revision);
 require(!proposal.is_null(),"Missing workflow action receipt state");
 J result={{"requestId",read.number(0)},{"revision",revision},{"outcome","applied"},
           {"proposal",proposal.at("proposal")},{"state",proposal.at("state")}};
 for(const char* field:{"approvalRevision","caseRevision","reason"}){
  if(proposal.contains(field))result[field]=proposal.at(field);
 }
 return result;
}
}

