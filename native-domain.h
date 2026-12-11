#pragma once
#define RAFTDB_WORKFLOW_PROPERTY_EVALUATOR "raftdb-ontology-property-v1"
// Native domain bindings. All mutations run only in the enclosing committed
// state-machine transaction; trusted operator input is not a client identity.
extern "C" {
 int* qk_policy_action();int* qk_policy_table();int* qk_policy_subject();int* qk_policy_role();int* qk_policy_actual();int* qk_policy_expected();int* qk_policy_condition();int* qk_policy_roles();
 int* qk_policy_effect();int* qk_policy_col_count();int* qk_policy_cols();int* qk_policy_fields();int* qk_policy_decisions();
 int qk_policy_match(int,int,int,int,int,int,int);int qk_policy_columns(int,int);
 int qk_integrity_capacity();int* qk_integrity_keys();double* qk_integrity_from();double* qk_integrity_to();
 double* qk_integrity_gap_from();double* qk_integrity_gap_to();int qk_integrity_work();
 int qk_integrity_unique(int,int);int qk_integrity_fk(int,int,int);int qk_integrity_gaps(int,double,double,int);
}
namespace native_domain {
using namespace native_query;
static const std::string IDENTITIES="SecurityIdentity",POLICIES="SecurityPolicy",CONSTRAINTS="TemporalConstraint";
struct Fact{std::string entity;J value;double from,to;};
using Facts=std::vector<Fact>;
struct IntegrityReject:std::runtime_error{using std::runtime_error::runtime_error;};
static std::string sec_name(const J& v){
 require(v.is_string(),"Invalid security identifier");auto s=v.get<std::string>();require(!s.empty()&&s.size()<=48,"Invalid security identifier");
 auto alnum=[](char c){return letter(c)||(c>='0'&&c<='9');};require(alnum(s[0]),"Invalid security identifier");for(char c:s)require(alnum(c)||c=='_'||c=='-',"Invalid security identifier");return s;
}
static std::string relation(const J& v){auto s=name(v);validate_read_names(s,"_");return s;}
static J fields(const J& a,int max,bool empty=false){
 require(a.is_array()&&(empty||!a.empty())&&a.size()<=std::size_t(max),"Invalid field list");
 std::set<std::string> seen;J out=J::array();for(const auto& v:a){auto f=name(v);require(seen.insert(f).second,"Duplicate field");out.push_back(f);}return out;
}
static J identity_value(const J& v){
 require(v.is_object(),"Invalid identity");auto tenant=sec_name(v.at("tenant"));const auto& roles=v.at("roles");
 require(roles.is_array()&&roles.size()<=16,"Invalid roles");std::set<std::string> sorted;for(const auto& r:roles)sorted.insert(sec_name(r));
 J attrs=v.value("attrs",J::object());require(attrs.is_object()&&attrs.size()<=16,"Invalid attributes");
 for(auto it=attrs.begin();it!=attrs.end();++it){name(J(it.key()));require(scalar(it.value()),"Invalid attribute");}
 return {{"tenant",tenant},{"roles",sorted},{"attrs",normalized(attrs)}};
}
static J policy_value(const J& p){
 require(p.is_object(),"Invalid policy");auto effect=p.at("effect"),action=p.at("action");
 require(effect=="allow"||effect=="deny","Invalid policy effect");require(action=="read"||action=="history"||action=="write"||action=="export","Invalid policy action");
 require(p.contains("role")!=p.contains("subject"),"Choose role or subject");
 J out={{"effect",effect},{"action",action},{"table",p.at("table")=="*"?"*":relation(p.at("table"))}};
 if(p.contains("role"))out["role"]=sec_name(p["role"]);else out["subject"]=sec_name(p["subject"]);
 auto cols=p.value("columns",J("*"));if(cols!="*"){cols=fields(cols,32);std::sort(cols.begin(),cols.end());}out["columns"]=cols;
 if(p.contains("where")){const auto& w=p["where"];require(w.is_object()&&w.contains("equals")!=w.contains("attr"),"Invalid ABAC condition");J where={{"field",name(w.at("field"))}};
  if(w.contains("equals")){require(scalar(w["equals"]),"Invalid scalar condition");where["equals"]=normalized(w["equals"]);}else where["attr"]=name(w["attr"]);out["where"]=where;
 }return out;
}
static J constraint_value(const J& v){
 require(v.is_object(),"Invalid constraint");bool scoped=v.value("tenantScoped",J(true))!=false;
 auto kind=v.value("kind","foreignKey");
 if(kind=="unique")return {{"kind","unique"},{"table",relation(v.at("table"))},{"fields",fields(v.at("fields"),8)},{"tenantScoped",scoped}};
 require(kind=="foreignKey","Invalid constraint kind");
 auto a=fields(v.at("fields"),8),b=fields(v.at("references"),8);require(a.size()==b.size(),"Invalid FK fields");
 auto action=v.value("onDelete","restrict");require(action=="restrict"||action=="cascade","Invalid delete action");
 J out={{"child",relation(v.at("child"))},{"parent",relation(v.at("parent"))},{"fields",a},{"references",b},{"tenantScoped",scoped}};
 if(action=="cascade")out["onDelete"]=action;return out;
}
static Facts facts(Db& db,const std::string& table,I revision,double from=-TIME,double to=INF,const std::string& entity=""){
 Statement s(db.db,"SELECT entity_key,value_json,valid_from,valid_to FROM temporal_versions WHERE relation=? AND (?='' OR entity_key=?) AND tx_from<=? AND (tx_to IS NULL OR tx_to>?) AND (? IS NULL OR valid_from<?) AND (valid_to IS NULL OR valid_to>?) ORDER BY entity_key,valid_from");
 s.text(1,table);s.text(2,entity);s.text(3,entity);s.integer(4,revision);s.integer(5,revision);s.end(6,to);s.end(7,to);s.integer(8,static_cast<I>(from));Facts out;
 while(s.row()){if(out.size()>=20000)throw IntegrityReject("Constraint/authorization scan limit");out.push_back({s.str(0),J::parse(s.str(1)),double(s.number(2)),s.null(3)?INF:double(s.number(3))});}return out;
}
static I latest(Db& db){return db.scalar("SELECT COALESCE(MAX(tx),0) FROM temporal_transactions");}
static I policy_time(Db& db){return db.scalar("SELECT COALESCE(MAX(recorded_at),0) FROM temporal_transactions");}
class Policy {
 std::string subject;J ident;std::vector<J> rules;
public:
 Policy(Db& db,I revision,I at,const std::string& actor):subject(actor){
  auto ids=facts(db,IDENTITIES,revision,at,double(at)+1,actor);if(ids.size()>1)throw std::runtime_error("Overlapping identities");
  if(!ids.empty())ident=identity_value(ids[0].value);
  if(!ident.is_null()){auto fs=facts(db,POLICIES,revision,at,double(at)+1);require(fs.size()<=10000,"Policy count limit");for(auto& r:fs)rules.push_back(policy_value(r.value));}
 }
 bool present()const{return !ident.is_null();}
 J read_context()const{return J::array({subject,ident,rules});}
 bool tenant_is(const std::string& tenant)const{return present()&&ident.at("tenant")==tenant;}
 bool has_role(const char* role)const{
  if(present())for(const auto& allowed:ident.at("roles"))if(allowed==role)return true;
  return false;
 }
 bool admin()const{return has_role("security-admin");}
 bool complete_read(const std::string& table)const{
  if(!present())return false;
  for(const char* action:{"read","history"}){
   bool allowed=false;
   for(const auto& rule:rules){
    if(rule.at("action")!=action||(rule.at("table")!=table&&rule.at("table")!="*"))continue;
    const bool matches=rule.contains("subject")?rule.at("subject")==subject:
     has_role(rule.at("role").get_ref<const std::string&>().c_str());
    if(!matches)continue;
    if(rule.at("effect")=="deny")return false;
    if(rule.at("columns")=="*"&&!rule.contains("where"))allowed=true;
   }
   if(!allowed)return false;
  }
  return true;
 }
 std::set<std::string> columns(const std::string& table,const std::string& action,const J& row)const{
  std::set<std::string> out;if(!present()||!row.is_object()||!row.contains("tenant")||row["tenant"]!=ident["tenant"])return out;
  validate_read_names(table,"_");require(row.size()<=10000,"Policy column count limit");
  Dict d;int act=d.id(action),tab=d.id(table),sub=d.id(subject),tenant=d.id(ident["tenant"]),rowTenant=d.id(row["tenant"]);
  const auto& roles=ident["roles"];for(int i=0;i<int(roles.size());++i)qk_policy_roles()[i]=d.id(roles[i]);
  for(int i=0;i<int(rules.size());++i){const auto& p=rules[i];qk_policy_action()[i]=d.id(p["action"]);qk_policy_table()[i]=p["table"]=="*"?0:d.id(p["table"]);qk_policy_subject()[i]=p.contains("subject")?d.id(p["subject"]):0;qk_policy_role()[i]=p.contains("role")?d.id(p["role"]):0;
   qk_policy_condition()[i]=p.contains("where");qk_policy_actual()[i]=qk_policy_expected()[i]=0;
   if(p.contains("where")){const auto& w=p["where"];auto f=w["field"].get<std::string>();if(row.contains(f)&&scalar(row[f]))qk_policy_actual()[i]=d.id(row[f],true);
    if(w.contains("equals"))qk_policy_expected()[i]=d.id(w["equals"],true);else {auto a=w["attr"].get<std::string>();if(ident["attrs"].contains(a))qk_policy_expected()[i]=d.id(ident["attrs"][a],true);}}
  }
  int n=qk_policy_match(rules.size(),act,tab,sub,tenant,rowTenant,roles.size());check(n);
  std::vector<int> matches(qk_index(),qk_index()+n);std::vector<std::string> names;
  for(auto it=row.begin();it!=row.end();++it){qk_policy_fields()[names.size()]=d.id(it.key());names.push_back(it.key());}
  for(int i=0;i<n;++i){const auto& p=rules[matches[i]];qk_policy_effect()[i]=p["effect"]=="allow"?1:2;auto cols=p["columns"];qk_policy_col_count()[i]=cols=="*"?-1:int(cols.size());
   if(cols!="*")for(int j=0;j<int(cols.size());++j)qk_policy_cols()[i*32+j]=d.id(cols[j]);}
  check(qk_policy_columns(n,names.size()));for(int i=0;i<int(names.size());++i)if(qk_policy_decisions()[i]==1)out.insert(names[i]);return out;
 }
 bool write(const std::string& table,const J& row)const{return row.is_object()&&!row.empty()&&columns(table,"write",row).size()==row.size();}
 J read(const std::string& table,const J& row,bool history,bool exporting=false)const{
  auto allowed=columns(table,"read",row);
  if(history){auto h=columns(table,"history",row);for(auto it=allowed.begin();it!=allowed.end();)if(!h.count(*it))it=allowed.erase(it);else ++it;}
  if(exporting){auto e=columns(table,"export",row);for(auto it=allowed.begin();it!=allowed.end();)if(!e.count(*it))it=allowed.erase(it);else ++it;}
  if(allowed.empty())return nullptr;J result=J::object();for(const auto& k:allowed)result[k]=row.at(k);return result;
 }
};
static J secured_query(Db& db,const std::string& actor,I revision,double from,double to,bool snapshot,bool historical,const std::string& plan,bool exporting=false){
 // Local trusted operator diagnostics use current committed policy state.
 // A remote gateway must provide a fresh committed fence before invoking it.
 I policyRevision=latest(db),at=policy_time(db);Policy policy(db,policyRevision,at,actor);
 require(policy.present(),"Authorization denied");
 return native_query::query(db,revision,from,to,snapshot,plan,[&](const std::string& table,const J& row){return policy.read(table,row,historical,exporting);});
}
static J tuple(const Fact& r,const J& fields,bool scoped){
 J result=J::array();bool hasNull=false;
 for(const auto& f:fields){auto k=f.get<std::string>();if(!r.value.contains(k))throw IntegrityReject("Missing constraint field");const auto& v=r.value[k];if(v.is_null())hasNull=true;result.push_back(v);}
 if(hasNull)return nullptr;
 for(const auto& v:result)if(!scalar(v))throw IntegrityReject("Non-scalar constraint field");
 if(scoped){if(!r.value.contains("tenant")||!r.value["tenant"].is_string()||r.value["tenant"]=="")throw IntegrityReject("Missing tenant");result.insert(result.begin(),r.value["tenant"]);}
 return result;
}
static std::vector<J> constraints(Db& db,I rev){
 auto f=facts(db,CONSTRAINTS,rev,-TIME,double(-TIME)+1);if(f.size()>64)throw IntegrityReject("Constraint count limit");
 std::vector<J> rules;for(auto& r:f)rules.push_back(constraint_value(r.value));return rules;
}
static void validate_integrity(Host& c){
 int work=0;for(auto& rule:constraints(c.db,c.revision)){
  bool unique=rule.value("kind","")=="unique",scoped=rule.value("tenantScoped",true);
  auto parents=facts(c.db,unique?rule["table"].get<std::string>():rule["parent"].get<std::string>(),c.revision);
  auto children=unique?Facts{}:facts(c.db,rule["child"].get<std::string>(),c.revision);
  if(parents.size()+children.size()>std::size_t(qk_integrity_capacity()))throw IntegrityReject("Constraint scan limit");
  Dict d;auto encode=[&](const Facts& a,const J& f,int offset){for(int i=0;i<int(a.size());++i){auto k=tuple(a[i],f,scoped);qk_integrity_keys()[offset+i]=k.is_null()?0:d.id(k,true);qk_integrity_from()[offset+i]=a[i].from;qk_integrity_to()[offset+i]=a[i].to;}};
  encode(parents,unique?rule["fields"]:rule["references"],0);encode(children,rule["fields"],parents.size());
  int rc=unique?qk_integrity_unique(parents.size(),1000000-work):qk_integrity_fk(parents.size(),children.size(),1000000-work);work+=qk_integrity_work();
  if(rc!=0)throw IntegrityReject("Temporal integrity violation or work limit");
 }
}
struct SecContext{
 Host& host;std::unique_ptr<Policy> policy;Facts before;std::string beforeTable;
};
static SecContext* sec=nullptr;
struct CascadeContext {
 Host& host;std::vector<J> rules;J rule;Facts parents,prior,children;Fact child;
 std::vector<std::pair<double,double>> gaps;
 std::set<std::pair<std::string,std::string>> explicitChanges;std::unique_ptr<Policy> policy;int work=0;
};
static CascadeContext* cascade=nullptr;
static std::vector<std::pair<double,double>> gaps(CascadeContext& c,const Facts& parents,const Fact& child,const J& k){
 int n=0;const auto expected=semantic_key(k);
 for(const auto& f:parents)if(semantic_key(tuple(f,c.rule["references"],c.rule.value("tenantScoped",true)))==expected){
  if(n>=qk_integrity_capacity())throw IntegrityReject("Cascade scan limit");
  qk_integrity_keys()[n]=1;qk_integrity_from()[n]=f.from;qk_integrity_to()[n]=f.to;++n;
 }
 int count=qk_integrity_gaps(n,child.from,child.to,1000000-c.work);c.work+=qk_integrity_work();if(count<0)throw IntegrityReject("Cascade work limit");
 std::vector<std::pair<double,double>> out;for(int i=0;i<count;++i)out.emplace_back(qk_integrity_gap_from()[i],qk_integrity_gap_to()[i]);return out;
}
static std::string client_key(const J& value){
 require(value.is_string(),"Invalid client key");
 auto key=value.get<std::string>();
 require(key.size()>=8&&key.size()<=64,"Invalid client key");
 for(char c:key)require(letter(c)||(c>='0'&&c<='9')||c=='-'||c=='_',"Invalid client key");
 return key;
}
static J security_body(const J& j){
 require(j.is_object()&&j.at("op").is_string(),"Invalid security command");std::string op=j["op"].get<std::string>();J body={{"op",op}};
 if(op=="secBootstrap"){body["subject"]=sec_name(j.at("subject"));body["tenant"]=sec_name(j.at("tenant"));require(!j.contains("ik"),"Invalid client key");return body;}
 body["actor"]=sec_name(j.at("actor"));
 if(op=="secFence"){require(!j.contains("ik"),"Invalid client key");
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
  if(j.contains("membershipIntent")){
   const auto& m=j.at("membershipIntent");require(m.is_object(),"Invalid membership intent");
   auto op=m.at("op").get<std::string>();
   if(op=="membershipStatus")require(m.size()==1,"Invalid membership status intent");
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
   else if(op=="identityOperationStatus"){require(m.size()==2,"Invalid identity status intent");count(m.at("proposalIndex"),2,2147483646);}
#endif
   else {require(op=="membershipPropose"&&m.size()==4,"Invalid membership proposal intent");count(m.at("targetMask"),1,127);count(m.at("expectedMask"),1,127);count(m.at("expectedConfigIndex"),0,2147483646);}
   body["membershipIntent"]=m;
  }
#endif
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
  if(j.contains("identityIntent")){
   require(!j.contains("membershipIntent"),"Conflicting administrative intents");
   const auto& m=j.at("identityIntent");
   require(m.is_object(),"Invalid identity intent");
   const auto op=m.at("op").get<std::string>();
   auto hex64=[&](const char* field){
    const auto v=m.at(field).get<std::string>();
    require(v.size()==64&&v.find_first_not_of("0123456789abcdef")==std::string::npos&&v.find_first_not_of('0')!=std::string::npos,"Invalid identity fingerprint");
   };
   if(op=="identityChallenge"||op=="identityStage"||op=="identityEnroll"){
    require(m.size()==(op=="identityChallenge"?5:6),"Invalid credential intent");count(m.at("slot"),0,6);
    auto epoch=m.at("expectedEpoch").get<std::string>();
    require(!epoch.empty()&&epoch.size()<=20&&epoch.find_first_not_of("0123456789")==std::string::npos&&(epoch.size()==1||epoch[0]!='0')&&(epoch.size()<20||epoch<="18446744073709551615"),"Invalid identity epoch");
    if(op=="identityChallenge"){
     auto action=m.at("action").get<std::string>();
     require(action=="enroll"||action=="stage","Invalid challenge action");
    }else{hex64("nonce");hex64("publicKeyFingerprint");}
    hex64("certificateFingerprint");
   }else if(op=="identityCancelStage"||op=="identityRetire"||op=="identityActivate"){
    require(m.size()==4,"Invalid credential retirement or cancellation intent");count(m.at("slot"),0,6);
    auto epoch=m.at("expectedEpoch").get<std::string>();
    require(!epoch.empty()&&epoch.size()<=20&&epoch.find_first_not_of("0123456789")==std::string::npos&&(epoch.size()==1||epoch[0]!='0')&&(epoch.size()<20||epoch<="18446744073709551615"),"Invalid identity epoch");
    hex64(op=="identityRetire"?"activeFingerprint":"stagedFingerprint");
   }else{
    require(op=="identityVerify"&&m.size()==2,"Invalid proof intent");hex64("nonce");
   }
   body["identityIntent"]=m;
  }
#endif
  return body;}
 if(op=="secWrite"){body["changes"]=j.at("changes");}
 else {
  require(op=="secIdentity"||op=="secPolicy"||op=="secConstraint","Unsupported security command");
  auto field=op=="secIdentity"?"subject":"key";body[field]=sec_name(j.at(field));J value=j.value("value",J());
  body["value"]=value.is_null()?J():op=="secIdentity"?identity_value(value):op=="secPolicy"?policy_value(value):constraint_value(value);
  if(op!="secConstraint"){if(j.contains("from"))body["from"]=instant(j.at("from"));if(j.contains("to")&&!j["to"].is_null()){require(body.contains("from"),"Finite end requires start");body["to"]=instant(j.at("to"));require(body["from"].get<I>()<body["to"].get<I>(),"Invalid grant interval");}}
 }
 if(j.contains("ik"))body["ik"]=client_key(j["ik"]);
 return body;
}
static std::string replay_key(J body){body.erase("ik");return key(body);}
}
namespace native_ontology_dependencies {
 static void catalog_published(Host&,const native_query::J&);
 static void schema_adopted(Host&,const native_query::J&);
}
#include "native-ontology-catalog.h"
#if defined(RAFTDB_NATIVE_CLUSTER)
#include "workflow/replicated_temporal.hpp"
#include "workflow/native_secured.inc"
#endif
using native_domain::IntegrityReject;
static Host parse_sql_command(Db&,I,const std::string&,bool,const native_query::J&);
static i32 sql_execute(Host&,bool);static int sql_managed(Host&,const std::string&);static bool sql_is_managed(Db&,I,I,const std::string&);
#include "native-ontology-schema.h"
#include "native-ontology-assertions.h"
#include "native-ontology-dependencies.h"
#include "native-ontology-reasoning.h"
#include "native-ontology-impact-inferences.h"
#include "native-ontology-impact.h"
#include "native-ontology-migration.h"
#include "native-ontology-validation.h"
#include "native-ontology-memory.h"
#include "native-ontology-read.h"
#include "native-ontology-graph-write.h"
#include "native-ontology-assertion-import.h"
#include "native-vault.h"
#include "workflow/native_operation_registry.inc"
#if defined(RAFTDB_NATIVE_CLUSTER)
#include "workflow/native_actions.inc"
#endif
static_assert(native_vault::security_operation>native_ontology_assertion_import::security_operation,
              "Vault security operation must not collide with ontology operations");
static Host parse_decoded_command(Db& db,I request,const std::string& raw,bool replicated,const native_query::J& j){
 using namespace native_query;using namespace native_domain;
 auto op=j.at("op").get<std::string>();
 if(native_vault::mutation(op)){
  Host c{db,request,0,instant(j.at("ts")),0,raw,"applied",{}};
  c.body=native_vault::mutation_body(j);
  c.operation=0;c.securityOp=native_vault::security_operation;
  return c;
 }
 if(native_ontology_memory::mutation(op)){
  Host c{db,request,0,instant(j.at("ts")),0,raw,"applied",{}};
  c.body=native_ontology_memory::mutation_body(j);
  c.operation=0;c.securityOp=native_ontology_memory::security_operation;
  return c;
 }
 if(op=="temporal")return parse_temporal(db,request,raw,replicated);
 if(op=="sqlSchema"||op=="sqlPatch")return parse_sql_command(db,request,raw,replicated,j);
#if defined(RAFTDB_NATIVE_CLUSTER)
 if(workflow_actions::mutation(op)||op==workflow_actions::wire_operation){
  Host c{db,request,0,instant(j.at("ts")),0,raw,"applied",{}};
  c.body=op==workflow_actions::wire_operation?workflow_actions::decode_command(j):workflow_actions::mutation_body(j);
  c.operation=0;c.securityOp=workflow_actions::security_operation;return c;
 }
 if(secured_workflow::mutation(op)){
  Host c{db,request,0,instant(j.at("ts")),0,raw,"applied",{}};
  c.body=secured_workflow::mutation_body(db,j);c.operation=0;c.securityOp=secured_workflow::security_operation;return c;
 }
#endif
 if(native_ontology_graph_write::mutation(op)){
  Host c{db,request,0,instant(j.at("ts")),0,raw,"applied",{}};
  c.body=native_ontology_graph_write::mutation_body(j);
  c.operation=0;c.securityOp=native_ontology_graph_write::security_operation;
  return c;
 }
 if(native_ontology_assertion_import::mutation(op)||op==native_ontology_assertion_import::wire_part){
  Host c{db,request,0,instant(j.at("ts")),0,raw,"applied",{}};
  c.body=native_ontology_assertion_import::mutation_body(j);
  c.operation=0;c.securityOp=native_ontology_assertion_import::security_operation;
  return c;
 }
 if(native_ontology_migration::mutation(op)||op==native_ontology_migration::wire_part){
  Host c{db,request,0,instant(j.at("ts")),0,raw,"applied",{}};
  c.body=native_ontology_migration::mutation_body(j);
  c.operation=0;c.securityOp=native_ontology_migration::security_operation;
  return c;
 }
 if(op==native_ontology_dependencies::wire_operation||native_ontology_dependencies::mutation(op)){
  Host c{db,request,0,instant(j.at("ts")),0,raw,"applied",{}};
  c.body=op==native_ontology_dependencies::wire_operation?native_ontology_dependencies::decode_command(j):
         native_ontology_dependencies::mutation_body(j);
  c.operation=0;c.securityOp=native_ontology_dependencies::security_operation;
  return c;
 }
 if(native_ontology_assertions::mutation(op)){
  Host c{db,request,0,instant(j.at("ts")),0,raw,"applied",{}};
  c.body=native_ontology_assertions::mutation_body(j);
  c.operation=0;c.securityOp=native_ontology_assertions::security_operation;
  return c;
 }
 if(native_ontology::mutation(op)||native_ontology_schema::mutation(op)){
  Host c{db,request,0,instant(j.at("ts")),0,raw,"applied",{}};
  const bool schema=native_ontology_schema::mutation(op);
  c.body=schema?native_ontology_schema::mutation_body(j):native_ontology::mutation_body(j);
  c.operation=0;c.securityOp=schema?native_ontology_schema::security_operation:native_ontology::security_operation;
  return c;
 }
 const std::vector<std::string> inventory={"put","delete","adjust","transfer"};
 auto inv=std::find(inventory.begin(),inventory.end(),op);
 if(inv!=inventory.end()){
  auto sku=[](const J& j){require(j.is_string(),"Invalid SKU");auto s=j.get<std::string>();require(!s.empty()&&s.size()<=24,"Invalid SKU");for(char a:s)require(letter(a)||(a>='0'&&a<='9')||a=='-'||a=='_',"Invalid SKU");return s;};
  auto k=sku(j.at("sku"));if(op!="delete"){int qty=count(j.at("qty"),op=="adjust"?-1000000:op=="transfer"?1:0,1000000);(void)qty;}
  if(op=="transfer")require(sku(j.at("to"))!=k,"Invalid transfer");
  if(op=="put"){auto label=j.at("label").get<std::string>();require(utf16(label).size()<=60&&label.find_first_not_of(" \t\r\n")!=std::string::npos,"Invalid inventory label");}
  Host c{db,request,0,instant(j.at("ts")),0,raw,"applied",{}};
  if(j.contains("lc")){require(j["lc"].is_number_integer()&&j["lc"].get<double>()>=0&&j["lc"].get<double>()<=SAFE,"Invalid logical clock");c.proposedLogical=j["lc"].get<I>();}
  c.operation=3+int(inv-inventory.begin());c.body=j;return c;
 }
 const std::vector<std::string> ops={"secBootstrap","secFence","secConstraint","secIdentity","secPolicy","secWrite"};
 auto it=std::find(ops.begin(),ops.end(),op);require(it!=ops.end(),"Unsupported native domain command");auto body=security_body(j);
 Host c{db,request,0,instant(j.at("ts")),0,raw,"applied",{}};
 if(j.contains("lc")){require(j["lc"].is_number_integer()&&j["lc"].get<double>()>=0&&j["lc"].get<double>()<=SAFE,"Invalid logical clock");c.proposedLogical=j["lc"].get<I>();}
 if(op=="secWrite"){
  auto temp=j;temp["op"]="temporal";auto parsed=parse_temporal(db,request,temp.dump(),false);c.changes=std::move(parsed.changes);
  J changes=J::array();for(const auto& ch:c.changes){J row={{"op",ch.set?"set":"delete"},{"table",ch.relation},{"key",ch.key}};if(!ch.implicitFrom)row["from"]=ch.from;if(ch.to!=INF)row["to"]=static_cast<I>(ch.to);if(ch.set)row["value"]=J::parse(ch.json);changes.push_back(row);}body["changes"]=changes;
 }
 c.body=std::move(body);c.operation=0;c.securityOp=static_cast<int>(it-ops.begin());return c;
}
static Host parse_command(Db& db,I request,const std::string& raw,bool replicated){
 native_query::require(raw.size()<(replicated?512u:65537u),"Command size invalid");
 return parse_decoded_command(db,request,raw,replicated,native_query::parse(raw));
}
static i32 domain_replay(Host& c){
 using namespace native_domain;
 if(c.operation!=0||!c.body.contains("ik"))return 0;
 auto actor=c.body["actor"].get<std::string>(),id=c.body["ik"].get<std::string>();
 Statement s(c.db.db,"SELECT command,outcome,log_index FROM local_receipts WHERE json_extract(command,'$.actor')=? AND json_extract(command,'$.ik')=? ORDER BY log_index LIMIT 1");s.text(1,actor);s.text(2,id);
 if(!s.row())return 0;Policy policy(c.db,c.previous,c.at,actor);
 bool allowed=c.securityOp==native_vault::security_operation?native_vault::authorized(c.db,policy,c.body,c.previous):
  c.securityOp==native_ontology::security_operation?native_ontology::allowed(policy,c.body):
  c.securityOp==native_ontology_schema::security_operation?native_ontology_schema::allowed(policy,c.body):
  c.securityOp==native_ontology_dependencies::security_operation?native_ontology_dependencies::allowed(policy,c.body):
  c.securityOp==native_ontology_migration::security_operation?native_ontology_migration::allowed(policy,c.body):
  c.securityOp==native_ontology_memory::security_operation?native_ontology_memory::allowed(policy,c.body,c.revision):
  c.securityOp==native_ontology_graph_write::security_operation?native_ontology_graph_write::allowed(policy,c.body):
  c.securityOp==native_ontology_assertion_import::security_operation?
   native_ontology_assertion_import::allowed(c.db,c.previous,policy,c.body):
  c.securityOp==native_ontology_assertions::security_operation?native_ontology_assertions::allowed(
   policy,native_ontology_assertions::values(c.body,c.revision)):
  c.securityOp==5?policy.present():policy.admin();

#if defined(RAFTDB_NATIVE_CLUSTER)
 if(c.securityOp==workflow_actions::security_operation)allowed=workflow_actions::replay_allowed(c,policy,s.number(2));
 if(c.securityOp==secured_workflow::security_operation)allowed=secured_workflow::allowed(c,policy);
#endif
 if(!allowed){c.outcome="rejected: authorization denied";return 1;}
 auto old=parse_command(c.db,c.request,s.str(0),false);
 c.outcome=replay_key(old.body)!=replay_key(c.body)?"rejected: idempotency key conflict":s.str(1);return 1;
}
static i32 domain_execute(Host& c,i32 op){
 using namespace native_domain;
 if(op==1)return sql_execute(c,false);if(op!=0)return -1;
 if(c.securityOp==native_vault::security_operation)return guard([&]{return native_vault::execute(c);});
 if(c.securityOp==native_ontology::security_operation)return guard([&]{return native_ontology::execute(c);});
 if(c.securityOp==native_ontology_schema::security_operation)return guard([&]{return native_ontology_schema::execute(c);});
 if(c.securityOp==native_ontology_assertions::security_operation)return guard([&]{
  const int result=native_ontology_assertions::execute(c);
  if(result==0)native_ontology_reasoning::refresh(c);
  return result;
 });
 if(c.securityOp==native_ontology_dependencies::security_operation)return guard([&]{return native_ontology_dependencies::execute(c);});
 if(c.securityOp==native_ontology_migration::security_operation)return guard([&]{return native_ontology_migration::execute(c);});
 if(c.securityOp==native_ontology_memory::security_operation)return guard([&]{return native_ontology_memory::execute(c);});
 if(c.securityOp==native_ontology_graph_write::security_operation)return guard([&]{return native_ontology_graph_write::execute(c);});
 if(c.securityOp==native_ontology_assertion_import::security_operation)return guard([&]{return native_ontology_assertion_import::execute(c);});

#if defined(RAFTDB_NATIVE_CLUSTER)
 if(c.securityOp==workflow_actions::security_operation)return guard([&]{return workflow_actions::execute(c);});
 if(c.securityOp==secured_workflow::security_operation)return guard([&]{return secured_workflow::execute(c);});
#endif
 SecContext context{c};if(sec)return -1;sec=&context;
 try{int rc=state_security(c.securityOp);sec=nullptr;return rc;}catch(...){sec=nullptr;throw;}
}
extern "C" i32 host_sec_bootstrapped(){return guard([]{Statement s(h().db.db,"SELECT 1 FROM temporal_versions WHERE relation='SecurityIdentity' LIMIT 1");return s.row()?1:0;});}
extern "C" i32 host_sec_identity(){return guard([]{using namespace native_domain;auto& c=h();sec->policy=std::make_unique<Policy>(c.db,c.previous,c.at,c.body["actor"].get<std::string>());return sec->policy->present()?1:0;});}
extern "C" i32 host_sec_admin(){return guard([]{return native_domain::sec->policy->admin()?1:0;});}
extern "C" i32 host_sec_metadata(i32 op){return guard([&]{
 using namespace native_domain;auto& c=h();auto& b=c.body;
 J v;std::string table,id;I from=c.at;double to=INF;
 if(op==0){table=IDENTITIES;id=b["subject"].get<std::string>();v={{"tenant",b["tenant"]},{"roles",J::array({"security-admin"})},{"attrs",J::object()}};}
 else if(op==2){table=CONSTRAINTS;id=b["key"].get<std::string>();v=b["value"];from=-TIME;}
 else {table=op==3?IDENTITIES:POLICIES;id=b[op==3?"subject":"key"].get<std::string>();v=b["value"];if(b.contains("from"))from=instant(b["from"]);if(b.contains("to"))to=instant(b["to"]);}
 c.change={table,id,v.is_null()?"":v.dump(),from,to,!v.is_null()};
 return state_replace(c.revision,from,to,c.change.set?1:0);
});}
extern "C" i32 host_sec_count(){return static_cast<i32>(h().changes.size());}
extern "C" i32 host_sec_managed(i32 i){return guard([&]{return sql_managed(h(),h().changes.at(i).relation);});}
extern "C" i32 host_sec_before(i32 i){return guard([&]{using namespace native_domain;auto& c=h();const auto& ch=c.changes.at(i);sec->beforeTable=ch.relation;sec->before=facts(c.db,ch.relation,c.previous,ch.implicitFrom?c.at:ch.from,ch.to,ch.key);return static_cast<i32>(sec->before.size());});}
extern "C" i32 host_sec_before_allowed(i32 i){return guard([&]{using namespace native_domain;return sec->policy->write(sec->beforeTable,sec->before.at(i).value)?1:0;});}
extern "C" i32 host_sec_kind(i32 i){return h().changes.at(i).set?1:0;}
extern "C" i32 host_sec_after_allowed(i32 i){return guard([&]{using namespace native_domain;const auto& ch=h().changes.at(i);return sec->policy->write(ch.relation,J::parse(ch.json))?1:0;});}
extern "C" i32 host_sec_apply(i32 managed){return managed?sql_execute(h(),true):state_batch();}
extern "C" i32 host_sec_reject(i32 reason){h().outcome=reason==1?"rejected: security already initialized":reason==2?"rejected: mixed managed and generic writes":"rejected: authorization denied";return 1;}
extern "C" i32 host_cascade_rules(){return static_cast<i32>(native_domain::cascade->rules.size());}
extern "C" i32 host_cascade_prepare(i32 i){
 using namespace native_domain;auto& x=*cascade;auto& c=x.host;
 x.rule=x.rules.at(i);x.parents=facts(c.db,x.rule["parent"].get<std::string>(),c.revision);x.prior=facts(c.db,x.rule["parent"].get<std::string>(),c.previous);x.children=facts(c.db,x.rule["child"].get<std::string>(),c.revision);
 if(x.parents.size()+x.prior.size()+x.children.size()>20000)throw IntegrityReject("Cascade scan limit");return static_cast<i32>(x.children.size());
}
extern "C" i32 host_cascade_child(i32 i){
 using namespace native_domain;auto& x=*cascade;x.child=x.children.at(i);auto k=tuple(x.child,x.rule["fields"],x.rule.value("tenantScoped",true));x.gaps.clear();if(k.is_null())return 0;
 x.work+=x.parents.size()+x.prior.size();if(x.work>1000000)throw IntegrityReject("Cascade work limit");
 x.gaps=gaps(x,x.parents,x.child,k);if(x.gaps.empty())return 0;auto table=x.rule["child"].get<std::string>();
 if(table=="inventory"||!gaps(x,x.prior,x.child,k).empty()||sql_is_managed(x.host.db,x.host.previous,x.host.at,table)||x.explicitChanges.count({table,x.child.entity})||(x.policy&&!x.policy->write(table,x.child.value)))throw IntegrityReject("Cascade not authorized or unsupported");
 return static_cast<i32>(x.gaps.size());
}
extern "C" i32 host_cascade_delete(i32 i){
 using namespace native_domain;auto& x=*cascade;auto& c=x.host;auto span=x.gaps.at(i);c.change={x.rule["child"].get<std::string>(),x.child.entity,"",static_cast<I>(span.first),span.second,false};
 return state_replace(c.revision,span.first,span.second,0);
}
static i32 domain_integrity(Host& c){
 using namespace native_domain;
 if(c.securityOp==native_vault::security_operation)return 0;
 if(c.securityOp==native_ontology_assertion_import::security_operation)return c.outcome=="applied"?0:1;
 if(c.securityOp==native_ontology_graph_write::security_operation&&c.outcome!="applied")return 1;
 // Public temporal constraints cannot name private ontology relations.
 if(c.securityOp==native_ontology::security_operation||c.securityOp==native_ontology_schema::security_operation||
    c.securityOp==native_ontology_assertions::security_operation||c.securityOp==native_ontology_dependencies::security_operation||
    c.securityOp==native_ontology_migration::security_operation||c.securityOp==native_ontology_memory::security_operation)return 0;

#if defined(RAFTDB_NATIVE_CLUSTER)
 if(c.securityOp==workflow_actions::security_operation||c.securityOp==secured_workflow::security_operation)return 0;
#endif
 try{
  std::vector<Change> changes=c.changes;if(changes.empty()&&c.operation==2&&!c.change.relation.empty())changes.push_back(c.change);
  try{native_ontology_schema::check_writes(c,changes);}
  catch(const std::exception&){c.outcome="rejected: ontology schema constraint";return 1;}
  bool deleting=!changes.empty()&&(c.operation==2||c.securityOp==5)&&std::all_of(changes.begin(),changes.end(),[](const Change& x){return !x.set;});
  if(deleting){CascadeContext x{c};for(auto& r:constraints(c.db,c.previous))if(r.value("onDelete","")=="cascade")x.rules.push_back(r);
   if(!x.rules.empty()){for(auto& ch:changes)x.explicitChanges.insert({ch.relation,ch.key});if(c.securityOp==5)x.policy=std::make_unique<Policy>(c.db,c.previous,c.at,c.body["actor"].get<std::string>());
    if(cascade)throw std::runtime_error("Reentrant cascade");cascade=&x;int rc;try{rc=state_cascade();cascade=nullptr;}catch(...){cascade=nullptr;throw;}if(rc)throw IntegrityReject("Cascade limit");}}
  validate_integrity(c);
  native_ontology_assertions::validate_references(c);
  return 0;
 }catch(const IntegrityReject&){return 1;}
}
