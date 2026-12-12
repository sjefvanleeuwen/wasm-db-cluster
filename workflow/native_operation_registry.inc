#pragma once
// Immutable, versioned ontology property operations used by workflow input bindings.
namespace secured_workflow { namespace workflow_operation_registry {
using native_query::J;
using native_query::require;
using native_domain::Policy;
using native_domain::sec_name;

constexpr const char* relation="@workflow/operations";

static bool mutation(const std::string& op){return op=="workflowOperationRegister";}
static std::string operation_key(const J& scope){
 return scope.at("tenant").get<std::string>()+":"+scope.at("operation").get<std::string>()+
        ":"+scope.at("version").get<std::string>();
}
static J mutation_body(J input){
 require(input.is_object()&&input.size()==10,"Invalid workflow operation registration");
 J body={{"op","workflowOperationRegister"},{"actor",sec_name(input.at("actor"))},
         {"tenant",sec_name(input.at("tenant"))},{"operation",sec_name(input.at("operation"))},
         {"version",sec_name(input.at("version"))},{"catalog",sec_name(input.at("catalog"))},
         {"ontologyVersion",sec_name(input.at("ontologyVersion"))},{"property",sec_name(input.at("property"))},
         {"ik",native_domain::client_key(input.at("ik"))}};
 native_query::instant(input.at("ts"));
 return body;
}
static J reference(const J& input){
 require(input.is_object()&&(input.size()==2||input.size()==6),"Invalid workflow operation reference");
 J out={{"operation",sec_name(input.at("operation"))},{"version",sec_name(input.at("version"))}};
 if(input.size()==6){
  out["registryRevision"]=input.at("registryRevision");
  out["evaluator"]=input.at("evaluator");
  out["publicationRevision"]=input.at("publicationRevision");
  out["schemaRevision"]=input.at("schemaRevision");
 }
 return out;
}
static J pinned_reference(const J& operation){
 return {{"operation",operation.at("operation")},{"version",operation.at("version")},
         {"registryRevision",operation.at("revision")},{"evaluator",operation.at("evaluator")},
         {"publicationRevision",operation.at("publicationRevision")},{"schemaRevision",operation.at("schemaRevision")}};
}
static J record(Db& db,const J& ref,I revision){
 return native_ontology::record(db,relation,operation_key(ref),revision);
}
static bool lookup(const std::string& op){return op=="workflowOperations";}
static J lookup_body(const J& input){
 require(input.is_object()&&input.size()==4+input.contains("revision")&&lookup(input.at("op")),
         "Invalid workflow operation lookup");
 J body={{"op","workflowOperations"},{"tenant",sec_name(input.at("tenant"))},
         {"catalog",sec_name(input.at("catalog"))},{"ontologyVersion",sec_name(input.at("ontologyVersion"))}};
 if(input.contains("revision")){
  const auto& revision=input.at("revision");
  require(revision.is_number_integer()&&revision.get<double>()>=0&&revision.get<double>()<=SAFE,
          "Invalid workflow operation revision");
  body["revision"]=revision.get<I>();
 }
 return body;
}
static bool allowed_lookup(const Policy& policy,const J& query){
 if(!policy.tenant_is(query.at("tenant").get<std::string>()))return false;
 J ontology={{"op","ontologyGet"},{"tenant",query.at("tenant")},
             {"catalog",query.at("catalog")},{"version",query.at("ontologyVersion")}};
 return native_ontology::allowed(policy,ontology);
}
static J visible(const Policy& policy,const J& value,bool historical=true){
 auto row=policy.read("WorkflowOperation",value,historical);
 for(const char* field:{"tenant","operation","version","catalog","ontologyVersion","kind","property",
                        "inputClass","type","relation","field","publicationRevision","schemaRevision",
                        "evaluator","revision"})
  if(!row.is_object()||!row.contains(field))return nullptr;
 row.erase("publisher");
 return row;
}
static J read(Db& db,const J& query,const Policy& policy,I revision,I checkpoint,bool historical){
 const J pin={{"tenant",query.at("tenant")},{"catalog",query.at("catalog")},{"version",query.at("ontologyVersion")}};
 const auto publication=native_ontology::record(db,native_ontology::versions,native_ontology::version_key(pin),revision);
 const auto schema=native_ontology::record(db,native_ontology_schema::adoptions,native_ontology::version_key(pin),revision);
 if(publication.is_null()||schema.is_null()||
    publication.value("publicationRevision",I(-1))!=schema.value("publicationRevision",I(-2)))return nullptr;
 const auto tenant=query.at("tenant").get<std::string>();
 const auto prefix=tenant+":";
 Statement rows(db.db,"SELECT value_json FROM temporal_versions WHERE relation=? AND entity_key>=? AND entity_key<? "
                       "AND tx_from<=? AND (tx_to IS NULL OR tx_to>?) ORDER BY entity_key");
 rows.text(1,relation);rows.text(2,prefix);rows.text(3,tenant+";");rows.integer(4,revision);rows.integer(5,revision);
 J operations=J::array();
 while(rows.row()){
  const auto stored=J::parse(rows.str(0));
  if(!stored.is_object()||stored.value("tenant",std::string())!=tenant||
     stored.value("catalog",std::string())!=query.at("catalog").get<std::string>()||
     stored.value("ontologyVersion",std::string())!=query.at("ontologyVersion").get<std::string>())continue;
  auto row=visible(policy,stored,historical);
  if(!row.is_null())operations.push_back(std::move(row));
 }
 return {{"tenant",tenant},{"catalog",query.at("catalog")},{"ontologyVersion",query.at("ontologyVersion")},
         {"revision",revision},{"checkpointRevision",checkpoint},{"operations",std::move(operations)}};
}
static J resolve(Db& db,const J& raw,const J& ontology,I revision,const Policy* policy,bool historical,bool* stale){
 const auto ref=reference(raw);
 J scope={{"tenant",ontology.at("tenant")},{"catalog",ontology.at("catalog")},
          {"ontologyVersion",ontology.at("version")},{"operation",ref.at("operation")},{"version",ref.at("version")}};
 auto found=record(db,scope,revision);
 if(found.is_null()||found.value("kind",std::string())!="property"||
    found.at("tenant")!=scope.at("tenant")||found.at("catalog")!=scope.at("catalog")||
    found.at("ontologyVersion")!=scope.at("ontologyVersion"))return nullptr;
 if(policy){
  auto permitted=visible(*policy,found,historical);
  if(permitted.is_null())return nullptr;
 }
 if(ref.size()==6&&(ref.at("registryRevision")!=found.at("revision")||
    ref.at("evaluator")!=found.at("evaluator")||ref.at("publicationRevision")!=found.at("publicationRevision")||
    ref.at("schemaRevision")!=found.at("schemaRevision"))){
  if(stale)*stale=true;
  return nullptr;
 }
 const auto pub=found.at("publicationRevision").get<I>(),schemaRev=found.at("schemaRevision").get<I>();
 const J pin={{"tenant",scope.at("tenant")},{"catalog",scope.at("catalog")},{"version",scope.at("ontologyVersion")}};
 const auto publication=native_ontology::record(db,native_ontology::versions,native_ontology::version_key(pin),pub);
 const auto schema=native_ontology::record(db,native_ontology_schema::adoptions,native_ontology::version_key(pin),schemaRev);
 if(publication.is_null()||schema.is_null()||publication.at("publicationRevision")!=pub||
    schema.at("publicationRevision")!=pub||schema.at("schemaRevision")!=schemaRev)return nullptr;
 J result=found;
 result.erase("publisher");
 return result;
}
static bool allowed(const Host& host,const Policy& policy){
 const auto& body=host.body;
 if(!policy.tenant_is(body.at("tenant").get<std::string>()))return false;
 J ontology={{"op","ontologyGet"},{"tenant",body.at("tenant")},
             {"catalog",body.at("catalog")},{"version",body.at("ontologyVersion")}};
 return native_ontology::allowed(policy,ontology)&&policy.write("WorkflowOperation",body);
}
static int execute(Host& host,const Policy& policy){
 const auto& body=host.body;
 if(!allowed(host,policy)){host.outcome="rejected: authorization denied";return 1;}
 J pin={{"tenant",body.at("tenant")},{"catalog",body.at("catalog")},{"version",body.at("ontologyVersion")}};
 const auto version=native_ontology::record(host.db,native_ontology::versions,native_ontology::version_key(pin),host.previous);
 const auto schema=native_ontology::record(host.db,native_ontology_schema::adoptions,native_ontology::version_key(pin),host.previous);
 if(version.is_null()||schema.is_null()||version.at("publicationRevision")!=schema.at("publicationRevision")){
  host.outcome="workflow-invalid";return 1;
 }
 const auto& properties=version.at("definition").at("properties");
 const J* property=nullptr;
 for(const auto& item:properties)if(item.at("id")==body.at("property")){property=&item;break;}
 if(!property||(property->at("type")!="string"&&property->at("type")!="decimal")||
    !schema.at("classes").contains(property->at("class").get<std::string>())){
  host.outcome="workflow-invalid";return 1;
 }
 const auto& classInfo=schema.at("classes").at(property->at("class").get<std::string>());
 J field;
 for(const auto& item:classInfo.at("properties"))if(item.at("id")==body.at("property")){field=item.at("field");break;}
 if(field.is_null()){host.outcome="workflow-invalid";return 1;}
 J entry={{"tenant",body.at("tenant")},{"operation",body.at("operation")},{"version",body.at("version")},
          {"kind","property"},{"catalog",body.at("catalog")},{"ontologyVersion",body.at("ontologyVersion")},
          {"publicationRevision",version.at("publicationRevision")},{"schemaRevision",schema.at("schemaRevision")},
          {"property",body.at("property")},{"inputClass",property->at("class")},{"type",property->at("type")},
          {"relation",classInfo.at("relation")},{"field",field},{"evaluator",RAFTDB_WORKFLOW_PROPERTY_EVALUATOR}};
 const auto key=operation_key(entry);
 const auto prior=record(host.db,entry,host.previous);
 if(!prior.is_null()){
  auto left=prior;left.erase("publisher");left.erase("revision");
  return left==entry?0:(host.outcome="workflow-conflict",1);
 }
 entry["publisher"]=body.at("actor");entry["revision"]=host.revision;
 native_ontology::store(host,relation,key,entry);
 return 0;
}
static J property_value(Db& db,const Policy& policy,const J& operation,const std::string& entity,
                        I revision,I at,J* evidence){
 Statement rows(db.db,"SELECT value_json,tx_from,valid_from,valid_to FROM temporal_versions WHERE relation=? "
  "AND entity_key=? AND tx_from<=? AND (tx_to IS NULL OR tx_to>?) "
  "AND valid_from<=? AND (valid_to IS NULL OR valid_to>?) ORDER BY tx_from DESC");
 rows.text(1,operation.at("relation").get<std::string>());rows.text(2,entity);
 rows.integer(3,revision);rows.integer(4,revision);rows.integer(5,at);rows.integer(6,at);
 if(!rows.row())return nullptr;
 const auto sourceRevision=rows.number(1),validFrom=rows.number(2);
 const auto validTo=rows.null(3)?INF:static_cast<double>(rows.number(3));
 const auto raw=J::parse(rows.str(0));
 if(rows.row()||!raw.is_object()||raw.value("tenant",std::string())!=operation.at("tenant"))return nullptr;
 const auto visibleRow=policy.read(operation.at("relation").get<std::string>(),raw,true);
 const auto field=operation.at("field").get<std::string>();
 const auto& type=operation.at("type").get_ref<const std::string&>();
 if(!visibleRow.is_object()||!visibleRow.contains(field)||
    !native_ontology_schema::value_type(visibleRow.at(field),type))return nullptr;
 if(evidence)*evidence={{"operation",operation.at("operation")},{"operationVersion",operation.at("version")},
                        {"operationRevision",operation.at("revision")},{"evaluator",operation.at("evaluator")},
                        {"ontology",{{"tenant",operation.at("tenant")},{"catalog",operation.at("catalog")},
                                     {"version",operation.at("ontologyVersion")},
                                     {"publicationRevision",operation.at("publicationRevision")},
                                     {"schemaRevision",operation.at("schemaRevision")}}},
                        {"property",operation.at("property")},{"class",operation.at("inputClass")},
                        {"relation",operation.at("relation")},{"entityKey",entity},{"field",field},
                        {"recordingRevision",sourceRevision},{"selectedRevision",revision},
                        {"validFrom",validFrom},{"validTo",validTo==INF?J(nullptr):J(static_cast<I>(validTo))}};
 if(type=="decimal"){
  const auto scalar=typed_values::scalar(visibleRow.at(field));
  if(!scalar||scalar.kind!=typed_values::Kind::decimal)return nullptr;
  return std::string(scalar.text);
 }
 return visibleRow.at(field);
}
}}

