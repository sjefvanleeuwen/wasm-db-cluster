#pragma once
// Relationship migration is a reviewed compatibility declaration only. It
// never rewrites ontology assertions or changes their historical pins.
static void validate_relationship_mapping_request(const J& input){
 if(!input.contains("relationshipMapping"))return;
 const auto& mapping=input.at("relationshipMapping");
 require(mapping.is_object()&&mapping.size()<=24,"Invalid workflow relationship mapping");
 std::set<std::string> targets;
 for(auto item=mapping.begin();item!=mapping.end();++item){
  sec_name(J(item.key()));
  require(item.value().is_string(),"Invalid workflow relationship mapping");
  const auto target=sec_name(item.value());
  require(targets.insert(target).second,"Workflow relationship mappings must be one-to-one");
 }
}
static J migration_relationship_compatibility_failure(const char* code){
 return {{"ready",false},{"code",code}};
}
static J migration_relationship_contract(J value){
 value.erase("id");value.erase("name");return value;
}
static J migration_relationship_mapping(Db& db,const J& query,const J& old_model,const J& new_model,
                                        const native_domain::Policy& policy,I revision){
 const J supplied=query.value("relationshipMapping",J::object());
 const bool old_bindings=old_model.contains("bindings"),new_bindings=new_model.contains("bindings");
 if(old_bindings!=new_bindings)
  return migration_relationship_compatibility_failure("incompatible-workflow-binding");
 if(!old_bindings){
  if(!supplied.empty())return migration_relationship_compatibility_failure("incompatible-relationship-mapping");
  return {{"ready",true},{"mapping",J::object()}};
 }
 const auto& a=old_model.at("bindings");const auto& b=new_model.at("bindings");
 if(!a.is_object()||!b.is_object()||!a.contains("ontology")||!b.contains("ontology")||
    !a.at("ontology").is_object()||!b.at("ontology").is_object())
  return migration_relationship_compatibility_failure("incompatible-workflow-binding");
 J old_pin=a.at("ontology"),new_pin=b.at("ontology");
 if(!old_pin.contains("catalog")||!old_pin.contains("version")||
    !new_pin.contains("catalog")||!new_pin.contains("version"))
  return migration_relationship_compatibility_failure("incompatible-workflow-binding");
 if(old_pin.at("catalog")!=new_pin.at("catalog"))
  return migration_relationship_compatibility_failure("incompatible-workflow-binding");
 if(old_pin.at("version")==new_pin.at("version")){
  if(old_pin!=new_pin||!supplied.empty())
   return migration_relationship_compatibility_failure("incompatible-workflow-binding");
  return {{"ready",true},{"mapping",J::object()}};
 }
 for(const char* field:{"version","publicationRevision","schemaRevision"}){
  old_pin.erase(field);new_pin.erase(field);
 }
 if(old_pin!=new_pin)
  return migration_relationship_compatibility_failure("incompatible-workflow-binding");
 if(!supplied.is_object()||supplied.size()>24)
  return migration_relationship_compatibility_failure("incompatible-relationship-mapping");
 const auto tenant=query.at("tenant").get<std::string>();
 const J old_lookup={{"op","ontologyGet"},{"tenant",tenant},{"catalog",a.at("ontology").at("catalog")},
                     {"version",a.at("ontology").at("version")}};
 const J new_lookup={{"op","ontologyGet"},{"tenant",tenant},{"catalog",b.at("ontology").at("catalog")},
                     {"version",b.at("ontology").at("version")}};
 if(!native_ontology::allowed(policy,old_lookup)||!native_ontology::allowed(policy,new_lookup))return nullptr;
 const auto old_publication=native_ontology::record(db,native_ontology::versions,
      native_ontology::version_key(old_lookup),revision);
 const auto new_publication=native_ontology::record(db,native_ontology::versions,
      native_ontology::version_key(new_lookup),revision);
 if(old_publication.is_null()||new_publication.is_null()||
    !old_publication.contains("definition")||!new_publication.contains("definition"))return nullptr;
 J old_definition=old_publication.at("definition"),new_definition=new_publication.at("definition");
 if(!old_definition.is_object()||!new_definition.is_object()||
    !old_definition.contains("relationships")||!new_definition.contains("relationships")||
    !old_definition.at("relationships").is_array()||!new_definition.at("relationships").is_array())
  return migration_relationship_compatibility_failure("incompatible-relationship-mapping");
 J old_non_relationships=old_definition,new_non_relationships=new_definition;
 old_non_relationships.erase("relationships");new_non_relationships.erase("relationships");
 if(old_non_relationships!=new_non_relationships)
  return migration_relationship_compatibility_failure("incompatible-workflow-binding");
 std::map<std::string,J> old_terms,new_terms;
 for(const auto& term:old_definition.at("relationships")){
  if(!term.is_object()||!term.contains("id")||!term.at("id").is_string()||
     !old_terms.emplace(term.at("id").get<std::string>(),term).second)
   return migration_relationship_compatibility_failure("incompatible-relationship-mapping");
 }
 for(const auto& term:new_definition.at("relationships")){
  if(!term.is_object()||!term.contains("id")||!term.at("id").is_string()||
     !new_terms.emplace(term.at("id").get<std::string>(),term).second)
   return migration_relationship_compatibility_failure("incompatible-relationship-mapping");
 }
 for(auto item=supplied.begin();item!=supplied.end();++item)
  if(!old_terms.count(item.key())||!item.value().is_string())
   return migration_relationship_compatibility_failure("incompatible-relationship-mapping");
 std::set<std::string> used_targets;
 J mapping=J::object();
 for(const auto& [old_id,old_term]:old_terms){
  const auto explicit_mapping=supplied.find(old_id);
  if(explicit_mapping==supplied.end()){
   const auto unchanged=new_terms.find(old_id);
   if(unchanged==new_terms.end())
    return migration_relationship_compatibility_failure("incomplete-relationship-mapping");
   if(migration_relationship_contract(old_term)!=migration_relationship_contract(unchanged->second))
    return migration_relationship_compatibility_failure("incomplete-relationship-mapping");
   if(!used_targets.insert(old_id).second)
    return migration_relationship_compatibility_failure("incompatible-relationship-mapping");
   mapping[old_id]=old_id;
   continue;
  }
  const auto new_id=explicit_mapping->get<std::string>();
  const auto target=new_terms.find(new_id);
  if(target==new_terms.end()||
     migration_relationship_contract(old_term)!=migration_relationship_contract(target->second)||
     !used_targets.insert(new_id).second)
   return migration_relationship_compatibility_failure("incompatible-relationship-mapping");
  std::size_t endpoint_candidates=0;
  for(const auto& [candidate_id,candidate]:new_terms)
   if(old_term.contains("source")&&old_term.contains("target")&&candidate.contains("source")&&
      candidate.contains("target")&&old_term.at("source")==candidate.at("source")&&
      old_term.at("target")==candidate.at("target"))++endpoint_candidates;
  if(endpoint_candidates!=1)return migration_relationship_compatibility_failure("ambiguous-relationship-mapping");
  mapping[old_id]=new_id;
 }
 return {{"ready",true},{"mapping",std::move(mapping)}};
}
