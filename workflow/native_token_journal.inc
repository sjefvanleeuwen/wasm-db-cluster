// Included in secured_workflow. Only the authoritative apply transaction can append a marking.
static int execute_token(Host& host,const J& definition,const native_domain::Policy& policy){
 namespace bpmn=raftdb::workflow::bpmn;
 namespace codec=bpmn::checkpoint_json;
 const auto& body=host.body;
 const auto& op=body.at("op");
 const bool starting=op=="workflowTokenStart";
 if(!definition.contains("program"))return reject(host,"workflow-invalid");
 const auto instance=case_key(body);
 const auto effective=native_query::instant(body.at("at"));
 const auto prior=case_state(host.db,body,host.previous,TIME);
 std::uint64_t expected=0;
 if(starting){
  if(!prior.is_null())return reject(host,"workflow-conflict");
 }else{
  expected=codec::unsigned_number(body.at("expected"));
  if(prior.is_null())return reject(host,"workflow-missing");
  if(!prior.contains("programFingerprint")||prior.at("definition")!=body.at("definition")||
     prior.at("version")!=body.at("version")||prior.at("instanceRevision")!=expected||
     effective<prior.at("validFrom").get<I>())return reject(host,"workflow-conflict");
  if(prior.at("terminal")==true)return reject(host,"workflow-finished");
 }

 const auto& immutable=definition.at("program");
 const auto program=bpmn::Program::compile(immutable.at("sourceXml").get_ref<const std::string&>(),
                                           body.at("version").get<std::string>());
 require(program.process()==body.at("definition")&&program.fingerprint()==immutable.at("fingerprint"),
         "Corrupt immutable BPMN program");
 auto execution=bpmn::Execution(program);
 if(!starting){
  auto row=record(host.db,events,instance+":"+std::to_string(expected),host.previous);
  require(!row.is_null()&&row.at("revision")==expected&&row.at("instance")==instance,
          "Missing prior BPMN token journal entry");
  execution=bpmn::Execution::restore(program,codec::decode(row.at("checkpoint")));
 }
 bpmn::ExecutionStep step;
 try{
  if(starting)step=execution.start(codec::values(body.at("values")),effective);
  else if(op=="workflowTokenDeliver")
   step=execution.deliver(body.at("ref").get<std::string>(),codec::values(body.at("values")),effective);
  else {
   const auto activation=codec::unsigned_number(body.at("activation"));
   if(op=="workflowTokenComplete")step=execution.complete(activation,codec::values(body.at("values")),effective);
   else if(op=="workflowTokenTrigger")step=execution.trigger(activation,body.at("ref").get<std::string>(),effective);
   else step=execution.fire_timer(activation,effective,host.at);
  }
 }catch(const std::invalid_argument&){return reject(host,"workflow-invalid");}
 for(const auto& work:step.work)
  if(work.due&&(*work.due<-TIME||*work.due>TIME))return reject(host,"workflow-invalid");

 const auto next_revision=expected+1;
 auto scope=definition_scope(body);
 scope["instance"]=body.at("instance");
 scope["programFingerprint"]=program.fingerprint();
 scope["state"]=codec::status_name(step.status);
 if(!policy.write("WorkflowCase",scope))return reject(host,"rejected: authorization denied");
 const bool terminal=step.status==bpmn::Status::completed||step.status==bpmn::Status::terminated||
                     step.status==bpmn::Status::failed;
 const J row={{"instance",instance},{"definition",program.process()},{"version",program.version()},
              {"actor",body.at("actor")},{"command",std::to_string(host.request)},{"event",op},
              {"revision",next_revision},{"from",starting?J(""):prior.at("state")},{"to",scope.at("state")},
              {"terminal",terminal?1:0},{"checkpoint",codec::encode(execution.checkpoint())},
              {"projection",codec::projection(step)}};
 const auto payload=row.dump();
 if(payload.size()>bundle::max_bytes)return reject(host,"workflow-invalid");
 Statement append(host.db.db,R"SQL(INSERT INTO temporal_versions(relation,entity_key,valid_from,valid_to,tx_from,tx_to,value_json)
 VALUES(?,?,?,NULL,?,NULL,?))SQL");
 append.text(1,events);append.text(2,instance+":"+std::to_string(next_revision));
 append.integer(3,effective);append.integer(4,host.revision);append.text(5,payload);append.done();
 return 0;
}
