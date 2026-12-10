#pragma once
#if defined(RAFTDB_NATIVE_CLUSTER)
#include "workflow/native_impact.inc"
#endif
// A draft preview reads one historical catalog/data coordinate while the
// request's fresh Raft fence supplies the current authorization policy.
namespace native_ontology_impact {
using native_query::J;
using native_query::count;
using native_query::require;
using native_domain::Policy;
using native_domain::sec_name;
using native_ontology_dependencies::Node;

static bool lookup(const std::string& op){
#if defined(RAFTDB_NATIVE_CLUSTER)
 if(workflow_impact::lookup(op))return true;
#endif
 return op=="ontologyImpactPreview";
}
static J lookup_body(const J& input){
#if defined(RAFTDB_NATIVE_CLUSTER)
 if(workflow_impact::lookup(input.at("op").get<std::string>()))return workflow_impact::lookup_body(input);
#endif
 const bool has_mapping=input.contains("mapping"),has_limit=input.contains("limit");
 require(input.size()==5+has_mapping+has_limit,"Invalid ontology impact fields");
 const auto at=native_query::instant(input.at("at"));
 require(at<TIME,"Impact valid-time instant out of range");
 J body={{"op",input.at("op")},{"tenant",sec_name(input.at("tenant"))},{"draft",sec_name(input.at("draft"))},
         {"revision",native_ontology_schema::revision(input.at("revision"))},{"at",at},
         {"limit",count(input.value("limit",J(64)),1,128)}};
 J mapping=J::object();
 if(has_mapping){
  require(input.at("mapping").is_object()&&input.at("mapping").size()<=64,"Invalid impact mapping");
  for(auto item=input.at("mapping").begin();item!=input.at("mapping").end();++item){
   auto from=sec_name(J(item.key()));const auto& to=item.value();
   require(to.is_array()&&!to.empty()&&to.size()<=16,"Invalid impact mapping destinations");
   std::set<std::string> unique;
   for(const auto& id:to)require(unique.insert(sec_name(id)).second,"Duplicate impact mapping destination");
   mapping[from]=unique;
  }
 }
 body["mapping"]=std::move(mapping);
 return body;
}
static bool allowed(const Policy& policy,const J& query){
#if defined(RAFTDB_NATIVE_CLUSTER)
 if(workflow_impact::lookup(query.at("op").get<std::string>()))return workflow_impact::allowed(policy,query);
#endif
 J draft={{"tenant",query.at("tenant")},{"op","ontologyDraftStatus"}};
 return native_ontology::allowed(policy,draft);
}
static J active_publication(Db& db,const J& draft,I revision){
 const auto prefix=native_ontology::key(draft,"catalog");
 Statement s(db.db,"SELECT value_json FROM temporal_versions WHERE relation=? AND entity_key>=? AND entity_key<? "
                   "AND tx_from<=? AND (tx_to IS NULL OR tx_to>?) ORDER BY tx_from DESC LIMIT 1");
 s.text(1,native_ontology::versions);s.text(2,prefix+":");s.text(3,prefix+";");s.integer(4,revision);s.integer(5,revision);
 return s.row()?J::parse(s.str(0)):J();
}
static I draft_revision(Db& db,const std::string& id,I fence){
 Statement s(db.db,"SELECT COALESCE(MAX(tx_from),0) FROM temporal_versions WHERE relation=? "
                   "AND entity_key>=? AND entity_key<? AND tx_from<=? AND (tx_to IS NULL OR tx_to>?)");
 s.text(1,native_ontology::parts);s.text(2,id+":");s.text(3,id+";");s.integer(4,fence);s.integer(5,fence);
 require(s.row()&&s.number(0)>0,"Ontology draft revision unavailable");
 return s.number(0);
}

struct Term {std::string kind;J value;};
using Terms=std::map<std::string,Term>;
static Terms terms(const J& contents){
 Terms out;
 const std::pair<const char*,const char*> groups[]={{"classes","class"},{"properties","property"},
                                                   {"relationships","relationship"},{"rules","rule"}};
 for(const auto& [group,kind]:groups)
  for(const auto& item:contents.at(group))out.emplace(item.at("id").get<std::string>(),Term{kind,item});
 return out;
}
static J constraints(const Term& term){
 if(term.kind=="property")return {{"type",term.value.at("type")},{"required",term.value.value("required",false)},
                                   {"unique",term.value.value("unique",false)}};
 if(term.kind=="relationship")return {{"source",term.value.at("source")},{"target",term.value.at("target")},
                                       {"maxTargets",term.value.value("maxTargets",0)}};
 return nullptr;
}
struct Delta {
 J changes=J::array(),checks=J::array(),migrations=J::array();
 std::set<std::string> affected;
};
static Delta compare(const Terms& before,const Terms& after,const J& mapping){
 Delta delta;
 for(auto item=mapping.begin();item!=mapping.end();++item){
  const auto& from=before.at(item.key());
  for(const auto& id:item.value())require(after.at(id.get<std::string>()).kind==from.kind,"Impact mapping kinds differ");
 }
 for(const auto& [id,old]:before){
  auto newer=after.find(id);
  const auto* next=newer==after.end()?nullptr:&newer->second;
  auto mapped=mapping.value(id,J::array());
  if(next&&old.value==next->value&&old.kind==next->kind&&mapped.empty())continue;
  const auto contract=next&&old.kind==next->kind&&
   native_ontology_dependencies::matching_contract(Node{old.kind,"",id},old.value,next->value);
  if(contract&&mapped.empty()&&old.value.value("name",J())==next->value.value("name",J()))continue;
  const auto status=mapped.size()>1?"split":!mapped.empty()?"replaced":!next?"removed":contract?"renamed":"modified";
  auto old_rules=constraints(old),new_rules=next?constraints(*next):J();
  delta.changes.push_back({{"id",id},{"kind",old.kind},{"status",status},{"before",old.value},
                           {"after",next?next->value:J()}});
  if(old_rules!=new_rules)delta.checks.push_back({{"id",id},{"before",std::move(old_rules)},{"after",std::move(new_rules)}});
  if(!contract||!mapped.empty())delta.migrations.push_back({{"from",id},{"candidates",mapped},{"reviewRequired",true}});
  delta.affected.insert(id);
 }
 for(const auto& [id,term]:after)if(!before.count(id)){
  delta.changes.push_back({{"id",id},{"kind",term.kind},{"status","added"},{"before",nullptr},{"after",term.value}});
  auto rules=constraints(term);
  if(!rules.is_null())delta.checks.push_back({{"id",id},{"before",nullptr},{"after",std::move(rules)}});
 }
 return delta;
}

static void compare_shapes(Delta& delta,const Terms& base_terms,const J& before,const J& after){
 std::map<std::string,std::pair<const J*,const J*>> shapes;
 for(const auto& shape:before)shapes[shape.at("id").get<std::string>()].first=&shape;
 for(const auto& shape:after)shapes[shape.at("id").get<std::string>()].second=&shape;
 for(const auto& [id,versions]:shapes){
  const auto [old,next]=versions;
  if(old&&next&&*old==*next)continue;
  delta.checks.push_back({{"id",id},{"kind","shacl"},{"status",!old?"added":!next?"removed":"modified"},
                          {"before",old?*old:J()},{"after",next?*next:J()}});
  for(const auto* shape:{old,next}){
   if(!shape)continue;
   for(const char* field:{"class","predicate","property","valueClass","qualifiedClass","targetPredicate"}){
    if(!shape->contains(field))continue;
    const auto& term=shape->at(field).get_ref<const std::string&>();
    if(base_terms.count(term))delta.affected.insert(term);
   }
  }
 }
}

struct Evidence {
 Db& db;
 const Policy& policy;
 const J& scope;
 I revision,at;
 std::size_t limit,work=0;
 bool complete=true;
 J facts=J::array(),paths=J::array();
 bool allow_scan(){
  if(++work<=20000)return true;
  complete=false;return false;
 }
 bool add_fact(J fact){
  if(facts.size()>=limit){complete=false;return false;}
  facts.push_back(std::move(fact));return true;
 }
};
static void class_facts(Evidence& out,const std::string& id,const Term& term){
 const auto is_property=term.kind=="property";
 const auto class_id=is_property?term.value.at("class").get<std::string>():id;
 const auto schema=native_ontology_schema::resolve(out.db,out.revision,out.scope,class_id);
 if(schema.is_null())return;
 const auto relation=schema.at("relation").get<std::string>();
 std::string field;
 if(is_property){
  for(const auto& p:schema.at("properties"))if(p.at("id")==id){field=p.at("field").get<std::string>();break;}
  if(field.empty())return;
 }
 Statement s(out.db.db,"SELECT entity_key,value_json,valid_from,valid_to,tx_from FROM temporal_versions "
   "WHERE relation=? AND tx_from<=? AND (tx_to IS NULL OR tx_to>?) AND valid_from<=? "
   "AND (valid_to IS NULL OR valid_to>?) AND json_extract(value_json,'$.tenant')=? ORDER BY entity_key");
 s.text(1,relation);s.integer(2,out.revision);s.integer(3,out.revision);s.integer(4,out.at);s.integer(5,out.at);
 s.text(6,out.scope.at("tenant").get<std::string>());
 while(s.row()&&out.allow_scan()){
  const auto visible=out.policy.read(relation,J::parse(s.str(1)),true);
  if(visible.is_null()||(!field.empty()&&!visible.contains(field)))continue;
  J fact={{"term",id},{"relation",relation},{"recordingRevision",s.number(4)},{"validFrom",s.number(2)},
          {"validTo",s.null(3)?J():J(s.number(3))}};
  J endpoint={{"tenant",out.scope.at("tenant")},{"table",relation},{"entityKey",s.str(0)}};
  auto key=out.policy.read(native_ontology_assertions::endpoint_policy,endpoint,true);
  if(key.contains("entityKey"))fact["entityKey"]=std::move(key.at("entityKey"));
  if(!field.empty())fact["value"]=visible.at(field);
  if(!out.add_fact(std::move(fact)))return;
 }
}

static void predicate_facts(Evidence& out,const std::string& predicate){
 const auto prefix=native_ontology::key(out.scope,"catalog")+":";
 Statement s(out.db.db,"SELECT DISTINCT json_extract(value_json,'$.value.subject') FROM temporal_versions "
   "WHERE relation=? AND entity_key>=? AND entity_key<? AND tx_from<=? AND (tx_to IS NULL OR tx_to>?) "
   "AND valid_from<=? AND (valid_to IS NULL OR valid_to>?) AND json_extract(value_json,'$.value.version')=? "
   "AND json_extract(value_json,'$.value.predicate')=? AND json_extract(value_json,'$.value.asserted')=1 ORDER BY 1");
 s.text(1,native_ontology_assertions::assertions);s.text(2,prefix);s.text(3,prefix+"\x7f");
 s.integer(4,out.revision);s.integer(5,out.revision);s.integer(6,out.at);s.integer(7,out.at);
 s.text(8,out.scope.at("version").get<std::string>());s.text(9,predicate);
 J body=out.scope;body["predicate"]=predicate;body["direction"]="outgoing";
 while(s.row()&&out.allow_scan()){
  body["entity"]=s.str(0);
  auto selected=native_ontology_assertions::read(out.db,body,out.policy,out.revision,out.at,out.at+1,true);
  for(auto& row:selected.at("rows")){
   row["term"]=predicate;
   if(!out.add_fact(std::move(row)))return;
  }
 }
}

static J read(Db& db,const J& body,const std::string& actor,const Policy& policy,I fence){
#if defined(RAFTDB_NATIVE_CLUSTER)
 if(workflow_impact::lookup(body.at("op").get<std::string>()))
  return workflow_impact::read(db,body,actor,policy,fence,native_domain::policy_time(db));
#endif
 const auto key=native_ontology::key(body,"draft");
 auto draft=native_ontology::record(db,native_ontology::drafts,key,fence);
 if(draft.is_null())return nullptr;
 const auto revision=body.at("revision").get<I>();
 require(revision<=fence,"Impact revision unavailable");
 const auto at=body.at("at").get<I>();
 const auto base=active_publication(db,draft,revision);
 if(base.is_null())return nullptr;
 const auto parts=native_ontology::definition_parts(db,key,draft.at("parts").get<int>(),fence);
 const auto candidate=native_ontology::draft_definition(native_ontology::assemble(parts),draft);
 J conflicts=J::array();
 const auto prefix=native_ontology::key(draft,"catalog")+":";
 for(const auto& [id,identity]:candidate.stable){
  const auto prior=native_ontology::record(db,native_ontology::identities,prefix+id,revision);
  if(!prior.is_null()&&prior!=identity)conflicts.push_back(id);
 }
 const auto before=terms(base.at("definition")),after=terms(candidate.terms);
 auto delta=compare(before,after,body.at("mapping"));
 compare_shapes(delta,before,base.value("shapes",J::array()),candidate.shapes);
 const J scope={{"tenant",base.at("tenant")},{"catalog",base.at("catalog")},{"version",base.at("version")}};
 const auto version=scope.at("version").get<std::string>();
 const auto limit=body.at("limit").get<std::size_t>();
 Evidence evidence{db,policy,scope,revision,at,limit};
 native_ontology_dependencies::Graph graph(db,revision,scope,actor,policy.admin());
 for(const auto& id:delta.affected){
  const auto& term=before.at(id);
  if(term.kind=="class"||term.kind=="property")class_facts(evidence,id,term);
  else if(term.kind=="relationship")predicate_facts(evidence,id);
  const auto current=static_cast<int>(evidence.paths.size());
  if(current>=static_cast<int>(limit)){evidence.complete=false;continue;}
  const Node root{term.kind,version,id};
  auto report=native_ontology_dependencies::walk(graph,root,true,8,static_cast<int>(limit)-current);
  if(!report.complete)evidence.complete=false;
  for(const auto& path:report.paths)
   evidence.paths.push_back({{"term",id},{"nodes",native_ontology_dependencies::path_json(path.nodes)},{"status",path.status}});
 }
 const auto candidate_revision=draft_revision(db,key,fence);
 J inferences=J::array();
 if(std::any_of(delta.changes.begin(),delta.changes.end(),[](const J& item){
   return item.at("kind")=="rule"||item.at("kind")=="relationship";
  })){
  const J prospective={{"version",draft.at("version")},{"draft",draft.at("draft")},
                       {"draftRevision",candidate_revision},{"source",draft.at("source")},{"definition",candidate.terms}};
  inferences=native_ontology_impact_inferences::compare(db,scope,base,prospective,policy,revision,at,limit,evidence.complete);
 }
 return {{"tenant",scope.at("tenant")},{"catalog",scope.at("catalog")},{"revision",revision},{"at",at},
         {"base",{{"version",scope.at("version")},{"publicationRevision",base.at("publicationRevision")},{"source",base.at("source")}}},
         {"draft",{{"id",draft.at("draft")},{"version",draft.at("version")},{"source",draft.at("source")},{"revision",candidate_revision}}},
         {"stableIdConflicts",std::move(conflicts)},
         {"changes",std::move(delta.changes)},{"constraints",std::move(delta.checks)},{"migrations",std::move(delta.migrations)},
         {"facts",std::move(evidence.facts)},{"inferences",std::move(inferences)},
         {"dependencyPaths",std::move(evidence.paths)},{"complete",evidence.complete}};
}
}

