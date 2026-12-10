#pragma once
// Compare the two rule programs over the same authorized recorded premises.
namespace native_ontology_impact_inferences {
using native_query::J;
using native_domain::Policy;
using namespace native_ontology_reasoning;

struct Supports {
 J values;
 std::set<std::string> signatures;
};
using Conclusions=std::map<FactKey,Supports>;

static std::string proof_signature(const ProofInput& input,const Fact& fact){
 J rules=J::array();
 for(const auto index:fact.rules){
  J rule=input.definitions.at(index);
  for(const char* field:{"tenant","catalog","version","publicationRevision","draftRevision","draft","source"})rule.erase(field);
  rules.push_back(std::move(rule));
 }
 std::sort(rules.begin(),rules.end());
 J premises=J::array();for(const auto index:fact.premises)premises.push_back(input.premises.at(index));
 std::sort(premises.begin(),premises.end());
 return J::array({std::move(rules),std::move(premises)}).dump();
}
static Conclusions conclusions(Db& db,const J& facts_scope,const J& rules_scope,const J& definition,
                               const Policy& policy,I revision,I at){
 ProofInput input;
 const auto relationships=relationship_terms(definition);
 compile_rules(input,rules_scope,definition,relationships,&policy,true);
 std::set<std::string> predicates;
 for(const auto& [id,term]:relationships)predicates.insert(id);
 if(!input.rules.empty())load_facts(input,db,facts_scope,&policy,revision,at,double(at)+1,true,predicates);
 const auto closure=close(input);
 std::map<FactKey,J> rows;
 std::map<FactKey,std::set<std::string>> signatures;
 std::size_t count=0;
 for(std::size_t i=0;i<closure.size();++i){
  const auto& fact=closure.at(i);
  if(fact.rules.empty())continue;
  budget(++count<=proof_limit,"Ontology impact proof limit");
  const auto identity=key(fact);
  auto row=rows.try_emplace(identity,J::array()).first;
  row->second.push_back(proof(input,closure,i));
  signatures[identity].insert(proof_signature(input,fact));
 }
 Conclusions out;
 for(auto& [identity,proofs]:rows){
  const auto& [subject,predicate,object,from,to]=identity;
  auto row=scope_values(rules_scope);
  row["subject"]=subject;row["predicate"]=predicate;row["object"]=object;row["proofs"]=std::move(proofs);
  auto visible=policy.read(inference_policy,row,true);
  if(!visible.contains("subject")||!visible.contains("predicate")||!visible.contains("object"))continue;
  const bool show_proofs=visible.contains("proofs");
  J values={{"validFrom",static_cast<I>(from)},{"validTo",to==INF?J():J(static_cast<I>(to))},{"values",std::move(visible)}};
  out.emplace(identity,Supports{std::move(values),show_proofs?std::move(signatures.at(identity)):std::set<std::string>{}});
 }
 return out;
}
static J compare(Db& db,const J& facts_scope,const J& before,const J& draft,const Policy& policy,
                 I revision,I at,std::size_t limit,bool& complete){
 J results=J::array();
 try{
  auto draft_scope=facts_scope;draft_scope["version"]=draft.at("version");
  const auto old=conclusions(db,facts_scope,facts_scope,before,policy,revision,at);
  const auto proposed=conclusions(db,facts_scope,draft_scope,draft,policy,revision,at);
  const auto add=[&](const char* status,const J& before,const J& after){
   if(results.size()>=limit){complete=false;return;}
   results.push_back({{"status",status},{"before",before},{"after",after}});
  };
  for(const auto& [key,previous]:old){
   auto next=proposed.find(key);
   if(next==proposed.end())add("removed",previous.values,J());
   else if(!previous.signatures.empty()&&!next->second.signatures.empty()&&previous.signatures!=next->second.signatures)
    add("proofsChanged",previous.values,next->second.values);
  }
  for(const auto& [key,next]:proposed)if(!old.count(key))add("added",J(),next.values);
 }catch(const Capacity&){complete=false;}
 catch(const UnsupportedProfile&){complete=false;}
 return results;
}
}
