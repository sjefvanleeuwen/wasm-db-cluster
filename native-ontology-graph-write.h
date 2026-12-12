#pragma once

// A graph write stages ordinary entity versions and named assertions inside
// the same Raft state-machine integrity savepoint.
namespace native_ontology_graph_write {
using native_query::J;
using native_query::require;
using native_domain::IntegrityReject;
using native_domain::Policy;
using native_ontology_assertions::Span;
using native_ontology_assertions::Spans;

constexpr int security_operation=13;
constexpr const char* stale_revision="rejected: stale ontology graph revision";
constexpr const char* invalid_graph="rejected: ontology graph constraint";
constexpr const char* denied="rejected: authorization denied";

struct Reject {
 const char* outcome;
};
static bool mutation(const std::string& op){return op=="ontologyGraphWrite";}
static I revision_operand(const J& value){
 require(value.is_number_integer()&&value.get<double>()>=0&&value.get<double>()<=SAFE,"Invalid graph revision");
 return value.get<I>();
}
static bool entity_edit(const J& edit){return edit.at(0)=="create"||edit.at(0)=="correct";}
static J mutation_body(const J& input){
 const bool has_from=input.contains("from"),has_to=input.contains("to"),has_source=input.contains("source");
 require(input.size()==10+has_from+has_to+has_source,"Invalid ontology graph command fields");
 auto body=native_ontology_assertions::version_key_body(input);
 body["op"]=input.at("op");
 body["actor"]=native_domain::sec_name(input.at("actor"));
 body["ik"]=native_domain::client_key(input.at("ik"));
 body["schemaRevision"]=revision_operand(input.at("schemaRevision"));
 body["dataRevision"]=revision_operand(input.at("dataRevision"));
 if(has_from)body["from"]=native_query::instant(input.at("from"));
 if(has_to&&!input.at("to").is_null()){
  require(has_from,"A graph end requires an explicit start");
  body["to"]=native_query::instant(input.at("to"));
  require(body.at("from")<body.at("to"),"Invalid graph effective interval");
 }
 if(has_source)body["source"]=native_ontology::text(input.at("source"),128);
 const auto& edits=input.at("edits");
 require(edits.is_array()&&!edits.empty()&&edits.size()<=8,"Expected one to eight graph edits");
 J normalized=J::array();
 std::set<std::pair<std::string,std::string>> entities;
 std::set<std::string> assertions;
 for(const auto& edit:edits){
  require(edit.is_array()&&!edit.empty()&&edit.at(0).is_string(),"Invalid graph edit");
  if(entity_edit(edit)){
   require(edit.size()==4&&edit.at(3).is_object()&&edit.at(3).size()<=32,"Invalid graph entity edit");
   auto type=native_domain::sec_name(edit.at(1));
   auto key=native_ontology_assertions::endpoint_key(edit.at(2));
   require(entities.emplace(type,key).second,"At most one edit per class and entity");
   require(edit.at(0)!="correct"||!edit.at(3).empty(),"An entity correction needs a field");
   typed_values::validate_tree(edit.at(3));
   normalized.push_back(J::array({edit.at(0),type,key,native_query::normalized(edit.at(3))}));
  }else{
   require(edit.size()==5&&(edit.at(0)=="connect"||edit.at(0)=="disconnect")&&has_source,
           "Graph edge edits need a supported operation and source");
   auto predicate=native_domain::sec_name(edit.at(1));
   auto id=native_domain::sec_name(edit.at(2));
   require(assertions.insert(id).second,"At most one edit per assertion");
   normalized.push_back(J::array({edit.at(0),predicate,id,native_ontology_assertions::endpoint_key(edit.at(3)),
                                 native_ontology_assertions::endpoint_key(edit.at(4))}));
  }
 }
 body["edits"]=std::move(normalized);
 return body;
}

static bool allowed(const Policy& policy,const J& body){
 return policy.tenant_is(body.at("tenant").get<std::string>());
}
static void check_entity_revision(Host& host,const std::string& table,const std::string& key,I base,I from,double to){
 Statement query(host.db.db,"SELECT 1 FROM temporal_versions WHERE relation=? AND entity_key=? "
  "AND ((tx_from>? AND tx_from<=?) OR (tx_to>? AND tx_to<=?)) AND (valid_to IS NULL OR valid_to>?) "
  "AND (? IS NULL OR valid_from<?) AND json_extract(value_json,'$.tenant')=? LIMIT 1");
 query.text(1,table);query.text(2,key);query.integer(3,base);query.integer(4,host.previous);
 query.integer(5,base);query.integer(6,host.previous);query.integer(7,from);
 query.end(8,to);query.end(9,to);query.text(10,host.body.at("tenant").get<std::string>());
 if(query.row())throw Reject{stale_revision};
}
static void check_edge_revision(Host& host,const J& body,I base,I from,double to){
 const auto prefix=native_ontology::key(body,"catalog")+":";
 Statement query(host.db.db,"SELECT 1 FROM temporal_versions WHERE relation='@ontology/assertions' "
  "AND entity_key>=? AND entity_key<? AND ((tx_from>? AND tx_from<=?) OR (tx_to>? AND tx_to<=?)) "
  "AND (valid_to IS NULL OR valid_to>?) AND (? IS NULL OR valid_from<?) AND "
  "((json_extract(value_json,'$.value.predicate')=? AND json_extract(value_json,'$.value.subject')=?) "
  "OR entity_key=?) LIMIT 1");
 query.text(1,prefix);query.text(2,prefix+"\x7f");query.integer(3,base);query.integer(4,host.previous);
 query.integer(5,base);query.integer(6,host.previous);query.integer(7,from);query.end(8,to);query.end(9,to);
 query.text(10,body.at("predicate").get<std::string>());query.text(11,body.at("subject").get<std::string>());
 query.text(12,prefix+body.at("assertion").get<std::string>());
 if(query.row())throw Reject{stale_revision};
}
static J edge_body(const J& body,const J& edit,I from,double to){
 auto result=native_ontology_assertions::version_key_body(body);
 result["op"]=edit.at(0)=="connect"?"ontologyAssert":"ontologyRetract";
 result["actor"]=body.at("actor");
 result["predicate"]=edit.at(1);result["assertion"]=edit.at(2);
 result["subject"]=edit.at(3);result["object"]=edit.at(4);
 result["source"]=body.at("source");result["from"]=from;
 if(to!=INF)result["to"]=static_cast<I>(to);
 return result;
}
static J fields(const J& edit,const J& descriptor){
 J result=J::object();
 const auto& updates=edit.at(3);
 for(auto update=updates.begin();update!=updates.end();++update){
  const auto& properties=descriptor.at("properties");
  const auto property=std::find_if(properties.begin(),properties.end(),[&](const J& item){
   return item.at("id")==update.key();
  });
  if(property==properties.end())throw Reject{invalid_graph};
  result[property->at("field").get<std::string>()]=update.value();
 }
 return result;
}
static void collect_entity_changes(std::vector<Change>& pending,Host& host,const Policy& policy,const J& edit,
                                   const J& descriptor,I base,I from,double to){
 const auto table=descriptor.at("relation").get<std::string>();
 const auto key=edit.at(2).get<std::string>();
 const auto before=native_domain::facts(host.db,table,host.previous,from,to,key);
 const auto values=fields(edit,descriptor);
 for(const auto& row:before)if(!policy.write(table,row.value))throw Reject{denied};
 check_entity_revision(host,table,key,base,from,to);
 if(edit.at(0)=="create"){
  if(!before.empty())throw Reject{invalid_graph};
  auto row=values;
  row["tenant"]=host.body.at("tenant");
  if(!policy.write(table,row))throw Reject{denied};
  pending.push_back({table,key,row.dump(),from,to,true});
  return;
 }
 Spans coverage;
 for(const auto& fact:before){
  const auto start=std::max(double(from),fact.from),end=std::min(to,fact.to);
  auto row=fact.value;
  row.update(values);
  if(!policy.write(table,row))throw Reject{denied};
  coverage.emplace_back(start,end);
  pending.push_back({table,key,row.dump(),static_cast<I>(start),end,true});
 }
 if(!native_ontology_assertions::covers(coverage,from,to))throw Reject{invalid_graph};
}

using Classes=std::set<std::pair<std::string,std::string>>;
static Spans membership_spans(Host& host,const J& classes,const Classes& types,const std::string& major,
                              const std::string& key,I from,double to,std::size_t& work){
 Spans spans;
 const auto& tenant=host.body.at("tenant");
 for(auto item=classes.begin();item!=classes.end();++item){
  if(!types.count({item.key(),major}))continue;
  const auto table=item.value().at("relation").get<std::string>();
  const auto versions=native_domain::facts(host.db,table,host.revision,from,to,key);
  for(const auto& version:versions){
   if(++work>100000)throw Reject{invalid_graph};
   if(version.value.value("tenant",J(nullptr))==tenant)
    spans.emplace_back(std::max(double(from),version.from),std::min(to,version.to));
  }
 }
 return spans;
}
static bool active(const Spans& spans,double at,std::size_t& work){
 for(const auto& [from,to]:spans){
  if(++work>100000)throw Reject{invalid_graph};
  if(from<=at&&at<to)return true;
 }
 return false;
}
static std::pair<bool,bool> affected_endpoints(const J& shape,const J& predicate){
 const bool trigger=shape.contains("targetPredicate")&&shape.at("targetPredicate")==predicate;
 const bool on_object=trigger&&native_ontology_validation::object_target(shape);
 const bool disjoint=shape.contains("disjoint")&&shape.at("disjoint")==predicate;
 const bool equals=shape.contains("equals")&&shape.at("equals")==predicate;
 return {shape.at("predicate")==predicate||(trigger&&!on_object)||disjoint||equals,on_object};
}
static Spans focus_spans(Host& host,const J& scope_body,const J& shape,const J& classes,const Classes& types,
                          const std::string& subject,I from,double to,std::size_t& work){
 if(!shape.contains("targetPredicate"))
  return membership_spans(host,classes,types,shape.at("class").get<std::string>(),subject,from,to,work);
 auto target=scope_body;
 target["predicate"]=shape.at("targetPredicate");
 const auto* endpoint=native_ontology_validation::object_target(shape)?"object":"subject";
 const auto rows=native_ontology_assertions::predicate_rows(host.db,host.revision,target,endpoint,subject,from,to,false);
 Spans focused;
 for(const auto& row:rows){
  if(++work>100000)throw Reject{invalid_graph};
  if(row.stored.at("value").at("asserted")==true)
   focused.emplace_back(std::max(double(from),row.from),std::min(to,row.to));
 }
 return focused;
}
static void check_shape(Host& host,const J& scope_body,const J& shape,const J& classes,const Classes& types,
                        const std::string& range,const std::string& subject,I from,double to,std::size_t& work){
 const auto focused=focus_spans(host,scope_body,shape,classes,types,subject,from,to,work);
 if(focused.empty())return;
 J scope=scope_body;
 scope["predicate"]=shape.at("predicate");
 const auto rows=native_ontology_assertions::predicate_rows(host.db,host.revision,scope,"subject",subject,from,to,false);
 const auto disjoint_predicate=shape.value("disjoint","");
 J disjoint_scope=scope;
 if(!disjoint_predicate.empty())disjoint_scope["predicate"]=disjoint_predicate;
 const auto disjoint_rows=disjoint_predicate.empty()?native_ontology_assertions::Assertions{}:
  native_ontology_assertions::predicate_rows(host.db,host.revision,disjoint_scope,"subject",subject,from,to,false);
 const auto equals_predicate=shape.value("equals","");
 J equals_scope=scope;
 if(!equals_predicate.empty())equals_scope["predicate"]=equals_predicate;
 const auto equals_rows=equals_predicate.empty()?native_ontology_assertions::Assertions{}:
  native_ontology_assertions::predicate_rows(host.db,host.revision,equals_scope,"subject",subject,from,to,false);
 const auto value_class=shape.value("valueClass","");
 const auto qualified_class=shape.value("qualifiedClass","");
 std::set<std::string> membership_checks;
 for(const auto& type:{value_class,qualified_class})
  if(!type.empty()&&!types.count({range,type}))membership_checks.insert(type);
 if(shape.contains("qualifiedDisjointClasses"))for(const auto& sibling:shape.at("qualifiedDisjointClasses")){
  const auto type=sibling.get<std::string>();
  if(!types.count({range,type}))membership_checks.insert(type);
 }
 if(shape.contains("orClasses"))for(const auto& alternative:shape.at("orClasses")){
  const auto type=alternative.get<std::string>();
  if(!types.count({range,type}))membership_checks.insert(type);
 }
 if(shape.contains("xoneClasses"))for(const auto& alternative:shape.at("xoneClasses")){
  const auto type=alternative.get<std::string>();
  if(!types.count({range,type}))membership_checks.insert(type);
 }
 if(shape.contains("andClasses"))for(const auto& required:shape.at("andClasses")){
  const auto type=required.get<std::string>();
  if(!types.count({range,type}))membership_checks.insert(type);
 }
 if(shape.contains("notClass")){
  const auto type=shape.at("notClass").get<std::string>();
  if(!types.count({range,type}))membership_checks.insert(type);
 }
 std::map<std::string,std::map<std::string,Spans>> object_types;
 std::set<double> points{double(from),to};
 const auto add_points=[&](const Spans& spans){
  for(const auto& [a,b]:spans){points.insert(a);points.insert(b);}
 };
 add_points(focused);
 for(const auto& row:disjoint_rows){
  if(++work>100000)throw Reject{invalid_graph};
  if(row.stored.at("value").at("asserted")==true){
   points.insert(std::max(double(from),row.from));
   points.insert(std::min(to,row.to));
  }
 }
 for(const auto& row:equals_rows){
  if(++work>100000)throw Reject{invalid_graph};
  if(row.stored.at("value").at("asserted")==true){
   points.insert(std::max(double(from),row.from));
   points.insert(std::min(to,row.to));
  }
 }
 for(const auto& row:rows){
  const auto& value=row.stored.at("value");
  if(value.at("asserted")==false)continue;
  points.insert(std::max(double(from),row.from));
  points.insert(std::min(to,row.to));
  if(membership_checks.empty())continue;
  const auto key=value.at("object").get<std::string>();
  auto [entry,inserted]=object_types.try_emplace(key);
  if(inserted)for(const auto& type:membership_checks){
   auto spans=membership_spans(host,classes,types,type,key,from,to,work);
   add_points(spans);
   entry->second.emplace(type,std::move(spans));
  }
 }
 const auto min=static_cast<std::size_t>(shape.value("minCount",0));
 const auto max=shape.contains("maxCount")?shape.at("maxCount").get<std::size_t>():native_ontology_assertions::scan_limit;
 const auto qualified_min=static_cast<std::size_t>(shape.value("qualifiedMinCount",0));
 const auto qualified_max=shape.value("qualifiedMaxCount",native_ontology_assertions::scan_limit);
 for(double at:points){
  if(at>=to||!active(focused,at,work))continue;
  std::set<std::string> values;
  for(const auto& row:rows){
   if(++work>100000)throw Reject{invalid_graph};
   if(row.from<=at&&at<row.to&&row.stored.at("value").at("asserted")==true)
    values.insert(row.stored.at("value").at("object").get<std::string>());
  }
  if(values.size()<min||values.size()>max)throw Reject{invalid_graph};
  if(!disjoint_predicate.empty()){
   std::set<std::string> other_values;
   for(const auto& row:disjoint_rows){
    if(++work>100000)throw Reject{invalid_graph};
    if(row.from<=at&&at<row.to&&row.stored.at("value").at("asserted")==true)
     other_values.insert(row.stored.at("value").at("object").get<std::string>());
   }
   for(const auto& value:values)if(other_values.count(value))throw Reject{invalid_graph};
  }
  if(!equals_predicate.empty()){
   std::set<std::string> other_values;
   for(const auto& row:equals_rows){
    if(++work>100000)throw Reject{invalid_graph};
    if(row.from<=at&&at<row.to&&row.stored.at("value").at("asserted")==true)
     other_values.insert(row.stored.at("value").at("object").get<std::string>());
   }
   if(values!=other_values)throw Reject{invalid_graph};
  }
  const auto& required=shape.value("hasValue","");
  if(!required.empty()&&!values.count(required))throw Reject{invalid_graph};
  if(shape.contains("allowedValues")){
   const auto& allowed=shape.at("allowedValues");
   for(const auto& value:values)
    if(std::find(allowed.begin(),allowed.end(),J(value))==allowed.end())throw Reject{invalid_graph};
  }
  if(membership_checks.count(value_class))
   for(const auto& key:values)if(!active(object_types.at(key).at(value_class),at,work))throw Reject{invalid_graph};
  if(shape.contains("orClasses"))for(const auto& key:values){
   bool accepted=false;
   for(const auto& alternative:shape.at("orClasses")){
    const auto type=alternative.get<std::string>();
    if(types.count({range,type})||active(object_types.at(key).at(type),at,work)){accepted=true;break;}
   }
   if(!accepted)throw Reject{invalid_graph};
  }
  if(shape.contains("xoneClasses"))for(const auto& key:values){
   std::size_t matches=0;
   for(const auto& alternative:shape.at("xoneClasses")){
    const auto type=alternative.get<std::string>();
    if(types.count({range,type})||active(object_types.at(key).at(type),at,work))++matches;
   }
   if(matches!=1)throw Reject{invalid_graph};
  }
  if(shape.contains("andClasses"))for(const auto& key:values){
   bool accepted=true;
   for(const auto& required:shape.at("andClasses")){
    const auto type=required.get<std::string>();
    if(!types.count({range,type})&&!active(object_types.at(key).at(type),at,work))accepted=false;
   }
   if(!accepted)throw Reject{invalid_graph};
  }
  if(shape.contains("notClass")){
   const auto type=shape.at("notClass").get<std::string>();
   if(types.count({range,type})){
    if(!values.empty())throw Reject{invalid_graph};
   }else for(const auto& key:values)
    if(active(object_types.at(key).at(type),at,work))throw Reject{invalid_graph};
  }
  if(!qualified_class.empty()){
   std::size_t qualified_count=values.size();
   if(membership_checks.count(qualified_class)||shape.contains("qualifiedValueShapesDisjoint"))
    qualified_count=std::count_if(values.begin(),values.end(),[&](const std::string& key){
     const auto matches=[&](const std::string& type){
      return types.count({range,type})||active(object_types.at(key).at(type),at,work);
     };
     if(!matches(qualified_class))return false;
     if(shape.contains("qualifiedValueShapesDisjoint"))
      for(const auto& sibling:shape.at("qualifiedDisjointClasses"))
       if(matches(sibling.get<std::string>()))return false;
     return true;
    });
   if(qualified_count<qualified_min||qualified_count>qualified_max)throw Reject{invalid_graph};
  }
 }
}
static void check_property_shape(Host& host,const J& shape,const J& classes,const std::string& subject,I from,double to){
 const auto class_id=shape.at("class").get<std::string>();
 const auto& class_schema=classes.at(class_id);
 const auto& descriptor=native_ontology_validation::property_descriptor(classes,class_id,shape.at("property").get<std::string>());
 const auto table=class_schema.at("relation").get<std::string>();
 const auto field=descriptor.at("field").get<std::string>();
 const auto tenant=host.body.at("tenant");
 const auto rows=native_domain::facts(host.db,table,host.revision,from,to,subject);
 std::size_t work=0;
 for(const auto& row:rows){
  if(++work>100000)throw Reject{invalid_graph};
  if(row.value.value("tenant",J(nullptr))!=tenant)continue;
  const bool has_property_value=row.value.contains(field)&&!row.value.at(field).is_null();
  if(shape.contains("equalsProperty")){
   const auto& other_descriptor=native_ontology_validation::property_descriptor(
    classes,class_id,shape.at("equalsProperty").get<std::string>());
   const auto other_field=other_descriptor.at("field").get<std::string>();
   const bool has_other_value=row.value.contains(other_field)&&!row.value.at(other_field).is_null();
   const std::string datatype=shape.at("propertyType")=="string"?
    native_ontology_interchange::iri(native_ontology_interchange::xsd,"string"):
    shape.at("propertyType")=="decimal"?
     native_ontology_interchange::iri(native_ontology_interchange::xsd,"decimal"):
     native_ontology_interchange::iri(native_ontology_interchange::xsd,"integer");
   if(has_property_value!=has_other_value||
      (has_property_value&&has_other_value&&!native_ontology_interchange::same_literal_term(
       row.value.at(field),row.value.at(other_field),datatype)))throw Reject{invalid_graph};
  }
  if(shape.contains("lessThanProperty")&&has_property_value){
   const auto& other_descriptor=native_ontology_validation::property_descriptor(
    classes,class_id,shape.at("lessThanProperty").get<std::string>());
   const auto other_field=other_descriptor.at("field").get<std::string>();
   if(!row.value.contains(other_field)||row.value.at(other_field).is_null())throw Reject{invalid_graph};
   const auto left=typed_values::scalar(row.value.at(field));
   const auto right=typed_values::scalar(row.value.at(other_field));
   const auto expected=shape.at("propertyType")=="decimal"?typed_values::Kind::decimal:typed_values::Kind::bigint;
   if(!left||!right||left.kind!=expected||right.kind!=expected||typed_values::compare(left,right)>=0)
    throw Reject{invalid_graph};
  }
  if(shape.contains("lessThanOrEqualsProperty")&&has_property_value){
   const auto& other_descriptor=native_ontology_validation::property_descriptor(
    classes,class_id,shape.at("lessThanOrEqualsProperty").get<std::string>());
   const auto other_field=other_descriptor.at("field").get<std::string>();
   if(!row.value.contains(other_field)||row.value.at(other_field).is_null())throw Reject{invalid_graph};
   const auto left=typed_values::scalar(row.value.at(field));
   const auto right=typed_values::scalar(row.value.at(other_field));
   const auto expected=shape.at("propertyType")=="decimal"?typed_values::Kind::decimal:typed_values::Kind::bigint;
   if(!left||!right||left.kind!=expected||right.kind!=expected||typed_values::compare(left,right)>0)
    throw Reject{invalid_graph};
  }
  if(!has_property_value){
   if(shape.contains("hasValue"))throw Reject{invalid_graph};
   continue;
  }
  if(shape.contains("datatype")&&
     !native_ontology_interchange::value_matches_datatype(row.value.at(field),shape.at("datatype").get<std::string>()))
   throw Reject{invalid_graph};
  if(shape.contains("allowedValues")&&
     std::find(shape.at("allowedValues").begin(),shape.at("allowedValues").end(),row.value.at(field))==
     shape.at("allowedValues").end())throw Reject{invalid_graph};
  if(shape.at("propertyType")=="string"){
   if(!row.value.at(field).is_string())throw Reject{invalid_graph};
   if(shape.contains("hasValue")&&row.value.at(field)!=shape.at("hasValue"))throw Reject{invalid_graph};
   const auto length=native_ontology_interchange::string_codepoints(row.value.at(field).get_ref<const std::string&>());
   if(shape.contains("minLength")&&length<shape.at("minLength").get<std::size_t>())throw Reject{invalid_graph};
   if(shape.contains("maxLength")&&length>shape.at("maxLength").get<std::size_t>())throw Reject{invalid_graph};
   if(shape.contains("pattern")&&!native_ontology_interchange::string_pattern_matches(
        shape.at("pattern").get_ref<const std::string&>(),row.value.at(field).get_ref<const std::string&>()))
    throw Reject{invalid_graph};
   continue;
  }
  const auto scalar=typed_values::scalar(row.value.at(field));
  const auto expected_kind=shape.at("propertyType")=="decimal"?typed_values::Kind::decimal:typed_values::Kind::bigint;
  if(!scalar||scalar.kind!=expected_kind)throw Reject{invalid_graph};
  if(shape.contains("minInclusive")&&typed_values::compare(scalar,typed_values::scalar(shape.at("minInclusive")))<0)
   throw Reject{invalid_graph};
  if(shape.contains("maxInclusive")&&typed_values::compare(scalar,typed_values::scalar(shape.at("maxInclusive")))>0)
   throw Reject{invalid_graph};
  if(shape.contains("hasValue")&&scalar.text!=typed_values::scalar(shape.at("hasValue")).text)
   throw Reject{invalid_graph};
 }
}
static void check_closed_subject(Host& host,const J& scope,const J& publication,const J& classes,const std::string& type,
                                  const std::set<std::string>& allowed,const std::string& subject,
                                  I from,double to,std::size_t& work){
 const auto types=native_ontology_validation::class_memberships(publication.at("definition"));
 const auto relationships=native_ontology_reasoning::relationship_terms(publication);
 const auto focused=membership_spans(host,classes,types,type,subject,from,to,work);
 if(focused.empty())return;
 for(auto concrete=classes.begin();concrete!=classes.end();++concrete){
  if(!types.count({concrete.key(),type}))continue;
  for(auto owner=classes.begin();owner!=classes.end();++owner){
   if(!types.count({concrete.key(),owner.key()}))continue;
   const auto& descriptor=owner.value();
   const auto rows=native_domain::facts(host.db,descriptor.at("relation").get<std::string>(),host.revision,
                                        from,to,subject);
   for(const auto& row:rows){
    if(++work>100000)throw Reject{invalid_graph};
    if(row.value.value("tenant",J(nullptr))!=scope.at("tenant")||
       row.from>=to||row.to<=double(from))continue;
    bool relevant=false;
    for(const auto& [focus_from,focus_to]:focused){
     if(++work>100000)throw Reject{invalid_graph};
     if(std::max(focus_from,row.from)<std::min(focus_to,row.to)){relevant=true;break;}
    }
    if(!relevant)continue;
    for(const auto& property:descriptor.at("properties")){
     const auto id=property.at("id").get<std::string>();
     if(allowed.count(id))continue;
     const auto field=property.at("field").get<std::string>();
     if(row.value.contains(field)&&!row.value.at(field).is_null())throw Reject{invalid_graph};
    }
   }
  }
 }
 for(const auto& [predicate,relationship]:relationships){
  if(allowed.count(predicate))continue;
  auto predicate_scope=scope;
  predicate_scope["predicate"]=predicate;
  const auto rows=native_ontology_assertions::predicate_rows(host.db,host.revision,predicate_scope,"subject",subject,
                                                               from,to,false);
  for(const auto& row:rows){
   if(++work>100000)throw Reject{invalid_graph};
   const auto& value=row.stored.at("value");
   if(value.at("asserted")!=true||row.from>=to||row.to<=double(from))continue;
   for(const auto& [focus_from,focus_to]:focused){
    if(++work>100000)throw Reject{invalid_graph};
    if(std::max(focus_from,row.from)<std::min(focus_to,row.to))throw Reject{invalid_graph};
   }
  }
 }
}
static void check_imported_shapes(Host& host,const J& publication,const J& classes,I from,double to){
 if(!publication.contains("shapes")||publication.at("shapes").empty())return;
 const auto types=native_ontology_validation::class_memberships(publication.at("definition"));
 const auto relationships=native_ontology_reasoning::relationship_terms(publication);
 std::size_t work=0;
 for(const auto& shape:publication.at("shapes")){
  if(shape.contains("nodeKind")){
   native_ontology_interchange::require_node_kind_alignment(shape,shape.contains("property"));
   if(native_ontology_interchange::node_kind_only_shape(shape))continue;
  }
  if(shape.contains("closedProperties")){
   const auto type=shape.at("class").get<std::string>();
   const auto& properties=shape.at("closedProperties");
   std::set<std::string> allowed;
   for(const auto& property:properties)allowed.insert(property.get<std::string>());
   std::set<std::string> affected;
   for(const auto& edit:host.body.at("edits"))
    affected.insert(entity_edit(edit)?edit.at(2).get<std::string>():edit.at(3).get<std::string>());
   for(const auto& subject:affected)
    check_closed_subject(host,host.body,publication,classes,type,allowed,subject,from,to,work);
  }
  if(shape.value("closedOnly",false))continue;
  if(shape.contains("property")){
   const auto type=shape.at("class").get<std::string>();
   std::set<std::string> affected;
   for(const auto& edit:host.body.at("edits"))if(entity_edit(edit)&&edit.at(1)==type)
    affected.insert(edit.at(2).get<std::string>());
   for(const auto& subject:affected)check_property_shape(host,shape,classes,subject,from,to);
   continue;
  }
  std::set<std::string> affected;
  const auto type=shape.at("class").get<std::string>(),predicate=shape.at("predicate").get<std::string>();
  const auto range=relationships.at(predicate).at("target").get<std::string>();
  std::set<std::string> membership_classes;
  if(shape.contains("qualifiedClass"))membership_classes.insert(shape.at("qualifiedClass").get<std::string>());
  if(shape.contains("qualifiedDisjointClasses"))for(const auto& sibling:shape.at("qualifiedDisjointClasses"))
   membership_classes.insert(sibling.get<std::string>());
  if(shape.contains("valueClass"))membership_classes.insert(shape.at("valueClass").get<std::string>());
  if(shape.contains("orClasses"))for(const auto& alternative:shape.at("orClasses"))
   membership_classes.insert(alternative.get<std::string>());
  if(shape.contains("xoneClasses"))for(const auto& alternative:shape.at("xoneClasses"))
   membership_classes.insert(alternative.get<std::string>());
  if(shape.contains("andClasses"))for(const auto& required:shape.at("andClasses"))
   membership_classes.insert(required.get<std::string>());
  if(shape.contains("notClass"))membership_classes.insert(shape.at("notClass").get<std::string>());
  auto scope=host.body;
  scope["predicate"]=predicate;
  for(const auto& edit:host.body.at("edits")){
   if(entity_edit(edit)){
    const auto& changed_class=edit.at(1).get_ref<const std::string&>();
    const auto& key=edit.at(2).get_ref<const std::string&>();
    if(types.count({changed_class,type}))affected.insert(key);
    for(const auto& target_class:membership_classes)
     if(!types.count({range,target_class})&&types.count({changed_class,target_class})){
      const auto edges=native_ontology_assertions::predicate_rows(host.db,host.revision,scope,"object",key,from,to,false);
      for(const auto& edge:edges){
       if(++work>100000)throw Reject{invalid_graph};
       const auto& value=edge.stored.at("value");
       if(value.at("asserted")==true)affected.insert(value.at("subject").get<std::string>());
      }
     }
   }else{
    const auto [subject,object]=affected_endpoints(shape,edit.at(1));
    if(subject)affected.insert(edit.at(3).get<std::string>());
    if(object)affected.insert(edit.at(4).get<std::string>());
   }
  }
  for(const auto& subject:affected){
   if(shape.contains("targetNode")&&subject!=shape.at("targetNode").get<std::string>())continue;
   check_shape(host,host.body,shape,classes,types,range,subject,from,to,work);
  }
 }
}

static void check_edge(Host& host,const J& edge,const Policy& policy,I base,I from,double to){
 using namespace native_ontology_assertions;
 const auto value=values(edge,host.revision);
 const auto rel=relationship(host.db,host.revision,edge);
 std::size_t work=0;
 const auto subjects=endpoint_spans(host.db,value,rel.subject_relation,"subject",host.revision,from,to,&policy,false,work);
 const auto objects=endpoint_spans(host.db,value,rel.object_relation,"object",host.revision,from,to,&policy,false,work);
 if(!covers(subjects,from,to)||!covers(objects,from,to))
  throw Reject{edge.at("op")=="ontologyRetract"?denied:"rejected: temporal referential integrity"};
 check_entity_revision(host,rel.subject_relation,edge.at("subject").get<std::string>(),base,from,to);
 check_entity_revision(host,rel.object_relation,edge.at("object").get<std::string>(),base,from,to);
 check_edge_revision(host,edge,base,from,to);
}

static int execute(Host& host){
 const auto& body=host.body;
 const auto actor=body.at("actor").get<std::string>();
 const Policy policy(host.db,host.previous,host.at,actor);
 try{
  if(!allowed(policy,body))throw Reject{denied};
  const auto expected_schema=body.at("schemaRevision").get<I>(),base=body.at("dataRevision").get<I>();
  const auto active=native_ontology::record(host.db,native_ontology_schema::active,
                                            native_ontology::key(body,"catalog"),host.previous);
  if(active.is_null()||active.at("version")!=body.at("version")||active.at("schemaRevision")!=expected_schema||
     base<expected_schema||base>host.previous)throw Reject{stale_revision};
  const auto& classes=active.at("classes");
  const auto publication=native_ontology::record(host.db,native_ontology::versions,native_ontology::version_key(body),host.previous);
  const I from=body.value("from",host.at);
  const double to=body.contains("to")?double(body.at("to").get<I>()):INF;
  std::vector<Change> pending;
  std::vector<J> connections,disconnections;
  std::set<std::string> changed_predicates;
  for(const auto& edit:body.at("edits")){
   if(entity_edit(edit)){
    const auto type=edit.at(1).get<std::string>();
    if(!classes.contains(type))throw Reject{invalid_graph};
    collect_entity_changes(pending,host,policy,edit,classes.at(type),base,from,to);
   }else{
    auto edge=edge_body(body,edit,from,to);
    if(!native_ontology_assertions::allowed(policy,native_ontology_assertions::values(edge,host.revision)))
     throw Reject{denied};
    changed_predicates.insert(edit.at(1).get<std::string>());
    (edit.at(0)=="connect"?connections:disconnections).push_back(std::move(edge));
   }
  }
  for(const auto& change:pending){
   host.change=change;
   const auto result=state_replace(host.revision,change.from,change.to,1);
   if(result!=0)return result;
  }
  host.changes=std::move(pending);
  for(const auto* phase:{&disconnections,&connections})for(const auto& edge:*phase){
   check_edge(host,edge,policy,base,from,to);
   const auto result=native_ontology_assertions::execute(host,edge,policy,host.revision);
   if(result!=0)return result==1?0:result;
  }
  check_imported_shapes(host,publication,classes,from,to);
  if(!changed_predicates.empty())native_ontology_reasoning::refresh(host,body,changed_predicates);
 }catch(const Reject& rejection){
  host.outcome=rejection.outcome;
 }catch(const IntegrityReject&){
  host.outcome=invalid_graph;
 }
 // Returning success lets the state machine perform all integrity checks and
 // roll back its own savepoint on any expected graph rejection.
 return 0;
}

static J receipt(Db& db,const J& body,const std::string& actor,I request,I revision,const std::string& outcome){
 Statement query(db.db,"SELECT request_id,log_index,outcome FROM local_receipts "
  "WHERE json_extract(command,'$.actor')=? AND json_extract(command,'$.ik')=? ORDER BY log_index LIMIT 1");
 query.text(1,actor);query.text(2,body.at("ik").get<std::string>());
 if(query.row()&&query.str(2)==outcome){
  request=query.number(0);
  revision=query.number(1);
 }
 return {{"requestId",request},{"revision",revision},{"outcome",outcome}};
}
}



