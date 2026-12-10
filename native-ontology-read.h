#pragma once
// Bounded ontology selections over one fenced recording and valid-time point.
namespace native_ontology_read {
using native_query::J;
using native_query::require;
using native_domain::Policy;
using native_domain::sec_name;

static bool lookup(const std::string& op){return op=="ontologyEntityRead";}
static J paths(const J& input,int depth,int& edges){
 require(input.is_array()&&input.size()<=64&&depth<=8,"Ontology selection depth or breadth limit");
 std::set<std::string> seen;
 J result=J::array();
 for(const auto& edge:input){
  require(++edges<=64&&edge.is_object()&&edge.size()==2,"Ontology selection edge limit");
  auto id=sec_name(edge.at("id"));
  require(seen.insert(id).second,"Duplicate ontology selection edge");
  result.push_back({{"id",id},{"paths",paths(edge.at("paths"),depth+1,edges)}});
 }
 return result;
}
static J lookup_body(const J& input){
 const bool pinned=input.contains("revision"),point=input.contains("at");
 require(input.size()==5+pinned+point,"Invalid ontology selection fields");
 const auto& roots=input.at("roots");
 require(roots.is_array()&&!roots.empty()&&roots.size()<=16,"Ontology selection root limit");
 J body={{"op",input.at("op")},{"tenant",sec_name(input.at("tenant"))},
         {"catalog",sec_name(input.at("catalog"))},{"version",sec_name(input.at("version"))},{"roots",J::array()}};
 int edges=0;
 for(const auto& root:roots){
  require(root.is_object()&&root.size()==3,"Invalid ontology root selection");
  body["roots"].push_back({{"classId",sec_name(root.at("classId"))},
                           {"key",native_ontology_assertions::endpoint_key(root.at("key"))},
                           {"paths",paths(root.at("paths"),0,edges)}});
 }
 if(pinned)body["revision"]=native_ontology_schema::revision(input.at("revision"));
 if(point)body["at"]=native_query::instant(input.at("at"));
 return body;
}
static bool allowed(const Policy& policy,const J& body){
 return native_ontology::allowed(policy,J{{"tenant",body.at("tenant")},{"op","ontologyGet"}});
}

class Selection {
 Db& db;
 const Policy& policy;
 J scope,adoption;
 std::map<std::string,J> relationships;
 I revision,at;
 bool historical;
 std::size_t visits=0;
public:
 Selection(Db& db,const Policy& policy,const J& body,I revision,I at,bool historical)
  :db(db),policy(policy),scope(native_ontology_assertions::version_key_body(body)),revision(revision),at(at),historical(historical){
  const auto id=native_ontology::version_key(scope);
  const auto publication=native_ontology::record(db,native_ontology::versions,id,revision);
  adoption=native_ontology::record(db,native_ontology_schema::adoptions,id,revision);
  require(!publication.is_null()&&!adoption.is_null(),"Ontology selection requires a published and adopted version");
  require(publication.at("publicationRevision")==adoption.at("publicationRevision"),"Ontology selection version mismatch");
  for(const auto& rel:publication.at("definition").at("relationships"))
   relationships.emplace(rel.at("id").get<std::string>(),rel);
 }
 J entity(const std::string& class_id,const std::string& key,const J& paths){
  require(++visits<=1024,"Ontology selection work limit");
  const auto table=adoption.at("classes").at(class_id).at("relation").get<std::string>();
  const auto stored=native_domain::facts(db,table,revision,at,double(at)+1,key);
  require(stored.size()<=1,"Ontology entity has overlapping facts");
  if(stored.empty())return nullptr;
  auto visible=policy.read(table,stored.front().value,historical);
  if(visible.is_null())return nullptr;
  J node={{"key",key},{"values",std::move(visible)},{"revision",revision},{"at",at},{"relationships",J::object()}};
  for(const auto& selected:paths){
   auto id=selected.at("id").get<std::string>();
   const auto& relation=relationships.at(id);
   require(relation.at("source")==class_id,"Ontology selection relationship does not belong to class");
   J descriptor=scope;
   descriptor["predicate"]=id;descriptor["entity"]=key;descriptor["direction"]="outgoing";
   auto recognized=native_ontology_assertions::read(db,descriptor,policy,revision,at,double(at)+1,historical);
   std::set<std::string> keys;
   for(const auto& edge:recognized.at("rows"))keys.insert(edge.at("values").at("object").get<std::string>());
   if(relation.value("maxTargets",0)==1)require(keys.size()<=1,"Ontology point cardinality violation");
   J targets=J::array();
   const auto target=relation.at("target").get<std::string>();
   for(const auto& child:keys){
    auto value=entity(target,child,selected.at("paths"));
    if(!value.is_null())targets.push_back(std::move(value));
   }
   node["relationships"][id]=std::move(targets);
  }
  return node;
 }
};

static J read(Db& db,const Policy& policy,const J& body,I fence,I time){
 const auto revision=body.value("revision",fence),at=body.value("at",time);
 require(revision<=fence&&at<TIME,"Ontology selection coordinates unavailable");
 Selection selection(db,policy,body,revision,at,body.contains("revision")||body.contains("at"));
 J roots=J::array();
 for(const auto& root:body.at("roots"))roots.push_back(selection.entity(root.at("classId"),root.at("key"),root.at("paths")));
 return {{"revision",revision},{"at",at},{"roots",std::move(roots)}};
}
}
