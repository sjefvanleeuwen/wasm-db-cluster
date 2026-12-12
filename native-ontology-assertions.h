#pragma once

// Logical keys and policy-visible values are distinct from the private storage
// references. Every revision uses the same replicated temporal replacement path.
namespace native_ontology_assertions {
using native_query::J;
using native_query::require;
using native_domain::IntegrityReject;
using native_domain::Policy;

constexpr int security_operation=8;
constexpr const char* assertions="@ontology/assertions";
constexpr const char* identities="@ontology/assertion-identities";
constexpr const char* assertion_policy="OntologyAssertions";
constexpr const char* endpoint_policy="OntologyEndpointKeys";
constexpr std::size_t scan_limit=20000;
constexpr std::size_t result_limit=1000;

static bool mutation(const std::string& op){
 return op=="ontologyAssert"||op=="ontologyRetract";
}
static bool lookup(const std::string& op){
 return op=="ontologyAssertions";
}
static std::string endpoint_key(const J& value){
 require(value.is_string(),"Expected an entity key");
 auto result=value.get<std::string>();
 require(!result.empty()&&result.size()<=100&&result.find('\0')==std::string::npos,"Invalid entity key");
 return result;
}
static J version_key_body(const J& input){
 return {{"tenant",native_domain::sec_name(input.at("tenant"))},
         {"catalog",native_domain::sec_name(input.at("catalog"))},
         {"version",native_domain::sec_name(input.at("version"))}};
}
static J mutation_body(const J& input){
 const bool has_from=input.contains("from"),has_to=input.contains("to");
 require(input.size()==12+has_from+has_to,"Invalid assertion command fields");
 auto body=version_key_body(input);
 body["op"]=input.at("op");
 body["actor"]=native_domain::sec_name(input.at("actor"));
 body["ik"]=native_domain::client_key(input.at("ik"));
 body["assertion"]=native_domain::sec_name(input.at("assertion"));
 body["predicate"]=native_domain::sec_name(input.at("predicate"));
 body["subject"]=endpoint_key(input.at("subject"));
 body["object"]=endpoint_key(input.at("object"));
 body["source"]=native_ontology::text(input.at("source"),128);
 if(has_from)body["from"]=native_query::instant(input.at("from"));
 if(has_to&&!input.at("to").is_null()){
  require(has_from,"An assertion end requires an explicit start");
  body["to"]=native_query::instant(input.at("to"));
  require(body.at("from")<body.at("to"),"Invalid assertion interval");
 }
 return body;
}
static J lookup_body(const J& input){
 const auto direction=input.at("direction").get<std::string>();
 require(direction=="outgoing"||direction=="incoming","Invalid assertion traversal direction");
 const bool revision=input.contains("revision"),at=input.contains("at");
 const bool from=input.contains("from"),to=input.contains("to"),retracted=input.contains("includeRetracted");
 const bool exporting=input.at("op")=="ontologyAssertions"&&input.contains("format");
 require(input.size()==7+revision+at+from+to+retracted+exporting&&!(at&&from)&&(!to||from),
         "Invalid assertion lookup fields");
 auto body=version_key_body(input);
 body["op"]=input.at("op");
 body["predicate"]=native_domain::sec_name(input.at("predicate"));
 body["entity"]=endpoint_key(input.at("entity"));
 body["direction"]=direction;
 if(exporting)body["format"]=native_ontology::interchange_format(input.at("format"));
 if(at)body["at"]=native_query::instant(input.at("at"));
 if(from)body["from"]=native_query::instant(input.at("from"));
 if(to){
  if(input.at("to").is_null())body["to"]=nullptr;
  else body["to"]=native_query::instant(input.at("to"));
 }
 if(revision){
  const auto& value=input.at("revision");
  require(value.is_number_integer()&&value.get<double>()>=0&&value.get<double>()<=SAFE,"Invalid assertion revision");
  body["revision"]=value.get<I>();
 }
 if(retracted){
  require(input.at("includeRetracted").is_boolean(),"Invalid assertion retraction flag");
  body["includeRetracted"]=input.at("includeRetracted");
 }
 return body;
}
static J values(const J& body,I revision){
 auto value=version_key_body(body);
 for(const char* key:{"assertion","subject","predicate","object","source"})value[key]=body.at(key);
 value["direction"]="outgoing";
 value["recordedBy"]=body.at("actor");
 value["recordingRevision"]=revision;
 value["asserted"]=body.at("op")=="ontologyAssert";
 return value;
}
static bool allowed(const Policy& policy,const J& value){
 return policy.tenant_is(value.at("tenant").get<std::string>())&&policy.write(assertion_policy,value);
}

using Span=std::pair<double,double>;
using Spans=std::vector<Span>;

static bool covers(const Spans& spans,double from,double to){
 for(const auto& [start,end]:spans){
  if(start>from)return false;
  from=std::max(from,end);
  if(from>=to)return true;
 }
 return false;
}
static Spans intersect(const Spans& a,const Spans& b){
 Spans out;
 std::size_t i=0,j=0;
 while(i<a.size()&&j<b.size()){
  const double start=std::max(a[i].first,b[j].first),end=std::min(a[i].second,b[j].second);
  if(start<end){
   if(!out.empty()&&out.back().second==start)out.back().second=end;
   else out.emplace_back(start,end);
  }
  if(a[i].second<=b[j].second)++i;else ++j;
 }
 return out;
}
static std::set<std::pair<std::string,std::string>> endpoint_class_memberships(const J& definition){
 using native_query::Rows;
 Rows instances,parents;
 for(const auto& type:definition.at("classes"))
  instances.push_back({{{"entity",type.at("id")},{"type",type.at("id")}},double(-TIME),INF});
 for(const auto& rule:definition.at("rules"))
  if(rule.at("kind")=="subclass")
   parents.push_back({{{"child",rule.at("child")},{"parent",rule.at("parent")}},double(-TIME),INF});
 std::set<std::pair<std::string,std::string>> result;
 for(const auto& row:native_query::ontology_closure(instances,parents,false))
  result.emplace(row.values.at("entity").get<std::string>(),row.values.at("type").get<std::string>());
 return result;
}
static std::vector<std::pair<std::string,std::string>> endpoint_relations(
 Db& db,const J& value,const std::string& relation,I rev){
 const auto key=native_ontology::version_key(value);
 const auto schema=native_ontology::record(db,native_ontology_schema::adoptions,key,rev);
 const auto publication=native_ontology::record(db,native_ontology::versions,key,rev);
 if(schema.is_null()||publication.is_null())throw IntegrityReject("Assertion schema is not adopted");
 const auto& classes=schema.at("classes");
 std::string target_class;
 for(auto item=classes.begin();item!=classes.end();++item)
  if(item.value().at("relation")==relation){target_class=item.key();break;}
 if(target_class.empty())throw IntegrityReject("Assertion endpoint class is not adopted");
 const auto memberships=endpoint_class_memberships(publication.at("definition"));
 std::vector<std::pair<std::string,std::string>> result;
 for(auto item=classes.begin();item!=classes.end();++item)
  if(memberships.count({item.key(),target_class}))
   result.emplace_back(item.value().at("relation").get<std::string>(),item.key());
 return result;
}
static Spans endpoint_spans(Db& db,const J& value,const std::string& table,const char* endpoint,
                            I rev,double from,double to,const Policy* policy,bool historical,std::size_t& work,
                            bool exporting=false){
 const auto& key=value.at(endpoint).get_ref<const std::string&>();
 const auto& tenant=value.at("tenant").get_ref<const std::string&>();
 if(policy){
  const J metadata={{"tenant",tenant},{"table",table},{"entityKey",key}};
  const auto visible=policy->read(endpoint_policy,metadata,historical,exporting);
  if(!visible.contains("entityKey"))return {};
 }
 Spans result;
 for(const auto& [candidate,unused_class]:endpoint_relations(db,value,table,rev)){
  (void)unused_class;
  if(++work>scan_limit)throw IntegrityReject("Assertion endpoint scan limit");
  Statement s(db.db,"SELECT value_json,valid_from,valid_to FROM temporal_versions "
   "WHERE relation=? AND entity_key=? AND tx_from<=? AND (tx_to IS NULL OR tx_to>?) "
   "AND (? IS NULL OR valid_from<?) AND (valid_to IS NULL OR valid_to>?) AND json_extract(value_json,'$.tenant')=? "
   "ORDER BY valid_from");
  s.text(1,candidate);s.text(2,key);s.integer(3,rev);s.integer(4,rev);
  s.end(5,to);s.end(6,to);s.integer(7,static_cast<I>(from));s.text(8,tenant);
  while(s.row()){
   if(++work>scan_limit)throw IntegrityReject("Assertion endpoint scan limit");
   if(policy&&policy->read(candidate,J::parse(s.str(0)),historical,exporting).is_null())continue;
   const double start=double(s.number(1)),end=s.null(2)?INF:double(s.number(2));
   result.emplace_back(std::max(from,start),std::min(to,end));
  }
 }
 return result;
}
struct Relationship {
 std::string subject_relation,object_relation;
 int max_targets=0;
};
static Relationship relationship(Db& db,I rev,const J& body){
 auto published=native_ontology::record(db,native_ontology::versions,native_ontology::version_key(body),rev);
 if(published.is_null())throw IntegrityReject("Unknown assertion catalog version");
 for(const auto& term:published.at("definition").at("relationships")){
  if(term.at("id")!=body.at("predicate"))continue;
  auto subject=native_ontology_schema::resolve(db,rev,body,term.at("source").get<std::string>());
  auto object=native_ontology_schema::resolve(db,rev,body,term.at("target").get<std::string>());
  if(subject.is_null()||object.is_null())throw IntegrityReject("Assertion schema is not adopted");
  return {subject.at("relation").get<std::string>(),object.at("relation").get<std::string>(),
          term.value("maxTargets",0)};
 }
 throw IntegrityReject("Unknown assertion predicate");
}

struct Assertion {
 J stored;
 double from,to;
};
using Assertions=std::vector<Assertion>;
static Assertions predicate_rows(Db& db,I rev,const J& body,const char* endpoint,const std::string& entity,
                                 double from,double to,bool all_versions){
 const auto prefix=native_ontology::key(body,"catalog")+":";
 Statement s(db.db,"SELECT value_json,valid_from,valid_to FROM temporal_versions "
  "WHERE relation=? AND entity_key>=? AND entity_key<? AND tx_from<=? AND (tx_to IS NULL OR tx_to>?) "
  "AND (valid_to IS NULL OR valid_to>?) AND (? IS NULL OR valid_from<?) "
  "AND json_extract(value_json,'$.value.predicate')=? AND json_extract(value_json,?)=? "
  "AND (? OR json_extract(value_json,'$.value.version')=?) ORDER BY entity_key,valid_from");
 s.text(1,assertions);s.text(2,prefix);s.text(3,prefix+"\x7f");s.integer(4,rev);s.integer(5,rev);
 s.integer(6,static_cast<I>(from));s.end(7,to);s.end(8,to);
 s.text(9,body.at("predicate").get<std::string>());s.text(10,std::string("$.value.")+endpoint);
 s.text(11,entity);s.integer(12,all_versions?1:0);s.text(13,body.at("version").get<std::string>());
 Assertions rows;
 while(s.row()){
  if(rows.size()>=scan_limit)throw IntegrityReject("Assertion predicate scan limit");
  rows.push_back({J::parse(s.str(0)),double(s.number(1)),s.null(2)?INF:double(s.number(2))});
 }
 return rows;
}
static bool within_cardinality(const J& value,const Assertions& rows,double from,double to,int max_targets){
 std::map<double,std::map<std::string,int>> events;
 const auto add=[&](const std::string& target,double start,double end){
  ++events[start][target];
  --events[end][target];
 };
 add(value.at("object").get<std::string>(),from,to);
 for(const auto& row:rows){
  const auto& previous=row.stored.at("value");
  if(previous.at("asserted")==false||previous.at("assertion")==value.at("assertion"))continue;
  add(previous.at("object").get<std::string>(),std::max(row.from,from),std::min(row.to,to));
 }
 std::map<std::string,int> active;
 for(const auto& event:events){
  for(const auto& [target,delta]:event.second){
   const auto at=active.try_emplace(target,0).first;
   at->second+=delta;
   if(at->second==0)active.erase(at);
  }
  if(active.size()>static_cast<std::size_t>(max_targets))return false;
 }
 return true;
}
static int execute(Host& host,const J& body,const Policy& policy,I data_revision,const J* imported=nullptr){
 const auto value=values(body,host.revision);
 if(!allowed(policy,value))return native_ontology::reject(host,"rejected: authorization denied");
 const I from=body.value("from",host.at);
 const double to=body.contains("to")?double(body.at("to").get<I>()):INF;
 const auto id=native_ontology::key(body,"catalog")+":"+body.at("assertion").get<std::string>();
 const J binding={{"subject",body.at("subject")},{"predicate",body.at("predicate")},{"version",body.at("version")}};
 bool new_binding=false;
 Relationship rel;
 try{
  rel=relationship(host.db,data_revision,body);
  const auto prior_binding=native_ontology::record(host.db,identities,id,data_revision);
  new_binding=prior_binding.is_null();
  if(!new_binding&&prior_binding!=binding)throw IntegrityReject("Assertion identity cannot be rebound");
  const auto old=native_domain::facts(host.db,assertions,data_revision,from,to,id);
  Spans retractable;
  for(const auto& fact:old){
   const auto& previous=fact.value.at("value");
   if(!allowed(policy,previous))return native_ontology::reject(host,"rejected: authorization denied");
   if(previous.at("asserted")==true&&previous.at("object")==value.at("object"))
    retractable.emplace_back(fact.from,fact.to);
  }
  if(value.at("asserted")==false){
   if(!covers(retractable,from,to))throw IntegrityReject("Retraction lacks a matching assertion");
  }else{
   std::size_t work=0;
   const auto subjects=endpoint_spans(host.db,value,rel.subject_relation,"subject",data_revision,from,to,&policy,false,work);
   const auto objects=endpoint_spans(host.db,value,rel.object_relation,"object",data_revision,from,to,&policy,false,work);
   if(!covers(subjects,from,to)||!covers(objects,from,to))throw IntegrityReject("Assertion endpoint is unavailable");
   // The import applies several slices before checking the final graph.
   if(rel.max_targets>0&&!imported){
    const auto rows=predicate_rows(host.db,data_revision,body,"subject",value.at("subject").get<std::string>(),from,to,true);
    if(!within_cardinality(value,rows,from,to,rel.max_targets))throw IntegrityReject("Temporal assertion cardinality");
   }
  }
 }catch(const IntegrityReject&){
  return native_ontology::reject(host,"rejected: temporal referential integrity");
 }
 if(new_binding)native_ontology::store(host,identities,id,binding);
 J stored={{"value",value},{"subjectRelation",rel.subject_relation},{"objectRelation",rel.object_relation}};
 if(imported)stored["importedProvenance"]=*imported;
 host.change={assertions,id,stored.dump(),from,to,true};
 return state_replace(host.revision,from,to,1);
}
static int execute(Host& host){
 const Policy policy(host.db,host.previous,host.at,host.body.at("actor").get<std::string>());
 return execute(host,host.body,policy,host.previous);
}

static void validate_references(Host& host){
 std::size_t work=0;
 std::set<I> seen;
 for(const auto& [table,key]:host.touched){
  if(table.empty()||table.front()=='@'||table=="inventory")continue;
  Statement s(host.db.db,"SELECT version_id,value_json,valid_from,valid_to FROM temporal_versions "
   "WHERE relation='@ontology/assertions' AND tx_to IS NULL AND json_extract(value_json,'$.value.asserted')=1 "
   "AND ((json_extract(value_json,'$.subjectRelation')=? AND json_extract(value_json,'$.value.subject')=?) "
   "OR (json_extract(value_json,'$.objectRelation')=? AND json_extract(value_json,'$.value.object')=?))");
  s.text(1,table);s.text(2,key);s.text(3,table);s.text(4,key);
  while(s.row()){
   if(!seen.insert(s.number(0)).second)continue;
   if(++work>scan_limit)throw IntegrityReject("Assertion reference validation limit");
   const auto stored=J::parse(s.str(1));
   const auto& value=stored.at("value");
   const double from=double(s.number(2)),to=s.null(3)?INF:double(s.number(3));
   const auto subjects=endpoint_spans(host.db,value,stored.at("subjectRelation").get<std::string>(),"subject",
                                     host.revision,from,to,nullptr,false,work);
   const auto objects=endpoint_spans(host.db,value,stored.at("objectRelation").get<std::string>(),"object",
                                    host.revision,from,to,nullptr,false,work);
   if(!covers(subjects,from,to)||!covers(objects,from,to))throw IntegrityReject("An assertion would lose an endpoint");
  }
 }
}
static J visible_assertion(const Policy& policy,const J& value,bool historical,bool exporting=false){
 auto visible=policy.read(assertion_policy,value,historical,exporting);
 for(const char* field:{"assertion","subject","predicate","object","direction","asserted"})
  if(!visible.contains(field))return nullptr;
 return visible;
}
static J read(Db& db,const J& body,const Policy& policy,I rev,double from,double to,bool historical){
 require(from<to,"Invalid assertion lookup interval");
 require(policy.tenant_is(body.at("tenant").get<std::string>()),"Assertion lookup denied");
 const bool include_retracted=body.value("includeRetracted",false);
 const bool exporting=body.contains("format");
 historical=historical||include_retracted;
 const auto rel=relationship(db,rev,body);
 const char* endpoint=body.at("direction")=="outgoing"?"subject":"object";
 const auto data=predicate_rows(db,rev,body,endpoint,body.at("entity").get<std::string>(),from,to,false);
 J result=J::array();
 std::size_t work=0;
 for(const auto& row:data){
  const auto& value=row.stored.at("value");
  if(value.at("asserted")==false&&!include_retracted)continue;
  J visible;
  const auto provenance=row.stored.find("importedProvenance");
  if(!exporting&&provenance!=row.stored.end()){
   auto projected=value;
   projected["importedProvenance"]=*provenance;
   visible=visible_assertion(policy,projected,historical);
   if(!visible.is_null())for(const char* field:{"source","recordedBy","recordingRevision"})
    if(!visible.contains(field))visible.erase("importedProvenance");
  }else visible=visible_assertion(policy,value,historical,exporting);
  if(visible.is_null())continue;
  const double start=std::max(row.from,from),end=std::min(row.to,to);
  const auto endpoint_revision=value.at("asserted")==true?rev:value.at("recordingRevision").get<I>();
  const auto subjects=endpoint_spans(db,value,rel.subject_relation,"subject",endpoint_revision,start,end,&policy,historical,work,exporting);
  const auto objects=endpoint_spans(db,value,rel.object_relation,"object",endpoint_revision,start,end,&policy,historical,work,exporting);
  for(const auto& [a,b]:intersect(subjects,objects)){
   require(result.size()<result_limit,"Assertion result limit");
   result.push_back({{"validFrom",static_cast<I>(a)},{"validTo",b==INF?J(nullptr):J(static_cast<I>(b))},
                     {"values",visible}});
  }
 }
 if(exporting)return native_ontology_interchange::assertion_export(body,rev,from,to,result);
 return {{"revision",rev},{"rows",std::move(result)}};
}
}
