#pragma once
// Published catalog definitions compile to ordinary named temporal relations.
// Binding metadata and all checks travel with the replicated application state.
namespace native_ontology_schema {
using namespace native_ontology;
using native_query::name;
using native_domain::relation;

constexpr int security_operation=7;
constexpr const char* drafts="@ontology/schema-drafts";
constexpr const char* parts="@ontology/schema-parts";
constexpr const char* adoptions="@ontology/schema-versions";
constexpr const char* active="@ontology/active-schemas";
constexpr const char* bindings="@ontology/relation-bindings";
constexpr const char* generated="@ontology/generated-relations";

static bool mutation(const std::string& op){
 return op=="ontologySchemaDraft"||op=="ontologySchemaPart"||op=="ontologySchemaApply";
}
static bool lookup(const std::string& op){
 return op=="ontologySchemaPreview"||op=="ontologySchemaGet";
}
static I revision(const J& value){
 require(value.is_number_integer()&&value.get<double>()>=0&&value.get<double>()<=SAFE,"Invalid schema revision");
 return value.get<I>();
}
static J mutation_body(const J& input){
 const auto& op=input.at("op");
 J body={{"op",op},{"tenant",sec_name(input.at("tenant"))},{"draft",sec_name(input.at("draft"))},
         {"actor",sec_name(input.at("actor"))},{"ik",native_domain::client_key(input.at("ik"))}};
 if(op=="ontologySchemaDraft"){
  require(input.size()==9,"Invalid schema draft fields");
  body["catalog"]=sec_name(input.at("catalog"));
  body["version"]=sec_name(input.at("version"));
  body["parts"]=count(input.at("parts"),0,max_parts);
 }else if(op=="ontologySchemaPart"){
  require(input.size()==8,"Invalid schema part fields");
  body["index"]=count(input.at("index"),0,max_parts-1);
  auto hex=text(input.at("hex"),2*max_part_bytes);
  require(hex.size()%2==0,"Invalid schema part encoding");
  for(char c:hex)require(raft_pipe::nibble(c)>=0,"Invalid schema part encoding");
  body["hex"]=std::move(hex);
 }else{
  require(input.size()==7,"Invalid schema apply fields");
  body["base"]=revision(input.at("base"));
 }
 return body;
}
static J lookup_body(const J& input){
 const auto& op=input.at("op");
 const bool pinned=input.contains("revision");
 J body={{"op",op},{"tenant",sec_name(input.at("tenant"))}};
 if(op=="ontologySchemaPreview"){
  require(input.size()==(pinned?4u:3u),"Invalid schema preview fields");
  body["draft"]=sec_name(input.at("draft"));
 }else{
  require(input.size()==(pinned?5u:4u),"Invalid schema lookup fields");
  body["catalog"]=sec_name(input.at("catalog"));
  body["version"]=sec_name(input.at("version"));
 }
 if(pinned)body["revision"]=revision(input.at("revision"));
 return body;
}
static bool allowed(const Policy& policy,const J& body){
 if(!policy.tenant_is(body.at("tenant").get<std::string>()))return false;
 if(policy.admin()||policy.has_role("ontology-publisher"))return true;
 return body.at("op")=="ontologySchemaGet"&&
        (policy.has_role("ontology-reader")||policy.has_role("ontology-author")||policy.has_role("ontology-reviewer"));
}

// Short deterministic names fit the public query grammar. Persistent ownership
// checks below treat collisions as conflicts instead of sharing rows.
static std::string stable_name(const char* prefix,const std::string& identity){
 std::uint64_t hash=14695981039346656037ull;
 for(unsigned char c:identity){hash^=c;hash*=1099511628211ull;}
 std::string suffix(16,'0');
 for(auto i=suffix.rbegin();i!=suffix.rend();++i){*i="0123456789abcdef"[hash&15];hash>>=4;}
 return prefix+suffix;
}
static J compile(Db& db,const J& draft,I base){
 const auto published=record(db,versions,version_key(draft),base);
 require(!published.is_null(),"Published ontology version unavailable");
 const auto id=key(draft,"draft");
 const int size=count(draft.at("parts"),0,max_parts);
 J mapping=J::object();
 if(size){
  auto source=assemble(definition_parts(db,id,size,base,parts));
  require(!source.empty(),"Incomplete ontology schema mapping");
  mapping=native_query::parse(source);
  require(mapping.is_object(),"Invalid ontology schema mapping");
 }
 const auto& definition=published.at("definition");
 const auto series=key(draft,"catalog");
 J classes=J::object();
 std::set<std::string> relations;
 for(const auto& term:definition.at("classes")){
  auto class_id=term.at("id").get<std::string>();
  const bool legacy=mapping.contains(class_id);
  const auto explicit_mapping=legacy?mapping.at(class_id):J::object();
  if(legacy)require(explicit_mapping.is_object()&&explicit_mapping.size()==2&&explicit_mapping.at("fields").is_object(),
                    "Invalid legacy class mapping");
  auto table=legacy?relation(explicit_mapping.at("relation")):stable_name("ont_",series+":"+class_id);
  require(table!="inventory"&&relations.emplace(table).second,"Schema relations must be distinct");
  J props=J::array();
  std::set<std::string> fields{"tenant"};
  for(const auto& property:definition.at("properties"))if(property.at("class")==class_id){
   auto property_id=property.at("id").get<std::string>();
   auto field=legacy?name(explicit_mapping.at("fields").at(property_id)):stable_name("p_",property_id);
   require(fields.emplace(field).second,"Schema fields must be distinct");
   props.push_back({{"id",property_id},{"field",field},{"type",property.at("type")},
                    {"required",property.value("required",false)},{"unique",property.value("unique",false)}});
  }
  if(legacy)require(explicit_mapping.at("fields").size()==props.size(),"Unknown legacy property mapping");
  classes[class_id]={{"relation",table},{"legacy",legacy},{"key",J::array({"tenant","entityKey"})},
                     {"properties",std::move(props)}};
 }
 for(auto item=mapping.begin();item!=mapping.end();++item)require(classes.contains(item.key()),"Unknown legacy class mapping");
 return {{"tenant",draft.at("tenant")},{"catalog",draft.at("catalog")},{"version",draft.at("version")},
         {"publicationRevision",published.at("publicationRevision")},{"classes",std::move(classes)},
         {"relationships",definition.at("relationships")}};
}
static J resolve(Db& db,I rev,const J& version,const std::string& class_id){
 const auto schema=record(db,adoptions,version_key(version),rev);
 if(schema.is_null()||!schema.at("classes").contains(class_id))return nullptr;
 return schema.at("classes").at(class_id);
}
static bool matching_plan(J adopted,const J& plan){
 adopted.erase("publisher");
 adopted.erase("schemaRevision");
 return adopted==plan;
}

static bool value_type(const J& value,const std::string& type){
 if(type=="string")return value.is_string();
 if(type=="boolean")return value.is_boolean();
 if(type=="number")return value.is_number()&&std::isfinite(value.get<double>());
 if(type=="integer"){
  if(!value.is_number())return false;
  const auto n=value.get<double>();
  return std::abs(n)<=SAFE&&std::floor(n)==n;
 }
 const auto scalar=typed_values::scalar(value);
 return scalar&&type==typed_values::kind_name(scalar.kind);
}
static void check_row(const J& schema,const J& value){
 std::size_t present=1; // tenant is required by the relation binding.
 for(const auto& p:schema.at("properties")){
  auto v=value.find(p.at("field").get_ref<const std::string&>());
  if(v!=value.end())++present;
  if(v==value.end()||v->is_null())require(!p.at("required").get<bool>(),"Missing required ontology property");
  else require(value_type(*v,p.at("type").get_ref<const std::string&>()),"Wrong ontology property type");
 }
 require(schema.at("legacy").get<bool>()||value.size()==present,"Unknown ontology property");
}
static void check_rows(Db& db,I rev,const J& schema,const std::string& tenant,bool verify_shape){
 using namespace native_query;
 std::vector<std::string> unique_fields;
 for(const auto& p:schema.at("properties"))if(p.at("unique").get<bool>())unique_fields.push_back(p.at("field").get<std::string>());
 if(!verify_shape&&unique_fields.empty())return;
 Statement rows(db.db,"SELECT value_json,valid_from,valid_to FROM temporal_versions "
  "WHERE relation=? AND tx_from<=? AND (tx_to IS NULL OR tx_to>?) AND json_extract(value_json,'$.tenant')=? "
  "ORDER BY valid_from,entity_key");
 rows.text(1,schema.at("relation").get<std::string>());rows.integer(2,rev);rows.integer(3,rev);rows.text(4,tenant);
 std::map<std::pair<std::string,std::string>,double> unique;
 int n=0;
 while(rows.row()){
  require(++n<=20000,"Ontology schema scan limit");
  const auto value=J::parse(rows.str(0));
  if(verify_shape)check_row(schema,value);
  for(const auto& field:unique_fields){
   auto v=value.find(field);
   if(v==value.end()||v->is_null())continue;
   auto& end=unique.try_emplace({field,native_query::semantic_key(*v)},-INF).first->second;
   require(end<=double(rows.number(1)),"Overlapping unique ontology property");
   end=rows.null(2)?INF:double(rows.number(2));
  }
 }
}
static J binding_id(const J& schema,const std::string& class_id){
 return {{"tenant",schema.at("tenant")},{"catalog",schema.at("catalog")},{"class",class_id}};
}
static void verify(Db& db,I rev,I at,const J& schema){
 const auto tenant=schema.at("tenant").get<std::string>();
 const auto series=key(schema,"catalog");
 const auto prior=record(db,active,series,rev);
 if(!prior.is_null()){
  for(auto item=prior.at("classes").begin();item!=prior.at("classes").end();++item){
   const auto& current=schema.at("classes").at(item.key());
   require(current.at("relation")==item.value().at("relation")&&current.at("legacy")==item.value().at("legacy"),
           "Published class relation cannot be rebound");
   for(const auto& old:item.value().at("properties")){
    const auto& props=current.at("properties");
    auto next=std::find_if(props.begin(),props.end(),[&](const J& p){return p.at("id")==old.at("id");});
    require(next!=props.end()&&next->at("field")==old.at("field"),"Published property cannot be rebound");
   }
  }
 }
 for(auto item=schema.at("classes").begin();item!=schema.at("classes").end();++item){
  const auto& desc=item.value();
  const auto table=desc.at("relation").get<std::string>();
  require(!sql_is_managed(db,rev,at,table),"Managed SQL relation cannot be adopted");
  const auto binding=record(db,bindings,tenant+":"+table,rev);
  const auto owner=binding_id(schema,item.key());
  require(binding.is_null()||binding.at("owner")==owner,"Ontology relation is already bound");
  const auto reservation=record(db,generated,table,rev);
  require(reservation.is_null()||reservation==owner,"Generated ontology relation is already reserved");
  if(desc.at("legacy").get<bool>()){
   Statement row(db.db,"SELECT 1 FROM temporal_versions WHERE relation=? AND tx_from<=? AND json_extract(value_json,'$.tenant')=? LIMIT 1");
   row.text(1,table);row.integer(2,rev);row.text(3,tenant);
   require(row.row(),"No previous rows for legacy adoption");
  }else if(reservation.is_null()){
   Statement row(db.db,"SELECT 1 FROM temporal_versions WHERE relation=? AND tx_from<=? LIMIT 1");
   row.text(1,table);row.integer(2,rev);
   require(!row.row(),"Generated ontology relation collides with existing data");
  }
  check_rows(db,rev,desc,tenant,true);
 }
}
static int execute(Host& host){
 const auto& body=host.body;
 const auto actor=body.at("actor").get<std::string>();
 Policy policy(host.db,host.previous,host.at,actor);
 if(!native_ontology_schema::allowed(policy,body))return reject(host,"rejected: authorization denied");
 const auto& op=body.at("op");
 const auto id=key(body,"draft");
 const auto draft=record(host.db,drafts,id,host.previous);
 if(op=="ontologySchemaDraft"){
  J candidate=body;
  candidate.erase("op");candidate.erase("ik");candidate["author"]=actor;candidate.erase("actor");
  if(!draft.is_null())return draft==candidate?0:reject(host,"rejected: ontology schema conflict");
  if(record(host.db,versions,version_key(candidate),host.previous).is_null())
   return reject(host,"rejected: ontology schema conflict");
  store(host,drafts,id,candidate);
  return 0;
 }
 if(draft.is_null())return reject(host,"rejected: ontology schema conflict");
 if(op=="ontologySchemaPart"){
  const auto index=body.at("index").get<int>();
  if(index>=draft.at("parts").get<int>())return reject(host,"rejected: ontology schema conflict");
  const auto slot=id+":"+std::to_string(index);
  J part={{"index",index},{"hex",body.at("hex")}};
  const auto current=record(host.db,parts,slot,host.previous);
  if(!current.is_null())return current==part?0:reject(host,"rejected: ontology schema conflict");
  store(host,parts,slot,part);
  return 0;
 }
 const auto key_at=body.at("base").get<I>();
 if(key_at>host.previous||record(host.db,drafts,id,key_at).is_null())
  return reject(host,"rejected: ontology schema conflict");
 J plan;
 try{
  plan=compile(host.db,draft,key_at);
  const auto already=record(host.db,adoptions,version_key(plan),host.previous);
  if(!already.is_null())return matching_plan(already,plan)?0:reject(host,"rejected: ontology schema conflict");
  const auto series=key(plan,"catalog");
  const auto current=record(host.db,active,series,host.previous);
  if(record(host.db,active,series,key_at)!=current||
     (!current.is_null()&&current.at("publicationRevision")>=plan.at("publicationRevision")))
   return reject(host,"rejected: ontology schema conflict");
  verify(host.db,host.previous,host.at,plan);
 }catch(const std::exception&){return reject(host,"rejected: invalid ontology schema");}
 const auto tenant=plan.at("tenant").get<std::string>();
 for(auto item=plan.at("classes").begin();item!=plan.at("classes").end();++item){
  const auto& desc=item.value();const auto table=desc.at("relation").get<std::string>();
  auto owner=binding_id(plan,item.key());
  store(host,bindings,tenant+":"+table,J{{"owner",owner},{"class",desc}});
  if(!desc.at("legacy").get<bool>()&&record(host.db,generated,table,host.previous).is_null())store(host,generated,table,owner);
 }
 plan["publisher"]=actor;plan["schemaRevision"]=host.revision;
 store(host,active,key(plan,"catalog"),plan);
 store(host,adoptions,version_key(plan),plan);
 native_ontology_dependencies::schema_adopted(host,plan);
 return 0;
}
static J read(Db& db,const J& body,I rev,I at){
 if(body.at("op")=="ontologySchemaGet")return record(db,adoptions,version_key(body),rev);
 const auto draft=record(db,drafts,key(body,"draft"),rev);
 if(draft.is_null())return nullptr;
 auto plan=compile(db,draft,rev);
 auto already=record(db,adoptions,version_key(plan),rev);
 if(already.is_null())verify(db,rev,at,plan);
 else require(matching_plan(already,plan),"Published ontology schema cannot be remapped");
 plan["base"]=rev;
 return plan;
}
static I schema_revision(Db& db,const J& body,I rev){
 const auto draft=record(db,drafts,key(body,"draft"),rev);
 return record(db,adoptions,version_key(draft),rev).at("schemaRevision").get<I>();
}

static void check_writes(Host& host,const std::vector<Change>& changes){
 std::map<std::pair<std::string,std::string>,J> checks;
 for(const auto& change:changes){
  if(!change.set)continue;
  const auto row=J::parse(change.json);
  const auto tenant= row.contains("tenant")&&row.at("tenant").is_string()?row.at("tenant").get<std::string>():"";
  const auto owner=record(host.db,generated,change.relation,host.previous);
  require(owner.is_null()||owner.at("tenant")==tenant,"Generated ontology relation tenant mismatch");
  if(!tenant.empty()){
   const auto value=record(host.db,bindings,tenant+":"+change.relation,host.previous);
   if(!value.is_null()){
    check_row(value.at("class"),row);
    checks.emplace(std::make_pair(tenant,change.relation),value.at("class"));
   }
  }
 }
 for(const auto& [id,schema]:checks)check_rows(host.db,host.revision,schema,id.first,false);
}
}
