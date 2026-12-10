#pragma once

namespace native_ontology_reasoning {
using native_query::J;
using native_query::require;
using native_domain::Policy;

constexpr const char* rule_policy="OntologyRules";
constexpr const char* inference_policy="OntologyInferences";
constexpr std::size_t fact_limit=4000;
constexpr std::size_t work_limit=100000;
constexpr std::size_t evidence_limit=16;
constexpr std::size_t proof_limit=512;
constexpr const char* derived_index="@ontology/derived";
constexpr const char* derived_state="@ontology/derived-state";

struct Capacity : std::runtime_error{using std::runtime_error::runtime_error;};
struct UnsupportedProfile : std::runtime_error{using std::runtime_error::runtime_error;};

static void budget(bool allowed,const char* message){
 if(!allowed)throw Capacity(message);
}

static bool lookup(const std::string& op){return op=="ontologyInferences";}
static J lookup_body(const J& input){
 require(!input.contains("includeRetracted"),"Inference uses active assertions at its revision");
 return native_ontology_assertions::lookup_body(input);
}

using Evidence=std::vector<std::size_t>;
constexpr std::size_t none=std::numeric_limits<std::size_t>::max();
struct Step {
 std::size_t rule=none,left=none,right=none;
};
struct Fact {
 std::string subject,predicate,object;
 double from,to;
 Evidence premises,rules;
 Step step;
};
struct Rule {
 std::string left,right,result;
 std::size_t evidence;
 bool reversed=false;
};
struct ProofInput {
 std::vector<Fact> facts;
 std::vector<Rule> rules;
 std::vector<J> premises,definitions;
};
using FactKey=std::tuple<std::string,std::string,std::string,double,double>;
using Index=std::map<std::pair<std::string,std::string>,Evidence>;

static FactKey key(const Fact& value){return {value.subject,value.predicate,value.object,value.from,value.to};}
static Evidence unite(const Evidence& a,const Evidence& b){
 Evidence result;
 std::set_union(a.begin(),a.end(),b.begin(),b.end(),std::back_inserter(result));
 budget(result.size()<=evidence_limit,"Ontology inference evidence limit");
 return result;
}

// Keep separate proofs even when they conclude the same fact. Evidence sets
// make cycles finite while retaining alternative independently usable sources.
static std::vector<Fact> close(const ProofInput& input){
 std::vector<Fact> result;
 std::map<FactKey,std::set<std::pair<Evidence,Evidence>>> known;
 Index by_subject,by_object;
 const auto accept=[&](Fact fact){
  if(!(fact.from<fact.to))return;
  auto& at=known[key(fact)];
  for(const auto& [premises,rules]:at){
   if(std::includes(fact.premises.begin(),fact.premises.end(),premises.begin(),premises.end())&&
      std::includes(fact.rules.begin(),fact.rules.end(),rules.begin(),rules.end()))return;
  }
  budget(result.size()<fact_limit,"Ontology inference result limit");
  at.emplace(fact.premises,fact.rules);
  by_subject[{fact.predicate,fact.subject}].push_back(result.size());
  by_object[{fact.predicate,fact.object}].push_back(result.size());
  result.push_back(std::move(fact));
 };
 for(const auto& fact:input.facts)accept(fact);
 std::size_t work=0;
 for(std::size_t next=0;next<result.size();++next){
  const Fact fact=result[next];
  for(const auto& rule:input.rules){
   budget(++work<=work_limit,"Ontology inference work limit");
   if(rule.right.empty()){
    if(fact.predicate==rule.left)accept({rule.reversed?fact.object:fact.subject,rule.result,
      rule.reversed?fact.subject:fact.object,fact.from,fact.to,fact.premises,unite(fact.rules,{rule.evidence}),
      {rule.evidence,next}});
    continue;
   }
   const auto combine=[&](std::size_t a,std::size_t b){
    budget(++work<=work_limit,"Ontology inference work limit");
    const auto& left=result[a];
    const auto& right=result[b];
    const double from=std::max(left.from,right.from),to=std::min(left.to,right.to);
    if(from>=to)return;
    accept({left.subject,rule.result,right.object,from,to,unite(left.premises,right.premises),
            unite(unite(left.rules,right.rules),{rule.evidence}),{rule.evidence,a,b}});
   };
   if(fact.predicate==rule.left){
    const auto at=by_subject.find({rule.right,fact.object});
    if(at!=by_subject.end()){
     const auto end=at->second.size();
     for(std::size_t i=0;i<end;++i)combine(next,at->second[i]);
    }
   }
   if(fact.predicate==rule.right){
    const auto at=by_object.find({rule.left,fact.subject});
    if(at!=by_object.end()){
     const auto end=at->second.size();
     for(std::size_t i=0;i<end;++i)combine(at->second[i],next);
    }
   }
  }
 }
 return result;
}

static J scope_values(const J& scope){
 return {{"tenant",scope.at("tenant")},{"catalog",scope.at("catalog")},{"version",scope.at("version")}};
}
using Relationships=std::map<std::string,J>;
static void compile_rules(ProofInput& input,const J& scope,const J& publication,const Relationships& relations,
                          const Policy* policy,bool historical){
 for(const auto& term:publication.at("definition").at("rules")){
  const auto tag=term.at("kind").get<std::string>();
  if(tag=="subclass")continue;
  auto evidence=scope_values(scope);
  if(publication.contains("publicationRevision"))evidence["publicationRevision"]=publication.at("publicationRevision");
  else{
   evidence["draftRevision"]=publication.at("draftRevision");
   evidence["draft"]=publication.at("draft");
   evidence["source"]=publication.at("source");
  }
  for(auto it=term.begin();it!=term.end();++it)evidence[it.key()]=it.value();
  auto visible=policy?policy->read(rule_policy,evidence,historical):evidence;
  bool permitted=true;
  for(auto it=term.begin();it!=term.end();++it)if(!visible.contains(it.key()))permitted=false;
  if(!permitted)continue;
  const auto field=[&](const char* name){return term.at(name).get<std::string>();};
  const auto index=input.definitions.size();
  if(tag=="subproperty"){
   auto child=field("child"),parent=field("parent");
   const auto& a=relations.at(child);const auto& b=relations.at(parent);
   if(a.at("source")!=b.at("source")||a.at("target")!=b.at("target"))
    throw UnsupportedProfile("Subproperty inference requires matching endpoint classes");
   input.rules.push_back({child,"",parent,index,false});
  }else if(tag=="inverse"){
   auto forward=field("relationship"),inverse=field("inverse");
   input.rules.push_back({forward,"",inverse,index,true});
   input.rules.push_back({inverse,"",forward,index,true});
  }else if(tag=="symmetric"){
   auto relation=field("relationship");
   input.rules.push_back({relation,"",relation,index,true});
  }else if(tag=="transitive"){
   auto relation=field("relationship");
   input.rules.push_back({relation,relation,relation,index,false});
  }else if(tag=="compose"){
   input.rules.push_back({field("left"),field("right"),field("result"),index,false});
  }
  input.definitions.push_back(std::move(visible));
 }
}

static void load_facts(ProofInput& input,Db& db,const J& body,const Policy* policy,I rev,
                       double from,double to,bool historical,const std::set<std::string>& predicates){
 using namespace native_ontology_assertions;
 const auto prefix=native_ontology::key(body,"catalog")+":";
 Statement s(db.db,"SELECT value_json,valid_from,valid_to FROM temporal_versions "
  "WHERE relation=? AND entity_key>=? AND entity_key<? AND tx_from<=? AND (tx_to IS NULL OR tx_to>?) "
  "AND (valid_to IS NULL OR valid_to>?) AND (? IS NULL OR valid_from<?) "
  "AND json_extract(value_json,'$.value.asserted')=1 AND json_extract(value_json,'$.value.version')=? "
  "ORDER BY entity_key,valid_from");
 s.text(1,assertions);s.text(2,prefix);s.text(3,prefix+"\x7f");s.integer(4,rev);s.integer(5,rev);
 s.integer(6,static_cast<I>(from));s.end(7,to);s.end(8,to);
 s.text(9,body.at("version").get<std::string>());
 std::size_t work=0;
 while(s.row()){
  budget(++work<=scan_limit,"Ontology assertion scan limit");
  const auto stored=J::parse(s.str(0));
  const auto& value=stored.at("value");
  auto predicate=value.at("predicate").get<std::string>();
  if(!predicates.count(predicate))continue;
  auto visible=policy?visible_assertion(*policy,value,historical):value;
  if(visible.is_null())continue;
  const double start=std::max(from,double(s.number(1))),end=s.null(2)?to:std::min(to,double(s.number(2)));
  const auto subject=endpoint_spans(db,value,stored.at("subjectRelation").get<std::string>(),
                                   "subject",rev,start,end,policy,historical,work);
  const auto object=endpoint_spans(db,value,stored.at("objectRelation").get<std::string>(),
                                  "object",rev,start,end,policy,historical,work);
  for(const auto& [a,b]:intersect(subject,object)){
   const auto i=input.premises.size();
   budget(i<fact_limit,"Ontology inference premise limit");
   input.premises.push_back({{"validFrom",static_cast<I>(a)},{"validTo",b==INF?J(nullptr):J(static_cast<I>(b))},
                             {"values",visible}});
   input.facts.push_back({value.at("subject").get<std::string>(),predicate,
                          value.at("object").get<std::string>(),a,b,{i},{}});
  }
 }
}

static Relationships relationship_terms(const J& publication){
 Relationships result;
 for(const auto& term:publication.at("definition").at("relationships"))
  result.emplace(term.at("id").get<std::string>(),term);
 return result;
}
static std::set<std::string> connected_predicates(const std::vector<Rule>& rules,std::set<std::string> predicates,
                                                  bool prerequisites){
 std::size_t before;
 do{
  before=predicates.size();
  for(const auto& rule:rules){
   if(prerequisites&&predicates.count(rule.result)){
    predicates.insert(rule.left);
    if(!rule.right.empty())predicates.insert(rule.right);
   }
   if(!prerequisites&&(predicates.count(rule.left)||predicates.count(rule.right)))predicates.insert(rule.result);
  }
 }while(before!=predicates.size());
 return predicates;
}
static std::set<std::string> reduce_to_outputs(ProofInput& input,const std::set<std::string>& outputs){
 auto needed=connected_predicates(input.rules,outputs,true);
 input.rules.erase(std::remove_if(input.rules.begin(),input.rules.end(),[&](const Rule& rule){
  return !needed.count(rule.result);
 }),input.rules.end());
 return needed;
}
static void refresh(Host& host,const J& body,const std::set<std::string>& changed){
 const auto scope=native_ontology::version_key(body);
 const auto publication=native_ontology::record(host.db,native_ontology::versions,scope,host.revision);
 if(publication.at("definition").at("rules").empty())return;

 const auto old=native_ontology::record(host.db,derived_state,scope,host.previous);
 const auto state=[&](bool complete){
  if(old.is_null()||old.at("complete")!=complete)
   native_ontology::store(host,derived_state,scope,{{"complete",complete}});
 };
 std::map<std::string,J> records;
 try{
  ProofInput input;
  compile_rules(input,body,publication,relationship_terms(publication),nullptr,false);
  if(input.rules.empty())return;
  std::set<std::string> affected;
  if(old.is_null()||old.at("complete")==false){
   for(const auto& rule:input.rules)affected.insert(rule.result);
  }else{
   affected=connected_predicates(input.rules,changed,false);
  }
  for(const auto& rule:input.rules)if(affected.count(rule.result))records.try_emplace(rule.result,J::array());
  if(records.empty())return;
  const auto needed=reduce_to_outputs(input,affected);
  load_facts(input,host.db,body,nullptr,host.revision,-TIME,INF,false,needed);
  for(const auto& fact:close(input)){
   auto record=records.find(fact.predicate);
   if(fact.rules.empty()||record==records.end())continue;
   budget(record->second.size()<proof_limit,"Ontology inference index proof limit");
   J sources=J::array(),rules=J::array();
   for(auto id:fact.premises){
    const auto& data=input.premises.at(id).at("values");
    sources.push_back({{"assertion",data.at("assertion")},{"recordingRevision",data.at("recordingRevision")}});
   }
   for(auto id:fact.rules)rules.push_back(input.definitions.at(id).at("id"));
   record->second.push_back({{"subject",fact.subject},{"object",fact.object},{"from",static_cast<I>(fact.from)},
                            {"to",fact.to==INF?J(nullptr):J(static_cast<I>(fact.to))},
                            {"premises",std::move(sources)},{"rules",std::move(rules)}});
  }
 }catch(const Capacity&){
  state(false);return;
 }catch(const UnsupportedProfile&){
  state(false);return;
 }catch(const native_domain::IntegrityReject&){
  state(false);return;
 }
 for(auto& [predicate,facts]:records){
  const auto id=scope+":"+predicate;
  auto latest=native_ontology::record(host.db,derived_index,id,host.previous);
  if(latest.is_null()&&facts.empty())continue;
  J replacement={{"publicationRevision",publication.at("publicationRevision")},{"facts",std::move(facts)}};
  if(latest!=replacement)native_ontology::store(host,derived_index,id,replacement);
 }
 state(true);
}
static void refresh(Host& host){
 refresh(host,host.body,{host.body.at("predicate").get<std::string>()});
}
static bool has_candidate(Db& db,const J& body,I revision,double from,double to){
 const auto scope=native_ontology::version_key(body);
 const auto state=native_ontology::record(db,derived_state,scope,revision);
 if(state.is_null()||state.at("complete")==false)return true;
 const auto id=scope+":"+body.at("predicate").get<std::string>();
 const auto indexed=native_ontology::record(db,derived_index,id,revision);
 if(indexed.is_null())return false;
 const char* endpoint=body.at("direction")=="outgoing"?"subject":"object";
 for(const auto& fact:indexed.at("facts")){
  if(fact.at(endpoint)!=body.at("entity"))continue;
  const auto end=fact.at("to").is_null()?INF:double(fact.at("to").get<I>());
  if(from<end&&double(fact.at("from").get<I>())<to)return true;
 }
 return false;
}

static J conclusion(const Fact& fact){
 return {{"subject",fact.subject},{"predicate",fact.predicate},{"object",fact.object},
         {"validFrom",static_cast<I>(fact.from)},{"validTo",fact.to==INF?J(nullptr):J(static_cast<I>(fact.to))}};
}
static J proof(const ProofInput& input,const std::vector<Fact>& closure,std::size_t id){
 const auto& fact=closure.at(id);
 J premises=J::array(),rules=J::array(),steps=J::array();
 for(auto source:fact.premises)premises.push_back(input.premises.at(source));
 for(auto rule:fact.rules)rules.push_back(input.definitions.at(rule));
 std::set<std::size_t> traced;
 Evidence pending{id};
 while(!pending.empty()){
  const auto current=pending.back();
  pending.pop_back();
  const auto& step=closure.at(current).step;
  if(step.rule==none||!traced.insert(current).second)continue;
  budget(traced.size()<=64,"Ontology inference proof step limit");
  pending.push_back(step.left);
  if(step.right!=none)pending.push_back(step.right);
 }
 for(auto current:traced){
  const auto& item=closure.at(current);
  const auto& step=item.step;
  J inputs=J::array({conclusion(closure.at(step.left))});
  if(step.right!=none)inputs.push_back(conclusion(closure.at(step.right)));
  steps.push_back({{"rule",input.definitions.at(step.rule).at("id")},{"inputs",std::move(inputs)},
                   {"conclusion",conclusion(item)}});
 }
 return {{"premises",std::move(premises)},{"rules",std::move(rules)},{"steps",std::move(steps)}};
}

static J read(Db& db,const J& body,const Policy& policy,I revision,double from,double to,bool historical){
 require(from<to,"Invalid inference interval");
 require(policy.tenant_is(body.at("tenant").get<std::string>()),"Inference denied");
 const auto publication=native_ontology::record(db,native_ontology::versions,native_ontology::version_key(body),revision);
 require(!publication.is_null(),"Unknown ontology version");
 (void)native_ontology_assertions::relationship(db,revision,body);
 if(!has_candidate(db,body,revision,from,to))return {{"revision",revision},{"rows",J::array()}};
 const auto entity=body.at("entity").get<std::string>(),predicate=body.at("predicate").get<std::string>();
 ProofInput input;
 compile_rules(input,body,publication,relationship_terms(publication),&policy,historical);
 const auto needed=reduce_to_outputs(input,{predicate});
 if(!input.rules.empty())load_facts(input,db,body,&policy,revision,from,to,historical,needed);
 std::map<FactKey,J> proofs;
 const bool outgoing=body.at("direction")=="outgoing";
 std::size_t count=0;
 const auto closure=close(input);
 for(std::size_t id=0;id<closure.size();++id){
  const auto& fact=closure[id];
  if(fact.rules.empty()||fact.predicate!=predicate||(outgoing?fact.subject:fact.object)!=entity)continue;
  require(++count<=proof_limit,"Ontology inference proof limit");
  auto& group=proofs.try_emplace(key(fact),J::array()).first->second;
  group.push_back(proof(input,closure,id));
 }
 J result=J::array();
 for(const auto& [identity,proof]:proofs){
  const auto& [subject,name,object,start,end]=identity;
  auto value=scope_values(body);
  value["subject"]=subject;
  value["predicate"]=name;
  value["object"]=object;
  value["proofs"]=proof;
  auto visible=policy.read(inference_policy,value,historical);
  if(!visible.contains("subject")||!visible.contains("predicate")||!visible.contains("object"))continue;
  result.push_back({{"validFrom",static_cast<I>(start)},{"validTo",end==INF?J(nullptr):J(static_cast<I>(end))},
                    {"values",std::move(visible)}});
 }
 return {{"revision",revision},{"rows",std::move(result)}};
}
}
