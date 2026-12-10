#pragma once

// Included after the database policy and workflow journal definitions.
namespace secured_workflow {
using native_query::J;
using native_query::require;
using native_domain::sec_name;
constexpr int security_operation=32;
constexpr char definitions[]="@workflow/definitions";
constexpr char events[]="@workflow/events";

static bool mutation(const std::string& op){
 return op=="workflowPublish"||op=="workflowStart"||op=="workflowSignal";
}

static J mutation_body(Db& db,J input){
 const auto op=input.at("op").get<std::string>();
 const bool publishing=op=="workflowPublish",starting=op=="workflowStart";
 require(input.is_object()&&input.size()==(publishing?6u:starting?9u:11u),"Invalid workflow command fields");
 sec_name(input.at("actor"));sec_name(input.at("tenant"));
 native_domain::client_key(input.at("ik"));
 native_query::instant(input.at("ts"));
 if(publishing){
  const auto& graph=input.at("graph");
  require(graph.is_object()&&graph.size()==4,"Invalid workflow definition fields");
  sec_name(graph.at("id"));sec_name(graph.at("version"));
  workflow_replication::definition(db,graph.dump());
 }else{
  sec_name(input.at("instance"));sec_name(input.at("definition"));sec_name(input.at("version"));
  native_query::instant(input.at("at"));
  if(!starting){
   sec_name(input.at("event"));
   const auto& expected=input.at("expected");
   require(expected.is_number_integer()&&expected.get<double>()>=1&&expected.get<double>()<=SAFE,"Invalid workflow revision");
  }
 }
 input.erase("ts");
 return input;
}

static void validate_lookup(const J& input){
 const auto n=3u+static_cast<unsigned>(input.contains("revision"))+static_cast<unsigned>(input.contains("at"));
 require(input.is_object()&&input.size()==n,"Invalid workflow state lookup");
 sec_name(input.at("tenant"));sec_name(input.at("instance"));
 if(input.contains("at"))native_query::instant(input.at("at"));
 if(input.contains("revision")){
  const auto& revision=input.at("revision");
  require(revision.is_number_integer()&&revision.get<double>()>=0&&revision.get<double>()<=SAFE,"Invalid data revision");
 }
}

static std::string case_key(const J& body){
 return body.at("tenant").get<std::string>()+"/"+body.at("instance").get<std::string>();
}

static J definition_scope(const J& body){
 const bool publishing=body.at("op")=="workflowPublish";
 return {{"tenant",body.at("tenant")},
         {"definition",publishing?body.at("graph").at("id"):body.at("definition")},
         {"version",publishing?body.at("graph").at("version"):body.at("version")}};
}

static J case_state(Db& db,const J& body,I revision,I at){
 const auto prefix=case_key(body);
 Statement s(db.db,"SELECT value_json,valid_from,tx_from FROM temporal_versions "
  "WHERE relation=? AND entity_key>=? AND entity_key<? AND tx_from<=? AND (tx_to IS NULL OR tx_to>?) "
  "AND valid_from<=? AND (valid_to IS NULL OR valid_to>?) ORDER BY tx_from DESC LIMIT 1");
 s.text(1,events);s.text(2,prefix+":");s.text(3,prefix+";");s.integer(4,revision);s.integer(5,revision);
 s.integer(6,at);s.integer(7,at);
 if(!s.row())return nullptr;
 const auto event=J::parse(s.str(0));
 return {{"tenant",body.at("tenant")},{"instance",body.at("instance")},{"definition",event.at("definition")},
         {"version",event.at("version")},{"state",event.at("to")},{"instanceRevision",event.at("revision")},
         {"terminal",event.at("terminal")==1},{"actor",event.at("actor")},{"validFrom",s.number(1)},{"dataRevision",s.number(2)}};
}

static bool allowed(Host& host,const native_domain::Policy& policy){
 const auto& body=host.body;
 if(!policy.tenant_is(body.at("tenant").get<std::string>()))return false;
 auto scope=definition_scope(body);
 if(body.at("op")=="workflowPublish"){
  scope["graph"]=body.at("graph");
  return policy.write("WorkflowDefinition",scope);
 }
 // Check the actual pin of an existing case as well as the requested pin.
 // This keeps an unrelated definition from granting access to the case.
 scope["instance"]=body.at("instance");
 if(!policy.write("WorkflowCase",scope))return false;
 auto prior=case_state(host.db,body,host.previous,TIME);
 if(prior.is_null())return true;
 scope["definition"]=prior.at("definition");scope["version"]=prior.at("version");
 return policy.write("WorkflowCase",scope);
}

static int execute(Host& host){
 const auto& body=host.body;
 const auto actor=body.at("actor").get<std::string>();
 native_domain::Policy policy(host.db,host.previous,host.at,actor);
 auto rejected=[&](const char* reason){host.outcome=reason;return 1;};
 if(!allowed(host,policy))return rejected("rejected: authorization denied");
 const auto scope=definition_scope(body);
 const auto id=scope.at("tenant").get<std::string>()+"/"+scope.at("definition").get<std::string>()+"/"+scope.at("version").get<std::string>();
 Statement read(host.db.db,"SELECT value_json FROM temporal_versions WHERE relation=? AND entity_key=? AND tx_to IS NULL");
 read.text(1,definitions);read.text(2,id);
 const auto prior=read.row()?J::parse(read.str(0)):J(nullptr);
 if(body.at("op")=="workflowPublish"){
  if(!prior.is_null())return prior.at("graph")==body.at("graph")?0:rejected("workflow-conflict");
  J record={{"graph",body.at("graph")},{"publisher",actor},{"revision",host.revision}};
  host.change={definitions,id,record.dump(),-TIME,INF,true};
  require(state_replace(host.revision,-TIME,INF,1)==0,"Workflow definition write failed");
  return 0;
 }
 if(prior.is_null())return rejected("workflow-missing");
 const bool starting=body.at("op")=="workflowStart";
 workflow_replication::Command cmd{};
 cmd.instance=case_key(body);cmd.effective=native_query::instant(body.at("at"));
 workflow_replication::Journal journal(host.db,cmd,host.revision,events,actor);
 journal.graph=prior.at("graph").dump();
 auto def=workflow_replication::definition(host.db,journal.graph);
 raftdb::workflow::Engine engine(std::move(def),journal);
 const auto command=std::to_string(host.request);
 const auto result=starting?engine.start(cmd.instance,command):
  engine.signal({cmd.instance,command,body.at("event").get<std::string>(),body.at("expected").get<std::uint64_t>()});
 host.outcome=workflow_replication::outcome(result.status);
 return result.status==raftdb::workflow::Status::applied?0:1;
}

static J receipt(Db& db,const std::string& actor,const J& body){
 Statement s(db.db,"SELECT request_id,log_index,outcome FROM local_receipts "
  "WHERE json_extract(command,'$.actor')=? AND json_extract(command,'$.ik')=? ORDER BY log_index LIMIT 1");
 s.text(1,actor);s.text(2,body.at("ik").get<std::string>());
 require(s.row(),"Missing committed workflow receipt");
 return {{"requestId",s.number(0)},{"revision",s.number(1)},{"outcome",s.str(2)}};
}
}
