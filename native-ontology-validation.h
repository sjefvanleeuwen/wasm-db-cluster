#pragma once

namespace native_ontology_validation {
using native_query::J;
using native_query::require;
using native_domain::Policy;

static bool lookup(const std::string& op){return op=="ontologyValidateSnapshot";}
static bool object_target(const J& shape){
 return shape.contains("targetEndpoint")&&shape.at("targetEndpoint")=="object";
}

static J lookup_body(const J& input){
 const bool pinned=input.contains("revision");
 require(input.size()==6+pinned,"Invalid ontology snapshot validation fields");
 const auto facts=input.at("facts").get<std::string>();
 require(facts=="asserted"||facts=="entailed","Select asserted or entailed relationship facts");
 auto result=native_ontology_assertions::version_key_body(input);
 result["op"]=input.at("op");
 result["at"]=native_query::instant(input.at("at"));
 result["facts"]=facts;
 if(pinned){
  const auto& revision=input.at("revision");
  require(revision.is_number_integer()&&revision.get<double>()>=0&&revision.get<double>()<=SAFE,
          "Invalid ontology validation revision");
  result["revision"]=revision.get<I>();
 }
 return result;
}

static std::set<std::pair<std::string,std::string>> class_memberships(const J& definition){
 using native_query::Rows;
 Rows instances,parents;
 for(const auto& type:definition.at("classes"))
  instances.push_back({{{"entity",type.at("id")},{"type",type.at("id")}},double(-TIME),INF});
 for(const auto& rule:definition.at("rules")){
  if(rule.at("kind")=="subclass")
   parents.push_back({{{"child",rule.at("child")},{"parent",rule.at("parent")}},double(-TIME),INF});
 }
 std::set<std::pair<std::string,std::string>> result;
 for(const auto& row:native_query::ontology_closure(instances,parents,false))
  result.emplace(row.values.at("entity").get<std::string>(),row.values.at("type").get<std::string>());
 return result;
}

static std::vector<std::string> focus_entities(Db& db,const std::string& table,const std::string& tenant,I rev,I at){
 Statement query(db.db,"SELECT entity_key FROM temporal_versions WHERE relation=? AND tx_from<=? "
  "AND (tx_to IS NULL OR tx_to>?) AND valid_from<=? AND (valid_to IS NULL OR valid_to>?) "
  "AND json_extract(value_json,'$.tenant')=? ORDER BY entity_key");
 query.text(1,table);query.integer(2,rev);query.integer(3,rev);query.integer(4,at);
 query.integer(5,at);query.text(6,tenant);
 std::vector<std::string> result;
 while(query.row()){
  require(result.size()<1000,"Ontology validation focus node limit");
  result.push_back(query.str(0));
 }
 return result;
}
static J entity_at(Db& db,const std::string& table,const std::string& key,const std::string& tenant,I rev,I at){
 Statement query(db.db,"SELECT value_json FROM temporal_versions WHERE relation=? AND entity_key=? AND tx_from<=? "
  "AND (tx_to IS NULL OR tx_to>?) AND valid_from<=? AND (valid_to IS NULL OR valid_to>?) "
  "AND json_extract(value_json,'$.tenant')=? LIMIT 2");
 query.text(1,table);query.text(2,key);query.integer(3,rev);query.integer(4,rev);query.integer(5,at);
 query.integer(6,at);query.text(7,tenant);
 if(!query.row())return nullptr;
 auto result=J::parse(query.str(0));
 require(!query.row(),"Overlapping ontology entity versions");
 return result;
}
static const J& property_descriptor(const J& classes,const std::string& class_id,const std::string& property_id){
 const auto& properties=classes.at(class_id).at("properties");
 auto found=std::find_if(properties.begin(),properties.end(),[&](const J& item){return item.at("id")==property_id;});
 require(found!=properties.end(),"SHACL property is not adopted by its focus class");
 return *found;
}

static J read(Db& db,const J& body,const Policy& policy,I revision,I at){
 const auto tenant=body.at("tenant").get<std::string>();
 if(!policy.tenant_is(tenant))return nullptr;
 const auto published=native_ontology::record(db,native_ontology::versions,native_ontology::version_key(body),revision);
 require(published.contains("shapes"),"Catalog version has no imported SHACL shapes");
 const auto& definition=published.at("definition");
 const bool entailed=body.at("facts")=="entailed";
 if(!policy.complete_read(native_ontology_assertions::assertion_policy)||
    !policy.complete_read(native_ontology_assertions::endpoint_policy)||
    !policy.complete_read(native_ontology_reasoning::rule_policy)||
    (entailed&&!policy.complete_read(native_ontology_reasoning::inference_policy)))return nullptr;

 const auto schema=native_ontology::record(db,native_ontology_schema::adoptions,native_ontology::version_key(body),revision);
 require(!schema.is_null(),"Catalog schema is not adopted at this revision");
 const auto& classes=schema.at("classes");
 for(auto item=classes.begin();item!=classes.end();++item)
  if(!policy.complete_read(item.value().at("relation").get<std::string>()))return nullptr;

 const auto terms=native_ontology_reasoning::relationship_terms(published);
 const auto classes_by_type=class_memberships(definition);
 std::map<std::string,std::vector<std::string>> concrete_instances;
 std::map<std::string,std::set<std::string>> instances;
 const auto members=[&](const std::string& target)->const std::set<std::string>&{
  auto [found,inserted]=instances.try_emplace(target);
  if(!inserted)return found->second;
  for(auto item=classes.begin();item!=classes.end();++item){
   if(!classes_by_type.count({item.key(),target}))continue;
   auto [concrete,first]=concrete_instances.try_emplace(item.key());
   if(first)concrete->second=focus_entities(db,item.value().at("relation").get<std::string>(),tenant,revision,at);
   found->second.insert(concrete->second.begin(),concrete->second.end());
   require(found->second.size()<=1000,"Ontology validation focus node limit");
  }
  return found->second;
 };
 const auto is_member=[&](const std::string& target,const std::string& entity){
  for(auto item=classes.begin();item!=classes.end();++item){
   if(!classes_by_type.count({item.key(),target}))continue;
   if(!entity_at(db,item.value().at("relation").get<std::string>(),entity,tenant,revision,at).is_null())
    return true;
  }
  return false;
 };
 std::set<std::string> outputs,object_target_predicates;
 for(const auto& shape:published.at("shapes")){
  if(shape.contains("closedProperties")){
   const auto target=shape.at("class").get<std::string>();
   for(const auto& [predicate,relationship]:terms)outputs.insert(predicate);
  }
  if(shape.value("closedOnly",false))continue;
  if(shape.contains("property"))continue;
  outputs.insert(shape.at("predicate").get<std::string>());
  if(shape.contains("disjoint"))outputs.insert(shape.at("disjoint").get<std::string>());
  if(shape.contains("equals"))outputs.insert(shape.at("equals").get<std::string>());
  if(shape.contains("targetPredicate")){
   const auto& trigger=shape.at("targetPredicate").get_ref<const std::string&>();
   outputs.insert(trigger);
   if(object_target(shape))object_target_predicates.insert(trigger);
  }
 }
 native_ontology_reasoning::ProofInput input;
 if(entailed)native_ontology_reasoning::compile_rules(input,body,published,terms,nullptr,false);
 const auto needed=native_ontology_reasoning::reduce_to_outputs(input,outputs);
 if(!outputs.empty())native_ontology_reasoning::load_facts(input,db,body,nullptr,revision,double(at),double(at)+1,false,needed);
 const auto facts=entailed?native_ontology_reasoning::close(input):std::move(input.facts);
 std::map<std::pair<std::string,std::string>,std::set<std::string>> objects;
 std::map<std::string,std::set<std::string>> linked_objects;
 for(const auto& fact:facts){
  if(outputs.count(fact.predicate))objects[{fact.predicate,fact.subject}].insert(fact.object);
  if(object_target_predicates.count(fact.predicate))linked_objects[fact.predicate].insert(fact.object);
 }

 J results=J::array();
 std::size_t checks=0;
 for(const auto& shape:published.at("shapes")){
  const auto target=shape.at("class").get<std::string>();
  if(shape.contains("nodeKind")){
   native_ontology_interchange::require_node_kind_alignment(shape,shape.contains("property"));
   if(native_ontology_interchange::node_kind_only_shape(shape))continue;
  }
  if(shape.contains("closedProperties")){
   const auto& allowed=shape.at("closedProperties");
   for(const auto& subject:members(target)){
    require(++checks<=1000,"Ontology validation check limit");
    std::set<std::pair<std::string,std::string>> reported;
    for(auto concrete=classes.begin();concrete!=classes.end();++concrete){
     if(!classes_by_type.count({concrete.key(),target}))continue;
     for(auto owner=classes.begin();owner!=classes.end();++owner){
      if(!classes_by_type.count({concrete.key(),owner.key()}))continue;
      const auto owner_row=entity_at(db,owner.value().at("relation").get<std::string>(),subject,tenant,revision,at);
      if(owner_row.is_null())continue;
      for(const auto& candidate:owner.value().at("properties")){
       const auto property=candidate.at("id").get<std::string>();
       const auto candidate_field=candidate.at("field").get<std::string>();
       if(std::find(allowed.begin(),allowed.end(),J(property))!=allowed.end()||
          !owner_row.contains(candidate_field)||owner_row.at(candidate_field).is_null())continue;
       if(!reported.emplace(property,owner_row.at(candidate_field).dump()).second)continue;
       require(results.size()<4000,"Ontology validation result limit");
       results.push_back({{"shape",shape.at("id")},{"shapeIri",shape.at("shapeIri")},{"focus",subject},
        {"property",property},{"value",owner_row.at(candidate_field)},
        {"component",native_ontology_interchange::iri(native_ontology_interchange::shacl,"ClosedConstraintComponent")},
        {"severity",shape.value("severity",native_ontology_interchange::iri(native_ontology_interchange::shacl,"Violation"))}});
      }
     }
    }
    for(const auto& [predicate,relationship]:terms){
     if(std::find(allowed.begin(),allowed.end(),J(predicate))!=allowed.end())continue;
     const auto values=objects.find({predicate,subject});
     if(values==objects.end())continue;
     for(const auto& value:values->second){
      if(!reported.emplace(predicate,value).second)continue;
      require(results.size()<4000,"Ontology validation result limit");
      results.push_back({{"shape",shape.at("id")},{"shapeIri",shape.at("shapeIri")},{"focus",subject},
       {"property",predicate},{"value",value},
       {"component",native_ontology_interchange::iri(native_ontology_interchange::shacl,"ClosedConstraintComponent")},
       {"severity",shape.value("severity",native_ontology_interchange::iri(native_ontology_interchange::shacl,"Violation"))}});
     }
    }
   }
  }
  if(shape.value("closedOnly",false))continue;
  if(shape.contains("property")){
   const auto& class_schema=schema.at("classes").at(target);
   const auto& descriptor=property_descriptor(schema.at("classes"),target,shape.at("property").get<std::string>());
   const auto table=class_schema.at("relation").get<std::string>();
   const auto field=descriptor.at("field").get<std::string>();
   for(const auto& subject:members(target)){
    require(++checks<=1000,"Ontology validation check limit");
    if(shape.contains("closedProperties")){
     const auto& allowed=shape.at("closedProperties");
     std::set<std::pair<std::string,std::string>> reported;
     for(auto concrete=classes.begin();concrete!=classes.end();++concrete){
      if(!classes_by_type.count({concrete.key(),target}))continue;
      const auto concrete_row=entity_at(db,concrete.value().at("relation").get<std::string>(),subject,tenant,revision,at);
      if(concrete_row.is_null())continue;
      for(const auto& candidate:concrete.value().at("properties")){
       const auto property=candidate.at("id").get<std::string>();
       const auto candidate_field=candidate.at("field").get<std::string>();
       if(std::find(allowed.begin(),allowed.end(),J(property))!=allowed.end()||
          !concrete_row.contains(candidate_field)||concrete_row.at(candidate_field).is_null())continue;
       if(!reported.emplace(property,concrete_row.at(candidate_field).dump()).second)continue;
       require(results.size()<4000,"Ontology validation result limit");
       results.push_back({{"shape",shape.at("id")},{"shapeIri",shape.at("shapeIri")},{"focus",subject},
        {"property",property},{"value",concrete_row.at(candidate_field)},
        {"component",native_ontology_interchange::iri(native_ontology_interchange::shacl,"ClosedConstraintComponent")},
        {"severity",shape.value("severity",native_ontology_interchange::iri(native_ontology_interchange::shacl,"Violation"))}});
      }
     }
     for(const auto& [predicate,relationship]:terms){
      if(!classes_by_type.count({relationship.at("source").get<std::string>(),target})||
         std::find(allowed.begin(),allowed.end(),J(predicate))!=allowed.end())continue;
      const auto values=objects.find({predicate,subject});
      if(values==objects.end())continue;
      for(const auto& value:values->second){
       if(!reported.emplace(predicate,value).second)continue;
       require(results.size()<4000,"Ontology validation result limit");
       results.push_back({{"shape",shape.at("id")},{"shapeIri",shape.at("shapeIri")},{"focus",subject},
        {"property",predicate},{"value",value},
        {"component",native_ontology_interchange::iri(native_ontology_interchange::shacl,"ClosedConstraintComponent")},
        {"severity",shape.value("severity",native_ontology_interchange::iri(native_ontology_interchange::shacl,"Violation"))}});
      }
     }
    }
    const auto row=entity_at(db,table,subject,tenant,revision,at);
    const auto add_has_value_issue=[&](){
     require(results.size()<4000,"Ontology validation result limit");
     J issue={{"shape",shape.at("id")},{"shapeIri",shape.at("shapeIri")},{"focus",subject},
              {"property",shape.at("property")},
              {"component",native_ontology_interchange::iri(native_ontology_interchange::shacl,"HasValueConstraintComponent")},
              {"severity",shape.value("severity",native_ontology_interchange::iri(native_ontology_interchange::shacl,"Violation"))},
              {"expected",shape.at("hasValue")}};
     if(!row.is_null()&&row.contains(field)&&!row.at(field).is_null())issue["value"]=row.at(field);
     if(shape.contains("messages"))issue["messages"]=shape.at("messages");
     results.push_back(std::move(issue));
    };
    const bool has_property_value=!row.is_null()&&row.contains(field)&&!row.at(field).is_null();
    if(shape.contains("equalsProperty")){
     const auto& other_descriptor=property_descriptor(classes,target,shape.at("equalsProperty"));
     const auto other_field=other_descriptor.at("field").get<std::string>();
     const bool has_other_value=!row.is_null()&&row.contains(other_field)&&!row.at(other_field).is_null();
     const std::string datatype=shape.at("propertyType")=="string"?
      native_ontology_interchange::iri(native_ontology_interchange::xsd,"string"):
      shape.at("propertyType")=="decimal"?
       native_ontology_interchange::iri(native_ontology_interchange::xsd,"decimal"):
       native_ontology_interchange::iri(native_ontology_interchange::xsd,"integer");
     const bool same=has_property_value&&has_other_value&&native_ontology_interchange::same_literal_term(
      row.at(field),row.at(other_field),datatype);
     if(has_property_value!=has_other_value||(has_property_value&&has_other_value&&!same)){
      const auto add_equals_issue=[&](const J& value){
       require(results.size()<4000,"Ontology validation result limit");
       J issue={{"shape",shape.at("id")},{"shapeIri",shape.at("shapeIri")},{"focus",subject},
                {"property",shape.at("property")},{"value",value},
                {"component",native_ontology_interchange::iri(native_ontology_interchange::shacl,"EqualsConstraintComponent")},
                {"severity",shape.value("severity",native_ontology_interchange::iri(native_ontology_interchange::shacl,"Violation"))},
                {"equals",shape.at("equalsProperty")}};
       if(shape.contains("messages"))issue["messages"]=shape.at("messages");
       results.push_back(std::move(issue));
      };
      if(has_property_value)add_equals_issue(row.at(field));
      if(has_other_value)add_equals_issue(row.at(other_field));
     }
    }
    if(!has_property_value){
     if(shape.contains("hasValue"))add_has_value_issue();
     continue;
    }
    if(shape.contains("datatype")&&
       !native_ontology_interchange::value_matches_datatype(row.at(field),shape.at("datatype").get<std::string>())){
     require(results.size()<4000,"Ontology validation result limit");
     J issue={{"shape",shape.at("id")},{"shapeIri",shape.at("shapeIri")},{"focus",subject},
              {"property",shape.at("property")},{"value",row.at(field)},
              {"component",native_ontology_interchange::iri(native_ontology_interchange::shacl,"DatatypeConstraintComponent")},
              {"severity",shape.value("severity",native_ontology_interchange::iri(native_ontology_interchange::shacl,"Violation"))},
              {"expected",shape.at("datatype")}};
     if(shape.contains("messages"))issue["messages"]=shape.at("messages");
     results.push_back(std::move(issue));
     continue;
    }
    const auto add_in_issue=[&](){
     require(results.size()<4000,"Ontology validation result limit");
     J issue={{"shape",shape.at("id")},{"shapeIri",shape.at("shapeIri")},{"focus",subject},
              {"property",shape.at("property")},{"value",row.at(field)},
              {"component",native_ontology_interchange::iri(native_ontology_interchange::shacl,"InConstraintComponent")},
              {"severity",shape.value("severity",native_ontology_interchange::iri(native_ontology_interchange::shacl,"Violation"))},
              {"in",shape.at("allowedValues")}};
     if(shape.contains("messages"))issue["messages"]=shape.at("messages");
     results.push_back(std::move(issue));
    };
    if(shape.at("propertyType")=="string"){
     require(row.at(field).is_string(),"Stored value does not match SHACL string property type");
     if(shape.contains("hasValue")&&row.at(field)!=shape.at("hasValue"))add_has_value_issue();
     if(shape.contains("allowedValues")&&
        std::find(shape.at("allowedValues").begin(),shape.at("allowedValues").end(),row.at(field))==shape.at("allowedValues").end())
      add_in_issue();
     const auto length=native_ontology_interchange::string_codepoints(row.at(field).get_ref<const std::string&>());
     const auto add_length_issue=[&](const char* component,const char* bound){
      require(results.size()<4000,"Ontology validation result limit");
      J issue={{"shape",shape.at("id")},{"shapeIri",shape.at("shapeIri")},{"focus",subject},
               {"property",shape.at("property")},{"value",row.at(field)},{"length",length},
               {"component",native_ontology_interchange::iri(native_ontology_interchange::shacl,component)},
               {"severity",shape.value("severity",native_ontology_interchange::iri(native_ontology_interchange::shacl,"Violation"))}};
      if(shape.contains("messages"))issue["messages"]=shape.at("messages");
      issue[bound]=shape.at(bound);
      results.push_back(std::move(issue));
     };
     if(shape.contains("minLength")&&length<shape.at("minLength").get<std::size_t>())
      add_length_issue("MinLengthConstraintComponent","minLength");
     if(shape.contains("maxLength")&&length>shape.at("maxLength").get<std::size_t>())
      add_length_issue("MaxLengthConstraintComponent","maxLength");
     if(shape.contains("pattern")&&!native_ontology_interchange::string_pattern_matches(
          shape.at("pattern").get_ref<const std::string&>(),row.at(field).get_ref<const std::string&>())){
      require(results.size()<4000,"Ontology validation result limit");
      J issue={{"shape",shape.at("id")},{"shapeIri",shape.at("shapeIri")},{"focus",subject},
               {"property",shape.at("property")},{"value",row.at(field)},
               {"pattern",shape.at("pattern")},
               {"component",native_ontology_interchange::iri(native_ontology_interchange::shacl,"PatternConstraintComponent")},
               {"severity",shape.value("severity",native_ontology_interchange::iri(native_ontology_interchange::shacl,"Violation"))}};
      if(shape.contains("messages"))issue["messages"]=shape.at("messages");
      results.push_back(std::move(issue));
     }
     continue;
    }
    const auto scalar=typed_values::scalar(row.at(field));
    const auto expected_kind=shape.at("propertyType")=="decimal"?typed_values::Kind::decimal:typed_values::Kind::bigint;
    require(scalar&&scalar.kind==expected_kind,"Stored value does not match SHACL numeric property type");
    if(shape.contains("allowedValues")&&
       std::find(shape.at("allowedValues").begin(),shape.at("allowedValues").end(),row.at(field))==shape.at("allowedValues").end())
     add_in_issue();
    const auto add_issue=[&](const char* component,const char* bound){
     require(results.size()<4000,"Ontology validation result limit");
     J issue={{"shape",shape.at("id")},{"shapeIri",shape.at("shapeIri")},{"focus",subject},
              {"property",shape.at("property")},{"value",row.at(field)},
              {"component",native_ontology_interchange::iri(native_ontology_interchange::shacl,component)},
              {"severity",shape.value("severity",native_ontology_interchange::iri(native_ontology_interchange::shacl,"Violation"))}};
     if(shape.contains("messages"))issue["messages"]=shape.at("messages");
     issue[bound]=shape.at(bound);
     results.push_back(std::move(issue));
    };
    if(shape.contains("minInclusive")&&typed_values::compare(scalar,typed_values::scalar(shape.at("minInclusive")))<0)
     add_issue("MinInclusiveConstraintComponent","minInclusive");
    if(shape.contains("maxInclusive")&&typed_values::compare(scalar,typed_values::scalar(shape.at("maxInclusive")))>0)
     add_issue("MaxInclusiveConstraintComponent","maxInclusive");
    if(shape.contains("hasValue")&&scalar.text!=typed_values::scalar(shape.at("hasValue")).text)
     add_has_value_issue();
    if(shape.contains("lessThanProperty")){
     const auto& other_descriptor=property_descriptor(classes,target,shape.at("lessThanProperty"));
     const auto other_field=other_descriptor.at("field").get<std::string>();
     const bool has_other_value=row.contains(other_field)&&!row.at(other_field).is_null();
     bool violates=!has_other_value;
     if(has_other_value){
      const auto other=typed_values::scalar(row.at(other_field));
      violates=!other||other.kind!=expected_kind||typed_values::compare(scalar,other)>=0;
     }
     if(violates){
      require(results.size()<4000,"Ontology validation result limit");
      J issue={{"shape",shape.at("id")},{"shapeIri",shape.at("shapeIri")},{"focus",subject},
               {"property",shape.at("property")},{"value",row.at(field)},
               {"component",native_ontology_interchange::iri(native_ontology_interchange::shacl,"LessThanConstraintComponent")},
               {"severity",shape.value("severity",native_ontology_interchange::iri(native_ontology_interchange::shacl,"Violation"))},
               {"lessThan",shape.at("lessThanProperty")}};
      if(shape.contains("messages"))issue["messages"]=shape.at("messages");
      results.push_back(std::move(issue));
     }
    }
    if(shape.contains("lessThanOrEqualsProperty")){
     const auto& other_descriptor=property_descriptor(classes,target,shape.at("lessThanOrEqualsProperty"));
     const auto other_field=other_descriptor.at("field").get<std::string>();
     const bool has_other_value=row.contains(other_field)&&!row.at(other_field).is_null();
     bool violates=!has_other_value;
     if(has_other_value){
      const auto other=typed_values::scalar(row.at(other_field));
      violates=!other||other.kind!=expected_kind||typed_values::compare(scalar,other)>0;
     }
     if(violates){
      require(results.size()<4000,"Ontology validation result limit");
      J issue={{"shape",shape.at("id")},{"shapeIri",shape.at("shapeIri")},{"focus",subject},
               {"property",shape.at("property")},{"value",row.at(field)},
               {"component",native_ontology_interchange::iri(native_ontology_interchange::shacl,"LessThanOrEqualsConstraintComponent")},
               {"severity",shape.value("severity",native_ontology_interchange::iri(native_ontology_interchange::shacl,"Violation"))},
               {"lessThanOrEquals",shape.at("lessThanOrEqualsProperty")}};
      if(shape.contains("messages"))issue["messages"]=shape.at("messages");
      results.push_back(std::move(issue));
     }
    }
   }
   continue;
  }
  const auto predicate=shape.at("predicate").get<std::string>();
  const auto range=terms.at(predicate).at("target").get<std::string>();
  std::set<std::string> linked_subjects;
  const bool selects_objects=object_target(shape);
  if(shape.contains("targetPredicate")&&!selects_objects){
   const auto& trigger=shape.at("targetPredicate").get_ref<const std::string&>();
   for(auto item=objects.lower_bound({trigger,""});item!=objects.end()&&item->first.first==trigger;++item){
    require(linked_subjects.size()<1000,"Ontology validation focus node limit");
    linked_subjects.insert(item->first.second);
   }
  }
  std::set<std::string> target_node_focus;
  const std::set<std::string>* focused=nullptr;
  if(selects_objects)focused=&linked_objects[shape.at("targetPredicate").get<std::string>()];
  else if(shape.contains("targetPredicate"))focused=&linked_subjects;
  else if(shape.contains("targetNode")){
   const auto& entity=shape.at("targetNode").get_ref<const std::string&>();
   if(is_member(target,entity))target_node_focus.insert(entity);
   focused=&target_node_focus;
  }else focused=&members(target);
  for(const auto& subject:*focused){
   require(++checks<=1000,"Ontology validation check limit");
   const auto values=objects.find({predicate,subject});
   const auto count=values==objects.end()?0:values->second.size();
   auto fail=[&](const std::string& component,J addition){
    J issue={{"shape",shape.at("id")},{"shapeIri",shape.at("shapeIri")},{"focus",subject},
             {"predicate",predicate},{"component",native_ontology_interchange::iri(native_ontology_interchange::shacl,component.c_str())}};
    if(shape.contains("targetPredicate"))issue["targetPredicate"]=shape.at("targetPredicate");
    if(selects_objects)issue["targetEndpoint"]="object";
    issue["severity"]=shape.value("severity",native_ontology_interchange::iri(native_ontology_interchange::shacl,"Violation"));
    if(shape.contains("messages"))issue["messages"]=shape.at("messages");
    issue.update(addition);
    results.push_back(std::move(issue));
   };
   if(shape.contains("minCount")&&count<shape.at("minCount").get<std::size_t>())
    fail("MinCountConstraintComponent",{{"observed",count},{"minCount",shape.at("minCount")}});
   if(shape.contains("maxCount")&&count>shape.at("maxCount").get<std::size_t>())
    fail("MaxCountConstraintComponent",{{"observed",count},{"maxCount",shape.at("maxCount")}});
   if(shape.contains("hasValue")){
    const auto& expected=shape.at("hasValue").get_ref<const std::string&>();
    if(values==objects.end()||!values->second.count(expected))
     fail("HasValueConstraintComponent",{{"expected",expected}});
   }
   if(shape.contains("allowedValues")&&values!=objects.end()){
    const auto& allowed=shape.at("allowedValues");
    for(const auto& value:values->second){
     if(std::find(allowed.begin(),allowed.end(),J(value))!=allowed.end())continue;
     require(results.size()<4000,"Ontology validation result limit");
     fail("InConstraintComponent",{{"value",value},{"in",allowed}});
    }
   }
   if(shape.contains("disjoint")&&values!=objects.end()){
    const auto& other_predicate=shape.at("disjoint").get_ref<const std::string&>();
    const auto other=objects.find({other_predicate,subject});
    if(other!=objects.end())for(const auto& value:values->second)
     if(other->second.count(value)){
      require(results.size()<4000,"Ontology validation result limit");
      fail("DisjointConstraintComponent",{{"value",value},{"disjoint",other_predicate}});
     }
   }
   if(shape.contains("equals")){
    const auto& other_predicate=shape.at("equals").get_ref<const std::string&>();
    const auto other=objects.find({other_predicate,subject});
    static const std::set<std::string> empty_values;
    const auto& left=values==objects.end()?empty_values:values->second;
    const auto& right=other==objects.end()?empty_values:other->second;
    for(const auto& value:left)if(!right.count(value)){
     require(results.size()<4000,"Ontology validation result limit");
     fail("EqualsConstraintComponent",{{"value",value},{"equals",other_predicate}});
    }
    for(const auto& value:right)if(!left.count(value)){
     require(results.size()<4000,"Ontology validation result limit");
     fail("EqualsConstraintComponent",{{"value",value},{"equals",other_predicate}});
    }
   }
   if(shape.contains("orClasses")&&values!=objects.end()){
    for(const auto& object:values->second){
     bool accepted=false;
     for(const auto& alternative:shape.at("orClasses")){
      const auto type=alternative.get<std::string>();
      if(classes_by_type.count({range,type})||members(type).count(object)){accepted=true;break;}
     }
     if(accepted)continue;
     require(results.size()<4000,"Ontology validation result limit");
     fail("OrConstraintComponent",{{"value",object}});
    }
   }
   if(shape.contains("xoneClasses")&&values!=objects.end()){
    for(const auto& object:values->second){
     std::size_t matches=0;
     for(const auto& alternative:shape.at("xoneClasses")){
      const auto type=alternative.get<std::string>();
      if(classes_by_type.count({range,type})||members(type).count(object))++matches;
     }
     if(matches==1)continue;
     require(results.size()<4000,"Ontology validation result limit");
     fail("XoneConstraintComponent",{{"value",object},{"matchedAlternatives",matches}});
    }
   }
   if(shape.contains("notClass")&&values!=objects.end()){
    const auto type=shape.at("notClass").get<std::string>();
    const bool type_is_range=classes_by_type.count({range,type})!=0;
    for(const auto& object:values->second){
     if(!type_is_range&&!members(type).count(object))continue;
     require(results.size()<4000,"Ontology validation result limit");
     fail("NotConstraintComponent",{{"value",object},{"excludedClass",type}});
    }
   }
   if(shape.contains("andClasses")&&values!=objects.end()){
    for(const auto& object:values->second){
     std::size_t matches=0;
     for(const auto& required:shape.at("andClasses")){
      const auto type=required.get<std::string>();
      if(classes_by_type.count({range,type})||members(type).count(object))++matches;
     }
     if(matches==shape.at("andClasses").size())continue;
     require(results.size()<4000,"Ontology validation result limit");
     fail("AndConstraintComponent",{{"value",object},{"requiredClasses",shape.at("andClasses")},
                                     {"matchedClasses",matches}});
    }
   }
   if(count&&shape.contains("valueClass")&&
      !classes_by_type.count({range,shape.at("valueClass").get<std::string>()})){
    const auto& accepted=members(shape.at("valueClass").get<std::string>());
    for(const auto& object:values->second){
     if(accepted.count(object))continue;
     require(results.size()<4000,"Ontology validation result limit");
     fail("ClassConstraintComponent",{{"value",object},{"class",range},{"valueClass",shape.at("valueClass")}});
    }
   }
   if(shape.contains("qualifiedClass")){
    const auto type=shape.at("qualifiedClass").get<std::string>();
    std::size_t qualified_count=count;
    if(count){
     const auto matches=[&](const std::string& value,const std::string& candidate){
      return classes_by_type.count({range,candidate})!=0||members(candidate).count(value)!=0;
     };
     qualified_count=std::count_if(values->second.begin(),values->second.end(),[&](const std::string& value){
      if(!matches(value,type))return false;
      if(shape.contains("qualifiedValueShapesDisjoint"))
       for(const auto& sibling:shape.at("qualifiedDisjointClasses"))
        if(matches(value,sibling.get<std::string>()))return false;
      return true;
     });
    }
    if(shape.contains("qualifiedMinCount")&&qualified_count<shape.at("qualifiedMinCount").get<std::size_t>())
     fail("QualifiedMinCountConstraintComponent",{{"observed",qualified_count},{"qualifiedClass",type},
                                                {"qualifiedMinCount",shape.at("qualifiedMinCount")}});
    if(shape.contains("qualifiedMaxCount")&&qualified_count>shape.at("qualifiedMaxCount").get<std::size_t>())
     fail("QualifiedMaxCountConstraintComponent",{{"observed",qualified_count},{"qualifiedClass",type},
                                                {"qualifiedMaxCount",shape.at("qualifiedMaxCount")}});
   }
  }
 }
 return {{"tenant",tenant},{"catalog",body.at("catalog")},{"version",body.at("version")},
         {"publicationRevision",published.at("publicationRevision")},{"schemaRevision",schema.at("schemaRevision")},
         {"revision",revision},{"at",at},{"facts",body.at("facts")},{"checked",checks},{"conforms",results.empty()},
         {"results",std::move(results)}};
}
}




