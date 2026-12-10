#pragma once
// Tenant catalog records use private temporal relations. Their names are
// outside the public relation grammar, so generic writes and scans cannot
// bypass this command handler. Existing snapshots carry their full history.
#include "raft-pipe-codec.h"
#include "native-ontology-interchange.h"

namespace native_ontology {
using native_query::J;
using native_query::count;
using native_query::require;
using native_domain::Policy;
using native_domain::sec_name;

constexpr int security_operation=6;
constexpr int max_parts=512;
constexpr int max_part_bytes=96;
constexpr int max_terms=512;
constexpr const char* drafts="@ontology/drafts";
constexpr const char* parts="@ontology/parts";
constexpr const char* versions="@ontology/versions";
constexpr const char* identities="@ontology/term-identities";
constexpr const char* rdf_identities="@ontology/term-iris";

static bool mutation(const std::string& op){
 return op=="ontologyDraft"||op=="ontologyPart"||op=="ontologyValidate"||
        op=="ontologyReview"||op=="ontologyPublish";
}
static bool lookup(const std::string& op){
 return op=="ontologyGet"||op=="ontologyDraftStatus"||op=="ontologyInterchangePreview"||op=="ontologyExport";
}
static std::string interchange_format(const J& value){
 const auto result=value.get<std::string>();
 require(result==native_ontology_interchange::jsonld_format||result==native_ontology_interchange::nquads_format,
         "Unsupported ontology interchange format");
 return result;
}
static std::string text(const J& value,std::size_t limit){
 require(value.is_string(),"Expected catalog text");
 auto result=value.get<std::string>();
 require(!result.empty()&&result.size()<=limit,"Invalid catalog text size");
 for(unsigned char c:result)require(c>=32&&c!=127,"Invalid catalog text");
 return result;
}
static J mutation_body(const J& input){
 const auto op=input.at("op").get<std::string>();
 const std::size_t extra=op=="ontologyDraft"?4+input.contains("format"):op=="ontologyPart"?2:0;
 require(input.size()==6+extra,"Invalid catalog command fields");
 J body={{"op",op},{"actor",sec_name(input.at("actor"))},{"ik",native_domain::client_key(input.at("ik"))},
         {"tenant",sec_name(input.at("tenant"))},{"draft",sec_name(input.at("draft"))}};
 if(op=="ontologyDraft"){
  body["catalog"]=sec_name(input.at("catalog"));
  body["version"]=sec_name(input.at("version"));
  body["parts"]=count(input.at("parts"),1,max_parts);
  body["source"]=text(input.at("source"),128);
  if(input.contains("format"))body["format"]=interchange_format(input.at("format"));
 }else if(op=="ontologyPart"){
  body["index"]=count(input.at("index"),0,max_parts-1);
  auto hex=text(input.at("hex"),2*max_part_bytes);
  require(hex.size()%2==0,"Invalid catalog part encoding");
  for(char c:hex)require(raft_pipe::nibble(c)>=0,"Invalid catalog part encoding");
  body["hex"]=std::move(hex);
 }
 return body;
}
static J lookup_body(const J& input){
 const auto op=input.at("op").get<std::string>();
 auto tenant=sec_name(input.at("tenant"));
 if(op=="ontologyDraftStatus"||op=="ontologyInterchangePreview"){
  require(input.size()==3,"Invalid catalog draft lookup");
  return {{"op",op},{"tenant",tenant},{"draft",sec_name(input.at("draft"))}};
 }
 const bool pinned=input.contains("revision");
 const bool exporting=op=="ontologyExport";
 require((op=="ontologyGet"||exporting)&&input.size()==4+pinned+exporting,"Invalid catalog version lookup");
 J body={{"op",op},{"tenant",tenant},{"catalog",sec_name(input.at("catalog"))},
         {"version",sec_name(input.at("version"))}};
 if(pinned){
  const auto& revision=input.at("revision");
  require(revision.is_number_integer()&&revision.get<double>()>=0&&revision.get<double>()<=SAFE,
          "Invalid catalog revision");
  body["revision"]=revision.get<I>();
 }
 if(exporting)body["format"]=interchange_format(input.at("format"));
 return body;
}
static bool allowed(const Policy& policy,const J& body){
 if(!policy.tenant_is(body.at("tenant").get<std::string>()))return false;
 if(policy.admin())return true;
 const auto& op=body.at("op");
 if(op=="ontologyReview")return policy.has_role("ontology-reviewer");
 if(op=="ontologyPublish")return policy.has_role("ontology-publisher");
 if((op=="ontologyGet"||op=="ontologyExport")&&policy.has_role("ontology-reader"))return true;
 if(lookup(op.get<std::string>()))
  return policy.has_role("ontology-author")||policy.has_role("ontology-reviewer")||policy.has_role("ontology-publisher");
 return policy.has_role("ontology-author");
}

static std::string key(const J& body,const char* id){
 return body.at("tenant").get<std::string>()+":"+body.at(id).get<std::string>();
}
static std::string version_key(const J& body){
 return key(body,"catalog")+":"+body.at("version").get<std::string>();
}
static J record(Db& db,const char* table,const std::string& id,I revision){
 Statement query(db.db,"SELECT value_json FROM temporal_versions WHERE relation=? AND entity_key=? "
  "AND tx_from<=? AND (tx_to IS NULL OR tx_to>?)");
 query.text(1,table);query.text(2,id);query.integer(3,revision);query.integer(4,revision);
 if(!query.row())return nullptr;
 auto result=J::parse(query.str(0));
 require(!query.row(),"Overlapping ontology records");
 return result;
}
static void store(Host& host,const char* table,const std::string& id,const J& value){
 host.change={table,id,value.dump(),-TIME,INF,true};
 require(state_replace(host.revision,-TIME,INF,1)==0,"Ontology record write failed");
}

static std::vector<std::string> definition_parts(Db& db,const std::string& draft,int expected,I revision,const char* relation=parts){
 std::vector<std::string> result(expected);
 const auto prefix=draft+":";
 Statement query(db.db,"SELECT value_json FROM temporal_versions WHERE relation=? AND entity_key>=? AND entity_key<? "
  "AND tx_from<=? AND (tx_to IS NULL OR tx_to>?) ORDER BY entity_key");
 query.text(1,relation);query.text(2,prefix);query.text(3,draft+";");
 query.integer(4,revision);query.integer(5,revision);
 while(query.row()){
  auto part=J::parse(query.str(0));
  auto& slot=result[count(part.at("index"),0,expected-1)];
  require(slot.empty(),"Overlapping ontology parts");
  slot=part.at("hex").get<std::string>();
 }
 return result;
}
static std::string assemble(const std::vector<std::string>& chunks){
 std::string result;
 for(const auto& hex:chunks){
  if(hex.empty())return {};
  require(hex.size()%2==0&&hex.size()<=2*max_part_bytes,"Invalid stored ontology part size");
  for(std::size_t i=0;i<hex.size();i+=2){
   auto a=raft_pipe::nibble(hex[i]),b=raft_pipe::nibble(hex[i+1]);
   require(a>=0&&b>=0,"Invalid stored ontology part encoding");
   result+=char(a*16+b);
  }
 }
 return result;
}
struct Definition {
 J terms;
 std::map<std::string,J> stable;
 J interchange;
 J shapes;
};
struct UnsupportedMinimumCardinality {};

static J rule_binding(const J& term,const std::map<std::string,J>& terms){
 require(term.is_object(),"Invalid rule");
 const auto kind=sec_name(term.at("kind"));
 J identity={{"kind","rule"},{"rule",kind}};
 const auto reference=[&](const char* field,const char* target)->const J&{
  const auto id=sec_name(term.at(field));
  auto found=terms.find(id);
  require(found!=terms.end()&&found->second.at("kind")==target,"Invalid ontology rule reference");
  identity[field]=id;
  return found->second;
 };
 if(kind=="subclass"||kind=="subproperty"){
  require(term.size()==4,"Invalid hierarchy rule fields");
  const char* type=kind=="subclass"?"class":"relationship";
  reference("child",type);
  reference("parent",type);
 }else if(kind=="inverse"){
  require(term.size()==4,"Invalid inverse rule fields");
  const auto& original=reference("relationship","relationship");
  const auto& inverse=reference("inverse","relationship");
  require(original.at("source")==inverse.at("target")&&original.at("target")==inverse.at("source"),
          "Inverse relationships must have reversed endpoint classes");
 }else if(kind=="symmetric"||kind=="transitive"){
  require(term.size()==3,"Invalid relationship rule fields");
  const auto& relation=reference("relationship","relationship");
  require(relation.at("source")==relation.at("target"),"Relationship rule requires one endpoint class");
 }else if(kind=="compose"){
  require(term.size()==5,"Invalid composition rule fields");
  const auto& left=reference("left","relationship");
  const auto& right=reference("right","relationship");
  const auto& output=reference("result","relationship");
  require(left.at("target")==right.at("source")&&left.at("source")==output.at("source")&&
          right.at("target")==output.at("target"),"Composition relationships must have compatible endpoint classes");
 }else{
  require(false,"Unsupported ontology rule kind");
 }
 return identity;
}

static Definition definition(const std::string& source){
 auto contents=native_query::parse(source);
 require(contents.is_object()&&contents.size()==4,"Invalid ontology definition fields");
 Definition result;
 const auto add=[&](const std::string& id,J identity){
  require(result.stable.size()<max_terms&&result.stable.emplace(id,std::move(identity)).second,
          "Duplicate or too many ontology terms");
 };
 const auto refers=[&](const std::string& id,const char* kind){
  auto found=result.stable.find(id);
  return found!=result.stable.end()&&found->second.at("kind")==kind;
 };
 const char* groups[]={"classes","properties","relationships","rules"};
 for(const auto* group:groups)require(contents.at(group).is_array(),"Expected ontology term list");
 for(const auto& term:contents.at("classes")){
  require(term.is_object()&&term.size()==2,"Invalid class fields");
  add(sec_name(term.at("id")),J{{"kind","class"}});
  text(term.at("name"),120);
 }
 const std::set<std::string> property_types={"string","integer","boolean","number","bigint","decimal","bytes",
                                            "date","time","instant","zone"};
 for(const auto& term:contents.at("properties")){
  require(term.is_object()&&term.size()==4+term.contains("required")+term.contains("unique"),"Invalid property fields");
  if(term.contains("required"))require(term.at("required").is_boolean(),"Invalid property constraint");
  if(term.contains("unique"))require(term.at("unique").is_boolean(),"Invalid property constraint");
  auto owner=sec_name(term.at("class"));
  auto type=sec_name(term.at("type"));
  require(refers(owner,"class")&&property_types.count(type),"Invalid property class or type");
  add(sec_name(term.at("id")),J{{"kind","property"},{"class",owner},{"type",type}});
  text(term.at("name"),120);
 }
 for(const auto& term:contents.at("relationships")){
  if(term.contains("minTargets"))throw UnsupportedMinimumCardinality{};
  require(term.is_object()&&term.size()==4+term.contains("maxTargets"),"Invalid relationship fields");
  auto from=sec_name(term.at("source")),to=sec_name(term.at("target"));
  require(refers(from,"class")&&refers(to,"class"),"Invalid relationship endpoints");
  J identity={{"kind","relationship"},{"source",from},{"target",to}};
  if(term.contains("maxTargets"))identity["maxTargets"]=count(term.at("maxTargets"),1,64);
  add(sec_name(term.at("id")),std::move(identity));
  text(term.at("name"),120);
 }
 for(const auto& term:contents.at("rules")){
  add(sec_name(term.at("id")),rule_binding(term,result.stable));
 }
 for(const auto* group:groups){
  auto& terms=contents.at(group);
  std::sort(terms.begin(),terms.end(),[](const J& a,const J& b){return a.at("id")<b.at("id");});
 }
 result.terms=std::move(contents);
 return result;
}

static Definition draft_definition(const std::string& source,const J& draft){
 if(!draft.contains("format"))return definition(source);
 auto dataset=native_ontology_interchange::parse(source,draft.at("format").get<std::string>());
 auto model=native_ontology_interchange::compile(dataset);
 auto result=definition(model.definition.dump());
 result.interchange={{"dataset",native_ontology_interchange::expanded_jsonld(dataset)},
                     {"identifiers",std::move(model.identifiers)}};
 result.shapes=std::move(model.shapes);
 return result;
}

static bool collect_rdf_identities(Db& db,const J& draft,const Definition& catalog,I revision,
                                   std::vector<std::pair<std::string,J>>& updates){
 if(catalog.interchange.is_null())return true;
 const auto prefix=key(draft,"catalog")+":";
 const auto& ids=catalog.interchange.at("identifiers");
 for(auto item=ids.begin();item!=ids.end();++item){
  const auto identifier=item.value().get<std::string>();
  const J binding={{"id",item.key()},{"iri",identifier}};
  for(const auto& index:{prefix+"id:"+item.key(),prefix+"iri:"+identifier}){
   auto prior=record(db,rdf_identities,index,revision);
   if(prior.is_null())updates.emplace_back(index,binding);
   else if(prior!=binding)return false;
  }
 }
 return true;
}

static int reject(Host& host,const char* outcome){
 host.outcome=outcome;
 return 1;
}
static int execute(Host& host){
 const auto& body=host.body;
 const auto actor=body.at("actor").get<std::string>();
 Policy policy(host.db,host.previous,host.at,actor);
 if(!allowed(policy,body))return reject(host,"rejected: authorization denied");
 const auto& op=body.at("op");
 const auto id=key(body,"draft");
 auto draft=record(host.db,drafts,id,host.previous);
 if(op=="ontologyDraft"){
  J candidate={{"tenant",body.at("tenant")},{"draft",body.at("draft")},{"catalog",body.at("catalog")},
               {"version",body.at("version")},{"parts",body.at("parts")},{"source",body.at("source")}};
  if(body.contains("format"))candidate["format"]=body.at("format");
  if(!draft.is_null()){
   if(draft.value("format","")!=candidate.value("format",""))return reject(host,"rejected: ontology catalog conflict");
   for(auto item=candidate.begin();item!=candidate.end();++item)
    if(draft.at(item.key())!=item.value())return reject(host,"rejected: ontology catalog conflict");
   return 0;
  }
  candidate["author"]=actor;
  store(host,drafts,id,candidate);
  return 0;
 }
 if(draft.is_null())return reject(host,"rejected: ontology catalog conflict");
 const auto size=count(draft.at("parts"),1,max_parts);
 if(op=="ontologyPart"){
  const auto index=body.at("index").get<int>();
  if(index>=size)return reject(host,"rejected: ontology catalog conflict");
  const auto part_id=id+":"+std::to_string(index);
  const auto existing=record(host.db,parts,part_id,host.previous);
  if(!existing.is_null())
   return existing.at("hex")==body.at("hex")?0:reject(host,"rejected: ontology catalog conflict");
  if(draft.contains("validatedAt"))return reject(host,"rejected: ontology catalog conflict");
  store(host,parts,part_id,J{{"index",index},{"hex",body.at("hex")}});
  return 0;
 }
 if(op=="ontologyReview"){
  if(!draft.contains("validatedAt"))return reject(host,"rejected: ontology draft not validated");
  if(draft.contains("reviewedAt"))return 0;
  draft["reviewer"]=actor;
  draft["reviewedAt"]=host.revision;
  store(host,drafts,id,draft);
  return 0;
 }
 if(op=="ontologyPublish"&&!draft.contains("reviewedAt"))return reject(host,"rejected: ontology draft not reviewed");
 auto source=assemble(definition_parts(host.db,id,size,host.previous));
 if(source.empty())return reject(host,"rejected: incomplete ontology draft");
 Definition catalog;
 try{catalog=draft_definition(source,draft);}
 catch(const UnsupportedMinimumCardinality&){return reject(host,"rejected: minimum relationship cardinality unsupported");}
 catch(const std::exception&){return reject(host,"rejected: invalid ontology definition");}
 const auto prefix=key(draft,"catalog")+":";
 std::vector<std::pair<std::string,J>> new_terms,new_rdf_ids;
 for(const auto& [term,identity]:catalog.stable){
  const auto term_id=prefix+term;
  const auto prior=record(host.db,identities,term_id,host.previous);
  if(prior.is_null())new_terms.emplace_back(term_id,identity);
  else if(prior!=identity)return reject(host,"rejected: ontology catalog conflict");
 }
 if(!collect_rdf_identities(host.db,draft,catalog,host.previous,new_rdf_ids))
  return reject(host,"rejected: ontology catalog conflict");
 if(op=="ontologyValidate"){
  if(draft.contains("validatedAt"))return 0;
  draft["validator"]=actor;
  draft["validatedAt"]=host.revision;
  store(host,drafts,id,draft);
  return 0;
 }
 const auto published_id=version_key(draft);
 const auto published=record(host.db,versions,published_id,host.previous);
 if(!published.is_null()){
  if(published.at("source")!=draft.at("source")||published.at("definition")!=catalog.terms||
     published.value("interchange",J(nullptr))!=catalog.interchange||published.value("shapes",J(nullptr))!=catalog.shapes)
   return reject(host,"rejected: ontology catalog conflict");
  return 0;
 }
 for(const auto& [term,identity]:new_terms)store(host,identities,term,identity);
 for(const auto& [term,identity]:new_rdf_ids)store(host,rdf_identities,term,identity);
 J version={{"tenant",draft.at("tenant")},{"catalog",draft.at("catalog")},
       {"version",draft.at("version")},{"source",draft.at("source")},{"author",draft.at("author")},
       {"reviewer",draft.at("reviewer")},{"publisher",actor},{"publicationRevision",host.revision},
       {"definition",std::move(catalog.terms)}};
 if(!catalog.interchange.is_null()){
  version["interchange"]=std::move(catalog.interchange);
  version["shapes"]=std::move(catalog.shapes);
 }
 store(host,versions,published_id,version);
 native_ontology_dependencies::catalog_published(host,version);
 return 0;
}
static J read(Db& db,const J& body,I revision){
 const auto& op=body.at("op");
 if(op=="ontologyGet")
  return record(db,versions,version_key(body),revision);
 if(op=="ontologyExport"){
  auto published=record(db,versions,version_key(body),revision);
  if(!published.contains("interchange"))return nullptr;
  const auto& dataset=published.at("interchange").at("dataset");
  const auto& format=body.at("format");
  J document=dataset;
  if(format==native_ontology_interchange::nquads_format){
   auto quads=native_ontology_interchange::expanded_jsonld(dataset.dump());
   document=native_ontology_interchange::print_nquads(quads);
  }
  return {{"tenant",body.at("tenant")},{"catalog",body.at("catalog")},{"version",body.at("version")},
          {"publicationRevision",published.at("publicationRevision")},{"format",format},{"document",std::move(document)}};
 }
 const auto id=key(body,"draft");
 auto draft=record(db,drafts,id,revision);
 if(draft.is_null())return draft;
 const auto chunks=definition_parts(db,id,count(draft.at("parts"),1,max_parts),revision);
 draft["partsReceived"]=std::count_if(chunks.begin(),chunks.end(),[](const std::string& s){return !s.empty();});
 if(op=="ontologyInterchangePreview"){
  require(draft.contains("format"),"Expected an RDF interchange draft");
  const auto source=assemble(chunks);
  if(source.empty())return {{"supported",nullptr},{"diagnostic","RDF draft is incomplete"}};
  try{
   const auto catalog=draft_definition(source,draft);
   std::vector<std::pair<std::string,J>> new_rdf_ids;
   if(!collect_rdf_identities(db,draft,catalog,revision,new_rdf_ids))
    return {{"supported",false},{"diagnostic","RDF stable ID or IRI conflicts with the published catalog"}};
   return {{"supported",true},{"definition",catalog.terms},{"identifiers",catalog.interchange.at("identifiers")},
           {"shapes",catalog.shapes}};
  }catch(const std::exception& error){
   return {{"supported",false},{"diagnostic",error.what()}};
  }
 }
 if(draft.contains("validatedAt")){
  const auto catalog=draft_definition(assemble(chunks),draft);
  draft["definition"]=catalog.terms;
  if(!catalog.interchange.is_null()){
   draft["identifiers"]=catalog.interchange.at("identifiers");
   draft["shapes"]=catalog.shapes;
  }
 }
 return draft;
}
static I publication_revision(Db& db,const J& body,I revision){
 const auto draft=record(db,drafts,key(body,"draft"),revision);
 const auto published=record(db,versions,version_key(draft),revision);
 return published.at("publicationRevision").get<I>();
}
}
