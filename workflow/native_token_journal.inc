// Included in secured_workflow. Only the authoritative apply transaction can append a marking.
static bool token_output_value_matches(const J& value,const J& mapping){
 if(!mapping.is_object()||!mapping.contains("type")||!mapping.at("type").is_string())return false;
 const auto type=mapping.at("type").get<std::string>();
 if(type=="string")return value.is_string();
 if(type=="boolean")return value.is_boolean();
 if(type=="number")return value.is_number()&&std::isfinite(value.get<double>());
 if(type=="integer"){
  if(!value.is_number_integer()&&!value.is_number_unsigned())return false;
  const long double number=value.get<long double>();
  constexpr long double exact_integer_limit=9007199254740991.0L;
  return number>=-exact_integer_limit&&number<=exact_integer_limit;
 }
 return false;
}
static bool token_input_value_matches(const raftdb::workflow::bpmn::Scalar& value,const J& mapping){
 if(!mapping.is_object()||!mapping.contains("type")||!mapping.at("type").is_string())return false;
 const auto type=mapping.at("type").get<std::string>();
 if(type=="string")return std::holds_alternative<std::string>(value);
 if(type=="boolean")return std::holds_alternative<bool>(value);
 const auto* number=std::get_if<double>(&value);
 if(!number||!std::isfinite(*number))return false;
 if(type=="number")return true;
 if(type=="integer"){
  constexpr double exact_integer_limit=9007199254740991.0;
  return std::trunc(*number)==*number&&*number>=-exact_integer_limit&&*number<=exact_integer_limit;
 }
 return false;
}
static bool token_bound_inputs_valid(const J& definition,const raftdb::workflow::bpmn::ExecutionStep& step){
 if(!definition.contains("bindings"))return true;
 const auto& bindings=definition.at("bindings");
 if(!bindings.is_object()||!bindings.contains("tasks")||!bindings.at("tasks").is_array())return false;
 for(const auto& work:step.work){
  for(const auto& task:bindings.at("tasks")){
   if(!task.is_object()||!task.contains("element")||!task.at("element").is_string())return false;
   if(task.at("element").get<std::string>()!=work.element)continue;
   if(!task.contains("inputs")||!task.at("inputs").is_object())return false;
   for(auto input=task.at("inputs").begin();input!=task.at("inputs").end();++input){
    const auto value=work.inputs.find(input.key());
    if(value==work.inputs.end()||!token_input_value_matches(value->second,input.value()))return false;
   }
   break;
  }
 }
 return true;
}
static bool token_bound_outputs_valid(const J& definition,const raftdb::workflow::bpmn::Execution& execution,
                                      std::uint64_t activation,const J& supplied){
 if(!definition.contains("bindings"))return true;
 const auto& bindings=definition.at("bindings");
 if(!bindings.is_object()||!bindings.contains("tasks")||!bindings.at("tasks").is_array()||
    !supplied.is_object())return false;
 const auto snapshot=execution.snapshot();
 const raftdb::workflow::bpmn::Work* active=nullptr;
 for(const auto& item:snapshot.work)if(item.activation==activation){active=&item;break;}
 if(!active)return false;
 for(const auto& task:bindings.at("tasks")){
  if(!task.is_object()||!task.contains("element")||!task.at("element").is_string())return false;
  if(task.at("element").get<std::string>()!=active->element)continue;
  if(!task.contains("outputs")||!task.at("outputs").is_object())return false;
  for(auto output=task.at("outputs").begin();output!=task.at("outputs").end();++output)
   if(!supplied.contains(output.key())||!token_output_value_matches(supplied.at(output.key()),output.value()))
    return false;
  return true;
 }
 return true;
}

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

 if(definition.contains("bindings")){
  const auto& bindings=definition.at("bindings");
  if(!bindings.is_object()||!bindings.contains("ontology")||!bindings.at("ontology").is_object())
   return reject(host,"workflow-invalid");
  const auto& pin=bindings.at("ontology");
  if(!pin.contains("catalog")||!pin.contains("version")||!pin.contains("publicationRevision"))
   return reject(host,"workflow-invalid");
  J ontologyScope={{"tenant",body.at("tenant")},{"catalog",pin.at("catalog")},{"version",pin.at("version")}};
  const auto ontology=native_ontology::record(host.db,native_ontology::versions,
                          native_ontology::version_key(ontologyScope),host.previous);
  if(ontology.is_null()||ontology.at("publicationRevision")!=pin.at("publicationRevision"))
   return reject(host,"workflow-invalid");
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
   if(op=="workflowTokenComplete"){
    if(!token_bound_outputs_valid(definition,execution,activation,body.at("values")))
     return reject(host,"workflow-invalid");
    step=execution.complete(activation,codec::values(body.at("values")),effective);
   }else if(op=="workflowTokenTrigger")step=execution.trigger(activation,body.at("ref").get<std::string>(),effective);
   else step=execution.fire_timer(activation,effective,host.at);
  }
 }catch(const std::invalid_argument&){return reject(host,"workflow-invalid");}
 if(!token_bound_inputs_valid(definition,step))return reject(host,"workflow-invalid");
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
