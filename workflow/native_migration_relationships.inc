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
static std::string migration_upload_key(const J& value){
 return value.at("tenant").get<std::string>()+"/"+value.at("migrationId").get<std::string>()+"/"+
        value.at("uploadId").get<std::string>();
}
static J migration_upload_scope(const J& value){
 return {{"tenant",value.at("tenant")},{"migrationId",value.at("migrationId")},
         {"instance",value.at("instance")},{"definition",value.at("definition")},
         {"fromVersion",value.at("fromVersion")},{"toVersion",value.at("toVersion")}};
}
static J migration_uploaded_relationship_map(Db& db,const J& query,I revision){
 try{
  if(!query.contains("migrationId")||!query.contains("relationshipMappingUpload"))return nullptr;
  const auto& ref=query.at("relationshipMappingUpload");
  const auto key=migration_upload_key({{"tenant",query.at("tenant")},{"migrationId",query.at("migrationId")},
                                        {"uploadId",ref.at("uploadId")}});
  const auto manifest=record(db,migration_uploads,key,revision);
  if(manifest.is_null())return nullptr;
  for(const char* field:{"tenant","migrationId","instance","definition","fromVersion","toVersion"})
   if(!manifest.contains(field)||manifest.at(field)!=query.at(field))return nullptr;
  if(manifest.value("uploadId",std::string())!=ref.at("uploadId").get<std::string>()||
     manifest.value("entryCount",I(-1))!=ref.at("entryCount").get<I>()||
     manifest.value("mappingDigest",std::string())!=ref.at("digest").get<std::string>())return nullptr;
  const auto count=manifest.at("partCount").get<std::size_t>();
  const auto& chunks=manifest.at("chunks");
  if(!chunks.is_object()||chunks.size()!=count)return nullptr;
  std::string encoded;
  for(std::size_t i=0;i<count;++i){
   const auto part_key=std::to_string(i);
   if(!chunks.contains(part_key)||!chunks.at(part_key).is_string())return nullptr;
   encoded+=chunks.at(part_key).get_ref<const std::string&>();
   if(encoded.size()>engine_detail_max_bytes)return nullptr;
  }
  const auto mapping=J::parse(encoded);
  if(!mapping.is_object()||mapping.size()!=manifest.at("entryCount").get<std::size_t>()||
     mapping.size()>24||engine_detail_digest(mapping)!=manifest.at("mappingDigest").get<std::string>())return nullptr;
  std::set<std::string> targets;
  for(auto item=mapping.begin();item!=mapping.end();++item)
   if(sec_name(J(item.key())).empty()||!item.value().is_string()||
      !targets.insert(sec_name(item.value())).second)return nullptr;
  return mapping;
 }catch(const std::exception&){return nullptr;}
}
static J migration_relationship_compatibility_failure(const char* code){
 return {{"ready",false},{"code",code}};
}
static J migration_relationship_contract(J value){
 value.erase("id");value.erase("name");return value;
}
static J migration_relationship_mapping(Db& db,const J& query,const J& old_model,const J& new_model,
                                        const native_domain::Policy& policy,I revision,I upload_revision){
 J resolved_query=query;
 if(query.contains("relationshipMappingUpload")){
  const auto uploaded=migration_uploaded_relationship_map(db,query,upload_revision);
  if(!uploaded.is_object())return migration_relationship_compatibility_failure("incomplete-relationship-mapping-upload");
  resolved_query["relationshipMapping"]=uploaded;
 }
 const J supplied=resolved_query.value("relationshipMapping",J::object());
 const bool old_bindings=old_model.contains("bindings"),new_bindings=new_model.contains("bindings");
 if(old_bindings!=new_bindings)
  return migration_relationship_compatibility_failure("incompatible-workflow-binding");
 if(!old_bindings){
  if(!supplied.empty())return migration_relationship_compatibility_failure("incompatible-relationship-mapping");
  return {{"ready",true},{"bound",false},{"mapping",J::object()},
          {"sourcePublicationRevision",nullptr},{"targetPublicationRevision",nullptr}};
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
 const bool same_ontology=old_pin.at("version")==new_pin.at("version");
 if(same_ontology){
  if(old_pin!=new_pin||!supplied.empty())
   return migration_relationship_compatibility_failure("incompatible-workflow-binding");
 }else{
  J old_base=old_pin,new_base=new_pin;
  for(const char* field:{"version","publicationRevision","schemaRevision"}){
   old_base.erase(field);new_base.erase(field);
  }
  if(old_base!=new_base)
   return migration_relationship_compatibility_failure("incompatible-workflow-binding");
 }
 if(!supplied.is_object()||supplied.size()>24)
  return migration_relationship_compatibility_failure("incompatible-relationship-mapping");
 const auto tenant=query.at("tenant").get<std::string>();
 const J old_lookup={{"op","ontologyGet"},{"tenant",tenant},{"catalog",a.at("ontology").at("catalog")},
                     {"version",a.at("ontology").at("version")}};
 const J new_lookup={{"op","ontologyGet"},{"tenant",tenant},{"catalog",b.at("ontology").at("catalog")},
                     {"version",b.at("ontology").at("version")}};
 if(same_ontology){
  // Identical immutable pins expose no relationship terms, so a migration
  // reviewer needs no ontology-read grant. Verify the pinned revision against
  // the internal publication record and return only that revision.
  const auto publication=native_ontology::record(db,native_ontology::versions,
       native_ontology::version_key(old_lookup),revision);
  if(publication.is_null()||!publication.contains("publicationRevision")||
     !old_pin.contains("publicationRevision")||!new_pin.contains("publicationRevision"))
   return migration_relationship_compatibility_failure("incompatible-workflow-binding");
  const J publication_revision=publication.at("publicationRevision");
  if(!publication_revision.is_number_integer()||publication_revision.get<I>()<0||
     publication_revision.get<I>()>revision||old_pin.at("publicationRevision")!=publication_revision||
     new_pin.at("publicationRevision")!=publication_revision)
   return migration_relationship_compatibility_failure("incompatible-workflow-binding");
  return {{"ready",true},{"bound",true},{"mapping",J::object()},
          {"sourcePublicationRevision",publication_revision},
          {"targetPublicationRevision",publication_revision}};
 }
 if(!native_ontology::allowed(policy,old_lookup)||!native_ontology::allowed(policy,new_lookup))return nullptr;
 const auto old_publication=native_ontology::record(db,native_ontology::versions,
      native_ontology::version_key(old_lookup),revision);
 const auto new_publication=native_ontology::record(db,native_ontology::versions,
      native_ontology::version_key(new_lookup),revision);
 if(old_publication.is_null()||new_publication.is_null()||
    !old_publication.contains("definition")||!new_publication.contains("definition")||
    !old_publication.contains("publicationRevision")||!new_publication.contains("publicationRevision"))return nullptr;
 const J old_publication_revision=old_publication.at("publicationRevision");
 const J new_publication_revision=new_publication.at("publicationRevision");
 if(!old_publication_revision.is_number_integer()||!new_publication_revision.is_number_integer())
  return migration_relationship_compatibility_failure("incompatible-workflow-binding");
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
     !term.contains("source")||!term.at("source").is_string()||
     !term.contains("target")||!term.at("target").is_string()||
     !old_terms.emplace(term.at("id").get<std::string>(),term).second)
   return migration_relationship_compatibility_failure("incompatible-relationship-mapping");
 }
 for(const auto& term:new_definition.at("relationships")){
  if(!term.is_object()||!term.contains("id")||!term.at("id").is_string()||
     !term.contains("source")||!term.at("source").is_string()||
     !term.contains("target")||!term.at("target").is_string()||
     !new_terms.emplace(term.at("id").get<std::string>(),term).second)
   return migration_relationship_compatibility_failure("incompatible-relationship-mapping");
 }
 if(old_terms.size()>24)
  return migration_relationship_compatibility_failure("relationship-mapping-limit");
 for(auto item=supplied.begin();item!=supplied.end();++item)
  if(!old_terms.count(item.key())||!item.value().is_string())
   return migration_relationship_compatibility_failure("incompatible-relationship-mapping");
 auto same_endpoints=[](const J& x,const J& y){
  return x.at("source")==y.at("source")&&x.at("target")==y.at("target");
 };
 std::set<std::string> used_targets;
 J mapping=J::object();
 for(const auto& [old_id,old_term]:old_terms){
  std::size_t old_endpoint_candidates=0,new_endpoint_candidates=0;
  for(const auto& [candidate_id,candidate]:old_terms)
   if(same_endpoints(old_term,candidate))++old_endpoint_candidates;
  for(const auto& [candidate_id,candidate]:new_terms)
   if(same_endpoints(old_term,candidate))++new_endpoint_candidates;
  if(new_endpoint_candidates>old_endpoint_candidates)
   return migration_relationship_compatibility_failure("ambiguous-relationship-mapping");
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
   if(mapping.size()>24)return migration_relationship_compatibility_failure("relationship-mapping-limit");
   continue;
  }
  const auto new_id=explicit_mapping->get<std::string>();
  const auto target=new_terms.find(new_id);
  if(target==new_terms.end()||
     migration_relationship_contract(old_term)!=migration_relationship_contract(target->second)||
     !used_targets.insert(new_id).second)
   return migration_relationship_compatibility_failure("incompatible-relationship-mapping");
  mapping[old_id]=new_id;
  if(mapping.size()>24)return migration_relationship_compatibility_failure("relationship-mapping-limit");
 }
 return {{"ready",true},{"bound",true},{"mapping",std::move(mapping)},
         {"sourcePublicationRevision",old_publication_revision},
         {"targetPublicationRevision",new_publication_revision}};
}
