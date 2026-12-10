#pragma once

#include "vault-record.h"

namespace native_vault {
using native_query::J;
using native_query::require;
using native_domain::Policy;
using native_domain::sec_name;
using raftdb::vault::Bytes;

// Current ontology operations occupy 6 through 14; keep vault mutations on
// the next unique operation number so replay and dispatch cannot alias them.
constexpr int security_operation=15;
constexpr std::size_t part_bytes=80;
constexpr std::size_t record_limit=raftdb::vault::secret_limit+raftdb::vault::wrapped_key_limit+600;
constexpr char drafts[]="@vault/drafts";
constexpr char parts[]="@vault/parts";
constexpr char versions[]="@vault/versions";
constexpr char heads[]="@vault/heads";
constexpr char accesses[]="@vault/access";
constexpr char completions[]="@vault/access-completions";
constexpr char rewraps[]="@vault/rewraps";
constexpr char policy_table[]="VaultCiphertext";
constexpr char lifecycle_policy[]="VaultLifecycle";
constexpr char retrieval_policy[]="VaultRetrieval";
constexpr char rewrap_policy[]="VaultRewrap";
constexpr char provider_policy[]="VaultProvider";
constexpr char completion_policy[]="VaultProviderCompletion";
constexpr char audit_policy[]="VaultAudit";
constexpr char conflict[]="rejected: vault envelope conflict";

static bool mutation(const std::string& op){
 return op=="vaultDraft"||op=="vaultPart"||op=="vaultPublish"||op=="vaultSetState"||op=="vaultAccess"||
        op=="vaultAccessComplete";
}
static bool lookup(const std::string& op){
 return op=="vaultMetadata"||op=="vaultAccessGet"||op=="vaultRewrapGet"||op=="vaultEnvelopeGet"||
        op=="vaultAccessCompletionGet";
}

static I checked_number(const J& value,I min,I max){
 require(value.is_number_integer()&&value.get<double>()>=double(min)&&value.get<double>()<=double(max),
         "Invalid vault number");
 return value.get<I>();
}

static std::string idempotency_key(const J& value){
 require(value.is_string(),"Expected a vault client key");
 const auto key=value.get<std::string>();
 require(key.size()>=8&&key.size()<=64,"Invalid vault client key");
 for(char c:key)require(letter(c)||(c>='0'&&c<='9')||c=='-'||c=='_',"Invalid vault client key");
 return key;
}

static Bytes decode_hex(const std::string& text){
 require(text.size()%2==0,"Invalid encrypted vault part");
 const auto nibble=[](char c)->unsigned{
  if(c>='0'&&c<='9')return static_cast<unsigned>(c-'0');
  if(c>='a'&&c<='f')return static_cast<unsigned>(c-'a'+10);
  throw std::invalid_argument("Invalid encrypted vault part");
 };
 Bytes result;
 result.reserve(text.size()/2);
 for(std::size_t i=0;i<text.size();i+=2)
  result.push_back(static_cast<unsigned char>((nibble(text[i])<<4)|nibble(text[i+1])));
 return result;
}

static J mutation_body(const J& input){
 const auto op=input.at("op").get<std::string>();
 if(op=="vaultAccess"){
  require(input.size()==10,"Invalid vault access fields");
  return {{"op",op},{"actor",sec_name(input.at("actor"))},{"tenant",sec_name(input.at("tenant"))},
          {"cluster",sec_name(input.at("cluster"))},{"resource",sec_name(input.at("resource"))},
          {"version",checked_number(input.at("version"),1,SAFE)},
          {"expected",checked_number(input.at("expected"),1,SAFE)},{"purpose",sec_name(input.at("purpose"))},
          {"ik",idempotency_key(input.at("ik"))}};
 }
 if(op=="vaultAccessComplete"){
  require(input.size()==10,"Invalid vault provider completion fields");
  auto outcome=input.at("outcome").get<std::string>();
  require(outcome=="opened"||outcome=="provider-unavailable","Invalid vault provider outcome");
  return {{"op",op},{"actor",sec_name(input.at("actor"))},{"tenant",sec_name(input.at("tenant"))},
          {"subject",sec_name(input.at("subject"))},{"accessKey",idempotency_key(input.at("accessKey"))},
          {"accessRevision",checked_number(input.at("accessRevision"),1,SAFE)},
          {"envelopeRevision",checked_number(input.at("envelopeRevision"),1,SAFE)},
          {"outcome",std::move(outcome)},{"ik",idempotency_key(input.at("ik"))}};
 }
 if(op=="vaultSetState"){
  require(input.size()==10,"Invalid vault lifecycle command fields");
  auto state=input.at("state").get<std::string>();
  require(state=="enabled"||state=="disabled"||state=="revoked","Invalid vault lifecycle state");
  return {{"op",op},{"actor",sec_name(input.at("actor"))},{"tenant",sec_name(input.at("tenant"))},
          {"cluster",sec_name(input.at("cluster"))},{"resource",sec_name(input.at("resource"))},
          {"version",checked_number(input.at("version"),1,SAFE)},
          {"expected",checked_number(input.at("expected"),1,SAFE)},{"state",state},{"ik",idempotency_key(input.at("ik"))}};
 }
 J body={{"op",op},{"actor",sec_name(input.at("actor"))},{"tenant",sec_name(input.at("tenant"))},
         {"draft",sec_name(input.at("draft"))},{"ik",idempotency_key(input.at("ik"))}};
 if(op=="vaultDraft"){
  const bool expiring=input.contains("expires"),rewrapping=input.contains("rewrap");
  require(input.size()==10+expiring+rewrapping&&!(expiring&&rewrapping),"Invalid vault draft fields");
  body["cluster"]=sec_name(input.at("cluster"));
  body["resource"]=sec_name(input.at("resource"));
  body["version"]=checked_number(input.at("version"),1,SAFE);
  body["bytes"]=checked_number(input.at("bytes"),1,rewrapping?raftdb::vault::key_replacement_limit:record_limit);
  if(expiring)body["expires"]=native_query::instant(input.at("expires"));
  if(rewrapping)body["rewrap"]=checked_number(input.at("rewrap"),1,SAFE);
 }else if(op=="vaultPart"){
  require(input.size()==8,"Invalid vault part fields");
  body["index"]=checked_number(input.at("index"),0,(record_limit-1)/part_bytes);
  const auto& text=input.at("hex").get_ref<const std::string&>();
  require(!text.empty()&&text.size()<=2*part_bytes,"Invalid encrypted vault part size");
  decode_hex(text);
  body["hex"]=text;
 }else require(input.size()==6,"Invalid vault publication fields");
 return body;
}

static std::string text(const J& body,const char* key){return body.at(key).get<std::string>();}
static std::string draft_key(const J& body){return text(body,"tenant")+"/"+text(body,"draft");}
static std::string resource_key(const J& body){
 return text(body,"cluster")+"/"+text(body,"tenant")+"/"+text(body,"resource");
}
static bool same_resource(const raftdb::vault::Identity& identity,const J& body){
 return identity.cluster==text(body,"cluster")&&identity.tenant==text(body,"tenant")&&
        identity.resource==text(body,"resource")&&identity.version==body.at("version").get<std::uint64_t>();
}
static std::string version_key(const J& body){
 return resource_key(body)+":"+std::to_string(body.at("version").get<I>());
}
static I envelope_revision(const J& metadata){
 return metadata.value("envelopeRevision",metadata.at("recordingRevision").get<I>());
}
static std::string access_key(const J& body){
 return text(body,"tenant")+"/"+text(body,"actor")+"/"+text(body,"ik");
}

static J record(Db& db,const char* relation,const std::string& key,I revision,I at=0){
 const auto rows=native_domain::facts(db,relation,revision,at,double(at)+1,key);
 require(rows.size()<=1,"Overlapping vault records");
 return rows.empty()?J(nullptr):rows.front().value;
}

static J intake(const J& body){
 J value={{"tenant",body.at("tenant")},{"cluster",body.at("cluster")},{"resource",body.at("resource")},
          {"version",body.at("version")},{"draft",body.at("draft")},{"bytes",body.at("bytes")},
          {"owner",body.at("actor")}};
 if(body.contains("expires"))value["expires"]=body.at("expires");
 if(body.contains("rewrap"))value["rewrap"]=body.at("rewrap");
 return value;
}

static J retrieval_scope(const J& body){
 J scope=J::object();
 for(const char* field:{"tenant","cluster","resource","version","purpose"})scope[field]=body.at(field);
 return scope;
}
static J access_ref(const J& input){
 return {{"tenant",sec_name(input.at("tenant"))},{"actor",sec_name(input.at("subject"))},
         {"ik",idempotency_key(input.at("accessKey"))}};
}

static bool authorized(Db& db,const Policy& policy,const J& body,I revision){
 const auto owner=body.at("actor");
 if(body.at("op")=="vaultDraft")return policy.write(body.contains("rewrap")?rewrap_policy:policy_table,intake(body));
 if(body.at("op")=="vaultSetState"){
  J scope=J::object();
  for(const char* field:{"tenant","cluster","resource","version","state"})scope[field]=body.at(field);
  return policy.write(lifecycle_policy,scope);
 }
 if(body.at("op")=="vaultAccess")return policy.write(retrieval_policy,retrieval_scope(body));
 if(body.at("op")=="vaultAccessComplete"){
  const auto access=record(db,accesses,access_key(access_ref(body)),revision);
  if(access.is_null()||access.at("accessRevision")!=body.at("accessRevision"))return false;
  auto scope=retrieval_scope(access);
  scope["requester"]=access.at("actor");
  scope["outcome"]=body.at("outcome");
  return policy.write(completion_policy,scope);
 }
 const auto draft=record(db,drafts,draft_key(body),revision);
 return !draft.is_null()&&draft.at("owner")==owner&&policy.write(draft.contains("rewrap")?rewrap_policy:policy_table,draft);
}

static int reject(Host& host,const char* reason){host.outcome=reason;return 1;}

static void store(Host& host,const char* relation,const std::string& key,const J& value,I from=-TIME){
 host.change={relation,key,value.dump(),from,INF,true};
 require(state_replace(host.revision,from,INF,1)==0,"Vault record storage failed");
}

static Bytes assemble(Db& db,const std::string& id,std::size_t size,I revision){
 Bytes result;
 result.reserve(size);
 for(std::size_t index=0;result.size()<size;++index){
  const auto part=record(db,parts,id+":"+std::to_string(index),revision);
  if(part.is_null())return {};
  const auto bytes=decode_hex(text(part,"hex"));
  if(bytes.size()!=std::min(part_bytes,size-result.size()))return {};
  result.insert(result.end(),bytes.begin(),bytes.end());
 }
 return result;
}

static int set_state(Host& host,const J& body){
 const auto key=version_key(body);
 auto version=record(host.db,versions,key,host.previous,host.at);
 if(version.is_null()||version.at("state")=="revoked"||
    version.value("stateRevision",version.at("recordingRevision"))!=body.at("expected"))return reject(host,conflict);
 const auto& state=body.at("state");
 if(state=="enabled"&&version.contains("expires")&&version.at("expires").get<I>()<=host.at)
  return reject(host,conflict);
 if(version.at("state")==state)return 0;
 version["state"]=state;
 version["stateRevision"]=host.revision;
 version["stateActor"]=body.at("actor");
 store(host,versions,key,version,host.at);
 return 0;
}

static bool eligible(const J& metadata,I at){
 return !metadata.is_null()&&metadata.at("state")=="enabled"&&
        (!metadata.contains("expires")||metadata.at("expires").get<I>()>at);
}

static int record_access(Host& host,const J& body){
 const auto version=record(host.db,versions,version_key(body),host.previous,host.at);
 if(!eligible(version,host.at)||version.value("stateRevision",version.at("recordingRevision"))!=body.at("expected"))
  return reject(host,conflict);
 J entry=J::object();
 for(const char* field:{"tenant","cluster","resource","version","actor","purpose","ik"})entry[field]=body.at(field);
 entry["stateRevision"]=version.value("stateRevision",version.at("recordingRevision"));
 entry["envelopeRevision"]=envelope_revision(version);
 entry["keyVersion"]=version.at("keyVersion");
 entry["authorizedAt"]=host.at;
 entry["policyRevision"]=host.previous;
 entry["accessRevision"]=host.revision;
 entry["state"]="authorized";
 store(host,accesses,access_key(body),entry);
 return 0;
}

static int publish_rewrap(Host& host,const J& draft,const std::string& draft_id){
 if(!record(host.db,rewraps,draft_id,host.previous).is_null())return 0;
 const auto key=version_key(draft);
 auto metadata=record(host.db,versions,key,host.previous,host.at);
 if(metadata.is_null()||metadata.at("state")=="revoked"||envelope_revision(metadata)!=draft.at("rewrap").get<I>()||
    (metadata.contains("expires")&&metadata.at("expires").get<I>()<=host.at))
  return reject(host,conflict);
 const auto encoded=assemble(host.db,draft_id,draft.at("bytes").get<std::size_t>(),host.previous);
 raftdb::vault::KeyReplacement replacement;
 try{replacement=raftdb::vault::decode_key_replacement(encoded);}
 catch(const std::invalid_argument&){return reject(host,conflict);}
 if(!same_resource(replacement.identity,draft)||replacement.base_revision!=draft.at("rewrap").get<std::uint64_t>()||
    replacement.key.provider_version==metadata.at("keyVersion"))
  return reject(host,conflict);
 J audit={
  {"tenant",draft.at("tenant")},{"cluster",draft.at("cluster")},{"resource",draft.at("resource")},
  {"version",draft.at("version")},{"draft",draft.at("draft")},{"actor",host.body.at("actor")},
  {"priorKeyVersion",metadata.at("keyVersion")},{"keyVersion",replacement.key.provider_version},
  {"priorEnvelopeRevision",draft.at("rewrap")},{"envelopeRevision",host.revision},
  {"stateRevision",metadata.value("stateRevision",metadata.at("recordingRevision"))},
  {"policyRevision",host.previous},{"rewrappedAt",host.at}
 };
 metadata["keyVersion"]=replacement.key.provider_version;
 metadata["envelopeRevision"]=host.revision;
 metadata["rewrapDraft"]=draft.at("draft");
 metadata["rewrapBytes"]=draft.at("bytes");
 store(host,versions,key,metadata,host.at);
 store(host,rewraps,draft_id,audit);
 return 0;
}

static int record_completion(Host& host,const Policy& policy);

static int execute(Host& host){
 const auto& body=host.body;
 const auto actor=text(body,"actor");
 Policy policy(host.db,host.previous,host.at,actor);
 if(!authorized(host.db,policy,body,host.previous))return reject(host,"rejected: authorization denied");
 if(body.at("op")=="vaultSetState")return set_state(host,body);
 if(body.at("op")=="vaultAccess")return record_access(host,body);
 if(body.at("op")=="vaultAccessComplete")return record_completion(host,policy);
 const auto id=draft_key(body);
 const auto prior=record(host.db,drafts,id,host.previous);
 const auto& op=body.at("op");
 if(op=="vaultDraft"){
  const auto draft=intake(body);
  if(!prior.is_null())return prior==draft?0:reject(host,conflict);
  store(host,drafts,id,draft);
  return 0;
 }
 if(op=="vaultPart"){
  const auto index=body.at("index").get<std::size_t>(),size=prior.at("bytes").get<std::size_t>();
  const auto offset=index*part_bytes;
  const auto& hex=body.at("hex").get_ref<const std::string&>();
  if(offset>=size||hex.size()!=2*std::min(part_bytes,size-offset))return reject(host,conflict);
  const auto key=id+":"+std::to_string(index);
  const auto existing=record(host.db,parts,key,host.previous);
  if(!existing.is_null())return existing.at("hex")==hex?0:reject(host,conflict);
  store(host,parts,key,{{"hex",hex}});
  return 0;
 }
 if(prior.contains("rewrap"))return publish_rewrap(host,prior,id);
 const auto resource=resource_key(prior);
 const auto version=prior.at("version").get<I>();
 const auto version_key=resource+":"+std::to_string(version);
 const auto old=record(host.db,versions,version_key,host.previous,host.at);
 if(!old.is_null())return old.at("draft")==prior.at("draft")?0:reject(host,conflict);
 const auto head=record(host.db,heads,resource,host.previous);
 if(version!=(head.is_null()?1:head.at("version").get<I>()+1))return reject(host,conflict);
 if(prior.contains("expires")&&prior.at("expires").get<I>()<=host.at)return reject(host,conflict);
 const auto envelope=assemble(host.db,id,prior.at("bytes").get<std::size_t>(),host.previous);
 if(envelope.empty())return reject(host,conflict);
 raftdb::vault::Record parsed;
 try{parsed=raftdb::vault::decode_record(envelope);}
 catch(const std::invalid_argument&){return reject(host,conflict);}
 if(!same_resource(parsed.identity,prior))return reject(host,conflict);
 J metadata=prior;
 metadata["recordingRevision"]=host.revision;
 metadata["stateRevision"]=host.revision;
 metadata["stateActor"]=actor;
 metadata["keyVersion"]=parsed.envelope.key.provider_version;
 metadata["state"]="enabled";
 store(host,versions,version_key,metadata);
 store(host,heads,resource,{{"version",version}});
 return 0;
}

static J lookup_body(const J& input){
 const bool pinned=input.contains("revision"),timed=input.contains("at");
 if(input.at("op")=="vaultEnvelopeGet"){
  const bool completion=input.contains("completionRevision");
  require(input.size()==5+input.contains("check")+completion&&!pinned&&!timed,"Invalid vault provider lookup fields");
  if(input.contains("check"))require(input.at("check").is_boolean(),"Invalid vault provider check");
  auto query=access_ref(input);
  query["op"]="vaultEnvelopeGet";
  query["accessRevision"]=checked_number(input.at("accessRevision"),1,SAFE);
  query["check"]=input.value("check",false);
  if(completion){
   require(query.at("check")==true,"The vault completion check omits the envelope");
   query["completionRevision"]=checked_number(input.at("completionRevision"),1,SAFE);
  }
  return query;
 }
 if(input.at("op")=="vaultRewrapGet"){
  require(!timed&&input.size()==3+pinned,"Invalid vault key replacement lookup fields");
  J body={{"op","vaultRewrapGet"},{"tenant",sec_name(input.at("tenant"))},{"draft",sec_name(input.at("draft"))}};
  if(pinned)body["revision"]=checked_number(input.at("revision"),0,SAFE);
  return body;
 }
 if(input.at("op")=="vaultAccessGet"||input.at("op")=="vaultAccessCompletionGet"){
  require(!timed&&input.size()==4+pinned,"Invalid vault audit lookup fields");
  auto body=access_ref(input);
  body["op"]=input.at("op");
  if(pinned)body["revision"]=checked_number(input.at("revision"),0,SAFE);
  return body;
 }
 require(input.size()==5+pinned+timed,"Invalid vault metadata lookup fields");
 J body={{"op","vaultMetadata"},{"cluster",sec_name(input.at("cluster"))},{"tenant",sec_name(input.at("tenant"))},
         {"resource",sec_name(input.at("resource"))},{"version",checked_number(input.at("version"),1,SAFE)}};
 if(pinned)body["revision"]=checked_number(input.at("revision"),0,SAFE);
 if(timed)body["at"]=native_query::instant(input.at("at"));
 return body;
}

static J provider_read(Db& db,const Policy& provider,const std::string& actor,const J& body,I revision,I at){
 const auto access=record(db,accesses,access_key(body),revision);
 if(access.is_null()||access.at("accessRevision")!=body.at("accessRevision"))return nullptr;
 const auto lookup=version_key(access);
 const auto current=record(db,versions,lookup,revision,at);
 if(!eligible(current,at)||current.value("stateRevision",current.at("recordingRevision"))!=access.at("stateRevision"))
  return nullptr;
 const auto current_envelope=envelope_revision(current);
 // Older intents carry the authorization coordinates from which their
 // original envelope can still be resolved without adopting a later rewrap.
 if(access.contains("envelopeRevision")){
  if(access.at("envelopeRevision")!=current_envelope||access.at("keyVersion")!=current.at("keyVersion"))return nullptr;
 }else{
  const auto original=record(db,versions,lookup,access.at("policyRevision").get<I>(),access.at("authorizedAt").get<I>());
  if(original.is_null()||envelope_revision(original)!=current_envelope)return nullptr;
 }
 auto scope=retrieval_scope(access);
 const Policy requester(db,revision,at,text(access,"actor"));
 if(!requester.write(retrieval_policy,scope))return nullptr;
 scope["requester"]=access.at("actor");
 scope["keyVersion"]=current.at("keyVersion");
 if(provider.columns(provider_policy,"read",scope).size()!=scope.size())return nullptr;
 J result={{"cluster",access.at("cluster")},{"tenant",access.at("tenant")},{"resource",access.at("resource")},
           {"version",access.at("version")},{"accessRevision",access.at("accessRevision")},{"stateRevision",access.at("stateRevision")},
           {"envelopeRevision",current_envelope},{"keyVersion",current.at("keyVersion")},{"fenceRevision",revision}};
 if(body.contains("completionRevision")){
  const auto completion=record(db,completions,access_key(body),revision);
  if(completion.is_null()||completion.at("provider")!=actor||completion.at("outcome")!="opened"||
     completion.at("accessRevision")!=access.at("accessRevision")||
     completion.at("completionRevision")!=body.at("completionRevision")||completion.at("envelopeRevision")!=current_envelope)
   return nullptr;
  result["completionRevision"]=completion.at("completionRevision");
 }
 if(body.at("check")==true)return result;
 auto original=raftdb::vault::decode_record(assemble(db,draft_key(current),current.at("bytes").get<std::size_t>(),revision));
 if(!same_resource(original.identity,access))return nullptr;
 if(current.contains("rewrapDraft")){
  const auto id=text(current,"tenant")+"/"+text(current,"rewrapDraft");
  auto replacement=raftdb::vault::decode_key_replacement(assemble(db,id,current.at("rewrapBytes").get<std::size_t>(),revision));
  if(!same_resource(replacement.identity,access))return nullptr;
  original.envelope.key=std::move(replacement.key);
 }
 if(original.envelope.key.provider_version!=current.at("keyVersion"))return nullptr;
 const auto record=raftdb::vault::encode_record(original);
 constexpr char digits[]="0123456789abcdef";
 std::string encoded(record.size()*2,'0');
 for(std::size_t i=0;i<record.size();++i){
  encoded[2*i]=digits[record[i]>>4];encoded[2*i+1]=digits[record[i]&15];
 }
 result["record"]=std::move(encoded);
 return result;
}

static int record_completion(Host& host,const Policy& policy){
 const auto& body=host.body;
 auto query=access_ref(body);
 query["accessRevision"]=body.at("accessRevision");
 query["check"]=true;
 const auto key=access_key(query);
 auto prior=record(host.db,completions,key,host.previous);
 if(!prior.is_null()){
  if(prior.at("provider")!=body.at("actor")||prior.at("outcome")!=body.at("outcome")||
     prior.at("envelopeRevision")!=body.at("envelopeRevision"))return reject(host,conflict);
  return 0;
 }
 auto allowed=provider_read(host.db,policy,text(body,"actor"),query,host.previous,host.at);
 if(allowed.is_null()||allowed.at("envelopeRevision")!=body.at("envelopeRevision"))return reject(host,conflict);
 auto completion=record(host.db,accesses,key,host.previous);
 completion.erase("state");
 completion["envelopeRevision"]=allowed.at("envelopeRevision");
 completion["keyVersion"]=allowed.at("keyVersion");
 completion["provider"]=body.at("actor");
 completion["outcome"]=body.at("outcome");
 completion["completionRevision"]=host.revision;
 completion["completionPolicyRevision"]=host.previous;
 completion["completedAt"]=host.at;
 store(host,completions,key,completion);
 return 0;
}

static J read(Db& db,const Policy& policy,const J& body,I revision,I at){
 if(body.at("op")=="vaultRewrapGet"){
  auto entry=record(db,rewraps,draft_key(body),revision);
  return entry.is_null()?J(nullptr):policy.read(audit_policy,entry,body.contains("revision"));
 }
 if(body.at("op")=="vaultAccessGet"||body.at("op")=="vaultAccessCompletionGet"){
  auto entry=record(db,body.at("op")=="vaultAccessGet"?accesses:completions,access_key(body),revision);
  return entry.is_null()?J(nullptr):policy.read(audit_policy,entry,body.contains("revision"));
 }
 auto metadata=record(db,versions,version_key(body),revision,at);
 if(metadata.is_null())return nullptr;
 if(metadata.at("state")=="enabled"&&metadata.contains("expires")&&metadata.at("expires").get<I>()<=at)
  metadata["state"]="expired";
 return policy.read(policy_table,metadata,body.contains("revision")||body.contains("at"));
}

static J access_receipt(Db& db,const J& body,const std::string& actor,I revision){
 J key=body;
 key["actor"]=actor;
 const auto entry=record(db,accesses,access_key(key),revision);
 require(!entry.is_null(),"Vault access receipt unavailable");
 return {{"accessRevision",entry.at("accessRevision")},{"state","authorized"}};
}

static J completion_receipt(Db& db,const J& body,I revision){
 const auto entry=record(db,completions,access_key(access_ref(body)),revision);
 require(!entry.is_null(),"Vault provider completion receipt unavailable");
 return {{"accessRevision",entry.at("accessRevision")},{"completionRevision",entry.at("completionRevision")},
         {"envelopeRevision",entry.at("envelopeRevision")},{"outcome",entry.at("outcome")}};
}
}
