#pragma once
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>
#include "publication_bundle.hpp"
#include "governance.hpp"
#if defined(RAFTDB_BPMN_DOCUMENT)
#include "bpmn_document.hpp"
#endif
#if defined(RAFTDB_BPMN_EXECUTION)
#include "token_checkpoint.hpp"
#endif

// Included after the database policy and workflow journal definitions.
namespace secured_workflow {
using native_query::J;
using native_query::require;
using native_domain::sec_name;
namespace workflow_operation_registry {
static bool mutation(const std::string&);
static J mutation_body(J);
static bool allowed(const Host&,const native_domain::Policy&);
static int execute(Host&,const native_domain::Policy&);
static J resolve(Db&,const J&,const J&,I,const native_domain::Policy*,bool historical=true,bool* stale=nullptr);
static J record(Db&,const J&,I);
static J reference(const J&);
static J pinned_reference(const J&);
static J property_value(Db&,const native_domain::Policy&,const J&,const std::string&,I,I,J*);
}
constexpr int security_operation=32;
constexpr char definitions[]="@workflow/definitions";
constexpr char events[]="@workflow/events";
constexpr char drafts[]="@workflow/deployment-drafts";
constexpr char parts[]="@workflow/deployment-parts";
constexpr char engine_registrations[]="@workflow/engine-registrations";
constexpr char engine_checkpoints[]="@workflow/engine-checkpoints";
constexpr char engine_uploads[]="@workflow/engine-detail-uploads";
constexpr char migration_proposals[]="@workflow/migration-proposals";
constexpr char migration_reviews[]="@workflow/migration-reviews";
constexpr char migration_audit[]="@workflow/migration-audit";
constexpr char migration_uploads[]="@workflow/migration-relationship-map-uploads";
static std::string engine_detail_digest(const J&);
constexpr std::size_t engine_detail_part_bytes=96;
constexpr std::size_t engine_detail_max_parts=128;
constexpr std::size_t engine_detail_max_bytes=engine_detail_part_bytes*engine_detail_max_parts;
constexpr std::size_t engine_upload_id_max_chars=36;
constexpr std::size_t engine_source_revision_max_chars=40;
constexpr std::size_t engine_part_idempotency_key_max_chars=24;
constexpr std::size_t engine_finalize_idempotency_key_max_chars=32;
static J record(Db&,const char*,const std::string&,I);
#include "native_migration_relationships.inc"
static std::string engine_id(const J&);
static void validate_engine_scope(const J& body,bool require_catalog=true){
 sec_name(body.at("tenant"));
 sec_name(body.at("engine"));
 if(require_catalog)sec_name(body.at("catalog"));
}
static J assemble_engine_details(Db&,const J&,I);
constexpr const char* decision_operation_id="decision-table-exact-match-v1";
constexpr const char* decision_operation_default_id="decision-table-default-v1";
constexpr const char* decision_operation_feel_decimal_id="decision-table-feel-decimal-v1";
static bool decision_operation_feel_decimal(const std::string& id){
 return id==decision_operation_feel_decimal_id;
}
static bool decision_operation_supported(const std::string& id){
 return id==decision_operation_id||id==decision_operation_default_id||
        decision_operation_feel_decimal(id);
}
static std::optional<std::string> decision_result(const J& operation,
 const std::map<std::string,std::string>& facts,const J* candidate_rows=nullptr){
 std::vector<raftdb::workflow::Rule> rules;
 const J& rows=candidate_rows?*candidate_rows:operation.at("rules");
 for(const auto& row:rows){
  if(!row.is_object()||!row.contains("when")||!row.at("when").is_object()||
     !row.contains("result")||!row.at("result").is_string())
   throw std::invalid_argument("invalid registered decision row");
  raftdb::workflow::Rule rule;rule.result=row.at("result").get<std::string>();
  for(auto condition=row.at("when").begin();condition!=row.at("when").end();++condition){
   if(!condition.value().is_string())throw std::invalid_argument("invalid registered decision condition");
   rule.when.emplace(condition.key(),condition.value().get<std::string>());
  }
  rules.push_back(std::move(rule));
 }
 if(decision_operation_feel_decimal(operation.value("id",std::string())))
  return raftdb::workflow::feel_decimal::decide(rules,facts,operation.at("hitPolicy")=="first");
 return raftdb::workflow::decide(rules,facts,operation.at("hitPolicy")=="first");
}
static bool decision_rule_matches(const J& operation,const J& row,
 const std::map<std::string,std::string>& facts){
 for(auto condition=row.at("when").begin();condition!=row.at("when").end();++condition){
  const auto found=facts.find(condition.key());
  if(found==facts.end())return false;
  if(decision_operation_feel_decimal(operation.value("id",std::string()))){
   if(!raftdb::workflow::feel_decimal::matches(condition.value().get<std::string>(),found->second))return false;
  }else if(found->second!=condition.value().get<std::string>())return false;
 }
 return true;
}
static bool decision_input_valid(const J& operation,const J& bindings,
 const std::string& name,const std::string& value){
 if(decision_operation_feel_decimal(operation.value("id",std::string()))){
  if(!operation.contains("inputTypes")||!operation.at("inputTypes").is_object()||
     !operation.at("inputTypes").contains(name)||operation.at("inputTypes").at(name)!="decimal"||
     !bindings.contains(name)||bindings.at(name).value("type",std::string())!="decimal")return false;
  try{(void)raftdb::workflow::feel_decimal::parse(value);return true;}
  catch(const std::invalid_argument&){return false;}
 }
 return bindings.contains(name)&&bindings.at(name).value("type",std::string())=="string";
}
namespace bundle=raftdb::workflow::publication;

static bool uploading(const std::string& op){
 return op=="workflowDraft"||op=="workflowPart"||op=="workflowDeploy";
}

static bool token_mutation(const std::string& op){
#if defined(RAFTDB_BPMN_EXECUTION)
 return op=="workflowTokenStart"||op=="workflowTokenComplete"||op=="workflowTokenTrigger"||
        op=="workflowTokenFire"||op=="workflowTokenDeliver";
#else
 (void)op;
 return false;
#endif
}

static bool engine_feed_mutation(const std::string& op){
 return op=="workflowEngineRegister"||op=="workflowEngineCheckpoint"||op=="workflowEngineCheckpointFinalize"||op=="workflowEngineDetailBegin"||op=="workflowEngineDetailPart";
}

static bool migration_map_upload_mutation(const std::string& op){
 return op=="workflowMigrationMapBegin"||op=="workflowMigrationMapPart";
}
static bool migration_mutation(const std::string& op){
 return op=="workflowMigrationPropose"||op=="workflowMigrationReview"||op=="workflowMigrationApply";
}
static bool mutation(const std::string& op){
 return migration_mutation(op)||migration_map_upload_mutation(op)||engine_feed_mutation(op)||op=="workflowPublish"||op=="workflowStart"||op=="workflowSignal"||op=="workflowDecision"||uploading(op)||token_mutation(op)||workflow_operation_registry::mutation(op);
}
static int digit(char c){return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:-1;}
static void check_part(const J& input){
 const auto hex=input.at("hex").get<std::string>();
 require(!hex.empty()&&hex.size()%2==0&&hex.size()<=2*bundle::part_bytes,"Invalid workflow part size");
 for(char c:hex)require(digit(c)>=0,"Invalid workflow part encoding");
}

static std::string engine_detail_digest(const J& details){
 static constexpr std::array<std::uint32_t,64> constants={
  0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
  0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
  0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
  0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
  0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
  0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
  0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
  0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2};
 const auto canonical=details.dump();
 std::vector<std::uint8_t> bytes(canonical.begin(),canonical.end());
 const auto bit_length=static_cast<std::uint64_t>(bytes.size())*8;
 bytes.push_back(0x80);
 while(bytes.size()%64!=56)bytes.push_back(0);
 for(int shift=56;shift>=0;shift-=8)bytes.push_back(static_cast<std::uint8_t>(bit_length>>shift));
 std::array<std::uint32_t,8> hash={0x6a09e667,0xbb67ae85,0x3c6ef372,0xa54ff53a,
                                   0x510e527f,0x9b05688c,0x1f83d9ab,0x5be0cd19};
 const auto rotate=[](std::uint32_t x,unsigned n){return (x>>n)|(x<<(32-n));};
 for(std::size_t offset=0;offset<bytes.size();offset+=64){
  std::array<std::uint32_t,64> words{};
  for(std::size_t i=0;i<16;++i){
   const auto at=offset+4*i;
   words[i]=(std::uint32_t(bytes[at])<<24)|(std::uint32_t(bytes[at+1])<<16)|
            (std::uint32_t(bytes[at+2])<<8)|std::uint32_t(bytes[at+3]);
  }
  for(std::size_t i=16;i<words.size();++i){
   const auto s0=rotate(words[i-15],7)^rotate(words[i-15],18)^(words[i-15]>>3);
   const auto s1=rotate(words[i-2],17)^rotate(words[i-2],19)^(words[i-2]>>10);
   words[i]=words[i-16]+s0+words[i-7]+s1;
  }
  auto a=hash[0],b=hash[1],c=hash[2],d=hash[3],e=hash[4],f=hash[5],g=hash[6],h=hash[7];
  for(std::size_t i=0;i<words.size();++i){
   const auto s1=rotate(e,6)^rotate(e,11)^rotate(e,25);
   const auto choice=(e&f)^((~e)&g);
   const auto temp1=h+s1+choice+constants[i]+words[i];
   const auto s0=rotate(a,2)^rotate(a,13)^rotate(a,22);
   const auto majority=(a&b)^(a&c)^(b&c);
   const auto temp2=s0+majority;
   h=g;g=f;f=e;e=d+temp1;d=c;c=b;b=a;a=temp1+temp2;
  }
  hash[0]+=a;hash[1]+=b;hash[2]+=c;hash[3]+=d;
  hash[4]+=e;hash[5]+=f;hash[6]+=g;hash[7]+=h;
 }
 std::string digest;digest.reserve(64);
 for(const auto word:hash)for(int shift=28;shift>=0;shift-=4)
  digest.push_back("0123456789abcdef"[(word>>shift)&0x0f]);
 return digest;
}
static J mutation_body(Db& db,J input){
 const auto op=input.at("op").get<std::string>();
 if(workflow_operation_registry::mutation(op))return workflow_operation_registry::mutation_body(std::move(input));
 if(migration_map_upload_mutation(op)){
  const bool begin=op=="workflowMigrationMapBegin";
  require(input.is_object()&&input.size()==(begin?14u:9u),"Invalid workflow relationship-map upload fields");
  for(const char* item:{"actor","tenant","migrationId","uploadId"})sec_name(input.at(item));
  const auto bounded=[](const J& value,const char* message,std::size_t maximum=22){
   const auto& id=value.get_ref<const std::string&>();
   require(!id.empty()&&id.size()<=maximum,message);
  };
  bounded(input.at("tenant"),"Invalid workflow-map tenant ID");
  bounded(input.at("migrationId"),"Invalid workflow-map migration ID");
  bounded(input.at("uploadId"),"Invalid workflow-map upload ID");
  bounded(input.at("actor"),"Invalid workflow-map actor ID");
  if(begin){
   for(const char* item:{"instance","definition","fromVersion","toVersion"})sec_name(input.at(item));
   bounded(input.at("instance"),"Invalid workflow-map instance ID",30);
   for(const char* item:{"definition","fromVersion","toVersion"})bounded(input.at(item),"Invalid workflow-map scope ID");
   require(input.at("fromVersion")!=input.at("toVersion"),"Invalid workflow-map scope");
   const auto entries=input.at("entryCount"),count=input.at("partCount");
   require(entries.is_number_integer()&&entries.get<double>()>0&&entries.get<double>()<=24,
           "Invalid workflow relationship-map entry count");
   require(count.is_number_integer()&&count.get<double>()>0&&count.get<double>()<=128,
           "Invalid workflow relationship-map part count");
   const auto digest=input.at("mappingDigest");
   require(digest.is_string()&&digest.get_ref<const std::string&>().size()==64&&
           digest.get_ref<const std::string&>().find_first_not_of("0123456789abcdef")==std::string::npos,
           "Invalid workflow relationship-map digest");
  }else{
   const auto index=input.at("partIndex"),part=input.at("partData");
   require(index.is_number_integer()&&index.get<double>()>=0&&index.get<double>()<128,
           "Invalid workflow relationship-map part index");
   require(part.is_string()&&!part.get_ref<const std::string&>().empty()&&
           part.get_ref<const std::string&>().size()<=96,"Workflow relationship-map part exceeds bound");
   for(const unsigned char byte:part.get_ref<const std::string&>())
    require(byte>=0x20,"Workflow relationship-map part contains a raw control byte");
  }
  const auto ik=native_domain::client_key(input.at("ik"));
  require(ik.size()<=24,"Workflow relationship-map idempotency key exceeds frame profile");
  native_query::instant(input.at("ts"));
  input.erase("ts");
  require(input.dump().size()<=512,"Workflow relationship-map command exceeds consensus frame");
  return input;
 }
 if(migration_mutation(op)){
  const bool proposing=op=="workflowMigrationPropose",reviewing=op=="workflowMigrationReview";
  const bool has_mapping=input.contains("relationshipMapping"),has_upload=input.contains("relationshipMappingUpload");
  const bool token_mapping=input.contains("tokenProgramMapping");
  require(!(has_mapping&&has_upload),"Use either inline or uploaded relationship mapping");
  require(!token_mapping||(!has_mapping&&!has_upload&&!input.contains("allowAdditiveFlows")),
          "Token-program migration does not accept graph or ontology mappings");
  require(input.is_object()&&input.size()==(proposing?(13u+(input.contains("allowAdditiveFlows")?1u:0u)+
          (has_mapping||has_upload?1u:0u)+(token_mapping?1u:0u)):reviewing?7u:6u),
          "Invalid workflow migration command fields");
  sec_name(input.at("actor"));sec_name(input.at("tenant"));sec_name(input.at("migrationId"));
  native_domain::client_key(input.at("ik"));native_query::instant(input.at("ts"));
  if(proposing){
   for(const char* item:{"instance","definition","fromVersion","toVersion"})sec_name(input.at(item));
   require(input.at("fromVersion")!=input.at("toVersion"),"Migration requires different workflow versions");
   const auto& ir=input.at("expectedInstanceRevision");const auto& dr=input.at("expectedDataRevision");
   require(ir.is_number_integer()&&ir.get<double>()>=1&&ir.get<double>()<=SAFE,"Invalid workflow case revision");
   require(dr.is_number_integer()&&dr.get<double>()>=0&&dr.get<double>()<=SAFE,"Invalid workflow data revision");
   if(input.contains("allowAdditiveFlows"))
    require(input.at("allowAdditiveFlows").is_boolean(),"Invalid additive workflow-flow option");
   validate_relationship_mapping_request(input);
   if(has_upload){const auto& ref=input.at("relationshipMappingUpload");
    require(ref.is_object()&&ref.size()==3&&ref.at("uploadId").is_string()&&ref.at("entryCount").is_number_integer()&&
     ref.at("entryCount").get<double>()>0&&ref.at("entryCount").get<double>()<=24&&ref.at("digest").is_string()&&
     ref.at("digest").get_ref<const std::string&>().size()==64,"Invalid workflow relationship-map reference");
    sec_name(ref.at("uploadId"));}
   if(token_mapping)
    require(input.at("tokenProgramMapping").is_string()&&
            input.at("tokenProgramMapping")=="identical-source-v1",
            "Unsupported BPMN token migration mapping");
   const auto& steps=input.at("steps");
   require(steps.is_object()&&(token_mapping?steps.empty():!steps.empty())&&steps.size()<=24,
           "Invalid workflow step mapping");
   std::set<std::string> targets;
   for(auto item=steps.begin();item!=steps.end();++item)
    require(targets.insert(sec_name(item.value())).second,"Workflow step mappings must be distinct");
  }else if(reviewing){
   require(input.at("decision").is_string()&&
           (input.at("decision")=="approve"||input.at("decision")=="reject"),
           "Invalid workflow migration review decision");
  }
  input.erase("ts");return input;
 }
 if(engine_feed_mutation(op)){
  if(op=="workflowEngineDetailBegin"){
   require(input.is_object()&&input.size()==10,"Invalid workflow detail begin fields");
   for(const char* item:{"actor","tenant","engine"})sec_name(input.at(item));
   validate_engine_scope(input,false);
   const auto upload_id=input.at("uploadId");
   sec_name(upload_id);
   require(upload_id.is_string()&&!upload_id.get_ref<const std::string&>().empty()&&
           upload_id.get_ref<const std::string&>().size()<=engine_upload_id_max_chars,
           "Invalid workflow detail upload ID");
   native_query::instant(input.at("ts"));
   const auto sequence=input.at("sequence"),count=input.at("partCount");
   require(sequence.is_number_integer()&&sequence.get<double>()>0&&sequence.get<double>()<SAFE,
           "Invalid workflow detail sequence");
   require(count.is_number_integer()&&count.get<double>()>0&&count.get<double>()<=engine_detail_max_parts,
           "Invalid workflow detail part count");
   const auto digest=input.at("detailDigest");
   require(digest.is_string()&&digest.get_ref<const std::string&>().size()==64&&
           digest.get_ref<const std::string&>().find_first_not_of("0123456789abcdef")==std::string::npos,
           "Invalid workflow detail digest");
   native_domain::client_key(input.at("ik"));
   input.erase("ts");
   require(input.dump().size()<=512,"Workflow detail begin exceeds consensus frame");
   return input;
  }
  if(op=="workflowEngineDetailPart"){
   require(input.is_object()&&input.size()==9,"Invalid workflow detail part fields");
   for(const char* item:{"actor","tenant","engine"})sec_name(input.at(item));
   validate_engine_scope(input,false);
   const auto upload_id=input.at("uploadId");
   sec_name(upload_id);
   require(upload_id.is_string()&&!upload_id.get_ref<const std::string&>().empty()&&
           upload_id.get_ref<const std::string&>().size()<=engine_upload_id_max_chars,
           "Invalid workflow detail upload ID");
   const auto part_key=native_domain::client_key(input.at("ik"));
   require(part_key.size()<=engine_part_idempotency_key_max_chars,
           "Workflow detail part idempotency key exceeds frame profile");
   native_query::instant(input.at("ts"));
   const auto index=input.at("partIndex");
   require(index.is_number_integer()&&index.get<double>()>=0&&index.get<double>()<engine_detail_max_parts,
           "Invalid workflow detail part index");
   const auto part=input.at("partData");
   require(part.is_string()&&!part.get_ref<const std::string&>().empty()&&
           part.get_ref<const std::string&>().size()<=engine_detail_part_bytes,
           "Workflow detail part exceeds bound");
   for(const unsigned char byte:part.get_ref<const std::string&>())
    require(byte>=0x20,"Workflow detail part contains a raw control byte");
   input.erase("ts");
   require(input.dump().size()<=512,"Workflow detail part exceeds consensus frame");
   return input;
  }
  const bool registration=op=="workflowEngineRegister";
  const bool uploaded=op=="workflowEngineCheckpointFinalize";
  if(uploaded){
   require(input.is_object()&&input.size()==10,"Invalid workflow checkpoint finalize fields");
   for(const char* item:{"actor","tenant","engine"})sec_name(input.at(item));
   validate_engine_scope(input,false);
   const auto upload_id=input.at("uploadId");
   sec_name(upload_id);
   require(upload_id.is_string()&&!upload_id.get_ref<const std::string&>().empty()&&
           upload_id.get_ref<const std::string&>().size()<=engine_upload_id_max_chars,
           "Invalid workflow detail upload ID");
   const auto finalize_key=native_domain::client_key(input.at("ik"));
   require(finalize_key.size()<=engine_finalize_idempotency_key_max_chars,
           "Workflow checkpoint idempotency key exceeds frame profile");
   native_query::instant(input.at("ts"));
   native_query::instant(input.at("checkpointTime"));
   const auto source=input.at("sourceRevision");
   sec_name(source);
   require(source.is_string()&&!source.get_ref<const std::string&>().empty()&&
           source.get_ref<const std::string&>().size()<=engine_source_revision_max_chars,
           "Invalid workflow engine source revision");
   const auto completeness=input.at("completeness");
   require(completeness.is_number_integer()&&completeness.get<double>()>=0&&completeness.get<double>()<=7,
           "Invalid workflow engine completeness flags");
   const auto fence=db.scalar("SELECT COALESCE(MAX(tx),0) FROM temporal_transactions");
   const auto manifest=record(db,engine_uploads,engine_id(input),fence);
   const auto registration=record(db,engine_registrations,engine_id(input),fence);
   require(!manifest.is_null()&&!registration.is_null()&&
           manifest.value("uploadId",std::string())==upload_id.get<std::string>()&&
           manifest.value("tenant",std::string())==input.at("tenant")&&
           manifest.value("engine",std::string())==input.at("engine")&&
           manifest.value("actor",std::string())==input.at("actor")&&
           registration.value("tenant",std::string())==input.at("tenant")&&
           registration.value("subject",std::string())==input.at("actor"),
           "Workflow detail upload absent or stale");
   input["catalog"]=registration.at("catalog");
   input["sequence"]=manifest.at("sequence");
   input["detailDigest"]=manifest.at("detailDigest");
   input["details"]=assemble_engine_details(db,input,fence);
  }
  const bool has_details=input.contains("details");
  require(input.is_object()&&input.size()==(registration?9u:uploaded?14u:(has_details?18u:17u)),
          "Invalid workflow engine feed fields");
  if(!registration&&!has_details&&!uploaded){
   input["details"]={{"dependencies",J::array()},{"definitions",J::array()},{"cases",J::array()}};
   input["dependenciesComplete"]=false;
   input["definitionsComplete"]=false;
   input["casesComplete"]=false;
   input["detailDigest"]=engine_detail_digest(input.at("details"));
  }
  for(const char* item:{"actor","tenant","engine","catalog"})sec_name(input.at(item));
  validate_engine_scope(input);
  const auto feed_key=native_domain::client_key(input.at("ik"));
  if(uploaded)require(feed_key.size()<=engine_finalize_idempotency_key_max_chars,
                     "Workflow checkpoint idempotency key exceeds frame profile");
  native_query::instant(input.at("ts"));
  if(registration){
   sec_name(input.at("subject"));
   const auto age=input.at("maxCheckpointAge");
   require(age.is_number_integer()&&age.get<double>()>0&&age.get<double>()<=TIME,
           "Invalid workflow engine checkpoint age");
  }else{
   const auto sequence=input.at("sequence");
   require(sequence.is_number_integer()&&sequence.get<double>()>0&&sequence.get<double>()<SAFE,
           "Invalid workflow engine sequence");
   native_query::instant(input.at("checkpointTime"));
   const auto source=input.at("sourceRevision");
   sec_name(source);
   require(source.is_string()&&!source.get_ref<const std::string&>().empty()&&
           source.get_ref<const std::string&>().size()<=engine_source_revision_max_chars,
           "Invalid workflow engine source revision");
   if(uploaded){
    const auto completeness=input.at("completeness");
    require(completeness.is_number_integer()&&completeness.get<double>()>=0&&completeness.get<double>()<=7,
            "Invalid workflow engine completeness flags");
    const auto flags=completeness.get<unsigned>();
    input["dependenciesComplete"]=(flags&1u)!=0;
    input["definitionsComplete"]=(flags&2u)!=0;
    input["casesComplete"]=(flags&4u)!=0;
   }else{
    for(const char* flag:{"dependenciesComplete","definitionsComplete","casesComplete"})
     require(input.at(flag).is_boolean(),"Invalid workflow engine completeness flags");
   }
   const auto digest=input.at("detailDigest");
   require(digest.is_string()&&digest.get_ref<const std::string&>().size()==64&&
           digest.get_ref<const std::string&>().find_first_not_of("0123456789abcdef")==std::string::npos,
           "Invalid workflow engine detail digest");
   if(uploaded){
    input["dependencyCount"]=input.at("details").at("dependencies").size();
    input["definitionCount"]=input.at("details").at("definitions").size();
    input["caseCount"]=input.at("details").at("cases").size();
   }
   for(const char* count:{"dependencyCount","definitionCount","caseCount"}){
    const auto value=input.at(count);
    require(value.is_number_integer()&&value.get<double>()>=0&&value.get<double>()<=1000000,
            "Invalid workflow engine detail count");
   }
   const auto& details=input.at("details");
   require(details.is_object()&&details.size()==3&&details.at("dependencies").is_array()&&
           details.at("definitions").is_array()&&details.at("cases").is_array()&&
           details.at("dependencies").size()<=256&&details.at("definitions").size()<=128&&
           details.at("cases").size()<=256&&details.dump().size()<=engine_detail_max_bytes,
           "Invalid workflow engine checkpoint details");
   auto node=[&](const J& value){
    require(value.is_array()&&value.size()==3,"Invalid external dependency node");
    for(const auto& part:value)require(part.is_string(),"Invalid external dependency node");
    const auto kind=value.at(0).get<std::string>();
    require(kind=="class"||kind=="property"||kind=="relationship"||kind=="rule",
            "Invalid external dependency node");
    sec_name(value.at(1));sec_name(value.at(2));
   };
   for(const auto& dependency:details.at("dependencies")){
    require(dependency.is_object()&&dependency.size()==5&&dependency.contains("source")&&
            dependency.contains("path")&&dependency.contains("definition")&&dependency.contains("version")&&
            dependency.contains("step"),
            "Invalid external dependency detail");
    node(dependency.at("source"));
    const auto& path=dependency.at("path");
    require(path.is_array()&&!path.empty()&&path.size()<=16&&path.front()==dependency.at("source"),
            "Invalid external dependency path");
    for(const auto& item:path)node(item);
    sec_name(dependency.at("definition"));sec_name(dependency.at("step"));
    require(dependency.at("version").is_string(),"Invalid external dependency version");sec_name(dependency.at("version"));
   }
   std::map<std::pair<std::string,std::string>,std::set<std::string>> external_steps;
   std::set<std::string> seen_definitions;
   for(const auto& definition:details.at("definitions")){
    require(definition.is_object()&&definition.size()==8,"Invalid external definition detail");
    for(const char* item:{"definition","version","catalog","ontologyVersion"})sec_name(definition.at(item));
    require(definition.at("catalog")==input.at("catalog"),"External definition catalog mismatch");
    const auto revision_value=definition.at("revision");
    const auto publication=definition.at("publicationRevision");
    const auto schema=definition.at("schemaRevision");
    require(revision_value.is_number_integer()&&revision_value.get<double>()>0&&revision_value.get<double>()<SAFE&&
            publication.is_number_integer()&&publication.get<double>()>0&&publication.get<double>()<SAFE&&
            schema.is_number_integer()&&schema.get<double>()>0&&schema.get<double>()<SAFE,
            "Invalid external definition revision");
    const auto identity=definition.at("definition").get<std::string>()+"\n"+
                        definition.at("version").get<std::string>();
    require(seen_definitions.insert(identity).second,"Duplicate external definition detail");
    const auto& steps=definition.at("steps");
    require(steps.is_object()&&!steps.empty()&&steps.size()<=256,"Invalid external definition graph");
    auto& names=external_steps[{definition.at("definition").get<std::string>(),
                                definition.at("version").get<std::string>()}];
    for(auto item=steps.begin();item!=steps.end();++item){
     sec_name(item.key());
     require(item.value().is_array()&&item.value().size()<=64,"Invalid external definition edge list");
     names.insert(item.key());
     for(const auto& target:item.value()){sec_name(target);require(steps.contains(target.get<std::string>()),"Unresolved external workflow edge");}
    }
   }
   for(const auto& dependency:details.at("dependencies")){
    const auto it=external_steps.find({dependency.at("definition").get<std::string>(),
                                 dependency.at("version").get<std::string>()});
    require(it!=external_steps.end()&&it->second.count(dependency.at("step").get<std::string>()),
            "External dependency has no definition step");
   }
   std::set<std::string> seen_cases;
   for(const auto& external_case:details.at("cases")){
    require(external_case.is_object()&&external_case.size()==6,"Invalid external running case");
    for(const char* item:{"instance","definition","version"})sec_name(external_case.at(item));
    const auto case_identity=external_case.at("definition").get<std::string>()+"\n"+
                             external_case.at("version").get<std::string>()+"\n"+
                             external_case.at("instance").get<std::string>();
    require(seen_cases.insert(case_identity).second,"Duplicate external case detail");
    const auto instance_revision=external_case.at("instanceRevision");
    const auto data_revision=external_case.at("dataRevision");
    require(instance_revision.is_number_integer()&&instance_revision.get<double>()>0&&instance_revision.get<double>()<SAFE&&
            data_revision.is_number_integer()&&data_revision.get<double>()>=0&&data_revision.get<double>()<SAFE,
            "Invalid external case revision");
    const auto def=external_steps.find({external_case.at("definition").get<std::string>(),
                                      external_case.at("version").get<std::string>()});
    const auto& active=external_case.at("activeSteps");
    require(def!=external_steps.end()&&active.is_array()&&!active.empty()&&active.size()<=64,
            "Invalid external active steps");
    for(const auto& step:active){sec_name(step);require(def->second.count(step.get<std::string>()),"Unknown external active step");}
   }
   if(input.at("dependenciesComplete").get<bool>())
    require(input.at("dependencyCount")==details.at("dependencies").size(),"Incomplete external dependency detail");
   if(input.at("definitionsComplete").get<bool>())
    require(input.at("definitionCount")==details.at("definitions").size(),"Incomplete external definition detail");
   if(input.at("casesComplete").get<bool>())
    require(input.at("caseCount")==details.at("cases").size(),"Incomplete external case detail");
   require(digest==engine_detail_digest(details),"Workflow engine detail digest mismatch");
   if(uploaded){
    input.erase("details");
    input.erase("dependencyCount");input.erase("definitionCount");input.erase("caseCount");
    input.erase("dependenciesComplete");input.erase("definitionsComplete");input.erase("casesComplete");
    input.erase("catalog");input.erase("sequence");input.erase("detailDigest");
   }
  }
  input.erase("ts");
  if(uploaded)require(input.dump().size()<=512,"Workflow checkpoint finalize exceeds consensus frame");
  return input;

 }
#if defined(RAFTDB_BPMN_EXECUTION)
 if(token_mutation(op)){
  namespace codec=raftdb::workflow::bpmn::checkpoint_json;
  const bool starting=op=="workflowTokenStart",trigger=op=="workflowTokenTrigger",fire=op=="workflowTokenFire";
  const bool delivering=op=="workflowTokenDeliver";
  require(input.is_object()&&input.size()==(starting?10u:fire?11u:12u),"Invalid BPMN token command fields");
  for(const char* item:{"actor","tenant","instance","definition","version"})sec_name(input.at(item));
  native_domain::client_key(input.at("ik"));
  native_query::instant(input.at("at"));native_query::instant(input.at("ts"));
  if(!starting){
   const auto expected=codec::unsigned_number(input.at("expected"));
   const auto work=delivering?1:codec::unsigned_number(input.at("activation"));
   require(expected>0&&expected<SAFE&&work>0&&work<=SAFE,"Invalid BPMN revision or activation");
  }
  if(trigger||delivering)require(input.at("ref").is_string()&&!input.at("ref").get_ref<const std::string&>().empty()&&
                     input.at("ref").get_ref<const std::string&>().size()<=128,"Invalid BPMN trigger reference");
  if(!fire&&!trigger)(void)codec::values(input.at("values"));
  input.erase("ts");
  return input;
 }
#endif
 const bool publishing=op=="workflowPublish",starting=op=="workflowStart",decision=op=="workflowDecision";
 const auto fields=op=="workflowDraft"?9u:op=="workflowPart"?8u:op=="workflowDeploy"?6u:
                  publishing?6u:starting?9u:11u+(decision&&input.contains("rationale")?1u:0u);
 require(input.is_object()&&input.size()==fields,"Invalid workflow command fields");
 sec_name(input.at("actor"));sec_name(input.at("tenant"));
 native_domain::client_key(input.at("ik"));
 native_query::instant(input.at("ts"));
 if(uploading(op)){
  sec_name(input.at("draft"));
  if(op=="workflowDraft"){
   sec_name(input.at("definition"));sec_name(input.at("version"));
   native_query::count(input.at("parts"),1,bundle::max_parts);
  }else if(op=="workflowPart"){
   native_query::count(input.at("index"),0,bundle::max_parts-1);check_part(input);
  }
 }else if(publishing){
  const auto& graph=input.at("graph");
  require(graph.is_object()&&graph.size()==4,"Invalid workflow definition fields");
  sec_name(graph.at("id"));sec_name(graph.at("version"));
  workflow_replication::definition(db,graph.dump());
 }else{
  sec_name(input.at("instance"));sec_name(input.at("definition"));sec_name(input.at("version"));
  native_query::instant(input.at("at"));
  if(!starting){
   const auto& expected=input.at("expected");
   require(expected.is_number_integer()&&expected.get<double>()>=1&&expected.get<double>()<=SAFE,"Invalid workflow revision");
   if(decision){
    if(input.contains("rationale")){
     const auto& rationale=input.at("rationale");
     require(rationale.is_string(),"Invalid workflow decision rationale");
     const auto& text=rationale.get_ref<const std::string&>();
     require(text.size()<=128,"Invalid workflow decision rationale");
     bool nonblank=false;
     for(std::size_t offset=0;offset<text.size();){
      const auto lead=static_cast<unsigned char>(text[offset++]);
      std::uint32_t point=0;
      if(lead<0x80)point=lead;
      else if((lead&0xe0)==0xc0){
       point=lead&0x1f;point=(point<<6)|(static_cast<unsigned char>(text[offset++])&0x3f);
      }else if((lead&0xf0)==0xe0){
       point=lead&0x0f;point=(point<<6)|(static_cast<unsigned char>(text[offset++])&0x3f);
       point=(point<<6)|(static_cast<unsigned char>(text[offset++])&0x3f);
      }else{
       point=lead&0x07;point=(point<<6)|(static_cast<unsigned char>(text[offset++])&0x3f);
       point=(point<<6)|(static_cast<unsigned char>(text[offset++])&0x3f);
       point=(point<<6)|(static_cast<unsigned char>(text[offset++])&0x3f);
      }
      require(!(point<=0x1f||(point>=0x7f&&point<=0x9f)||point==0x2028||point==0x2029),
              "Invalid workflow decision rationale");
      const bool whitespace=point==0x20||point==0x00a0||point==0x1680||
       (point>=0x2000&&point<=0x200a)||point==0x2028||point==0x2029||
       point==0x202f||point==0x205f||point==0x3000;
      if(!whitespace)nonblank=true;
     }
     require(nonblank,"Invalid workflow decision rationale");
    }
    const auto& values=input.at("values");
    require(values.is_object()&&!values.empty()&&values.size()<=32,"Invalid workflow operation inputs");
    for(auto item=values.begin();item!=values.end();++item){
     sec_name(item.key());
     if(item.value().is_string())
      require(!item.value().get_ref<const std::string&>().empty()&&item.value().get_ref<const std::string&>().size()<=256,
              "Invalid workflow operation input value");
     else{
      require(item.value().is_object()&&item.value().size()==1&&item.value().contains("entity"),
              "Invalid ontology property input reference");
      sec_name(item.value().at("entity"));
     }
    }
   }else sec_name(input.at("event"));
  }
 }
 input.erase("ts");
 return input;
}

static void validate_lookup(const J& input){
 if(input.at("op")=="workflowDraftValidate"){
  require(input.is_object()&&(input.size()==3||(input.size()==4&&input.contains("revision"))),"Invalid workflow draft validation");
  sec_name(input.at("tenant"));sec_name(input.at("draft"));
  if(input.contains("revision")){
   const auto& revision=input.at("revision");
   require(revision.is_number_integer()&&revision.get<double>()>=0&&revision.get<double>()<=SAFE,
           "Invalid workflow draft validation revision");
  }
  return;
 }
 if(input.at("op")=="workflowMigrationPreview"){
  const bool has_upload=input.contains("relationshipMappingUpload");
  const bool token_mapping=input.contains("tokenProgramMapping");
  require(input.size()==9+(input.contains("allowAdditiveFlows")?1u:0u)+
          (input.contains("relationshipMapping")?1u:0u)+(has_upload?2u:0u)+(token_mapping?1u:0u),
          "Invalid workflow migration preview");
  require(!(has_upload&&input.contains("relationshipMapping")),"Use either inline or uploaded relationship mapping");
  if(input.contains("allowAdditiveFlows"))
   require(input.at("allowAdditiveFlows").is_boolean(),"Invalid additive workflow-flow option");
  if(token_mapping)
   require(input.at("tokenProgramMapping").is_string()&&
           input.at("tokenProgramMapping")=="identical-source-v1"&&
           !input.contains("relationshipMapping")&&!has_upload&&!input.contains("allowAdditiveFlows"),
           "Unsupported BPMN token migration mapping");
  validate_relationship_mapping_request(input);
  for(const char* item:{"tenant","instance","definition","fromVersion","toVersion"})sec_name(input.at(item));
  if(has_upload){sec_name(input.at("migrationId"));const auto& ref=input.at("relationshipMappingUpload");
   require(ref.is_object()&&ref.size()==3&&ref.at("uploadId").is_string()&&ref.at("entryCount").is_number_integer()&&
    ref.at("entryCount").get<double>()>0&&ref.at("entryCount").get<double>()<=24&&ref.at("digest").is_string()&&
    ref.at("digest").get_ref<const std::string&>().size()==64,"Invalid workflow relationship-map reference");
   sec_name(ref.at("uploadId"));}
  const auto& ir=input.at("expectedInstanceRevision");const auto& dr=input.at("expectedDataRevision");
  require(ir.is_number_integer()&&ir.get<double>()>=1&&ir.get<double>()<=SAFE,"Invalid workflow case revision");
  require(dr.is_number_integer()&&dr.get<double>()>=0&&dr.get<double>()<=SAFE,"Invalid workflow data revision");
  require(input.at("fromVersion")!=input.at("toVersion"),"Migration requires different workflow versions");
  const auto& steps=input.at("steps");
  require(steps.is_object()&&(token_mapping?steps.empty():!steps.empty())&&steps.size()<=24,
          "Invalid workflow step mapping");
  std::set<std::string> targets;
  for(auto item=steps.begin();item!=steps.end();++item)
   require(targets.insert(sec_name(item.value())).second,"Workflow step mappings must be distinct");
  return;
 }
 if(input.at("op")=="workflowDecisionCandidatePreview"){
  require(input.size()==6+input.contains("revision")+input.contains("candidateHitPolicy")+
          input.contains("candidateDefault"),"Invalid candidate decision preview");
  sec_name(input.at("tenant"));sec_name(input.at("instance"));
  const auto& case_revision=input.at("caseRevision");
  require(case_revision.is_number_integer()&&case_revision.get<double>()>=1&&case_revision.get<double>()<=SAFE,
          "Invalid workflow case revision");
  const auto& selected=input.at("selectedRevision");
  require(selected.is_number_integer()&&selected.get<double>()>=0&&selected.get<double>()<=SAFE,
          "Invalid selected recording revision");
  if(input.contains("revision")){
   const auto& revision=input.at("revision");
   require(revision.is_number_integer()&&revision.get<double>()>=0&&revision.get<double>()<=SAFE,
           "Invalid workflow event revision");
  }
  if(input.contains("candidateHitPolicy"))
   require(input.at("candidateHitPolicy").is_string()&&
           (input.at("candidateHitPolicy")=="first"||input.at("candidateHitPolicy")=="unique"),
           "Invalid candidate hit policy");
  if(input.contains("candidateDefault"))
   sec_name(input.at("candidateDefault"));
  const auto& rows=input.at("candidateRules");
  require(rows.is_array()&&!rows.empty()&&rows.size()<=64&&rows.dump().size()<=4096,
          "Invalid candidate rule table");
  for(const auto& row:rows){
   require(row.is_object()&&row.size()==2&&row.contains("when")&&row.at("when").is_object()&&
           row.at("when").size()<=32&&row.contains("result")&&row.at("result").is_string(),
           "Invalid candidate decision rule");
   sec_name(row.at("result"));
   for(auto item=row.at("when").begin();item!=row.at("when").end();++item){
    sec_name(item.key());
    require(item.value().is_string()&&item.value().get_ref<const std::string&>().size()<=256,
            "Invalid candidate decision condition");
   }
  }
  return;
 }
 if(input.at("op")=="workflowDecisionPreview"){
  require(input.size()==5+input.contains("revision"),"Invalid workflow decision preview");
  sec_name(input.at("tenant"));sec_name(input.at("instance"));
  const auto& case_revision=input.at("caseRevision");
  require(case_revision.is_number_integer()&&case_revision.get<double>()>=1&&case_revision.get<double>()<=SAFE,
          "Invalid workflow case revision");
  const auto& selected=input.at("selectedRevision");
  require(selected.is_number_integer()&&selected.get<double>()>=0&&selected.get<double>()<=SAFE,
          "Invalid selected recording revision");
  if(input.contains("revision")){
   const auto& revision=input.at("revision");
   require(revision.is_number_integer()&&revision.get<double>()>=0&&revision.get<double>()<=SAFE,
           "Invalid workflow event revision");
  }
  return;
 }
 if(input.at("op")=="workflowDecisionExplain"){
  require(input.size()==4+input.contains("revision"),"Invalid workflow decision explanation");
  sec_name(input.at("tenant"));sec_name(input.at("instance"));
  const auto& case_revision=input.at("caseRevision");
  require(case_revision.is_number_integer()&&case_revision.get<double>()>=1&&case_revision.get<double>()<=SAFE,
          "Invalid workflow case revision");
  if(input.contains("revision")){
   const auto& revision=input.at("revision");
   require(revision.is_number_integer()&&revision.get<double>()>=0&&revision.get<double>()<=SAFE,
           "Invalid workflow decision revision");
  }
  return;
 }
 if(input.at("op")=="workflowDefinition"){
  require(input.size()==4+input.contains("revision"),"Invalid workflow definition lookup");
  sec_name(input.at("tenant"));sec_name(input.at("definition"));sec_name(input.at("version"));
  if(input.contains("revision")){
   const auto& revision=input.at("revision");
   require(revision.is_number_integer()&&revision.get<double>()>=0&&revision.get<double>()<=SAFE,"Invalid data revision");
  }
  return;
 }
 const auto n=3u+static_cast<unsigned>(input.contains("revision"))+static_cast<unsigned>(input.contains("at"));
 require(input.is_object()&&input.size()==n,"Invalid workflow state lookup");
 sec_name(input.at("tenant"));sec_name(input.at("instance"));
 if(input.contains("at"))native_query::instant(input.at("at"));
 if(input.contains("revision")){
  const auto& revision=input.at("revision");
  require(revision.is_number_integer()&&revision.get<double>()>=0&&revision.get<double>()<=SAFE,"Invalid data revision");
 }
}

static std::string case_key(const J& body){
 return body.at("tenant").get<std::string>()+"/"+body.at("instance").get<std::string>();
}

static J definition_scope(const J& body){
 const bool publishing=body.value("op",std::string())=="workflowPublish";
 return {{"tenant",body.at("tenant")},
         {"definition",publishing?body.at("graph").at("id"):body.at("definition")},
         {"version",publishing?body.at("graph").at("version"):body.at("version")}};
}
static std::string definition_id(const J& scope){
 return scope.at("tenant").get<std::string>()+"/"+scope.at("definition").get<std::string>()+
        "/"+scope.at("version").get<std::string>();
}
static std::string draft_id(const J& body){
 return body.at("tenant").get<std::string>()+"/"+body.at("draft").get<std::string>();
}
static std::string engine_id(const J& body){
 return body.at("tenant").get<std::string>()+"/"+body.at("engine").get<std::string>();
}
static J record(Db& db,const char* relation,const std::string& id,I revision){
 Statement s(db.db,"SELECT value_json FROM temporal_versions WHERE relation=? AND entity_key=? "
                   "AND tx_from<=? AND (tx_to IS NULL OR tx_to>?)");
 s.text(1,relation);s.text(2,id);s.integer(3,revision);s.integer(4,revision);
 if(!s.row())return nullptr;
 auto result=J::parse(s.str(0));
 require(!s.row(),"Overlapping workflow records");
 return result;
}
static void store(Host& host,const char* relation,const std::string& id,const J& value){
 host.change={relation,id,value.dump(),-TIME,INF,true};
 require(state_replace(host.revision,-TIME,INF,1)==0,"Workflow record write failed");
}
static J publication(Db& db,const J& body,I revision){
 auto scope=definition_scope(body);
 auto value=record(db,definitions,definition_id(scope),revision);
 if(value.is_null())return value;
 for(auto item=scope.begin();item!=scope.end();++item)value[item.key()]=item.value();
 return value;
}
static J task_action_options(Db& db,const J& state,const J& visible,const native_domain::Policy& policy,I revision){
 J actions=J::array();
 if(state.is_null()||!visible.contains("tenant")||!visible.contains("instance")||!visible.contains("definition")||
    !visible.contains("version")||!visible.contains("state")||!visible.contains("terminal")||visible.at("terminal").get<bool>())
  return actions;
 auto scope=definition_scope(visible);scope["instance"]=visible.at("instance");
 if(!policy.write("WorkflowCase",scope))return actions;
 auto model=publication(db,visible,revision);
 if(model.is_null())return actions;
 auto definition=policy.read("WorkflowDefinition",model,false);
 if(definition.is_null()||!definition.contains("graph")||!definition.at("graph").contains("steps")||
    !definition.at("graph").at("steps").is_object())return actions;
 const auto& steps=definition.at("graph").at("steps");
 const auto step=visible.at("state").get<std::string>();
 if(!steps.contains(step)||!steps.at(step).is_object())return actions;
 for(auto edge=steps.at(step).begin();edge!=steps.at(step).end();++edge)
  actions.push_back({{"kind","signal"},{"event",edge.key()}});
 return actions;
}

struct BindingError {const char* category;};
static void binding_require(bool valid,const char* category){if(!valid)throw BindingError{category};}

static J ontology_bindings(Db& db,const J& raw,const J& graph,const J& draft,I revision,
                           const native_domain::Policy* operationPolicy=nullptr,bool historical=true){
 require(raw.is_object()&&raw.size()==2&&raw.at("ontology").is_object()&&raw.at("tasks").is_array(),
         "Invalid workflow ontology bindings");
 const auto& pin=raw.at("ontology");
 require(pin.size()==2,"Invalid workflow ontology pin");
 J scope={{"tenant",draft.at("tenant")},{"catalog",sec_name(pin.at("catalog"))},
          {"version",sec_name(pin.at("version"))}};
 const auto version=native_ontology::record(db,native_ontology::versions,
                        native_ontology::version_key(scope),revision);
 binding_require(!version.is_null(),"ontology-version-missing");
 const auto& definition=version.at("definition");
 require(definition.is_object()&&definition.size()==4,"Invalid published ontology definition");
 std::map<std::string,std::string> properties,rules;
 for(const auto& item:definition.at("properties"))
  properties.emplace(sec_name(item.at("id")),item.at("class").get<std::string>()+":"+item.at("type").get<std::string>());
 for(const auto& item:definition.at("rules"))rules.emplace(sec_name(item.at("id")),"rule");
 const auto& steps=graph.at("steps");
 require(raw.at("tasks").size()<=64,"Too many workflow task bindings");
 J canonical={{"ontology",{{"catalog",scope.at("catalog")},{"version",scope.at("version")},
                            {"publicationRevision",version.at("publicationRevision")}}},
              {"tasks",J::array()}};
 std::set<std::string> elements;
 for(const auto& task:raw.at("tasks")){
  const bool has_rule=task.contains("rule"),has_operation=task.contains("operation");
  require(task.is_object()&&task.size()==3+has_rule+has_operation&&(has_rule||has_operation),
          "Invalid workflow task binding");
  const auto element=sec_name(task.at("element"));
  binding_require(steps.is_object()&&steps.contains(element),"task-reference-unresolved");
  binding_require(elements.insert(element).second,"duplicate-task-binding");
  J mapped={{"element",element}};
  if(has_rule){
   const auto rule=sec_name(task.at("rule"));
   binding_require(rules.count(rule),"rule-reference-unresolved");
   mapped["rule"]=rule;
  }
  for(const char* direction:{"inputs","outputs"}){
   const auto& mappings=task.at(direction);
   require(mappings.is_object()&&mappings.size()<=32,"Invalid workflow property mappings");
   J result=J::object();
   for(auto item=mappings.begin();item!=mappings.end();++item){
    sec_name(item.key());
    const bool has_source=item.value().contains("sourceOperation");
    const bool has_literal=item.value().contains("allowProposedLiteral");
    require(item.value().is_object()&&item.value().size()==2+has_source+has_literal,"Invalid workflow property mapping");
    const auto property=sec_name(item.value().at("property"));
    const auto type=sec_name(item.value().at("type"));
    const auto found=properties.find(property);
    binding_require(found!=properties.end(),"property-reference-unresolved");
    const auto colon=found->second.find(':');
    binding_require(colon!=std::string::npos&&found->second.substr(colon+1)==type,"property-type-mismatch");
    J mapping={{"property",property},{"class",found->second.substr(0,colon)},{"type",type}};
    if(has_literal){
     binding_require(std::string(direction)=="inputs","literal-input-on-output");
     binding_require(item.value().at("allowProposedLiteral").is_boolean(),"literal-input-option-invalid");
     binding_require(type=="string","literal-input-type-mismatch");
     if(item.value().at("allowProposedLiteral").get<bool>())mapping["allowProposedLiteral"]=true;
    }
    if(has_source){
     binding_require(std::string(direction)=="inputs","operation-source-on-output");
     bool stale=false;
     auto operation=workflow_operation_registry::resolve(db,item.value().at("sourceOperation"),scope,revision,
                                                           operationPolicy,historical,&stale);
     binding_require(!operation.is_null(),stale?"operation-registry-pin-stale":"operation-reference-unavailable");
     binding_require(operation.at("property")==property&&operation.at("type")==type&&
                     operation.at("inputClass")==mapping.at("class"),"operation-binding-mismatch");
     mapping["sourceOperation"]=workflow_operation_registry::pinned_reference(operation);
    }
    result[item.key()]=std::move(mapping);
   }
   mapped[direction]=std::move(result);
  }
  if(has_operation){
   const auto& operation=task.at("operation");
   const auto operation_id=operation.is_object()?operation.value("id",std::string()):std::string();
   const bool default_profile=operation_id==decision_operation_default_id;
   const bool feel_decimal_profile=decision_operation_feel_decimal(operation_id);
   require(operation.is_object()&&operation.size()==((default_profile||feel_decimal_profile)?5u:4u)&&
           decision_operation_supported(operation_id)&&
           (operation.at("hitPolicy")=="unique"||operation.at("hitPolicy")=="first")&&
           operation.at("rules").is_array()&&!operation.at("rules").empty()&&operation.at("rules").size()<=64,
           "Invalid registered workflow operation");
   const auto output=sec_name(operation.at("result"));
   require(mapped.at("outputs").contains(output)&&mapped.at("outputs").at(output).at("type")=="string",
           "Registered decision result must map to a string output");
   if(default_profile){
    const auto fallback=sec_name(operation.at("default"));
    require(steps.at(element).contains(fallback),
            "Registered default transition must be outgoing from its task");
   }
   require(mapped.at("inputs").is_object()&&!mapped.at("inputs").empty(),
           "Registered decision operation requires string inputs");
   if(feel_decimal_profile){
    require(operation.contains("inputTypes")&&operation.at("inputTypes").is_object()&&
            !operation.at("inputTypes").empty()&&
            operation.at("inputTypes").size()==mapped.at("inputs").size(),
            "FEEL decimal operation requires declared input types");
    for(auto item=mapped.at("inputs").begin();item!=mapped.at("inputs").end();++item){
     require(item.value().at("type")=="decimal"&&operation.at("inputTypes").contains(item.key())&&
             operation.at("inputTypes").at(item.key())=="decimal",
             "FEEL decimal operation input type mismatch");
    }
   }else for(auto item=mapped.at("inputs").begin();item!=mapped.at("inputs").end();++item)
    require(item.value().at("type")=="string","Registered decision operation requires string inputs");
   J rules=J::array();
   for(const auto& row:operation.at("rules")){
    require(row.is_object()&&row.size()==2&&row.at("when").is_object()&&row.at("when").size()<=32,
            "Invalid registered decision rule");
    const auto result=sec_name(row.at("result"));
    require(steps.at(element).contains(result),"Registered decision result is not a task transition");
    J when=J::object();
    if(feel_decimal_profile)require(row.at("when").size()==mapped.at("inputs").size(),
                                    "FEEL decimal rule must test every declared input");
    for(auto condition=row.at("when").begin();condition!=row.at("when").end();++condition){
     sec_name(condition.key());
     require(mapped.at("inputs").contains(condition.key())&&condition.value().is_string()&&
             condition.value().get_ref<const std::string&>().size()<=256,
             "Registered decision condition does not match a string input");
     if(feel_decimal_profile)
      (void)raftdb::workflow::feel_decimal::parse_tests(condition.value().get<std::string>());
     when[condition.key()]=condition.value();
    }
    rules.push_back({{"when",std::move(when)},{"result",result}});
   }
   mapped["operation"]={{"id",operation_id},{"hitPolicy",operation.at("hitPolicy")},
                        {"result",output},{"rules",std::move(rules)}};
   if(default_profile)mapped["operation"]["default"]=operation.at("default");
   if(feel_decimal_profile)mapped["operation"]["inputTypes"]=operation.at("inputTypes");
  }
  canonical["tasks"].push_back(std::move(mapped));
 }
 return canonical;
}

static void validate_token_io_bindings(const J& bindings){
 require(bindings.is_object()&&bindings.contains("tasks")&&bindings.at("tasks").is_array(),
         "Invalid workflow token bindings");
 for(const auto& task:bindings.at("tasks")){
  require(task.is_object(),"Invalid workflow token task bindings");
  for(const auto* direction:{"inputs","outputs"}){
   require(task.contains(direction)&&task.at(direction).is_object(),
           "Invalid workflow token I/O bindings");
   for(auto mapping_it=task.at(direction).begin();mapping_it!=task.at(direction).end();++mapping_it){
    const auto& mapping=mapping_it.value();
    require(mapping.is_object()&&mapping.contains("type")&&mapping.at("type").is_string(),
            "Invalid workflow token I/O type");
    const auto type=mapping.at("type").get<std::string>();
    const bool supported=type=="string"||type=="boolean"||type=="number"||type=="integer";
    binding_require(supported,direction==std::string("inputs")?
                    "token-input-type-unsupported":"token-output-type-unsupported");
   }
  }
 }
}

static J assembled(Db& db,const J& draft,I revision,J* bindingLookup=nullptr,
                    const native_domain::Policy* operationPolicy=nullptr,bool historical=true,
                    J* definitionMetadata=nullptr){
 const auto id=draft_id(draft);
 const int count=native_query::count(draft.at("parts"),1,bundle::max_parts);
 std::vector<std::string> chunks(count);
 Statement s(db.db,"SELECT value_json FROM temporal_versions WHERE relation=? AND entity_key>=? AND entity_key<? "
                   "AND tx_from<=? AND (tx_to IS NULL OR tx_to>?) ORDER BY entity_key");
 s.text(1,parts);s.text(2,id+":");s.text(3,id+";");s.integer(4,revision);s.integer(5,revision);
 while(s.row()){
  auto part=J::parse(s.str(0));
  auto& slot=chunks[native_query::count(part.at("index"),0,count-1)];
  require(slot.empty(),"Duplicate workflow part");
  check_part(part);slot=part.at("hex").get<std::string>();
 }
 std::string raw;
 for(const auto& hex:chunks){
  require(!hex.empty(),"Incomplete workflow package");
  for(std::size_t i=0;i<hex.size();i+=2)raw+=static_cast<char>(digit(hex[i])*16+digit(hex[i+1]));
 }
 auto package=native_query::parse(raw,bundle::max_bytes);
 if(definitionMetadata){
  *definitionMetadata={{"publisher",draft.value("actor",J(nullptr))}};
  if(package.is_object()&&package.contains("format"))(*definitionMetadata)["format"]=package.at("format");
 }
 require(package.is_object(),"Invalid workflow package");
 if(bindingLookup&&package.contains("bindings")&&package.at("bindings").is_object()&&
    package.at("bindings").contains("ontology")&&package.at("bindings").at("ontology").is_object()){
  const auto& pin=package.at("bindings").at("ontology");
  if(pin.contains("catalog")&&pin.at("catalog").is_string()&&pin.contains("version")&&pin.at("version").is_string())
   *bindingLookup={{"op","ontologyGet"},{"tenant",draft.at("tenant")},
                   {"catalog",pin.at("catalog")},{"version",pin.at("version")}};
 }
 bool token=false;
#if defined(RAFTDB_BPMN_EXECUTION)
 token=package.at("format")==bundle::token_format;
#endif
 if(!token){
  require((package.size()==3||package.size()==4)&&package.at("format")==bundle::format,"Invalid workflow package");
  const auto& graph=package.at("graph");
  require(graph.is_object()&&graph.size()==4&&graph.at("id")==draft.at("definition")&&
          graph.at("version")==draft.at("version"),"Workflow package does not match the draft");
  (void)workflow_replication::definition(db,graph.dump());
  if(package.contains("bindings"))
   package["bindings"]=ontology_bindings(db,package.at("bindings"),graph,draft,revision,operationPolicy,historical);
 }
 const auto& source=package.at("source");
 require(source.is_object()&&source.size()==2,"Invalid workflow source bundle");
 const auto entry=source.at("entry").get<std::string>();
 const auto& files=source.at("files");
 require(bundle::path(entry)&&files.is_object()&&!files.empty()&&files.size()<=64&&files.contains(entry),
         "Invalid workflow source entry");
 for(auto file=files.begin();file!=files.end();++file){
  require(bundle::path(file.key())&&file.value().is_string()&&bundle::valid_base64(file.value().get_ref<const std::string&>()),
          "Invalid workflow source file");
 }
#if defined(RAFTDB_BPMN_EXECUTION)
 if(token){
  require((package.size()==2||package.size()==3)&&files.size()==1,"BPMN token programs require one standalone source file");
  const auto xml=bundle::decode_base64(files.at(entry).get_ref<const std::string&>());
  const auto program=raftdb::workflow::bpmn::Program::compile(xml,draft.at("version").get<std::string>());
  require(program.process()==draft.at("definition"),"BPMN token program does not match the draft");
  if(package.contains("bindings")){
   J graph={{"steps",J::object()}};
   require(package.at("bindings").is_object()&&package.at("bindings").contains("tasks")&&
           package.at("bindings").at("tasks").is_array(),"Invalid workflow ontology bindings");
   for(const auto& task:package.at("bindings").at("tasks")){
    const auto element=sec_name(task.at("element"));
    binding_require(program.has_element(element),"task-reference-unresolved");
    graph["steps"][element]=J::object();
   }
   package["bindings"]=ontology_bindings(db,package.at("bindings"),graph,draft,revision,operationPolicy,historical);
   validate_token_io_bindings(package["bindings"]);
  }
  package["program"]={{"fingerprint",program.fingerprint()},{"sourceXml",program.source()}};
 }
#endif
 return package;
}

static bool draft_definition_visible(const native_domain::Policy& policy,const J& scope,bool historical){
 J projection=scope;
 for(const char* field:{"format","publisher","graph","bundle","bindings"})
  if(!projection.contains(field))projection[field]=nullptr;
 const auto visible=policy.read("WorkflowDefinition",projection,historical);
 for(const char* field:{"tenant","definition","version","format","publisher","graph","bundle","bindings"})
  if(!visible.is_object()||!visible.contains(field))return false;
 return true;
}

static J draft_validation(Db& db,const J& query,const native_domain::Policy& policy,
                          I revision,I checkpoint,bool historical,bool* authorizationDenied=nullptr){
 if(authorizationDenied)*authorizationDenied=false;
 const auto tenant=query.at("tenant").get<std::string>();
 if(!policy.tenant_is(tenant)){
  if(authorizationDenied)*authorizationDenied=true;
  return nullptr;
 }
 const auto draft=record(db,drafts,draft_id(query),revision);
 if(draft.is_null())return nullptr;
 auto scope=definition_scope(draft);
 const auto published=record(db,definitions,definition_id(scope),revision);
 if(published.is_object()){
  for(const char* field:{"format","publisher"})
   if(published.contains(field))scope[field]=published.at(field);
 }
 if(!scope.contains("publisher"))scope["publisher"]=draft.value("actor",J(nullptr));
 if(!draft_definition_visible(policy,scope,historical))return nullptr;
 J bindingLookup;
 J assemblyMetadata={{"publisher",draft.value("actor",J(nullptr))}};
 std::vector<J> diagnostics;
 auto add=[&](const std::string& code,const std::string& message){
  diagnostics.push_back({{"code",code},{"message",message}});
 };
 J package;
 try{
  package=assembled(db,draft,revision,&bindingLookup,&policy,historical,&assemblyMetadata);
 }catch(const BindingError& error){
  if(!bindingLookup.is_null()&&!native_ontology::allowed(policy,bindingLookup)){
   if(authorizationDenied)*authorizationDenied=true;
   return nullptr;
  }
  add(error.category,"Workflow draft binding validation failed");
 }catch(const std::exception& error){
  if(!bindingLookup.is_null()&&!native_ontology::allowed(policy,bindingLookup)){
   if(authorizationDenied)*authorizationDenied=true;
   return nullptr;
  }
  add("draft-package-invalid",error.what());
 }
 if(!bindingLookup.is_null()&&!native_ontology::allowed(policy,bindingLookup)){
  if(authorizationDenied)*authorizationDenied=true;
  return nullptr;
 }
 J inspected=scope;
 for(const char* field:{"format","publisher"})
  if(assemblyMetadata.contains(field))inspected[field]=assemblyMetadata.at(field);
 if(package.is_object()){
  inspected["graph"]=package.value("graph",J(nullptr));
  inspected["bundle"]=package.value("source",J(nullptr));
  inspected["bindings"]=package.value("bindings",J(nullptr));
 }
 if(!draft_definition_visible(policy,inspected,historical))return nullptr;
 I draftRevision=0;
 {
  Statement stored(db.db,"SELECT tx_from FROM temporal_versions WHERE relation=? AND entity_key=? "
                          "AND tx_from<=? AND (tx_to IS NULL OR tx_to>?) ORDER BY tx_from DESC LIMIT 1");
  stored.text(1,drafts);stored.text(2,draft_id(query));stored.integer(3,revision);stored.integer(4,revision);
  if(stored.row())draftRevision=stored.number(0);
 }
#if defined(RAFTDB_BPMN_DOCUMENT)
 if(package.is_object()){
  try{
   std::map<std::string,std::string> sources;
   const auto& source=package.at("source");
   for(auto item=source.at("files").begin();item!=source.at("files").end();++item)
    sources.emplace(item.key(),bundle::decode_base64(item.value().get<std::string>()));
   const auto model=raftdb::workflow::xml::BpmnBundle::from_documents(
     source.at("entry").get<std::string>(),draft.at("version").get<std::string>(),sources);
   if(!package.contains("program")){
    const auto deployment=model.deployment();
    for(const auto& item:deployment.diagnostics)
     diagnostics.push_back({{"code",item.code},{"file",item.element.file},{"element",item.element.id},
                            {"type",item.element.type},{"message",item.reason}});
    if(!deployment.definition)
     add("bpmn-deployment-unavailable","The BPMN source cannot produce the package's event-graph profile");
    else if(native_query::parse(raftdb::workflow::xml::json(*deployment.definition))!=package.at("graph"))
     add("bpmn-graph-mismatch","The BPMN deployment graph does not match the staged graph");
   }else{
    const auto inspection=model.inspect();
    for(const auto& item:inspection.diagnostics)
     diagnostics.push_back({{"code",item.code},{"file",item.element.file},{"element",item.element.id},
                            {"type",item.element.type},{"message",item.reason}});
   }
  }catch(const std::exception& error){
   add("malformed-bpmn",error.what());
  }
 }
#else
 if(package.is_object())add("bpmn-validation-unavailable","This build does not include the BPMN document inspector");
#endif
 const bool ready=package.is_object()&&diagnostics.empty();
 return {{"kind","workflow-draft-validation"},{"tenant",tenant},{"draft",query.at("draft")},
         {"definition",scope.at("definition")},{"version",scope.at("version")},
         {"revision",revision},{"checkpointRevision",checkpoint},{"draftRevision",draftRevision},
         {"freshness",historical?"historical":revision<checkpoint?"stale":"current"},
         {"ready",ready},{"diagnostics",std::move(diagnostics)},
         {"sideEffects",{{"published",false},{"workflowRecordsWritten",false}}}};
}

static J case_state(Db& db,const J& body,I revision,I at){
 const auto prefix=case_key(body);
 Statement s(db.db,"SELECT value_json,valid_from,tx_from FROM temporal_versions "
  "WHERE relation=? AND entity_key>=? AND entity_key<? AND tx_from<=? AND (tx_to IS NULL OR tx_to>?) "
  "AND valid_from<=? AND (valid_to IS NULL OR valid_to>?) ORDER BY tx_from DESC LIMIT 1");
 s.text(1,events);s.text(2,prefix+":");s.text(3,prefix+";");s.integer(4,revision);s.integer(5,revision);
 s.integer(6,at);s.integer(7,at);
 if(!s.row())return nullptr;
 const auto event=J::parse(s.str(0));
 J result={{"tenant",body.at("tenant")},{"instance",body.at("instance")},{"definition",event.at("definition")},
         {"version",event.at("version")},{"state",event.at("to")},{"instanceRevision",event.at("revision")},
         {"terminal",event.at("terminal")==1},{"actor",event.at("actor")},{"validFrom",s.number(1)},{"dataRevision",s.number(2)}};
#if defined(RAFTDB_BPMN_EXECUTION)
 if(event.contains("projection")){
  result.update(event.at("projection"));
  result["programFingerprint"]=event.at("checkpoint").at("program");
 }
#endif
 if(event.contains("decision"))result["decision"]=event.at("decision");
 return result;
}

static bool migration_visible_case(const J& row){
 for(const char* field:{"tenant","instance","definition","version","state","instanceRevision","terminal","validFrom","dataRevision"})
  if(!row.is_object()||!row.contains(field))return false;
 return true;
}
static bool migration_visible_model(const J& row){
 for(const char* field:{"tenant","definition","version","graph","format","profile","revision"})
  if(!row.is_object()||!row.contains(field))return false;
 return true;
}
static const J* migration_task(const J& model,const std::string& step){
 if(!model.contains("bindings"))return nullptr;
 const auto& bindings=model.at("bindings");
 if(!bindings.is_object()||!bindings.contains("tasks")||!bindings.at("tasks").is_array())return nullptr;
 const J* found=nullptr;
 for(const auto& task:bindings.at("tasks")){
  if(!task.is_object()||!task.contains("element")||!task.at("element").is_string())return nullptr;
  if(task.at("element")==step){if(found)return nullptr;found=&task;}
 }
 return found;
}
static J migration_preview(Db& db,const J& query,const native_domain::Policy& policy,I data_revision,I fence,I at){
 try{
  const auto tenant=query.at("tenant").get<std::string>();
  if(!policy.tenant_is(tenant))return nullptr;
  const auto state=case_state(db,query,data_revision,at);
  if(state.is_null())return nullptr;
  const auto visible=policy.read("WorkflowCase",state,false);
  if(!migration_visible_case(visible))return nullptr;
  const J from_scope={{"tenant",query.at("tenant")},{"definition",query.at("definition")},{"version",query.at("fromVersion")}};
  const J to_scope={{"tenant",query.at("tenant")},{"definition",query.at("definition")},{"version",query.at("toVersion")}};
  const auto source=publication(db,from_scope,data_revision),target=publication(db,to_scope,data_revision);
  if(source.is_null()||target.is_null())return nullptr;
  const auto old_model=policy.read("WorkflowDefinition",source,false),new_model=policy.read("WorkflowDefinition",target,false);
  if(query.contains("tokenProgramMapping")){
#if defined(RAFTDB_BPMN_EXECUTION)
   using namespace raftdb::workflow::bpmn;
   namespace codec=raftdb::workflow::bpmn::checkpoint_json;
   auto incompatible=[](const char* code){return J{{"kind","workflow-migration-preview"},{"ready",false},{"code",code}};};
   if(query.at("tokenProgramMapping")!="identical-source-v1")
    return incompatible("unsupported-workflow-profile");
   if(visible.at("definition")!=query.at("definition")||visible.at("version")!=query.at("fromVersion")||
      visible.at("instanceRevision")!=query.at("expectedInstanceRevision")||
      visible.at("dataRevision")!=query.at("expectedDataRevision"))
    return incompatible("stale-case-checkpoint");
   if(visible.at("terminal").get<bool>())
    return incompatible("case-terminal");
   for(const auto* model:{&old_model,&new_model})
    for(const char* field:{"tenant","definition","version","format","revision","program"})
     if(!model->is_object()||!model->contains(field))return nullptr;
   if(old_model.at("format")!=bundle::token_format||new_model.at("format")!=bundle::token_format||
      !old_model.at("program").is_object()||!new_model.at("program").is_object()||
      !old_model.at("program").contains("sourceXml")||!new_model.at("program").contains("sourceXml")||
      !old_model.at("program").contains("fingerprint")||!new_model.at("program").contains("fingerprint"))
    return incompatible("unsupported-workflow-profile");
   if(old_model.at("tenant")!=tenant||new_model.at("tenant")!=tenant||
      old_model.at("definition")!=query.at("definition")||new_model.at("definition")!=query.at("definition")||
      old_model.at("version")!=query.at("fromVersion")||new_model.at("version")!=query.at("toVersion"))
    return nullptr;
   if((source.contains("bindings")&&!old_model.contains("bindings"))||
      (target.contains("bindings")&&!new_model.contains("bindings")))return nullptr;
   if(old_model.value("bindings",J())!=new_model.value("bindings",J()))
    return incompatible("incompatible-workflow-binding");
   const auto& old_program_data=old_model.at("program");
   const auto& new_program_data=new_model.at("program");
   if(!old_program_data.at("sourceXml").is_string()||!new_program_data.at("sourceXml").is_string()||
      old_program_data.at("sourceXml")!=new_program_data.at("sourceXml"))
    return incompatible("incompatible-token-program");
   const auto source_program=Program::compile(old_program_data.at("sourceXml").get<std::string>(),
                                              query.at("fromVersion").get<std::string>());
   const auto target_program=Program::compile(new_program_data.at("sourceXml").get<std::string>(),
                                              query.at("toVersion").get<std::string>());
   if(source_program.process()!=query.at("definition").get<std::string>()||
      target_program.process()!=query.at("definition").get<std::string>()||
      source_program.fingerprint()!=old_program_data.at("fingerprint")||
      target_program.fingerprint()!=new_program_data.at("fingerprint"))
    return nullptr;
   if(!visible.contains("programFingerprint")||
      visible.at("programFingerprint")!=source_program.fingerprint())
    return incompatible("stale-token-checkpoint");
   const auto expected=query.at("expectedInstanceRevision").get<std::uint64_t>();
   const auto previous=record(db,events,case_key(query)+":"+std::to_string(expected),data_revision);
   if(previous.is_null()||!previous.contains("checkpoint")||!previous.contains("projection")||
      previous.value("instance",std::string())!=case_key(query)||
      previous.value("revision",std::uint64_t(0))!=expected||
      previous.value("version",std::string())!=query.at("fromVersion").get<std::string>()||
      previous.value("definition",std::string())!=query.at("definition").get<std::string>())
    return incompatible("stale-token-checkpoint");
   auto saved=codec::decode(previous.at("checkpoint"));
   if(saved.program!=source_program.fingerprint())return incompatible("stale-token-checkpoint");
   const auto source_execution=Execution::restore(source_program,saved);
   if(codec::status_name(source_execution.snapshot().status)!=visible.at("state").get<std::string>())
    return incompatible("stale-token-checkpoint");
   saved.program=target_program.fingerprint();
   const auto target_execution=Execution::restore(target_program,saved);
   const auto target_snapshot=target_execution.snapshot();
   if(codec::status_name(target_snapshot.status)!=visible.at("state").get<std::string>())
    return incompatible("incompatible-token-checkpoint");
   auto expected_target_checkpoint=codec::encode(source_execution.checkpoint());
   expected_target_checkpoint["program"]=target_program.fingerprint();
   if(codec::encode(target_execution.checkpoint())!=expected_target_checkpoint)
    return incompatible("incompatible-token-checkpoint");
   const auto relationship_check=migration_relationship_mapping(db,query,old_model,new_model,policy,data_revision,fence);
   if(!relationship_check.is_object())return nullptr;
   if(!relationship_check.value("ready",false))
    return {{"kind","workflow-migration-preview"},{"ready",false},
     {"code",relationship_check.value("code",std::string("incompatible-workflow-binding"))}};
   return {{"kind","workflow-migration-preview"},{"ready",true},
    {"tokenProgramMapping","identical-source-v1"},
    {"sourceProgramFingerprint",source_program.fingerprint()},
    {"targetProgramFingerprint",target_program.fingerprint()},
    {"tokenState",visible.at("state")},{"observedRevision",data_revision},
    {"checkpoint",{{"instanceRevision",visible.at("instanceRevision")},
                   {"dataRevision",visible.at("dataRevision")},{"fenceRevision",fence}}},
    {"source",{{"definition",visible.at("definition")},{"version",visible.at("version")},
               {"revision",old_model.at("revision")}}},
    {"target",{{"definition",new_model.at("definition")},{"version",new_model.at("version")},
               {"revision",new_model.at("revision")}}},
    {"steps",J::object()},{"relationshipBound",relationship_check.value("bound",false)},
    {"relationshipMapping",relationship_check.value("mapping",J::object())},
    {"relationshipMappingUpload",query.value("relationshipMappingUpload",J())},
    {"relationshipSourcePublicationRevision",relationship_check.value("sourcePublicationRevision",J())},
    {"relationshipTargetPublicationRevision",relationship_check.value("targetPublicationRevision",J())}};
#else
   return {{"kind","workflow-migration-preview"},{"ready",false},{"code","unsupported-workflow-profile"}};
#endif
  }
  if(!migration_visible_model(old_model)||!migration_visible_model(new_model))return nullptr;
  if((source.contains("bindings")&&!old_model.contains("bindings"))||
     (target.contains("bindings")&&!new_model.contains("bindings")))return nullptr;
  if(old_model.at("tenant")!=tenant||new_model.at("tenant")!=tenant||
     old_model.at("definition")!=query.at("definition")||new_model.at("definition")!=query.at("definition")||
     old_model.at("version")!=query.at("fromVersion")||new_model.at("version")!=query.at("toVersion"))return nullptr;
  if(visible.at("definition")!=query.at("definition")||visible.at("version")!=query.at("fromVersion")||
     visible.at("instanceRevision")!=query.at("expectedInstanceRevision")||
     visible.at("dataRevision")!=query.at("expectedDataRevision"))
   return {{"kind","workflow-migration-preview"},{"ready",false},{"code","stale-case-checkpoint"}};
  if(visible.at("terminal").get<bool>())
   return {{"kind","workflow-migration-preview"},{"ready",false},{"code","case-terminal"}};
  auto supported=[](const J& model){return model.value("format",std::string())==bundle::format&&
   model.at("profile").is_object()&&model.at("profile").value("bpmn",std::string())=="linear-event-graph-v1"&&
   !model.contains("program");};
  if(!supported(old_model)||!supported(new_model))
   return {{"kind","workflow-migration-preview"},{"ready",false},{"code","unsupported-workflow-profile"}};
  const auto& old_graph=old_model.at("graph");const auto& new_graph=new_model.at("graph");
  if(!old_graph.is_object()||!new_graph.is_object()||!old_graph.contains("steps")||!new_graph.contains("steps")||
     !old_graph.at("steps").is_object()||!new_graph.at("steps").is_object())
   return {{"kind","workflow-migration-preview"},{"ready",false},{"code","incompatible-workflow-mapping"}};
  auto walk=[](const J& graph,const std::string& start,std::set<std::string>& visited)->bool{
   const auto& steps=graph.at("steps");if(!steps.contains(start))return false;
   std::vector<std::string> pending{start};visited.insert(start);std::size_t edges=0;
   for(std::size_t i=0;i<pending.size();++i){
    if(pending.size()>24)return false;
    const auto& flows=steps.at(pending[i]);if(!flows.is_object())return false;
    for(auto flow=flows.begin();flow!=flows.end();++flow){
     if(++edges>512||!flow.value().is_string())return false;
     const auto next=flow.value().get<std::string>();if(!steps.contains(next))return false;
     if(visited.insert(next).second)pending.push_back(next);
    }
   }
   return true;
  };
  const auto active=visible.at("state").get<std::string>();
  std::set<std::string> old_nodes,new_nodes;
  if(!walk(old_graph,active,old_nodes))
   return {{"kind","workflow-migration-preview"},{"ready",false},{"code","incompatible-workflow-mapping"}};
  const auto& supplied=query.at("steps");
  if(old_nodes.size()>24||supplied.size()!=old_nodes.size())
   return {{"kind","workflow-migration-preview"},{"ready",false},{"code","incomplete-step-mapping"}};
  std::map<std::string,std::string> mapping;std::set<std::string> mapped;
  for(auto item=supplied.begin();item!=supplied.end();++item){
   const auto from=sec_name(J(item.key())),to=sec_name(item.value());
   if(!old_nodes.count(from)||!mapped.insert(to).second)
    return {{"kind","workflow-migration-preview"},{"ready",false},{"code","incompatible-workflow-mapping"}};
   mapping.emplace(from,to);
  }
  auto active_target=mapping.find(active);
  if(active_target==mapping.end()||!walk(new_graph,active_target->second,new_nodes))
   return {{"kind","workflow-migration-preview"},{"ready",false},{"code","incompatible-workflow-mapping"}};
  std::set<std::string> additive_steps;
  for(const auto& step:new_nodes)if(!mapped.count(step))additive_steps.insert(step);
  const bool allow_additive=query.value("allowAdditiveFlows",false);
  if(!additive_steps.empty()&&!allow_additive)
   return {{"kind","workflow-migration-preview"},{"ready",false},{"code","incompatible-workflow-mapping"}};
  const auto relationship_check=migration_relationship_mapping(db,query,old_model,new_model,policy,data_revision,fence);
  if(!relationship_check.is_object())return nullptr;
  if(!relationship_check.value("ready",false))
   return {{"kind","workflow-migration-preview"},{"ready",false},
           {"code",relationship_check.value("code",std::string("incompatible-workflow-binding"))}};
  const J relationship_mapping=relationship_check.at("mapping");
  const bool relationship_bound=relationship_check.value("bound",false);
  const J relationship_source_publication_revision=
    relationship_check.value("sourcePublicationRevision",J());
  const J relationship_target_publication_revision=
    relationship_check.value("targetPublicationRevision",J());
  const bool old_bindings=old_model.contains("bindings"),new_bindings=new_model.contains("bindings");
  if(old_bindings&&new_bindings){
   const auto& a=old_model.at("bindings");const auto& b=new_model.at("bindings");
   if(!a.is_object()||!b.is_object()||!a.contains("tasks")||!b.contains("tasks")||
      !a.at("tasks").is_array()||!b.at("tasks").is_array())
    return {{"kind","workflow-migration-preview"},{"ready",false},{"code","incompatible-workflow-binding"}};
  }
  for(const auto& from:old_nodes){
   const auto& flows=old_graph.at("steps").at(from);const auto& mapped_flows=new_graph.at("steps").at(mapping.at(from));
   if(!flows.is_object()||!mapped_flows.is_object()||mapped_flows.size()<flows.size())
    return {{"kind","workflow-migration-preview"},{"ready",false},{"code","incompatible-workflow-mapping"}};
   for(auto flow=flows.begin();flow!=flows.end();++flow){
    if(!mapped_flows.contains(flow.key())||!flow.value().is_string()||
       !mapping.count(flow.value().get<std::string>())||
       mapped_flows.at(flow.key())!=mapping.at(flow.value().get<std::string>()))
     return {{"kind","workflow-migration-preview"},{"ready",false},{"code","incompatible-workflow-mapping"}};
   }
   for(auto flow=mapped_flows.begin();flow!=mapped_flows.end();++flow){
    if(!flows.contains(flow.key())&&
       (!allow_additive||!flow.value().is_string()||!additive_steps.count(flow.value().get<std::string>())))
     return {{"kind","workflow-migration-preview"},{"ready",false},{"code","incompatible-workflow-mapping"}};
   }
   const auto* old_task=migration_task(old_model,from);const auto* new_task=migration_task(new_model,mapping.at(from));
   if((old_task==nullptr)!=(new_task==nullptr))
    return {{"kind","workflow-migration-preview"},{"ready",false},{"code","incompatible-workflow-binding"}};
   if(old_task){auto a=*old_task,b=*new_task;a.erase("element");b.erase("element");if(a!=b)
    return {{"kind","workflow-migration-preview"},{"ready",false},{"code","incompatible-workflow-binding"}};}
  }
  for(const auto& step:additive_steps){
   const auto& flows=new_graph.at("steps").at(step);
   if(!flows.is_object())return {{"kind","workflow-migration-preview"},{"ready",false},{"code","incompatible-workflow-mapping"}};
   for(auto flow=flows.begin();flow!=flows.end();++flow)
    if(!flow.value().is_string()||!additive_steps.count(flow.value().get<std::string>()))
     return {{"kind","workflow-migration-preview"},{"ready",false},{"code","incompatible-workflow-mapping"}};
  }
  J output=J::object();for(const auto& item:mapping)output[item.first]=item.second;
  J additions=J::array();for(const auto& step:additive_steps)additions.push_back(step);
  return {{"kind","workflow-migration-preview"},{"ready",true},{"allowAdditiveFlows",allow_additive},
   {"additiveSteps",std::move(additions)},{"observedRevision",data_revision},
   {"checkpoint",{{"instanceRevision",visible.at("instanceRevision")},{"dataRevision",visible.at("dataRevision")},{"fenceRevision",fence}}},
   {"source",{{"definition",visible.at("definition")},{"version",visible.at("version")},{"revision",old_model.at("revision")}}},
   {"target",{{"definition",new_model.at("definition")},{"version",new_model.at("version")},{"revision",new_model.at("revision")}}},
   {"activeStep",active},{"targetActiveStep",active_target->second},{"steps",std::move(output)},
   {"relationshipBound",relationship_bound},{"relationshipMapping",relationship_mapping},
    {"relationshipMappingUpload",query.value("relationshipMappingUpload",J())},
   {"relationshipSourcePublicationRevision",relationship_source_publication_revision},
   {"relationshipTargetPublicationRevision",relationship_target_publication_revision}};
 }catch(const std::exception&){return nullptr;}
}

static std::string migration_key(const J& value){
 return value.at("tenant").get<std::string>()+"/"+value.at("migrationId").get<std::string>();
}
static J migration_query(const J& proposal){
 J query={{"op","workflowMigrationPreview"},{"tenant",proposal.at("tenant")},
         {"instance",proposal.at("instance")},{"definition",proposal.at("definition")},
         {"fromVersion",proposal.at("fromVersion")},{"toVersion",proposal.at("toVersion")},
         {"expectedInstanceRevision",proposal.at("expectedInstanceRevision")},
         {"expectedDataRevision",proposal.at("expectedDataRevision")},{"steps",proposal.at("steps")},
         {"allowAdditiveFlows",proposal.value("allowAdditiveFlows",false)},
         {"relationshipMapping",proposal.value("relationshipMapping",J::object())}};
 if(proposal.contains("tokenProgramMapping"))query["tokenProgramMapping"]=proposal.at("tokenProgramMapping");
 if(proposal.contains("relationshipMappingUpload")){
  query["migrationId"]=proposal.at("migrationId");
  query["relationshipMappingUpload"]=proposal.at("relationshipMappingUpload");
  query.erase("relationshipMapping");
 }
 return query;
}
static J migration_case_scope(const J& proposal,const char* version){
 return {{"tenant",proposal.at("tenant")},{"instance",proposal.at("instance")},
         {"definition",proposal.at("definition")},{"version",proposal.at(version)}};
}
static J migration_review_scope(const J& proposal){
 return {{"tenant",proposal.at("tenant")},{"instance",proposal.at("instance")},
         {"migrationId",proposal.at("migrationId")},{"definition",proposal.at("definition")},
         {"fromVersion",proposal.at("fromVersion")},{"toVersion",proposal.at("toVersion")}};
}
static bool migration_case_write_access(const native_domain::Policy& policy,const J& proposal){
 return policy.write("WorkflowCase",migration_case_scope(proposal,"fromVersion"))&&
        policy.write("WorkflowCase",migration_case_scope(proposal,"toVersion"));
}
static bool migration_preview_ready(Db& db,const J& proposal,const native_domain::Policy& policy,I revision,I fence){
 const auto result=migration_preview(db,migration_query(proposal),policy,revision,fence,TIME);
 if(!result.is_object()||!result.value("ready",false))return false;
 if(proposal.contains("relationshipMapping")&&
    result.value("relationshipMapping",J::object())!=proposal.at("relationshipMapping"))return false;
 if(proposal.contains("relationshipMappingUpload")&&
    result.value("relationshipMappingUpload",J())!=proposal.at("relationshipMappingUpload"))return false;
 if(proposal.contains("relationshipBound")&&
    result.value("relationshipBound",false)!=proposal.at("relationshipBound"))return false;
 if(proposal.contains("relationshipSourcePublicationRevision")&&
    result.value("relationshipSourcePublicationRevision",J())!=
      proposal.at("relationshipSourcePublicationRevision"))return false;
 if(proposal.contains("relationshipTargetPublicationRevision")&&
    result.value("relationshipTargetPublicationRevision",J())!=
      proposal.at("relationshipTargetPublicationRevision"))return false;
 if(proposal.contains("tokenProgramMapping")&&
    (result.value("tokenProgramMapping",std::string())!=proposal.at("tokenProgramMapping")||
     result.value("sourceProgramFingerprint",std::string())!=proposal.value("sourceProgramFingerprint",std::string())||
     result.value("targetProgramFingerprint",std::string())!=proposal.value("targetProgramFingerprint",std::string())))
  return false;
 return true;
}
static J migration_proposal_record(const J& body,const std::string& actor,I revision){
 J proposal={{"tenant",body.at("tenant")},{"migrationId",body.at("migrationId")},
         {"instance",body.at("instance")},{"definition",body.at("definition")},
         {"fromVersion",body.at("fromVersion")},{"toVersion",body.at("toVersion")},
         {"expectedInstanceRevision",body.at("expectedInstanceRevision")},
         {"expectedDataRevision",body.at("expectedDataRevision")},{"steps",body.at("steps")},
         {"allowAdditiveFlows",body.value("allowAdditiveFlows",false)},
         {"relationshipMapping",body.value("relationshipMapping",J::object())},
         {"relationshipMappingRequest",body.value("relationshipMapping",J::object())},
         {"author",actor},{"createdRevision",revision}};
 if(body.contains("tokenProgramMapping"))proposal["tokenProgramMapping"]=body.at("tokenProgramMapping");
 if(body.contains("relationshipMappingUpload"))proposal["relationshipMappingUpload"]=body.at("relationshipMappingUpload");
 return proposal;
}
static bool migration_write_access(const native_domain::Policy& policy,const J& proposal){
 return migration_case_write_access(policy,proposal)&&
        policy.write("WorkflowMigrationProposal",migration_review_scope(proposal));
}
static bool migration_review_access(const native_domain::Policy& policy,const J& proposal){
 return migration_case_write_access(policy,proposal)&&
        policy.write("WorkflowMigrationReview",migration_review_scope(proposal));
}

struct Upload {
 J draft,package,bindingLookup;
 std::string diagnostic;
};
static Upload upload(Host& host){
 const auto& body=host.body;
 Upload context;
 if(body.at("op")=="workflowDraft"){
  context.draft=definition_scope(body);
  for(const char* item:{"draft","parts","actor"})context.draft[item]=body.at(item);
 }else{
  context.draft=record(host.db,drafts,draft_id(body),host.previous);
  if(context.draft.is_null()||context.draft.at("actor")!=body.at("actor")){context.draft=nullptr;return context;}
  if(body.at("op")=="workflowDeploy")try{
   context.package=assembled(host.db,context.draft,host.previous,&context.bindingLookup);
  }catch(const BindingError& error){context.package=nullptr;context.diagnostic=error.category;}
   catch(const std::exception&){context.package=nullptr;
    if(!context.bindingLookup.is_null())context.diagnostic="binding-manifest-invalid";}
 }
 return context;
}
static bool allowed_upload(Host& host,const J& body,const Upload& context,const native_domain::Policy& policy){
 if(context.draft.is_null())return false;
 auto scope=definition_scope(context.draft);
 if(body.at("op")=="workflowDeploy"){
  const bool ready=context.package.is_object();
  if(!ready&&!context.bindingLookup.is_null()&&!native_ontology::allowed(policy,context.bindingLookup))return false;
  scope["graph"]=ready?context.package.value("graph",J()):J();
  scope["bundle"]=ready?context.package.at("source"):J();
  if(ready&&context.package.contains("bindings")){
   const auto& pin=context.package.at("bindings").at("ontology");
   const J lookup={{"op","ontologyGet"},{"tenant",body.at("tenant")},
                   {"catalog",pin.at("catalog")},{"version",pin.at("version")}};
   if(!native_ontology::allowed(policy,lookup))return false;
   J operationOntology=context.package.at("bindings").at("ontology");
   operationOntology["tenant"]=body.at("tenant");
   const auto& tasks=context.package.at("bindings").at("tasks");
   for(const auto& task:tasks)for(const auto& direction:{"inputs","outputs"})
    for(auto item=task.at(direction).begin();item!=task.at(direction).end();++item)
     if(item.value().contains("sourceOperation")&&
        workflow_operation_registry::resolve(host.db,item.value().at("sourceOperation"),
          operationOntology,host.previous,&policy).is_null())return false;
   scope["bindings"]=context.package.at("bindings");
  }
#if defined(RAFTDB_BPMN_EXECUTION)
  if(ready&&context.package.contains("program"))
   scope["programFingerprint"]=context.package.at("program").at("fingerprint");
#endif
 }
 return policy.write("WorkflowDefinition",scope);
}
static int reject(Host& host,const char* reason){host.outcome=reason;return 1;}
static int execute_upload(Host& host,const native_domain::Policy& policy){
 const auto& body=host.body;
 if(!policy.tenant_is(body.at("tenant").get<std::string>()))return reject(host,"rejected: authorization denied");
 const auto context=upload(host);
 if(!allowed_upload(host,body,context,policy))return reject(host,"rejected: authorization denied");
 const auto& op=body.at("op");
 const auto id=draft_id(body);
 if(op=="workflowDraft"){
  const auto previous=record(host.db,drafts,id,host.previous);
  if(!previous.is_null())return previous==context.draft?0:reject(host,"workflow-conflict");
  store(host,drafts,id,context.draft);return 0;
 }
 if(op=="workflowPart"){
  const auto index=body.at("index").get<int>();
  if(index>=context.draft.at("parts").get<int>())return reject(host,"workflow-invalid");
  const auto key=id+":"+std::to_string(index);
  const J next={{"index",index},{"hex",body.at("hex")}};
  const auto prior=record(host.db,parts,key,host.previous);
  if(!prior.is_null())return prior==next?0:reject(host,"workflow-conflict");
  store(host,parts,key,next);return 0;
 }
 if(context.package.is_null()){
  if(!context.diagnostic.empty()&&!context.bindingLookup.is_null())
   return reject(host,(std::string("workflow-invalid: ")+context.diagnostic).c_str());
  return reject(host,"workflow-invalid");
 }
 const auto key=definition_id(context.draft);
 const auto previous=record(host.db,definitions,key,host.previous);
 const auto& source=context.package.at("source");
 const J bindings=context.package.value("bindings",J());
#if defined(RAFTDB_BPMN_EXECUTION)
 if(context.package.contains("program")){
  const auto& program=context.package.at("program");
  if(!previous.is_null())return previous.value("program",J())==program&&previous.value("bundle",J())==source&&
                            previous.value("bindings",J())==bindings?0:
                            reject(host,"workflow-conflict");
  J published={{"program",program},{"bundle",source},{"format",bundle::token_format},
                               {"profile",{{"bpmn","token-execution-v1"},{"dmn",nullptr}}},
                               {"publisher",body.at("actor")},{"revision",host.revision}};
  if(!bindings.is_null())published["bindings"]=bindings;
  store(host,definitions,key,published);
  return 0;
 }
#endif
 const auto& graph=context.package.at("graph");
 if(!previous.is_null())return previous.value("graph",J())==graph&&previous.value("bundle",J())==source&&
                           previous.value("bindings",J())==bindings?0:
                           reject(host,"workflow-conflict");
 J published={{"graph",graph},{"bundle",source},{"format",bundle::format},
                             {"profile",{{"bpmn","linear-event-graph-v1"},{"dmn",nullptr}}},
                             {"publisher",body.at("actor")},{"revision",host.revision}};
 if(!bindings.is_null())published["bindings"]=bindings;
 store(host,definitions,key,published);
 return 0;
}

static bool allowed(Host& host,const native_domain::Policy& policy,const char* case_policy="WorkflowCase"){
 const auto& body=host.body;
 if(!policy.tenant_is(body.at("tenant").get<std::string>()))return false;
 if(workflow_operation_registry::mutation(body.at("op").get<std::string>()))return workflow_operation_registry::allowed(host,policy);
 if(uploading(body.at("op").get<std::string>()))return allowed_upload(host,body,upload(host),policy);
 if(migration_map_upload_mutation(body.at("op").get<std::string>())){
  if(!policy.tenant_is(body.at("tenant").get<std::string>()))return false;
  const auto key=migration_upload_key(body);
  const auto manifest=record(host.db,migration_uploads,key,host.previous);
  if(body.at("op")=="workflowMigrationMapBegin"){
   auto scope=migration_upload_scope(body);
   return migration_case_write_access(policy,scope)&&policy.write("WorkflowMigrationProposal",migration_review_scope(scope));
  }
  return !manifest.is_null()&&manifest.value("tenant",std::string())==body.at("tenant")&&
   manifest.value("migrationId",std::string())==body.at("migrationId")&&
   manifest.value("uploadId",std::string())==body.at("uploadId")&&
   manifest.value("actor",std::string())==body.at("actor")&&
   migration_case_write_access(policy,manifest)&&policy.write("WorkflowMigrationProposal",migration_review_scope(manifest));
 }
 if(engine_feed_mutation(body.at("op").get<std::string>())){
  if(body.at("op")=="workflowEngineRegister")return policy.admin();
  const auto registration=record(host.db,engine_registrations,engine_id(body),host.previous);
  return !registration.is_null()&&registration.value("tenant",std::string())==body.at("tenant")&&
         (!body.contains("catalog")||registration.value("catalog",std::string())==body.at("catalog"))&&
         registration.value("subject",std::string())==body.at("actor");
 }
 const auto op=body.at("op").get<std::string>();
 if(op=="workflowMigrationPropose"){
  const auto proposal=migration_proposal_record(body,body.at("actor").get<std::string>(),host.revision);
  return migration_write_access(policy,proposal);
 }
 if(op=="workflowMigrationReview"||op=="workflowMigrationApply"){
  const auto proposal=record(host.db,migration_proposals,migration_key(body),host.previous);
  if(proposal.is_null()||proposal.value("author",std::string())==body.at("actor"))return false;
  if(!migration_review_access(policy,proposal))return false;
  if(op=="workflowMigrationApply"){
   const native_domain::Policy author_policy(host.db,host.previous,host.at,proposal.at("author").get<std::string>());
   if(!author_policy.tenant_is(body.at("tenant").get<std::string>())||
      !migration_write_access(author_policy,proposal))return false;
  }
  return true;
 }
 auto scope=definition_scope(body);
 if(body.at("op")=="workflowPublish"){
  scope["graph"]=body.at("graph");
  return policy.write("WorkflowDefinition",scope);
 }
 auto token_binding_readable=[&](const J& definition){
  if(!definition.is_object()||!definition.contains("bindings"))return true;
  if(!definition.at("bindings").is_object()||!definition.at("bindings").contains("ontology"))return false;
  const auto& pin=definition.at("bindings").at("ontology");
  if(!pin.is_object()||!pin.contains("catalog")||!pin.contains("version"))return false;
  const J lookup={{"op","ontologyGet"},{"tenant",body.at("tenant")},
                  {"catalog",pin.at("catalog")},{"version",pin.at("version")}};
  return native_ontology::allowed(policy,lookup);
 };
 // Check the actual pin of an existing case as well as the requested pin.
 // This keeps an unrelated definition from granting access to the case.
 scope["instance"]=body.at("instance");
 if(!policy.write(case_policy,scope))return false;
 auto prior=case_state(host.db,body,host.previous,TIME);
 if(prior.is_null()){
  if(token_mutation(op))return token_binding_readable(publication(host.db,body,host.previous));
  return true;
 }
 scope["definition"]=prior.at("definition");scope["version"]=prior.at("version");
 if(!policy.write(case_policy,scope))return false;
 if(token_mutation(op)){
  J actual=body;actual["definition"]=prior.at("definition");actual["version"]=prior.at("version");
  if(!token_binding_readable(publication(host.db,actual,host.previous)))return false;
 }
 if(body.at("op")=="workflowDecision"){
  const auto definition=publication(host.db,body,host.previous);
  if(definition.is_null()||!definition.contains("bindings"))return false;
  const auto& pin=definition.at("bindings").at("ontology");
  const J lookup={{"op","ontologyGet"},{"tenant",body.at("tenant")},
                  {"catalog",pin.at("catalog")},{"version",pin.at("version")}};
  if(!native_ontology::allowed(policy,lookup))return false;
  J operationOntology=pin;operationOntology["tenant"]=body.at("tenant");
  const auto& tasks=definition.at("bindings").at("tasks");
  for(const auto& task:tasks)
   if(task.contains("element")&&task.at("element")==prior.at("state")&&task.contains("inputs"))
   for(auto item=task.at("inputs").begin();item!=task.at("inputs").end();++item){
    if(!item.value().contains("sourceOperation"))continue;
    bool suppliedLiteral=false;
    if(host.governedWorkflowAction&&body.contains("values")&&body.at("values").is_object()&&
       body.at("values").contains(item.key())){
     const auto& supplied=body.at("values").at(item.key());
     suppliedLiteral=supplied.is_string()&&item.value().value("allowProposedLiteral",false);
    }
    if(!suppliedLiteral&&workflow_operation_registry::resolve(host.db,item.value().at("sourceOperation"),
       operationOntology,host.previous,&policy).is_null())return false;
   }
 }
 return true;
}

static J assemble_engine_details(Db& db,const J& body,I revision){
 const auto manifest=record(db,engine_uploads,engine_id(body),revision);
 require(!manifest.is_null()&&manifest.value("tenant",std::string())==body.at("tenant")&&
         manifest.value("engine",std::string())==body.at("engine")&&
         manifest.value("actor",std::string())==body.at("actor")&&
         manifest.value("catalog",std::string())==body.at("catalog")&&
         manifest.value("uploadId",std::string())==body.at("uploadId")&&
         manifest.value("sequence",I(-1))==body.at("sequence").get<I>()&&
         manifest.value("detailDigest",std::string())==body.at("detailDigest").get<std::string>(),
         "Workflow detail upload absent or stale");
 const auto count=manifest.at("partCount").get<std::size_t>();
 const auto& chunks=manifest.at("chunks");
 require(chunks.is_object()&&chunks.size()==count,"Workflow detail upload incomplete");
 std::string encoded;
 for(std::size_t i=0;i<count;++i){
  const auto part_key=std::to_string(i);
  require(chunks.contains(part_key)&&chunks.at(part_key).is_string(),"Workflow detail upload incomplete");
  encoded+=chunks.at(part_key).get<std::string>();
  require(encoded.size()<=engine_detail_max_bytes,"Workflow detail upload exceeds bound");
 }
 const auto details=J::parse(encoded);
 require(engine_detail_digest(details)==body.at("detailDigest").get<std::string>(),
         "Workflow engine detail digest mismatch");
 return details;
}
static int execute_engine_feed(Host& host,const native_domain::Policy& policy){
 const auto& body=host.body;
 auto rejected=[&](const char* reason){host.outcome=reason;return 1;};
 const auto key=engine_id(body);
 if(body.at("op")=="workflowEngineRegister"){
  if(!policy.admin())return rejected("rejected: authorization denied");
  J registration={{"tenant",body.at("tenant")},{"engine",body.at("engine")},
                  {"catalog",body.at("catalog")},{"subject",body.at("subject")},
                  {"maxCheckpointAge",body.at("maxCheckpointAge")},
                  {"registeredBy",body.at("actor")},{"revision",host.revision}};
  store(host,engine_registrations,key,registration);
  return 0;
 }
 const auto registration=record(host.db,engine_registrations,key,host.previous);
 if(registration.is_null())return rejected("workflow-missing");
 if(registration.value("tenant",std::string())!=body.at("tenant")||
    (body.contains("catalog")&&registration.value("catalog",std::string())!=body.at("catalog"))||
    registration.value("subject",std::string())!=body.at("actor"))
  return rejected("rejected: authorization denied");
 if(body.at("op")=="workflowEngineDetailBegin"){
  const auto sequence=body.at("sequence").get<I>();
  const auto prior_checkpoint=record(host.db,engine_checkpoints,key,host.previous);
  if(!prior_checkpoint.is_null()&&sequence<prior_checkpoint.at("sequence").get<I>())
   return rejected("workflow-conflict");
  auto old=record(host.db,engine_uploads,key,host.previous);
  if(!old.is_null()){
   const auto prior_sequence=old.at("sequence").get<I>();
   if(sequence<prior_sequence)return rejected("workflow-conflict");
   if(sequence==prior_sequence){
    const bool identical=old.value("uploadId",std::string())==body.at("uploadId")&&
      old.value("actor",std::string())==body.at("actor")&&
      old.value("partCount",I(-1))==body.at("partCount").get<I>()&&
      old.value("detailDigest",std::string())==body.at("detailDigest");
    if(!identical)return rejected("workflow-conflict");
    if(!prior_checkpoint.is_null()&&sequence<=prior_checkpoint.at("sequence").get<I>()){
     if(sequence!=prior_checkpoint.at("sequence").get<I>()||
        prior_checkpoint.value("detailDigest",std::string())!=body.at("detailDigest"))
      return rejected("workflow-conflict");
    }
    return 0;
   }
  }
  if(!prior_checkpoint.is_null()&&sequence<=prior_checkpoint.at("sequence").get<I>())
   return rejected("workflow-conflict");
  J manifest={{"tenant",body.at("tenant")},{"engine",body.at("engine")},
              {"catalog",registration.at("catalog")},{"actor",body.at("actor")},
              {"uploadId",body.at("uploadId")},{"sequence",sequence},
              {"partCount",body.at("partCount")},{"detailDigest",body.at("detailDigest")},
              {"chunks",J::object()}};
  store(host,engine_uploads,key,manifest);
  return 0;
 }
 if(body.at("op")=="workflowEngineDetailPart"){
  auto manifest=record(host.db,engine_uploads,key,host.previous);
  if(manifest.is_null()||manifest.value("uploadId",std::string())!=body.at("uploadId")||
     manifest.value("tenant",std::string())!=body.at("tenant")||
     manifest.value("engine",std::string())!=body.at("engine")||
     manifest.value("actor",std::string())!=body.at("actor")||
     manifest.value("catalog",std::string())!=registration.at("catalog"))
   return rejected("workflow-conflict");
  const auto prior_checkpoint=record(host.db,engine_checkpoints,key,host.previous);
  if(!prior_checkpoint.is_null()&&manifest.at("sequence").get<I>()<=prior_checkpoint.at("sequence").get<I>())
   return rejected("workflow-conflict");
  const auto index=std::to_string(body.at("partIndex").get<std::size_t>());
  const auto& chunks=manifest["chunks"];
  if(body.at("partIndex").get<std::size_t>()>=manifest.at("partCount").get<std::size_t>())
   return rejected("workflow-conflict");
  if(chunks.contains(index)){
   if(chunks.at(index)!=body.at("partData"))return rejected("workflow-conflict");
  }else{
   std::size_t total=body.at("partData").get_ref<const std::string&>().size();
   for(const auto& item:chunks)total+=item.get_ref<const std::string&>().size();
   if(total>engine_detail_max_bytes)return rejected("workflow-detail-limit");
   manifest["chunks"][index]=body.at("partData");
  }
  store(host,engine_uploads,key,manifest);
  return 0;
 }
 const bool uploaded=body.at("op")=="workflowEngineCheckpointFinalize";
 J effective=body;
 if(uploaded){
  const auto manifest=record(host.db,engine_uploads,key,host.previous);
  if(manifest.is_null()||manifest.value("uploadId",std::string())!=body.at("uploadId")||
     manifest.value("tenant",std::string())!=body.at("tenant")||
     manifest.value("engine",std::string())!=body.at("engine")||
     manifest.value("actor",std::string())!=body.at("actor")||
     manifest.value("catalog",std::string())!=registration.at("catalog"))
   return rejected("workflow-conflict");
  effective["catalog"]=registration.at("catalog");
  effective["sequence"]=manifest.at("sequence");
  effective["detailDigest"]=manifest.at("detailDigest");
 }
 const auto previous=record(host.db,engine_checkpoints,key,host.previous);
 const auto sequence=effective.at("sequence").get<I>();
 bool sequence_gap=false;
 const J details=uploaded?assemble_engine_details(host.db,effective,host.previous):body.at("details");
 const auto complete=[&](const char* field,unsigned bit){
  return uploaded?(body.at("completeness").get<unsigned>()&bit)!=0:body.at(field).get<bool>();
 };
 const auto dependency_count=details.at("dependencies").size();
 const auto definition_count=details.at("definitions").size();
 const auto case_count=details.at("cases").size();
 if(!previous.is_null()){
  const auto last=previous.at("sequence").get<I>();
  if(sequence<last)return rejected("workflow-conflict");
  if(sequence==last){
   const bool identical=previous.at("checkpointTime")==body.at("checkpointTime")&&
      previous.at("sourceRevision")==body.at("sourceRevision")&&
      previous.at("dependenciesComplete")==complete("dependenciesComplete",1u)&&
      previous.at("definitionsComplete")==complete("definitionsComplete",2u)&&
      previous.at("casesComplete")==complete("casesComplete",4u)&&
      previous.at("dependencyCount")==dependency_count&&
      previous.at("definitionCount")==definition_count&&
      previous.at("caseCount")==case_count&&
      previous.at("detailDigest")==effective.at("detailDigest")&&previous.at("details")==details;
   return identical?0:rejected("workflow-conflict");
  }
  sequence_gap=sequence>last+1;
 }
 J checkpoint={{"tenant",body.at("tenant")},{"engine",body.at("engine")},
               {"catalog",effective.at("catalog")},{"sequence",sequence},
               {"checkpointTime",body.at("checkpointTime")},{"sourceRevision",body.at("sourceRevision")},
               {"dependenciesComplete",complete("dependenciesComplete",1u)},
               {"definitionsComplete",complete("definitionsComplete",2u)},
               {"casesComplete",complete("casesComplete",4u)},
               {"dependencyCount",dependency_count},{"definitionCount",definition_count},
               {"caseCount",case_count},{"detailDigest",effective.at("detailDigest")},
               {"details",details},{"sequenceGap",sequence_gap},{"committedRevision",host.revision}};
 store(host,engine_checkpoints,key,checkpoint);
 return 0;
}

static int execute_migration(Host& host,const native_domain::Policy& policy){
 const auto& body=host.body;const auto op=body.at("op").get<std::string>();
 const auto actor=body.at("actor").get<std::string>();const auto key=migration_key(body);
 if(op=="workflowMigrationMapBegin"){
  const auto scope=migration_upload_scope(body);
  const auto upload_key=migration_upload_key(body);
  auto prior=record(host.db,migration_uploads,upload_key,host.previous);
  if(!prior.is_null()){
   J expected={{"tenant",body.at("tenant")},{"migrationId",body.at("migrationId")},
    {"uploadId",body.at("uploadId")},{"instance",body.at("instance")},{"definition",body.at("definition")},
    {"fromVersion",body.at("fromVersion")},{"toVersion",body.at("toVersion")},
    {"actor",actor},{"entryCount",body.at("entryCount")},{"partCount",body.at("partCount")},
    {"mappingDigest",body.at("mappingDigest")},{"chunks",J::object()}};
   for(const char* field:{"createdRevision","chunks"})prior.erase(field);
   expected.erase("chunks");
   if(prior==expected){host.outcome="workflow-duplicate";return 1;}
   return reject(host,"workflow-conflict");
  }
  J manifest=scope;
  manifest["uploadId"]=body.at("uploadId");manifest["actor"]=actor;
  manifest["entryCount"]=body.at("entryCount");manifest["partCount"]=body.at("partCount");
  manifest["mappingDigest"]=body.at("mappingDigest");manifest["createdRevision"]=host.revision;
  manifest["chunks"]=J::object();
  store(host,migration_uploads,upload_key,manifest);return 0;
 }
 if(op=="workflowMigrationMapPart"){
  const auto key=migration_upload_key(body);
  auto manifest=record(host.db,migration_uploads,key,host.previous);
  if(manifest.is_null()||manifest.value("tenant",std::string())!=body.at("tenant")||
     manifest.value("migrationId",std::string())!=body.at("migrationId")||
     manifest.value("uploadId",std::string())!=body.at("uploadId")||
     manifest.value("actor",std::string())!=actor)return reject(host,"workflow-conflict");
  const auto index=body.at("partIndex").get<std::size_t>();
  if(index>=manifest.at("partCount").get<std::size_t>())return reject(host,"workflow-conflict");
  const auto part_key=std::to_string(index);
  const auto& chunks=manifest.at("chunks");
  if(chunks.contains(part_key)){
   if(chunks.at(part_key)!=body.at("partData"))return reject(host,"workflow-conflict");
   host.outcome="workflow-duplicate";return 1;
  }
  std::size_t total=body.at("partData").get_ref<const std::string&>().size();
  for(const auto& item:chunks)total+=item.get_ref<const std::string&>().size();
  if(total>engine_detail_max_bytes)return reject(host,"workflow-detail-limit");
  manifest["chunks"][part_key]=body.at("partData");
  store(host,migration_uploads,key,manifest);return 0;
 }
 if(op=="workflowMigrationPropose"){
  if(body.contains("relationshipMappingUpload")){
   const J reference=body.at("relationshipMappingUpload");
   const J upload_key={{"tenant",body.at("tenant")},{"migrationId",body.at("migrationId")},
                       {"uploadId",reference.at("uploadId")}};
   const auto manifest=record(host.db,migration_uploads,migration_upload_key(upload_key),host.previous);
   if(manifest.is_null()||manifest.value("actor",std::string())!=actor)
    return reject(host,"rejected: authorization denied");
  }
  auto proposal=migration_proposal_record(body,actor,host.revision);
  const auto previous=record(host.db,migration_proposals,key,host.previous);
  if(!previous.is_null()){
   J stored=previous,requested=proposal;
   if(!stored.contains("relationshipMappingRequest"))
    stored["relationshipMappingRequest"]=stored.value("relationshipMapping",J::object());
   for(const char* field:{"createdRevision","relationshipMapping","relationshipBound",
       "relationshipSourcePublicationRevision","relationshipTargetPublicationRevision",
       "sourceProgramFingerprint","targetProgramFingerprint"}){
    stored.erase(field);requested.erase(field);
   }
   if(requested==stored){host.outcome="workflow-duplicate";return 1;}
   return reject(host,"workflow-conflict");
  }
  const auto preview=migration_preview(host.db,migration_query(proposal),policy,host.previous,host.revision,TIME);
  if(!preview.is_object()||!preview.value("ready",false)){
   const auto stale=preview.is_object()&&preview.value("code",std::string())=="stale-case-checkpoint";
   return reject(host,stale?"workflow-conflict":"workflow-invalid");
  }
  proposal["relationshipMapping"]=preview.value("relationshipMapping",J::object());
  proposal["relationshipBound"]=preview.value("relationshipBound",false);
  proposal["relationshipSourcePublicationRevision"]=
    preview.value("relationshipSourcePublicationRevision",J());
  proposal["relationshipTargetPublicationRevision"]=
    preview.value("relationshipTargetPublicationRevision",J());
  if(proposal.contains("tokenProgramMapping")){
   proposal["sourceProgramFingerprint"]=preview.at("sourceProgramFingerprint");
   proposal["targetProgramFingerprint"]=preview.at("targetProgramFingerprint");
  }
  store(host,migration_proposals,key,proposal);return 0;
 }
 const auto proposal=record(host.db,migration_proposals,key,host.previous);
 if(proposal.is_null())return reject(host,"workflow-missing");
 if(proposal.value("author",std::string())==actor)return reject(host,"rejected: authorization denied");
 const auto review=record(host.db,migration_reviews,key,host.previous);
 if(op=="workflowMigrationReview"){
  const auto decision=body.at("decision").get<std::string>();
  if(!migration_preview_ready(host.db,proposal,policy,host.previous,host.revision))
   return reject(host,"workflow-conflict");
  if(!review.is_null()){
   if(review.value("proposal",J())==proposal&&review.value("reviewer",std::string())==actor&&
      review.value("decision",std::string())==decision){host.outcome="workflow-duplicate";return 1;}
   return reject(host,"workflow-conflict");
  }
  const J receipt={{"tenant",proposal.at("tenant")},{"migrationId",proposal.at("migrationId")},
                   {"proposal",proposal},{"reviewer",actor},{"decision",decision},
                   {"reviewRevision",host.revision}};
  store(host,migration_reviews,key,receipt);
  if(decision=="reject")return reject(host,"workflow-migration-rejected");
  return 0;
 }
 if(op!="workflowMigrationApply")return reject(host,"workflow-invalid");
 if(review.is_null()||review.value("decision",std::string())!="approve")
  return reject(host,"workflow-migration-unreviewed");
 if(review.value("reviewer",std::string())!=actor||review.value("proposal",J())!=proposal)
  return reject(host,"workflow-conflict");
 const auto old_audit=record(host.db,migration_audit,key,host.previous);
 if(!old_audit.is_null()){
  if(old_audit.value("proposal",J())==proposal&&old_audit.value("reviewer",std::string())==actor){
   host.outcome="workflow-duplicate";return 1;
  }
  return reject(host,"workflow-conflict");
 }
 const native_domain::Policy author_policy(host.db,host.previous,host.at,proposal.at("author").get<std::string>());
 if(!author_policy.tenant_is(proposal.at("tenant").get<std::string>())||
    !migration_write_access(author_policy,proposal))
  return reject(host,"rejected: authorization denied");
 const auto preview=migration_preview(host.db,migration_query(proposal),policy,host.previous,host.revision,TIME);
 if(!preview.is_object()||!preview.value("ready",false))
  return reject(host,preview.is_object()&&preview.value("code",std::string())=="stale-case-checkpoint"?
                     "workflow-conflict":"workflow-invalid");
 if(!migration_preview_ready(host.db,proposal,author_policy,host.previous,host.revision))
  return reject(host,"rejected: authorization denied");
 const auto state=case_state(host.db,migration_query(proposal),host.previous,TIME);
 if(state.is_null())return reject(host,"workflow-conflict");
 const auto visible=policy.read("WorkflowCase",state,false);
 if(!migration_visible_case(visible))return reject(host,"rejected: authorization denied");
 const auto instance=proposal.at("instance").get<std::string>();
 const auto expected=proposal.at("expectedInstanceRevision").get<std::uint64_t>();
 const auto targetVersion=proposal.at("toVersion").get<std::string>();
 const auto targetQuery=J{{"tenant",proposal.at("tenant")},{"definition",proposal.at("definition")},
                          {"version",proposal.at("toVersion")}};
 const auto target=publication(host.db,targetQuery,host.previous);
 const I effective=visible.at("validFrom").get<I>();
 if(proposal.contains("tokenProgramMapping")){
#if defined(RAFTDB_BPMN_EXECUTION)
  namespace codec=raftdb::workflow::bpmn::checkpoint_json;
  if(!target.is_object()||!target.contains("program")||!target.at("program").is_object())
   return reject(host,"workflow-invalid");
  const auto source_query=J{{"tenant",proposal.at("tenant")},{"definition",proposal.at("definition")},
                            {"version",proposal.at("fromVersion")}};
  const auto source=publication(host.db,source_query,host.previous);
  if(!source.is_object()||!source.contains("program")||!source.at("program").is_object())
   return reject(host,"workflow-invalid");
  const auto source_program=raftdb::workflow::bpmn::Program::compile(
    source.at("program").at("sourceXml").get<std::string>(),proposal.at("fromVersion").get<std::string>());
  const auto target_program=raftdb::workflow::bpmn::Program::compile(
    target.at("program").at("sourceXml").get<std::string>(),targetVersion);
  if(source_program.fingerprint()!=proposal.value("sourceProgramFingerprint",std::string())||
     target_program.fingerprint()!=proposal.value("targetProgramFingerprint",std::string()))
   return reject(host,"workflow-conflict");
  const auto previous=record(host.db,events,case_key(proposal)+":"+std::to_string(expected),host.previous);
  if(previous.is_null()||!previous.contains("checkpoint")||!previous.contains("projection")||
     previous.value("instance",std::string())!=case_key(proposal)||
     previous.value("revision",std::uint64_t(0))!=expected||
     previous.value("version",std::string())!=proposal.at("fromVersion").get<std::string>()||
     previous.value("definition",std::string())!=proposal.at("definition").get<std::string>())
   return reject(host,"workflow-conflict");
  auto checkpoint=codec::decode(previous.at("checkpoint"));
  if(checkpoint.program!=source_program.fingerprint())return reject(host,"workflow-conflict");
  const auto source_execution=raftdb::workflow::bpmn::Execution::restore(source_program,checkpoint);
  const auto source_snapshot=source_execution.snapshot();
  const auto source_status=std::string(codec::status_name(source_snapshot.status));
  if(source_status!=visible.at("state").get<std::string>())
   return reject(host,"workflow-conflict");
  checkpoint.program=target_program.fingerprint();
  const auto migrated=raftdb::workflow::bpmn::Execution::restore(target_program,checkpoint);
  const auto snapshot=migrated.snapshot();
  const auto status=std::string(codec::status_name(snapshot.status));
  if(status!=visible.at("state").get<std::string>()||status!=preview.value("tokenState",std::string()))
   return reject(host,"workflow-conflict");
  auto expected_target_checkpoint=codec::encode(source_execution.checkpoint());
  expected_target_checkpoint["program"]=target_program.fingerprint();
  if(codec::encode(migrated.checkpoint())!=expected_target_checkpoint)
   return reject(host,"workflow-conflict");
  auto source_scope=migration_case_scope(proposal,"fromVersion");
  source_scope["programFingerprint"]=source_program.fingerprint();
  source_scope["state"]=source_status;
  auto target_scope=migration_case_scope(proposal,"toVersion");
  target_scope["programFingerprint"]=target_program.fingerprint();
  target_scope["state"]=status;
  if(!author_policy.write("WorkflowCase",source_scope)||!policy.write("WorkflowCase",source_scope)||
     !author_policy.write("WorkflowCase",target_scope)||!policy.write("WorkflowCase",target_scope))
   return reject(host,"rejected: authorization denied");
  const auto next_revision=expected+1;
  J row={{"instance",case_key(proposal)},{"definition",proposal.at("definition")},
         {"version",targetVersion},{"actor",actor},{"command",std::to_string(host.request)},
         {"event","migration"},{"revision",next_revision},{"from",visible.at("state")},
         {"to",status},{"terminal",0},{"checkpoint",codec::encode(checkpoint)},
         {"projection",previous.at("projection")}};
  if(row.dump().size()>bundle::max_bytes)return reject(host,"workflow-invalid");
  Statement append(host.db.db,R"SQL(INSERT INTO temporal_versions(relation,entity_key,valid_from,valid_to,tx_from,tx_to,value_json)
 VALUES(?,?,?,NULL,?,NULL,?))SQL");
  append.text(1,events);append.text(2,case_key(proposal)+":"+std::to_string(next_revision));
  append.integer(3,effective);append.integer(4,host.revision);append.text(5,row.dump());append.done();
  const J audit={{"tenant",proposal.at("tenant")},{"migrationId",proposal.at("migrationId")},
    {"instance",proposal.at("instance")},{"author",proposal.at("author")},{"reviewer",actor},
    {"applyActor",actor},{"proposal",proposal},{"review",review},{"source",preview.at("source")},
    {"target",preview.at("target")},{"mapping",proposal.at("steps")},
    {"tokenProgramMapping",proposal.at("tokenProgramMapping")},
    {"sourceProgramFingerprint",proposal.at("sourceProgramFingerprint")},
    {"targetProgramFingerprint",proposal.at("targetProgramFingerprint")},
    {"relationshipBound",proposal.value("relationshipBound",preview.value("relationshipBound",false))},
    {"relationshipSourcePublicationRevision",proposal.value("relationshipSourcePublicationRevision",
      preview.value("relationshipSourcePublicationRevision",J()))},
    {"relationshipTargetPublicationRevision",proposal.value("relationshipTargetPublicationRevision",
      preview.value("relationshipTargetPublicationRevision",J()))},
    {"sourceActiveStep",visible.at("state")},{"targetState",status},
    {"caseRevision",next_revision},{"dataRevision",host.revision},
    {"validTime",effective},{"migrationRevision",host.revision}};
  store(host,migration_audit,key,audit);return 0;
#else
  return reject(host,"workflow-invalid");
#endif
 }
 if(!target.is_object()||!target.contains("graph")||!target.contains("revision"))
  return reject(host,"workflow-invalid");
 workflow_replication::Command command{host.proposed,effective,static_cast<I>(expected),
  case_key(proposal),"migration",target.at("graph").dump()};
 workflow_replication::Journal journal(host.db,command,host.revision,events,actor);
 workflow_replication::Record migrated{case_key(proposal),proposal.at("definition").get<std::string>(),
  targetVersion,std::to_string(host.request),"migration",
  visible.at("state").get<std::string>(),preview.at("targetActiveStep").get<std::string>(),
  expected+1,false};
 const auto status=journal.commit(migrated,expected);
 if(status!=workflow_replication::Status::applied)
  return reject(host,status==workflow_replication::Status::conflict?"workflow-conflict":"workflow-invalid");
 const J audit={{"tenant",proposal.at("tenant")},{"migrationId",proposal.at("migrationId")},
  {"instance",proposal.at("instance")},{"author",proposal.at("author")},{"reviewer",actor},{"applyActor",actor},
  {"proposal",proposal},{"review",review},{"source",preview.at("source")},{"target",preview.at("target")},
  {"mapping",proposal.at("steps")},{"allowAdditiveFlows",proposal.value("allowAdditiveFlows",false)},
  {"relationshipBound",proposal.value("relationshipBound",preview.value("relationshipBound",false))},
  {"relationshipMapping",proposal.value("relationshipMapping",J::object())},
  {"relationshipSourcePublicationRevision",
    proposal.value("relationshipSourcePublicationRevision",
                   preview.value("relationshipSourcePublicationRevision",J()))},
  {"relationshipTargetPublicationRevision",
    proposal.value("relationshipTargetPublicationRevision",
                   preview.value("relationshipTargetPublicationRevision",J()))},
  {"additiveSteps",preview.value("additiveSteps",J::array())},{"sourceActiveStep",visible.at("state")},
  {"targetActiveStep",preview.at("targetActiveStep")},{"caseRevision",expected+1},
  {"dataRevision",host.revision},{"validTime",effective},{"migrationRevision",host.revision}};
 store(host,migration_audit,key,audit);return 0;
}

#if defined(RAFTDB_BPMN_EXECUTION)
#include "native_token_journal.inc"
#endif

static int execute(Host& host,const char* case_policy="WorkflowCase"){
 const auto& body=host.body;
 const auto actor=body.at("actor").get<std::string>();
 native_domain::Policy policy(host.db,host.previous,host.at,actor);
 if(workflow_operation_registry::mutation(body.at("op").get<std::string>()))return workflow_operation_registry::execute(host,policy);
 if(uploading(body.at("op").get<std::string>()))return execute_upload(host,policy);
 auto rejected=[&](const char* reason){host.outcome=reason;return 1;};
 if(!allowed(host,policy,case_policy))return rejected("rejected: authorization denied");
 if(engine_feed_mutation(body.at("op").get<std::string>()))return execute_engine_feed(host,policy);
 if(migration_mutation(body.at("op").get<std::string>())||
    migration_map_upload_mutation(body.at("op").get<std::string>()))return execute_migration(host,policy);
 const auto scope=definition_scope(body);
 const auto id=definition_id(scope);
 const auto prior=record(host.db,definitions,id,host.previous);
 if(body.at("op")=="workflowPublish"){
  if(!prior.is_null())return prior.value("graph",J())==body.at("graph")?0:rejected("workflow-conflict");
  J record={{"graph",body.at("graph")},{"publisher",actor},{"revision",host.revision}};
  store(host,definitions,id,record);
  return 0;
 }
 if(prior.is_null())return rejected("workflow-missing");
#if defined(RAFTDB_BPMN_EXECUTION)
 if(token_mutation(body.at("op").get<std::string>()))return execute_token(host,prior,policy);
#endif
 if(!prior.contains("graph"))return rejected("workflow-invalid");
 const bool starting=body.at("op")=="workflowStart";
 workflow_replication::Command cmd{};
 cmd.instance=case_key(body);cmd.effective=native_query::instant(body.at("at"));
 workflow_replication::Journal journal(host.db,cmd,host.revision,events,actor);
 journal.graph=prior.at("graph").dump();
 auto def=workflow_replication::definition(host.db,journal.graph);
 raftdb::workflow::Engine engine(std::move(def),journal);
 const auto command=std::to_string(host.request);
 J decision=nullptr;
 std::string event;
 if(!starting&&body.at("op")=="workflowDecision"){
  const auto current=case_state(host.db,body,host.previous,cmd.effective);
  if(current.is_null())return rejected("workflow-missing");
  if(current.at("terminal")==true)return rejected("workflow-finished");
  if(!prior.contains("bindings"))return rejected("workflow-invalid");
  const auto& bindings=prior.at("bindings");
  const auto& tasks=bindings.at("tasks");
  const J* binding=nullptr;
  for(const auto& task:tasks)
   if(task.at("element")==current.at("state")&&task.contains("operation")){binding=&task;break;}
  if(!binding)return rejected("workflow-invalid");
  const auto& pin=bindings.at("ontology");
  J ontologyScope={{"tenant",body.at("tenant")},{"catalog",pin.at("catalog")},{"version",pin.at("version")}};
  const auto ontology=native_ontology::record(host.db,native_ontology::versions,
                        native_ontology::version_key(ontologyScope),host.previous);
  if(ontology.is_null()||ontology.at("publicationRevision")!=pin.at("publicationRevision"))
   return rejected("workflow-invalid");
  const auto& inputMap=binding->at("inputs");
  const auto& supplied=body.at("values");
  const auto& operation=binding->at("operation");
  if(supplied.size()!=inputMap.size())return rejected("workflow-invalid");
  std::map<std::string,std::string> facts;
  J effectiveInputs=J::object(),inputEvidence=J::object(),inputSources=J::object();
  bool propertySourced=false,callerSourced=false;
  for(auto item=inputMap.begin();item!=inputMap.end();++item){
   if(!supplied.contains(item.key()))return rejected("workflow-invalid");
   const auto& suppliedValue=supplied.at(item.key());
   if(suppliedValue.is_string()){
    if(item.value().contains("sourceOperation")&&
       (!item.value().value("allowProposedLiteral",false)||!host.governedWorkflowAction))
     return rejected("workflow-invalid");
    const auto value=suppliedValue.get<std::string>();
    if(!decision_input_valid(operation,inputMap,item.key(),value))return rejected("workflow-invalid");
    facts.emplace(item.key(),value);effectiveInputs[item.key()]=value;
    inputSources[item.key()]="caller";callerSourced=true;
   }else if(item.value().contains("sourceOperation")&&suppliedValue.is_object()&&
            suppliedValue.size()==1&&suppliedValue.contains("entity")){
    const auto entity=sec_name(suppliedValue.at("entity"));
    auto registered=workflow_operation_registry::resolve(host.db,item.value().at("sourceOperation"),
                                                           ontologyScope,host.previous,&policy);
    if(registered.is_null()||registered.at("property")!=item.value().at("property")||
       registered.at("type")!=item.value().at("type"))return rejected("workflow-invalid");
    J witness;
    const auto value=workflow_operation_registry::property_value(host.db,policy,registered,entity,
                                                                  host.previous,cmd.effective,&witness);
    if(!value.is_string()||!decision_input_valid(operation,inputMap,item.key(),value.get<std::string>()))
     return rejected("workflow-invalid");
    facts.emplace(item.key(),value.get<std::string>());
    effectiveInputs[item.key()]=value;
    inputEvidence[item.key()]=std::move(witness);
    inputSources[item.key()]="ontology-property";propertySourced=true;
   }else return rejected("workflow-invalid");
  }
  std::optional<std::string> result;
  try{result=decision_result(operation,facts);}
  catch(const std::invalid_argument&){return rejected("workflow-invalid");}
  if(!result&&operation.at("id")==decision_operation_default_id)
   result=operation.at("default").get<std::string>();
  if(!result)return rejected("workflow-invalid");
  event=*result;
  decision={{"operation",operation.at("id")},{"activityId",binding->at("element")},
            {"definition",{{"id",body.at("definition")},{"version",body.at("version")},
                           {"publicationRevision",prior.at("revision")}}},
            {"tableSource","workflow-definition"},
            {"inputSource",propertySourced?(callerSourced?"mixed":"ontology-property"):"caller"},
            {"inputSources",inputSources},{"ontology",pin},
            {"validTime",cmd.effective},{"event",event},{"inputs",effectiveInputs},
            {"outputs",{{operation.at("result").get<std::string>(),event}}}};
  if(body.contains("rationale"))decision["rationale"]=body.at("rationale");
  if(propertySourced){
   decision["inputEvidence"]=std::move(inputEvidence);
   decision["evaluator"]=RAFTDB_WORKFLOW_PROPERTY_EVALUATOR;
  }
 }else if(!starting)event=body.at("event").get<std::string>();
 const auto result=starting?engine.start(cmd.instance,command):
  engine.signal({cmd.instance,command,event,body.at("expected").get<std::uint64_t>()});
 if(result.status==raftdb::workflow::Status::applied&&!decision.is_null()){
  decision["activityOccurrenceId"]=cmd.instance+":"+std::to_string(result.record->revision);
  Statement save(host.db.db,"UPDATE temporal_versions SET value_json=json_set(value_json,'$.decision',json(?)) "
   "WHERE relation=? AND entity_key=? AND tx_from=? AND tx_to IS NULL");
  save.text(1,decision.dump());save.text(2,events);save.text(3,cmd.instance+":"+std::to_string(result.record->revision));
  save.integer(4,host.revision);save.done();
  require(sqlite3_changes(host.db.db)==1,"Workflow decision journal write failed");
 }
 host.outcome=workflow_replication::outcome(result.status);
 return result.status==raftdb::workflow::Status::applied?0:1;
}

static J decision_preview(Db&,const J&,const native_domain::Policy&,I,I,const J* candidate_rows=nullptr,bool replay_only=false);

static J decision_explanation(Db& db,const J& query,const native_domain::Policy& policy,I revision,I fence){
 const auto case_revision=query.at("caseRevision").get<I>();
 if(revision>fence)return nullptr;
 const auto id=case_key(query)+":"+std::to_string(case_revision);
 Statement event_query(db.db,"SELECT value_json,valid_from,tx_from FROM temporal_versions "
  "WHERE relation=? AND entity_key=? AND tx_from<=? AND (tx_to IS NULL OR tx_to>?) "
  "ORDER BY tx_from DESC LIMIT 1");
 event_query.text(1,events);event_query.text(2,id);event_query.integer(3,revision);event_query.integer(4,revision);
 if(!event_query.row())return nullptr;
 const auto event=J::parse(event_query.str(0));
 const I valid_from=event_query.number(1),recording_revision=event_query.number(2);
 if(!event.is_object()||!event.contains("decision")||!event.contains("from")||!event.contains("to")||
    !event.contains("event")||!event.contains("revision")||event.at("revision")!=case_revision)return nullptr;
 J case_row={{"tenant",query.at("tenant")},{"instance",query.at("instance")},
             {"definition",event.at("definition")},{"version",event.at("version")},{"state",event.at("to")},
             {"instanceRevision",event.at("revision")},{"terminal",event.at("terminal")==1},
             {"validFrom",valid_from},{"dataRevision",recording_revision},{"stepToken",recording_revision}};
 if(event.contains("actor"))case_row["actor"]=event.at("actor");
 case_row["decision"]=event.at("decision");
 const auto visible_case=policy.read("WorkflowCase",case_row,true);
 if(!visible_case.is_object()||!visible_case.contains("decision"))return nullptr;
 const auto& decision=visible_case.at("decision");
 for(const char* field:{"operation","definition","ontology","tableSource","inputSource","validTime","event","inputs","outputs"})
  if(!decision.contains(field))return nullptr;
 if(!decision.at("tableSource").is_string()||!decision.at("inputSource").is_string()||
    decision.at("tableSource")!="workflow-definition"||
    decision.at("validTime")!=valid_from||decision.at("event")!=event.at("event"))return nullptr;
 if(decision.contains("activityId")&&
    (!decision.at("activityId").is_string()||decision.at("activityId")!=event.at("from")))return nullptr;
 if(decision.contains("activityOccurrenceId")&&
    (!decision.at("activityOccurrenceId").is_string()||decision.at("activityOccurrenceId")!=id))return nullptr;
 const auto input_source=decision.at("inputSource").get<std::string>();
 if(input_source=="ontology-property"||input_source=="mixed"){
  if(!decision.contains("inputEvidence")||!decision.at("inputEvidence").is_object()||
     !decision.contains("evaluator")||decision.at("evaluator")!=RAFTDB_WORKFLOW_PROPERTY_EVALUATOR||
     !decision.at("definition").is_object())
   return nullptr;
  J replay_query=query;
  replay_query["selectedRevision"]=0;
  const auto replay=decision_preview(db,replay_query,policy,revision,fence,nullptr,true);
  if(!replay.is_object()||!replay.contains("recorded")||!replay.contains("preview"))return nullptr;
  const auto& original=replay.at("recorded");
  const auto& reproduced=replay.at("preview");
  if(!original.contains("recordingRevision")||original.at("recordingRevision")!=recording_revision||
     !reproduced.contains("event")||reproduced.at("event")!=decision.at("event")||
     !reproduced.contains("outputs")||reproduced.at("outputs")!=decision.at("outputs")||
     !reproduced.contains("inputs")||reproduced.at("inputs")!=decision.at("inputs"))return nullptr;
  J recorded=original;
  recorded["ontology"]=decision.at("ontology");
  recorded["inputSource"]=decision.at("inputSource");
  recorded["outputs"]=decision.at("outputs");
  recorded["inputEvidence"]=decision.at("inputEvidence");
  if(decision.contains("inputSources"))recorded["inputSources"]=decision.at("inputSources");
  recorded["evaluator"]=decision.at("evaluator");
  if(decision.contains("activityId"))recorded["activityId"]=decision.at("activityId");
  if(decision.contains("activityOccurrenceId"))recorded["activityOccurrenceId"]=decision.at("activityOccurrenceId");
  if(decision.contains("rationale"))recorded["rationale"]=decision.at("rationale");
  if(visible_case.contains("actor"))recorded["actor"]=visible_case.at("actor");
  J evidence={{"tableSource","workflow-definition"},{"inputSource",input_source},
              {"inputEvidence",reproduced.value("inputEvidence",J::object())}};
  if(reproduced.contains("matchedRule")&&!reproduced.at("matchedRule").is_null())
   evidence["matchedRule"]=reproduced.at("matchedRule");
  if(reproduced.contains("defaultTransition"))evidence["defaultTransition"]=reproduced.at("defaultTransition");
  const auto reproduction=reproduced.value("outcome",std::string())=="defaulted"?"defaulted":"matched";
  return {{"recorded",std::move(recorded)},{"evidence",std::move(evidence)},
          {"reproduction",reproduction}};
 }
 if(input_source!="caller")return nullptr;
 if(!decision.at("definition").is_object()||decision.at("definition").size()!=3||
    decision.at("definition").value("id",std::string())!=event.at("definition").get<std::string>()||
    decision.at("definition").value("version",std::string())!=event.at("version").get<std::string>())return nullptr;
 const I publication_revision=decision.at("definition").at("publicationRevision").get<I>();
 J definition_query={{"op","workflowDefinition"},{"tenant",query.at("tenant")},
                     {"definition",event.at("definition")},{"version",event.at("version")}};
 const auto model=publication(db,definition_query,publication_revision);
 if(!model.is_object()||model.value("revision",I(-1))!=publication_revision)return nullptr;
 const auto visible_model=policy.read("WorkflowDefinition",model,true);
 if(!visible_model.is_object()||!visible_model.contains("graph")||!visible_model.contains("bindings")||
    !visible_model.at("bindings").is_object()||!visible_model.at("bindings").contains("ontology")||
    !visible_model.at("bindings").contains("tasks"))return nullptr;
 const auto& pin=visible_model.at("bindings").at("ontology");
 if(decision.at("ontology")!=pin)return nullptr;
 J ontology_lookup={{"op","ontologyGet"},{"tenant",query.at("tenant")},
                    {"catalog",pin.at("catalog")},{"version",pin.at("version")}};
 if(!native_ontology::allowed(policy,ontology_lookup))return nullptr;
 const auto ontology=native_ontology::read(db,ontology_lookup,revision);
 if(!ontology.is_object()||!ontology.contains("publicationRevision")||
    ontology.at("publicationRevision")!=pin.at("publicationRevision"))return nullptr;

 const J* binding=nullptr;
 for(const auto& task:visible_model.at("bindings").at("tasks")){
  if(task.is_object()&&task.contains("element")&&task.at("element")==event.at("from")&&
     task.contains("operation")&&task.at("operation").is_object()&&
     task.at("operation").value("id",std::string())==decision.at("operation").get<std::string>()){
   if(binding)return nullptr;
   binding=&task;
  }
 }
 if(!binding||!binding->contains("inputs"))return nullptr;
 const auto& operation=binding->at("operation");
 if(!decision_operation_supported(operation.value("id",std::string()))||
    !operation.contains("hitPolicy")||
    (operation.at("hitPolicy")!="first"&&operation.at("hitPolicy")!="unique")||
    !operation.contains("result")||!operation.at("result").is_string()||!operation.contains("rules")||
    !operation.at("rules").is_array()||!binding->at("inputs").is_object()||
    !decision.at("inputs").is_object()||decision.at("inputs").size()!=binding->at("inputs").size())return nullptr;
 std::map<std::string,std::string> facts;
 for(auto input=binding->at("inputs").begin();input!=binding->at("inputs").end();++input){
  const auto name=input.key();
  if(!decision.at("inputs").contains(name)||!decision.at("inputs").at(name).is_string()||
     !decision_input_valid(operation,binding->at("inputs"),name,
                           decision.at("inputs").at(name).get<std::string>()))return nullptr;
  facts.emplace(name,decision.at("inputs").at(name).get<std::string>());
 }
 std::optional<std::string> result;
 try{
  result=decision_result(operation,facts);
 }catch(const std::invalid_argument&){return nullptr;}
 const auto from=event.at("from").get<std::string>();
 const bool default_profile=operation.at("id")==decision_operation_default_id;
 if(default_profile&&(operation.size()!=5||!operation.contains("default")||
    !operation.at("default").is_string()))return nullptr;
 if(!result&&default_profile)result=operation.at("default").get<std::string>();
 if(!result||event.at("event")!=*result||!visible_model.at("graph").at("steps").contains(from)||
    !visible_model.at("graph").at("steps").at(from).contains(*result)||
    event.at("to")!=visible_model.at("graph").at("steps").at(from).at(*result)||
    decision.at("outputs")!=J{{operation.at("result").get<std::string>(),*result}})return nullptr;
 std::size_t matched_index=0;
 const J* matched=nullptr;
 for(const auto& row:operation.at("rules")){
  if(decision_rule_matches(operation,row,facts)){matched=&row;break;}
  ++matched_index;
 }
 if(!matched&&!default_profile)return nullptr;
 J recorded={{"tenant",query.at("tenant")},{"instance",query.at("instance")},
             {"caseRevision",case_revision},{"recordingRevision",recording_revision},
             {"validTime",valid_from},{"definition",decision.at("definition")},
             {"ontology",pin},{"operation",decision.at("operation")},
             {"inputSource","caller"},{"inputs",decision.at("inputs")},
             {"event",decision.at("event")},{"outputs",decision.at("outputs")},
             {"nextStep",event.at("to")}};
 if(decision.contains("activityId"))recorded["activityId"]=decision.at("activityId");
 if(decision.contains("activityOccurrenceId"))recorded["activityOccurrenceId"]=decision.at("activityOccurrenceId");
 if(decision.contains("rationale"))recorded["rationale"]=decision.at("rationale");
 if(visible_case.contains("actor"))recorded["actor"]=visible_case.at("actor");
 J evidence={{"tableSource","workflow-definition"},{"inputs",decision.at("inputs")}};
 if(matched)evidence["matchedRule"]={{"index",matched_index},{"when",matched->at("when")},
                                     {"result",matched->at("result")}};
 else evidence["defaultTransition"]=operation.at("default");
 return {{"recorded",std::move(recorded)},{"evidence",std::move(evidence)},
         {"reproduction",matched?"matched":"defaulted"}};
}


static J decision_preview(Db& db,const J& query,const native_domain::Policy& policy,I revision,I fence,const J* candidate_rows,bool replay_only){
 try{
 const I case_revision=query.at("caseRevision").get<I>();
 const I selected_revision=query.at("selectedRevision").get<I>();
 if(revision>fence||selected_revision>fence)return nullptr;
 const auto id=case_key(query)+":"+std::to_string(case_revision);
 Statement event_query(db.db,"SELECT value_json,valid_from,tx_from FROM temporal_versions "
  "WHERE relation=? AND entity_key=? AND tx_from<=? AND (tx_to IS NULL OR tx_to>?) "
  "ORDER BY tx_from DESC LIMIT 1");
 event_query.text(1,events);event_query.text(2,id);
 event_query.integer(3,revision);event_query.integer(4,revision);
 if(!event_query.row())return nullptr;
 const auto event=J::parse(event_query.str(0));
 const I valid_time=event_query.number(1),recording_revision=event_query.number(2);
 if(!event.is_object()||!event.contains("decision")||!event.at("decision").is_object()||
    !event.contains("definition")||!event.at("definition").is_string()||
    event.at("definition").get_ref<const std::string&>().empty()||
    !event.contains("version")||!event.at("version").is_string()||
    event.at("version").get_ref<const std::string&>().empty()||
    !event.contains("from")||!event.at("from").is_string()||
    event.at("from").get_ref<const std::string&>().empty()||
    !event.contains("to")||!event.at("to").is_string()||
    event.at("to").get_ref<const std::string&>().empty()||
    !event.contains("event")||!event.at("event").is_string()||
    !event.contains("revision")||!event.at("revision").is_number_integer()||
    event.at("revision")!=case_revision||
    !event.contains("terminal")||!event.at("terminal").is_number_integer()||
    (event.at("terminal")!=0&&event.at("terminal")!=1)||
    valid_time < -TIME||valid_time > TIME||recording_revision<0)return nullptr;
 J case_row={{"tenant",query.at("tenant")},{"instance",query.at("instance")},
             {"definition",event.at("definition")},{"version",event.at("version")},{"state",event.at("to")},
             {"instanceRevision",event.at("revision")},{"terminal",event.at("terminal")==1},
             {"validFrom",valid_time},{"dataRevision",recording_revision},{"stepToken",recording_revision},
             {"decision",event.at("decision")}};
 if(event.contains("actor"))case_row["actor"]=event.at("actor");
 const auto visible_case=policy.read("WorkflowCase",case_row,true);
 if(!visible_case.is_object()||!visible_case.contains("decision"))return nullptr;
 const auto& decision=visible_case.at("decision");
 for(const char* field:{"operation","definition","ontology","tableSource","inputSource","validTime","event","inputs","outputs","inputEvidence","evaluator"})
  if(!decision.contains(field))return nullptr;
 if(!decision.at("operation").is_string()||!decision.at("definition").is_object()||
    !decision.at("ontology").is_object()||!decision.at("tableSource").is_string()||
    !decision.at("inputSource").is_string()||!decision.at("validTime").is_number_integer()||
    !decision.at("event").is_string()||!decision.at("inputs").is_object()||
    !decision.at("outputs").is_object()||!decision.at("inputEvidence").is_object()||
    !decision.at("evaluator").is_string()||
    decision.at("tableSource")!="workflow-definition"||
    (decision.at("inputSource")!="ontology-property"&&decision.at("inputSource")!="mixed")||
    decision.at("validTime")!=valid_time||decision.at("event")!=event.at("event")||
    decision.at("evaluator")!=RAFTDB_WORKFLOW_PROPERTY_EVALUATOR)return nullptr;
 const auto& decision_definition=decision.at("definition");
 if(decision_definition.size()!=3||!decision_definition.contains("id")||
    !decision_definition.at("id").is_string()||!decision_definition.contains("version")||
    !decision_definition.at("version").is_string()||!decision_definition.contains("publicationRevision")||
    !decision_definition.at("publicationRevision").is_number_integer()||
    decision_definition.value("id",std::string())!=event.at("definition").get<std::string>()||
    decision_definition.value("version",std::string())!=event.at("version").get<std::string>())return nullptr;
 const I publication_revision=decision_definition.at("publicationRevision").get<I>();
 if(publication_revision<0||publication_revision>revision)return nullptr;
 J definition_query={{"op","workflowDefinition"},{"tenant",query.at("tenant")},
                     {"definition",event.at("definition")},{"version",event.at("version")}};
 const auto model=publication(db,definition_query,publication_revision);
 if(!model.is_object()||!model.contains("revision")||!model.at("revision").is_number_integer()||
    model.at("revision")!=publication_revision)return nullptr;
 const auto visible_model=policy.read("WorkflowDefinition",model,true);
 if(!visible_model.is_object()||!visible_model.contains("graph")||!visible_model.at("graph").is_object()||
    !visible_model.contains("bindings")||!visible_model.at("bindings").is_object()||
    !visible_model.at("bindings").contains("ontology")||!visible_model.at("bindings").at("ontology").is_object()||
    !visible_model.at("bindings").contains("tasks")||!visible_model.at("bindings").at("tasks").is_array())return nullptr;
 const auto& pin=visible_model.at("bindings").at("ontology");
 if(!pin.contains("catalog")||!pin.at("catalog").is_string()||
    !pin.contains("version")||!pin.at("version").is_string()||
    !pin.contains("publicationRevision")||!pin.at("publicationRevision").is_number_integer()||
    pin.at("publicationRevision").get<I>()<0||pin.at("publicationRevision").get<I>()>revision||
    decision.at("ontology")!=pin)return nullptr;
 J ontology_lookup={{"op","ontologyGet"},{"tenant",query.at("tenant")},
                    {"catalog",pin.at("catalog")},{"version",pin.at("version")}};
 if(!native_ontology::allowed(policy,ontology_lookup))return nullptr;
 const auto ontology=native_ontology::read(db,ontology_lookup,revision);
 if(!ontology.is_object()||!ontology.contains("publicationRevision")||
    !ontology.at("publicationRevision").is_number_integer()||
    ontology.at("publicationRevision")!=pin.at("publicationRevision"))return nullptr;
 const J operation_ontology={{"tenant",query.at("tenant")},{"catalog",pin.at("catalog")},
                             {"version",pin.at("version")}};
 const J* binding=nullptr;
 for(const auto& task:visible_model.at("bindings").at("tasks")){
  if(task.is_object()&&task.contains("element")&&task.at("element").is_string()&&
     task.at("element")==event.at("from")&&task.contains("operation")&&task.at("operation").is_object()&&
     task.at("operation").contains("id")&&task.at("operation").at("id").is_string()&&
     task.at("operation").at("id")==decision.at("operation")){
   if(binding)return nullptr;
   binding=&task;
  }
 }
 if(!binding||!binding->contains("inputs")||!binding->at("inputs").is_object()||
    decision.at("inputs").size()!=binding->at("inputs").size())return nullptr;
 const auto& operation=binding->at("operation");
 if(!operation.is_object()||!decision_operation_supported(operation.value("id",std::string()))||
    !operation.contains("hitPolicy")||!operation.at("hitPolicy").is_string()||
    (operation.at("hitPolicy")!="first"&&operation.at("hitPolicy")!="unique")||
    !operation.contains("result")||!operation.at("result").is_string()||
    !operation.contains("rules")||!operation.at("rules").is_array())return nullptr;
 const bool default_profile=operation.at("id")==decision_operation_default_id;
 if(default_profile&&(operation.size()!=5||!operation.contains("default")||
    !operation.at("default").is_string()))return nullptr;
 J candidate_operation=operation;
 if(candidate_rows){
  if(query.contains("candidateHitPolicy"))
   candidate_operation["hitPolicy"]=query.at("candidateHitPolicy");
  if(query.contains("candidateDefault")){
   if(!default_profile)return nullptr;
   candidate_operation["default"]=sec_name(query.at("candidateDefault"));
  }
 }
 std::map<std::string,std::string> facts,original_facts;
 J preview_inputs=J::object(),preview_evidence=J::object();
 bool property_source=false,caller_source=false;
 const bool explicit_input_sources=decision.contains("inputSources");
 if(explicit_input_sources&&(!decision.at("inputSources").is_object()||
    decision.at("inputSources").size()!=binding->at("inputs").size()))return nullptr;
 for(auto input=binding->at("inputs").begin();input!=binding->at("inputs").end();++input){
  const auto name=input.key();
  if(!decision.at("inputs").contains(name)||!decision.at("inputs").at(name).is_string()||
     !decision_input_valid(operation,binding->at("inputs"),name,
                           decision.at("inputs").at(name).get<std::string>()))return nullptr;
  const bool has_source_operation=input.value().is_object()&&input.value().contains("sourceOperation");
  bool input_is_property=false;
  if(explicit_input_sources){
   if(!decision.at("inputSources").contains(name)||!decision.at("inputSources").at(name).is_string())return nullptr;
   const auto& source=decision.at("inputSources").at(name);
   if(source=="ontology-property")input_is_property=true;
   else if(source!="caller")return nullptr;
  }else if(has_source_operation&&decision.at("inputEvidence").contains(name)){
   input_is_property=true;
  }else if(has_source_operation&&decision.at("inputSource")=="caller"&&
           input.value().value("allowProposedLiteral",false)){
   input_is_property=false;
  }
  if(!has_source_operation||!input_is_property){
   if(has_source_operation&&(!input.value().value("allowProposedLiteral",false)||
      (explicit_input_sources&&decision.at("inputEvidence").contains(name))))return nullptr;
   const auto value=decision.at("inputs").at(name).get<std::string>();
   facts.emplace(name,value);original_facts.emplace(name,value);preview_inputs[name]=value;
   caller_source=true;continue;
  }
  if(!decision.at("inputEvidence").contains(name)||!decision.at("inputEvidence").at(name).is_object())return nullptr;
  const auto& original=decision.at("inputEvidence").at(name);
  if(!original.contains("entityKey")||!original.contains("selectedRevision")||
     !original.at("selectedRevision").is_number_integer()||original.at("selectedRevision").get<I>()<0||
     original.at("selectedRevision").get<I>()>=recording_revision)return nullptr;
  const auto& source_ref=input.value().at("sourceOperation");
  if(!source_ref.is_object()||source_ref.size()!=6||
     !source_ref.contains("operation")||!source_ref.at("operation").is_string()||
     !source_ref.contains("version")||!source_ref.at("version").is_string()||
     !source_ref.contains("registryRevision")||!source_ref.at("registryRevision").is_number_integer()||
     source_ref.at("registryRevision").get<I>()<0||
     !source_ref.contains("evaluator")||!source_ref.at("evaluator").is_string()||
     !source_ref.contains("publicationRevision")||!source_ref.at("publicationRevision").is_number_integer()||
     !source_ref.contains("schemaRevision")||!source_ref.at("schemaRevision").is_number_integer())return nullptr;
  const auto registered=workflow_operation_registry::resolve(db,source_ref,operation_ontology,revision,&policy);
  if(registered.is_null()||registered.at("property")!=input.value().value("property",J())||
     registered.at("type")!=input.value().value("type",J())||
     registered.at("evaluator")!=RAFTDB_WORKFLOW_PROPERTY_EVALUATOR)return nullptr;
  if(original.value("operation",J())!=registered.at("operation")||
     original.value("operationVersion",J())!=registered.at("version")||
     original.value("operationRevision",J())!=registered.at("revision")||
     original.value("evaluator",J())!=registered.at("evaluator")||
     original.value("property",J())!=registered.at("property")||
     original.value("class",J())!=registered.at("inputClass")||
     original.value("relation",J())!=registered.at("relation")||
     original.value("field",J())!=registered.at("field"))return nullptr;
  J original_evidence;
  const auto original_value=workflow_operation_registry::property_value(db,policy,registered,
       original.at("entityKey").get<std::string>(),original.at("selectedRevision").get<I>(),valid_time,
       &original_evidence);
  if(!original_value.is_string()||original_value!=decision.at("inputs").at(name)||
     original_evidence!=original)return nullptr;
  original_facts.emplace(name,original_value.get<std::string>());
  J selected_evidence;
  J value;
  if(replay_only){
   value=original_value;
   selected_evidence=original_evidence;
  }else{
   value=workflow_operation_registry::property_value(db,policy,registered,
        original.at("entityKey").get<std::string>(),selected_revision,valid_time,&selected_evidence);
  }
  if(!value.is_string())return nullptr;
  facts.emplace(name,value.get<std::string>());preview_inputs[name]=value;
  preview_evidence[name]=std::move(selected_evidence);property_source=true;
 }
 if(!property_source)return nullptr;
 if(explicit_input_sources){
  const auto expected_source=caller_source?"mixed":"ontology-property";
  if(decision.at("inputSource")!=expected_source)return nullptr;
 }else if(decision.at("inputSource")!="ontology-property")return nullptr;
 std::optional<std::string> recorded_result;
 try{recorded_result=decision_result(operation,original_facts);}
 catch(const std::invalid_argument&){return nullptr;}
 if(!recorded_result&&default_profile)recorded_result=operation.at("default").get<std::string>();
 if(!recorded_result||!decision.at("event").is_string()||
    *recorded_result!=decision.at("event").get<std::string>()||
    decision.at("outputs")!=J{{operation.at("result").get<std::string>(),*recorded_result}})return nullptr;
 const auto recorded_from=event.at("from").get<std::string>();
 if(!visible_model.at("graph").contains("steps")||
    !visible_model.at("graph").at("steps").contains(recorded_from)||
    !visible_model.at("graph").at("steps").at(recorded_from).contains(*recorded_result)||
    event.at("to")!=visible_model.at("graph").at("steps").at(recorded_from).at(*recorded_result))return nullptr;
 const J& preview_rows=candidate_rows?*candidate_rows:operation.at("rules");
 if(candidate_rows){
  if(!candidate_rows->is_array()||candidate_rows->empty()||candidate_rows->size()>64||
     candidate_rows->dump().size()>4096)return nullptr;
  const auto& declared_inputs=binding->at("inputs");
  const auto& transitions=visible_model.at("graph").at("steps").at(recorded_from);
  if(query.contains("candidateDefault")&&
     (!default_profile||!transitions.contains(candidate_operation.at("default").get<std::string>())))return nullptr;
  for(const auto& row:*candidate_rows){
   if(!row.is_object()||row.size()!=2||!row.contains("when")||!row.at("when").is_object()||
      row.at("when").size()>32||!row.contains("result")||!row.at("result").is_string())return nullptr;
   const auto event_name=sec_name(row.at("result"));
   if(!transitions.contains(event_name))return nullptr;
   if(decision_operation_feel_decimal(operation.value("id",std::string()))&&
      row.at("when").size()!=declared_inputs.size())return nullptr;
   for(auto condition=row.at("when").begin();condition!=row.at("when").end();++condition){
    if(!declared_inputs.contains(condition.key())||!condition.value().is_string()||
       condition.value().get_ref<const std::string&>().size()>256)return nullptr;
    if(decision_operation_feel_decimal(operation.value("id",std::string()))){
     try{(void)raftdb::workflow::feel_decimal::parse_tests(condition.value().get<std::string>());}
     catch(const std::invalid_argument&){return nullptr;}
    }
   }
  }
 }
 std::optional<std::string> result;
 try{result=decision_result(candidate_rows?candidate_operation:operation,facts,candidate_rows);}
 catch(const std::invalid_argument&){return nullptr;}
 const bool defaulted=!result&&default_profile;
 if(defaulted)result=(candidate_rows?candidate_operation:operation).at("default").get<std::string>();
 J preview={{"outcome",defaulted?"defaulted":result?"matched":"no-match"},{"selectedRevision",selected_revision},
            {"validTime",valid_time},{"hitPolicy",operation.at("hitPolicy")},
            {"inputs",std::move(preview_inputs)},{"inputEvidence",std::move(preview_evidence)}};
 if(candidate_rows){
  preview["ruleSource"]="candidate";
  preview["hitPolicy"]=candidate_operation.at("hitPolicy");
  if(query.contains("candidateDefault"))preview["candidateDefault"]=candidate_operation.at("default");
  preview["candidateRules"]=*candidate_rows;
 }
 if(result){
  const auto from=event.at("from").get<std::string>();
  if(!visible_model.at("graph").contains("steps")||
     !visible_model.at("graph").at("steps").contains(from)||
     !visible_model.at("graph").at("steps").at(from).contains(*result))return nullptr;
  const auto next=visible_model.at("graph").at("steps").at(from).at(*result);
  std::size_t matched_index=0;const J* matched=nullptr;
  for(const auto& row:preview_rows){
   if(decision_rule_matches(operation,row,facts)){matched=&row;break;}
   ++matched_index;
  }
  if((!matched&&!default_profile)||!next.is_string()||
    (!matched&&*result!=(candidate_rows?candidate_operation:operation).at("default").get<std::string>()))return nullptr;
  preview["operation"]=operation.at("id");
  preview["matchedRule"]=matched?
   J{{"index",matched_index},{"when",matched->at("when")},{"result",matched->at("result")}}:J();
  if(!matched)preview["defaultTransition"]=(candidate_rows?candidate_operation:operation).at("default");
  preview["outputs"]={{operation.at("result").get<std::string>(),*result}};
  preview["event"]=*result;preview["nextStep"]=next;
 }else{
  preview["operation"]=operation.at("id");preview["outputs"]=J::object();
  preview["event"]=nullptr;preview["nextStep"]=nullptr;preview["matchedRule"]=nullptr;
 }
 return {{"kind","counterfactual-preview"},{"recorded",{{"caseRevision",case_revision},
         {"recordingRevision",recording_revision},{"validTime",valid_time},
         {"definition",decision.at("definition")},{"operation",decision.at("operation")},
         {"event",decision.at("event")},{"inputs",decision.at("inputs")}}},
         {"preview",std::move(preview)}};
 }catch(const std::exception&){return nullptr;}
}

static J decision_candidate_preview(Db& db,const J& query,const native_domain::Policy& policy,I revision,I fence){
 try{
  const auto baseline=decision_preview(db,query,policy,revision,fence);
  const auto candidate=decision_preview(db,query,policy,revision,fence,&query.at("candidateRules"));
  if(!baseline.is_object()||!baseline.contains("recorded")||!baseline.contains("preview")||
     !candidate.is_object()||!candidate.contains("recorded")||!candidate.contains("preview")||
     baseline.at("recorded")!=candidate.at("recorded"))return nullptr;
  const auto& before=baseline.at("preview");const auto& after=candidate.at("preview");
  if(!before.contains("outcome")||!before.contains("event")||!after.contains("outcome")||!after.contains("event"))
   return nullptr;
  return {{"kind","candidate-rule-preview"},{"recorded",baseline.at("recorded")},
          {"selectedRevision",query.at("selectedRevision")},
          {"baseline",before},{"candidate",after},
          {"comparison",{{"outcomeChanged",before.at("outcome")!=after.at("outcome")},
                         {"eventChanged",before.at("event")!=after.at("event")}}}};
 }catch(const std::exception&){return nullptr;}
}

static J receipt(Db& db,const std::string& actor,const J& body){
 Statement s(db.db,"SELECT request_id,log_index,outcome FROM local_receipts "
  "WHERE json_extract(command,'$.actor')=? AND json_extract(command,'$.ik')=? ORDER BY log_index LIMIT 1");
 s.text(1,actor);s.text(2,body.at("ik").get<std::string>());
 require(s.row(),"Missing committed workflow receipt");
 const auto outcome=s.str(2);
 J receipt={{"requestId",s.number(0)},{"revision",s.number(1)},
            {"outcome",outcome.rfind("workflow-invalid: ",0)==0?"workflow-invalid":outcome}};
 if(outcome.rfind("workflow-invalid: ",0)==0)
  receipt["diagnostic"]=outcome.substr(std::string("workflow-invalid: ").size());
 if(body.at("op")=="workflowDeploy"&&receipt.at("outcome")=="applied"){
  const auto draft=record(db,drafts,draft_id(body),s.number(1));
  receipt["publicationRevision"]=record(db,definitions,definition_id(draft),s.number(1)).at("revision");
 }
 if(body.at("op")=="workflowDecision"&&receipt.at("outcome")=="applied"){
  const auto state=case_state(db,body,s.number(1),native_query::instant(body.at("at")));
  if(state.contains("decision"))receipt["decision"]=state.at("decision");
 }
 if(body.at("op")=="workflowMigrationReview"&&
    (receipt.at("outcome")=="applied"||receipt.at("outcome")=="workflow-duplicate"))
  receipt["review"]=record(db,migration_reviews,migration_key(body),s.number(1));
 if(body.at("op")=="workflowMigrationApply"&&
    (receipt.at("outcome")=="applied"||receipt.at("outcome")=="workflow-duplicate"))
  receipt["migration"]=record(db,migration_audit,migration_key(body),s.number(1));
 return receipt;
}
}

