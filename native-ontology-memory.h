#pragma once

namespace native_ontology_memory {
using native_query::J;
using native_query::require;
using native_domain::Policy;
using native_domain::sec_name;

constexpr int security_operation=12;
constexpr const char* notes="@ontology/notes";
constexpr const char* proposals="@ontology/note-proposals";
constexpr const char* note_policy="OntologyMemoryNote";
constexpr const char* proposal_policy="OntologyMemoryProposal";
constexpr const char* review_policy="OntologyMemoryReview";
constexpr const char* conflict="rejected: ontology memory conflict";
constexpr const char* denied="rejected: authorization denied";

static bool mutation(const std::string& op){
 return op=="ontologyNoteAppend"||op=="ontologyNotePropose"||op=="ontologyNoteReview";
}
static bool lookup(const std::string& op){
 return op=="ontologyNoteGet"||op=="ontologyNoteHistory"||op=="ontologyNoteProposalGet"||op=="ontologyRecall";
}
static J scope(const J& input){return native_ontology_assertions::version_key_body(input);}
static std::string storage_key(const J& body,const char* field){
 return native_ontology::version_key(body)+":"+body.at(field).get<std::string>();
}
static J evidence_coordinates(const J& input){
 if(input.is_null())return nullptr;
 require(input.is_object()&&input.size()==3,"Invalid note evidence coordinates");
 const auto revision=native_ontology_schema::revision(input.at("revision"));
 require(revision>0,"A note citation requires a committed evidence revision");
 return {{"assertion",sec_name(input.at("assertion"))},{"revision",revision},
         {"at",native_query::instant(input.at("at"))}};
}
static J mutation_body(const J& input){
 auto body=scope(input);
 const auto op=input.at("op").get<std::string>();
 body["op"]=op;
 body["actor"]=sec_name(input.at("actor"));
 body["ik"]=native_domain::client_key(input.at("ik"));
 if(op=="ontologyNoteReview"){
  require(input.size()==9,"Invalid memory review fields");
  body["proposal"]=sec_name(input.at("proposal"));
  const auto& decision=input.at("decision");
  require(decision=="approve"||decision=="reject","Invalid proposal decision");
  body["decision"]=decision;
  return body;
 }
 const bool proposing=op=="ontologyNotePropose",ended=input.contains("to");
 const bool has_evidence=input.contains("evidence");
 require(input.size()==11+ended+has_evidence+(proposing?2:0),"Invalid memory command fields");
 body["note"]=sec_name(input.at("note"));
 body["text"]=native_ontology::text(input.at("text"),160);
 body["source"]=native_ontology::text(input.at("source"),96);
 if(has_evidence)body["evidence"]=evidence_coordinates(input.at("evidence"));
 body["from"]=native_query::instant(input.at("from"));
 if(ended&&input.at("to")!=nullptr){
  body["to"]=native_query::instant(input.at("to"));
  require(body.at("from")<body.at("to"),"Invalid note interval");
 }
 if(proposing){
  body["proposal"]=sec_name(input.at("proposal"));
  auto expected=native_ontology_schema::revision(input.at("expected"));
  require(expected>0,"A proposal requires a prior note revision");
  body["expected"]=expected;
 }
 return body;
}
static J lookup_body(const J& input){
 auto body=scope(input);
 const auto op=input.at("op").get<std::string>();
 const bool pinned=input.contains("revision"),timed=input.contains("at");
 body["op"]=op;
 if(pinned)body["revision"]=native_ontology_schema::revision(input.at("revision"));
 if(timed)body["at"]=native_query::instant(input.at("at"));
 if(op=="ontologyNoteHistory"){
  const bool ended=input.contains("to"),limited=input.contains("limit");
  require(input.size()==6+pinned+ended+limited&&!timed,"Invalid note history fields");
  body["note"]=sec_name(input.at("note"));
  body["from"]=native_query::instant(input.at("from"));
  body["to"]=ended&&!input.at("to").is_null()?J(native_query::instant(input.at("to"))):J();
  require(body.at("to").is_null()||body.at("from")<body.at("to"),"Invalid note history interval");
  body["limit"]=native_query::count(input.value("limit",J(64)),1,128);
  return body;
 }
 if(op=="ontologyRecall"){
  require(input.size()==7+pinned+timed,"Invalid ontology recall fields");
  body["classId"]=sec_name(input.at("classId"));
  body["key"]=native_ontology_assertions::endpoint_key(input.at("key"));
  body["evidencePredicate"]=sec_name(input.at("evidencePredicate"));
  return body;
 }
 const bool proposal=op=="ontologyNoteProposalGet";
 require(input.size()==5+pinned+timed&&!(proposal&&timed),"Invalid memory lookup fields");
 const char* key=proposal?"proposal":"note";
 body[key]=sec_name(input.at(key));
 return body;
}
static J note_value(const J& body,const std::string& actor,I revision){
 auto record=scope(body);
 for(const char* field:{"note","text","source"})record[field]=body.at(field);
 record["recordedBy"]=actor;
 record["recordingRevision"]=revision;
 if(body.contains("evidence")&&!body.at("evidence").is_null())record["evidence"]=body.at("evidence");
 return record;
}
static J draft_value(const J& body,I revision){
 auto record=scope(body);
 for(const char* field:{"note","proposal","text","source","expected","from"})record[field]=body.at(field);
 record["to"]=body.value("to",J(nullptr));
 record["proposedBy"]=body.at("actor");
 record["proposalRevision"]=revision;
 record["state"]="pending";
 if(body.contains("evidence"))record["evidence"]=body.at("evidence");
 return record;
}
static bool allowed(const Policy& policy,const J& body,I revision){
 if(!policy.tenant_is(body.at("tenant").get<std::string>()))return false;
 const auto& op=body.at("op");
 if(op=="ontologyNoteAppend")return policy.write(note_policy,note_value(body,body.at("actor").get<std::string>(),revision));
 if(op=="ontologyNotePropose")return policy.write(proposal_policy,draft_value(body,revision));
 auto review=scope(body);
 review["proposal"]=body.at("proposal");
 review["decision"]=body.at("decision");
 return policy.write(review_policy,review);
}
static double valid_end(const J& body){
 return body.contains("to")&&body.at("to")!=nullptr?double(body.at("to").get<I>()):INF;
}
static bool covers_version(const native_domain::Facts& prior,I from,double to,I expected){
 return prior.size()==1&&prior.front().from<=double(from)&&prior.front().to>=to&&
        prior.front().value.at("recordingRevision")==expected;
}
static int save_note(Host& host,const J& value,const std::string& key,I from,double to){
 host.change={notes,key,value.dump(),from,to,true};
 return state_replace(host.revision,from,to,1);
}
static bool catalog_read_allowed(const Policy& policy,const J& body){
 return native_ontology_schema::allowed(policy,{{"tenant",body.at("tenant")},{"op","ontologySchemaGet"}});
}
static J cited_assertion(Db& db,const J& note,const J& link,const Policy& policy,I fence){
 using namespace native_ontology_assertions;
 const auto revision=link.at("revision").get<I>();
 const auto at=link.at("at").get<I>();
 const auto to=double(at)+1;
 if(revision>fence||!catalog_read_allowed(policy,note))return nullptr;
 const auto key=native_ontology::key(note,"catalog")+":"+link.at("assertion").get<std::string>();
 const auto rows=native_domain::facts(db,assertions,revision,at,to,key);
 if(rows.empty())return nullptr;
 require(rows.size()==1,"Overlapping cited assertion versions");
 const auto& stored=rows.front().value;
 const auto& value=stored.at("value");
 if(value.at("asserted")!=true||value.at("version")!=note.at("version")||
    value.at("tenant")!=note.at("tenant"))return nullptr;
 auto visible=visible_assertion(policy,value,true);
 if(visible.is_null())return nullptr;
 std::size_t work=0;
 for(const char* role:{"subject","object"}){
  const auto relation=stored.at(std::string(role)+"Relation").get<std::string>();
  const auto spans=endpoint_spans(db,value,relation,role,revision,at,to,&policy,true,work);
  if(!covers(spans,at,to))return nullptr;
 }
 return {{"revision",revision},{"at",at},{"assertion",std::move(visible)}};
}
static bool evidence_allowed(Host& host,const J& note,const Policy& policy){
 const auto item=note.find("evidence");
 return item==note.end()||item->is_null()||!cited_assertion(host.db,note,*item,policy,host.previous).is_null();
}
static J visible_note(Db& db,const J& stored,const char* table,const Policy& policy,I revision,bool historical){
 auto visible=policy.read(table,stored,historical);
 if(!visible.contains("evidence")||visible.at("evidence").is_null())return visible;
 auto evidence=cited_assertion(db,stored,visible.at("evidence"),policy,revision);
 if(evidence.is_null())visible.erase("evidence");
 else visible["evidence"]=std::move(evidence);
 return visible.empty()?J(nullptr):visible;
}
static J note_history(Db& db,const J& body,const Policy& policy,I revision){
 const auto from=body.at("from").get<I>();
 const auto to=valid_end(body);
 const auto limit=body.at("limit").get<std::size_t>();
 Statement query(db.db,"SELECT valid_from,valid_to,value_json FROM temporal_versions "
  "WHERE relation=? AND entity_key=? AND tx_from<=? AND (tx_to IS NULL OR tx_to>?) "
  "AND (valid_to IS NULL OR valid_to>?) AND (? IS NULL OR valid_from<?) ORDER BY valid_from,version_id");
 query.text(1,notes);query.text(2,storage_key(body,"note"));query.integer(3,revision);query.integer(4,revision);
 query.integer(5,from);query.end(6,to);query.end(7,to);
 J rows=J::array(),next_from=nullptr;
 std::size_t scanned=0;
 while(query.row()){
  require(++scanned<=20000,"Note history scan limit");
  auto visible=visible_note(db,J::parse(query.str(2)),note_policy,policy,revision,true);
  if(visible.is_null())continue;
  if(rows.size()==limit){
   next_from=rows.back().at("validTo");
   require(!next_from.is_null(),"Overlapping note history intervals");
   break;
  }
  const auto start=std::max(from,query.number(0));
  const auto end=query.null(1)?to:std::min(to,double(query.number(1)));
  rows.push_back({{"validFrom",start},{"validTo",end==INF?J():J(static_cast<I>(end))},
                  {"note",std::move(visible)}});
 }
 auto result=scope(body);
 result["note"]=body.at("note");
 result["revision"]=revision;
 result["from"]=from;
 result["to"]=body.at("to");
 result["rows"]=std::move(rows);
 result["nextFrom"]=next_from;
 return result;
}
static int execute(Host& host){
 const auto& body=host.body;
 const auto op=body.at("op").get<std::string>();
 const auto actor=body.at("actor").get<std::string>();
 Policy policy(host.db,host.previous,host.at,actor);
 if(!allowed(policy,body,host.revision))return native_ontology::reject(host,denied);
 if(native_ontology::record(host.db,native_ontology::versions,native_ontology::version_key(body),host.previous).is_null())
  return native_ontology::reject(host,conflict);
 if(op=="ontologyNoteAppend"){
  const auto key=storage_key(body,"note");
  if(!native_domain::facts(host.db,notes,host.previous,-TIME,INF,key).empty())return native_ontology::reject(host,conflict);
  if(!evidence_allowed(host,body,policy))return native_ontology::reject(host,denied);
  return save_note(host,note_value(body,actor,host.revision),key,body.at("from").get<I>(),valid_end(body));
 }
 const auto proposal_key=storage_key(body,"proposal");
 auto proposal=native_ontology::record(host.db,proposals,proposal_key,host.previous);
 const bool proposing=op=="ontologyNotePropose";
 const bool approving=!proposing&&body.at("decision")=="approve";
 if(proposing?!proposal.is_null():proposal.is_null()||proposal.at("state")!="pending")
  return native_ontology::reject(host,conflict);
 if(!proposing){
  const auto visible=policy.read(proposal_policy,proposal,false);
  if(visible.is_null()||(approving&&proposal.contains("evidence")&&!visible.contains("evidence")))
   return native_ontology::reject(host,denied);
 }
 if(proposing)proposal=draft_value(body,host.revision);
 const auto key=storage_key(proposal,"note");
 const auto from=proposal.at("from").get<I>(),expected=proposal.at("expected").get<I>();
 const auto to=valid_end(proposal);
 const auto prior=native_domain::facts(host.db,notes,host.previous,from,to,key);
 if(proposing||approving){
  if(prior.empty()||policy.read(note_policy,prior.front().value,false).is_null())
   return native_ontology::reject(host,denied);
  if(!covers_version(prior,from,to,expected))return native_ontology::reject(host,conflict);
  if(proposing&&!proposal.contains("evidence")&&prior.front().value.contains("evidence")){
   proposal["evidence"]=prior.front().value.at("evidence");
   if(!policy.write(proposal_policy,proposal))return native_ontology::reject(host,denied);
  }
  if(!evidence_allowed(host,proposal,policy))return native_ontology::reject(host,denied);
 }
 if(approving){
  auto value=note_value(proposal,actor,host.revision);
  value["proposedBy"]=proposal.at("proposedBy");
  if(!policy.write(note_policy,prior.front().value)||!policy.write(note_policy,value))
   return native_ontology::reject(host,denied);
  if(save_note(host,value,key,from,to)!=0)return -1;
 }
 if(!proposing){
  proposal["state"]=approving?"committed":"rejected";
  proposal["reviewedBy"]=actor;
  proposal["reviewRevision"]=host.revision;
 }
 native_ontology::store(host,proposals,proposal_key,proposal);
 return 0;
}
static bool can_read(const Policy& policy,const J& body){
 if(body.at("op")!="ontologyRecall")return policy.tenant_is(body.at("tenant").get<std::string>());
 return catalog_read_allowed(policy,body);
}
static J recall(Db& db,const J& body,const Policy& policy,I revision,I at,bool historical){
 const auto scope_key=native_ontology::version_key(body);
 const auto schema=native_ontology::record(db,native_ontology_schema::adoptions,scope_key,revision);
 if(schema.is_null())return nullptr;
 const auto& class_id=body.at("classId").get_ref<const std::string&>();
 const auto& predicate=body.at("evidencePredicate");
 const auto& classes=schema.at("classes");
 if(!classes.contains(class_id))return nullptr;
 const auto& relationships=schema.at("relationships");
 const auto edge=std::find_if(relationships.begin(),relationships.end(),[&](const J& item){
  return item.at("id")==predicate&&item.at("source")==class_id;
 });
 if(edge==relationships.end())return nullptr;
 const auto& binding=classes.at(class_id);
 const auto table=binding.at("relation").get<std::string>();
 const J plan={{"op","scan"},{"table",table},{"key",body.at("key")}};
 const auto to=double(at)+1;
 const auto selected=native_query::query(db,revision,at,to,true,plan.dump(),
  [&](const std::string& relation,const J& row){return policy.read(relation,row,historical);});
 auto result=scope(body);
 for(const char* field:{"classId","key"})result[field]=body.at(field);
 result["revision"]=revision;
 result["mode"]=selected.at("mode");
 result["kind"]="asserted";
 result["facts"]=J::array();
 result["assertions"]=J::array();
 for(const auto& row:selected.at("rows")){
  const auto& visible=row.at("values");
  J properties=J::object();
  for(const auto& prop:binding.at("properties")){
   const auto& field=prop.at("field").get_ref<const std::string&>();
   if(visible.contains(field))properties[prop.at("id").get<std::string>()]=visible.at(field);
  }
  result["facts"].push_back({{"validFrom",row.at("validFrom")},{"validTo",row.at("validTo")},
                             {"properties",std::move(properties)}});
 }
 if(!result.at("facts").empty()){
  auto descriptor=scope(body);
  descriptor["predicate"]=predicate;
  descriptor["entity"]=body.at("key");
  descriptor["direction"]="outgoing";
  // Evidence was read at an explicit history pin by the original MCP tool.
  result["assertions"]=native_ontology_assertions::read(db,descriptor,policy,revision,at,to,true).at("rows");
 }
 return result;
}
static J read(Db& db,const J& body,const Policy& policy,I revision,I at){
 require(policy.tenant_is(body.at("tenant").get<std::string>()),"Ontology memory lookup denied");
 const bool historical=body.contains("revision")||body.contains("at");
 if(body.at("op")=="ontologyRecall")return recall(db,body,policy,revision,at,historical);
 if(body.at("op")=="ontologyNoteHistory")return note_history(db,body,policy,revision);
 if(body.at("op")=="ontologyNoteProposalGet"){
  auto proposal=native_ontology::record(db,proposals,storage_key(body,"proposal"),revision);
  return proposal.is_null()?J(nullptr):visible_note(db,proposal,proposal_policy,policy,revision,historical);
 }
 const auto rows=native_domain::facts(db,notes,revision,at,double(at)+1,storage_key(body,"note"));
 if(rows.empty())return nullptr;
 require(rows.size()==1,"Overlapping note versions");
 return visible_note(db,rows.front().value,note_policy,policy,revision,historical);
}
static J receipt(Db& db,const J& body,const std::string& actor){
 Statement query(db.db,"SELECT request_id,log_index FROM local_receipts "
  "WHERE json_extract(command,'$.actor')=? AND json_extract(command,'$.ik')=? ORDER BY log_index LIMIT 1");
 query.text(1,actor);query.text(2,body.at("ik").get<std::string>());
 require(query.row(),"Missing ontology memory receipt");
 const auto& op=body.at("op");
 return {{"requestId",query.number(0)},{"revision",query.number(1)},{"outcome","applied"},
         {"state",op=="ontologyNoteAppend"?"committed":op=="ontologyNotePropose"?"pending":
          body.at("decision")=="approve"?"committed":"rejected"}};
}
}
