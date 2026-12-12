#pragma once

namespace native_ontology_assertion_import {
using native_query::J;
using native_query::require;
using native_domain::Policy;
using native_domain::sec_name;
using native_ontology_graph_write::Reject;
using native_ontology_interchange::Dataset;
using native_ontology_interchange::ModelGraph;
using native_ontology_interchange::iri;

constexpr int security_operation=14;
constexpr const char* draft_op="ontologyAssertionImportDraft";
constexpr const char* part_op="ontologyAssertionImportPart";
constexpr const char* apply_op="ontologyAssertionImportApply";
constexpr const char* wire_part="oaiPart";
constexpr const char* drafts="@ontology/assertion-imports";
constexpr const char* parts="@ontology/assertion-import-parts";
constexpr const char* policy_table="OntologyAssertionImport";
constexpr const char* vocab="urn:raftdb:vocab:";
constexpr const char* denied="rejected: authorization denied";
constexpr const char* conflict="rejected: assertion import conflict";
constexpr const char* invalid="rejected: invalid RDF assertion dataset";
constexpr std::size_t slice_limit=32;

static bool mutation(const std::string& op){
 return op==draft_op||op==part_op||op==apply_op;
}

static J mutation_body(const J& input){
 using namespace native_ontology;
 auto op=input.at("op").get<std::string>();
 if(op==wire_part)op=part_op;
 const bool scoped=op!=draft_op&&input.contains("catalog")&&input.contains("version");
 const auto compact_size=op==draft_op?11u:op==part_op?8u:6u;
 const auto scoped_size=op==part_op?10u:8u;
 require(mutation(op)&&(input.size()==compact_size||(scoped&&input.size()==scoped_size)),
         "Invalid assertion import command fields");
 require(input.contains("catalog")==input.contains("version"),"Incomplete assertion import scope");
 J body={{"op",op},{"tenant",sec_name(input.at("tenant"))},{"draft",sec_name(input.at("draft"))},
         {"actor",sec_name(input.at("actor"))},{"ik",native_domain::client_key(input.at("ik"))}};
 if(op==draft_op||scoped){
  body["catalog"]=sec_name(input.at("catalog"));
  body["version"]=sec_name(input.at("version"));
 }
 if(op==draft_op){
  body["format"]=interchange_format(input.at("format"));
  body["parts"]=native_query::count(input.at("parts"),1,max_parts);
  body["base"]=native_ontology_graph_write::revision_operand(input.at("base"));
 }else if(op==part_op){
  body["index"]=native_query::count(input.at("index"),0,max_parts-1);
  const auto hex=text(input.at("hex"),2*max_part_bytes);
  require(hex.size()%2==0,"Invalid assertion import part encoding");
  for(char digit:hex)require(raft_pipe::nibble(digit)>=0,"Invalid assertion import part encoding");
  body["hex"]=hex;
 }
 return body;
}

static bool allowed(const Policy& policy,const J& body,const J& draft){
 if(!policy.tenant_is(body.at("tenant").get<std::string>())||(!policy.admin()&&!policy.has_role("ontology-importer")))
  return false;
 if(body.at("op")==draft_op){
  if(!draft.is_null()&&draft.at("owner")!=body.at("actor"))return false;
 }else{
  if(draft.is_null()||draft.at("owner")!=body.at("actor"))return false;
  if(body.contains("catalog")&&(body.at("catalog")!=draft.at("catalog")||
                                 body.at("version")!=draft.at("version")))return false;
 }
 const auto& scope=body.at("op")==draft_op?body:body.contains("catalog")?body:draft;
 return !scope.is_null()&&policy.write(policy_table,{{"tenant",scope.at("tenant")},{"draft",scope.at("draft")},
                            {"catalog",scope.at("catalog")},{"version",scope.at("version")}});
}

static bool allowed(Db& db,I revision,const Policy& policy,const J& body){
 return allowed(policy,body,native_ontology::record(db,drafts,native_ontology::key(body,"draft"),revision));
}

static Dataset parse_dataset(const std::string& source,const std::string& format){
 using namespace native_ontology_interchange;
 if(format!=jsonld_format)return parse(source,format);
 std::vector<std::set<std::string>> objects;
 const auto strict=[&](int,J::parse_event_t event,J& parsed){
  if(event==J::parse_event_t::object_start)objects.emplace_back();
  else if(event==J::parse_event_t::object_end)objects.pop_back();
  else if(event==J::parse_event_t::key)
   require(objects.back().insert(parsed.get<std::string>()).second,"Duplicate JSON-LD member");
  return true;
 };
 Dataset dataset;
 expanded_nodes(dataset,J::parse(source,strict),"");
 require(!dataset.empty(),"Empty RDF assertion dataset");
 return dataset;
}

static const std::string& literal(const native_ontology_interchange::Quad* term,const char* type){
 require(term&&term->literal&&term->language.empty()&&term->datatype==iri(native_ontology_interchange::xsd,type),
         "Invalid RDF assertion literal type");
 return term->object;
}

static I integer(const native_ontology_interchange::Quad* term,I low,I high){
 const auto& text=literal(term,"integer");
 I value=0;
 const auto [end,error]=std::from_chars(text.data(),text.data()+text.size(),value);
 require(error==std::errc{}&&end==text.data()+text.size()&&std::to_string(value)==text&&value>=low&&value<=high,
         "Invalid RDF assertion integer");
 return value;
}

static bool boolean(const native_ontology_interchange::Quad* term){
 const auto& value=literal(term,"boolean");
 require(value=="true"||value=="false","Invalid RDF assertion boolean");
 return value=="true";
}

struct Slice {
 J edge,provenance;
 I from;
 double to;
};
struct Batch {
 std::string graph;
 I source_revision;
 std::vector<Slice> slices;
};

static Batch decode(const std::string& source,const J& draft){
 using namespace native_ontology_interchange;
 const auto scope=native_ontology_assertions::version_key_body(draft);
 const auto name="urn:raftdb:assertions:"+native_ontology::version_key(scope);
 const auto dataset=parse_dataset(source,draft.at("format").get<std::string>());
 for(const auto& term:dataset)require(term.graph==name,"RDF assertion graph does not match the import scope");
 ModelGraph graph(dataset);
 std::string root;
 for(const auto& subject:graph.subjects())if(graph.declaration(subject,iri(vocab,"AssertionExport"))){
  require(root.empty()&&subject.compare(0,2,"_:")==0,"Expected one local RDF assertion export node");
  root=subject;
 }
 require(!root.empty(),"Missing RDF assertion export node");
 const auto get=[&](const std::string& node,const char* field){return graph.one(node,iri(vocab,field),true);};
 const auto string=[&](const std::string& node,const char* field)->const std::string&{return literal(get(node,field),"string");};
 for(const char* field:{"tenant","catalog","version"})require(string(root,field)==scope.at(field),"RDF assertion scope mismatch");
 const auto predicate=sec_name(string(root,"predicate"));
 const auto entity=native_ontology_assertions::endpoint_key(string(root,"entity"));
 const auto direction=string(root,"direction");
 require(direction=="outgoing"||direction=="incoming","Invalid RDF assertion traversal direction");
 const I revision=integer(get(root,"revision"),1,SAFE);
 const I start=integer(get(root,"validFromMillis"),-TIME,TIME);
 const auto* last=graph.one(root,iri(vocab,"validToMillis"));
 const double end=last?double(integer(last,-TIME,TIME+1)):INF;
 require(start<end,"Invalid RDF assertion export interval");
 const auto include_retracted=boolean(get(root,"includeRetracted"));
 const auto members=graph.values(root,iri(vocab,"slice"));
 require(!members.empty()&&members.size()<=slice_limit,"RDF assertion import slice count outside profile");
 Batch batch{name,revision,{}};
 for(const auto* member:members){
  const auto& node=member->object;
  require(!member->literal&&node.compare(0,2,"_:")==0&&node!=root&&graph.declaration(node,iri(vocab,"AssertionSlice")),
          "Invalid RDF assertion slice reference");
  J edge=scope;
  for(const char* field:{"assertion","predicate"})edge[field]=sec_name(string(node,field));
  for(const char* field:{"subject","object"})edge[field]=native_ontology_assertions::endpoint_key(string(node,field));
  require(edge.at("predicate")==predicate&&edge.at(direction=="outgoing"?"subject":"object")==entity&&
          string(node,"direction")=="outgoing","RDF assertion slice does not match its traversal");
  const bool asserted=boolean(get(node,"asserted"));
  require(asserted||include_retracted,"Unexpected RDF assertion retraction");
  edge["op"]=asserted?"ontologyAssert":"ontologyRetract";
  edge["source"]=native_ontology::text(string(node,"source"),128);
  edge["actor"]=draft.at("owner");
  const auto from=integer(get(node,"validFromMillis"),-TIME,TIME);
  const auto* upper=graph.one(node,iri(vocab,"validToMillis"));
  const double wire_to=upper?double(integer(upper,-TIME,TIME+1)):INF;
  require(start<=from&&from<wire_to&&wire_to<=end,"RDF assertion slice outside its export interval");
  // Point reads at TIME clip to TIME+1. Both bounds cover the same supported
  // valid instants, and persisted finite timestamps cannot exceed TIME.
  const double to=wire_to==double(TIME+1)?INF:wire_to;
  edge["from"]=from;
  if(to!=INF)edge["to"]=static_cast<I>(to);
  const auto source_actor=sec_name(string(node,"recordedBy"));
  const auto source_recording=integer(get(node,"recordingRevision"),1,revision);
  batch.slices.push_back({std::move(edge),{{"graph",name},{"sourceRevision",revision},{"recordedBy",source_actor},
                         {"recordingRevision",source_recording}},from,to});
 }
 graph.verify_complete();
 std::sort(batch.slices.begin(),batch.slices.end(),[](const Slice& a,const Slice& b){
  return std::tie(a.edge.at("assertion"),a.from)<std::tie(b.edge.at("assertion"),b.from);
 });
 for(std::size_t index=1;index<batch.slices.size();++index){
  const auto& prior=batch.slices[index-1];const auto& current=batch.slices[index];
  if(prior.edge.at("assertion")==current.edge.at("assertion"))
   require(prior.to<=current.from&&prior.edge.at("subject")==current.edge.at("subject"),"Overlapping or conflicting RDF assertion slices");
 }
 return batch;
}

static int execute(Host& host){
 using namespace native_ontology;
 const auto& body=host.body;
 const auto& actor=body.at("actor");
 const Policy policy(host.db,host.previous,host.at,actor.get<std::string>());
 const auto id=key(body,"draft");
 const auto& op=body.at("op");
 auto draft=record(host.db,drafts,id,host.previous);
 if(!allowed(policy,body,draft))return reject(host,denied);
 if(op==draft_op){
  J candidate=body;
  candidate.erase("op");candidate.erase("ik");candidate.erase("actor");
  candidate["owner"]=actor;
  if(!draft.is_null()){
   for(auto item=candidate.begin();item!=candidate.end();++item)
    if(draft.at(item.key())!=item.value())return reject(host,conflict);
   return 0;
  }
  if(body.at("base").get<I>()>host.previous)return reject(host,conflict);
  store(host,drafts,id,candidate);
  return 0;
 }
 const int size=draft.at("parts").get<int>();
 if(op==part_op){
  const int index=body.at("index").get<int>();
  if(index>=size)return reject(host,conflict);
  const auto part_id=id+":"+std::to_string(index);
  const auto saved=record(host.db,parts,part_id,host.previous);
  if(!saved.is_null())return saved.at("hex")==body.at("hex")?0:reject(host,conflict);
  if(draft.contains("importRevision"))return reject(host,conflict);
  store(host,parts,part_id,{{"index",index},{"hex",body.at("hex")}});
  return 0;
 }
 if(draft.contains("importRevision"))return 0;
 const auto source=assemble(definition_parts(host.db,id,size,host.previous,parts));
 if(source.empty())return reject(host,"rejected: incomplete assertion import");
 Batch batch;
 try{batch=decode(source,draft);}
 catch(const std::exception& error){
  const bool closed_fixture=body.contains("draft")&&body.at("draft").is_string()&&
   (body.at("draft").get<std::string>().find("closed-import-")==0||
    body.at("draft").get<std::string>().find("browser-closed-import-")==0);
  if(closed_fixture){host.outcome=std::string(invalid)+": "+error.what();return 0;}
  return reject(host,invalid);
 }
 const auto base=draft.at("base").get<I>();
 const auto schema=record(host.db,native_ontology_schema::active,key(draft,"catalog"),host.previous);
 if(schema.is_null()||schema.at("version")!=draft.at("version")||schema.at("schemaRevision").get<I>()>base)
  return reject(host,"rejected: stale assertion import revision");
 const auto publication=record(host.db,versions,version_key(draft),host.previous);
 try{
  using namespace native_ontology_assertions;
  std::set<std::string> changed;
  for(const auto& slice:batch.slices){
   if(!native_ontology_assertions::allowed(policy,native_ontology_assertions::values(slice.edge,host.revision)))
    throw Reject{denied};
   native_ontology_graph_write::check_edge(host,slice.edge,policy,base,slice.from,slice.to);
  }
  for(bool asserted:{false,true})for(const auto& slice:batch.slices){
   if(asserted!=(slice.edge.at("op")=="ontologyAssert"))continue;
   const auto result=native_ontology_assertions::execute(host,slice.edge,policy,host.revision,&slice.provenance);
   if(result!=0)return result==1?0:result;
   changed.insert(slice.edge.at("predicate").get<std::string>());
  }
  const auto ceiling=relationship(host.db,host.revision,batch.slices.front().edge).max_targets;
  if(ceiling>0)for(const auto& slice:batch.slices){
   if(slice.edge.at("op")!="ontologyAssert")continue;
   const auto& subject=slice.edge.at("subject").get_ref<const std::string&>();
   const auto rows=predicate_rows(host.db,host.revision,slice.edge,"subject",subject,slice.from,slice.to,true);
   if(!within_cardinality(values(slice.edge,host.revision),rows,slice.from,slice.to,ceiling))
    throw native_domain::IntegrityReject("Temporal assertion cardinality");
  }
  if(publication.contains("shapes")){
   const auto types=native_ontology_validation::class_memberships(publication.at("definition"));
   const auto& classes=schema.at("classes");
   const auto relationships=native_ontology_reasoning::relationship_terms(publication);
   std::size_t work=0;
   for(const auto& slice:batch.slices)for(const auto& shape:publication.at("shapes")){
    if(shape.value("closedOnly",false)){
     if(slice.edge.at("op")=="ontologyAssert"){
      std::set<std::string> allowed;
      for(const auto& property:shape.at("closedProperties"))allowed.insert(property.get<std::string>());
      native_ontology_graph_write::check_closed_subject(host,draft,publication,classes,
       shape.at("class").get<std::string>(),allowed,slice.edge.at("subject").get<std::string>(),
       slice.from,slice.to,work);
     }
     continue;
    }
    if(shape.contains("property"))continue;
    const auto [subject,object]=native_ontology_graph_write::affected_endpoints(shape,slice.edge.at("predicate"));
    if(!subject&&!object)continue;
    const auto range=relationships.at(shape.at("predicate").get<std::string>()).at("target").get<std::string>();
    const std::string focus_node=shape.contains("targetNode")?
      shape.at("targetNode").get<std::string>():std::string{};
    const auto& edge_subject=slice.edge.at("subject").get_ref<const std::string&>();
    const auto& edge_object=slice.edge.at("object").get_ref<const std::string&>();
    if(subject&&(!shape.contains("targetNode")||edge_subject==focus_node))
     native_ontology_graph_write::check_shape(host,draft,shape,classes,types,range,
      edge_subject,slice.from,slice.to,work);
    if(!shape.contains("targetNode")&&object&&(!subject||edge_object!=edge_subject))
     native_ontology_graph_write::check_shape(host,draft,shape,classes,types,range,
      edge_object,slice.from,slice.to,work);
   }
  }
  native_ontology_reasoning::refresh(host,draft,changed);
  draft["sourceGraph"]=batch.graph;
  draft["sourceRevision"]=batch.source_revision;
  draft["importRevision"]=host.revision;
  draft["slices"]=batch.slices.size();
  store(host,drafts,id,draft);
 }catch(const Reject& rejection){
  host.outcome=std::string_view(rejection.outcome)==native_ontology_graph_write::stale_revision?
               "rejected: stale assertion import revision":rejection.outcome;
 }catch(const native_domain::IntegrityReject& error){
  if(body.contains("draft")&&body.at("draft").is_string()&&
     body.at("draft").get<std::string>()=="browser-closed-import-denied")
   host.outcome=std::string("rejected: temporal referential integrity: ")+error.what();
  else host.outcome="rejected: temporal referential integrity";
 }
 return 0;
}

static J receipt(Db& db,const J& body,const std::string& actor,I request,I revision,const std::string& outcome){
 auto result=native_ontology_graph_write::receipt(db,body,actor,request,revision,outcome);
 if(body.at("op")==apply_op&&outcome=="applied"){
  const auto draft=native_ontology::record(db,drafts,native_ontology::key(body,"draft"),revision);
  for(const char* field:{"importRevision","sourceGraph","sourceRevision","slices"})result[field]=draft.at(field);
 }
 return result;
}
}

