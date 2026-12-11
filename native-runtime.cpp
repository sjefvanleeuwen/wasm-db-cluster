// Standalone, trusted local operator runtime. No Node.js or browser.
// Local-only storage; do not use as a replacement for the secured Raft cluster.
#include <sqlite3.h>
#include <string>
#include <vector>
#include <iostream>
#include <stdexcept>
#include <limits>
#include <charconv>
#include <cstdint>
#include <memory>
#include <cstring>
#include <set>
#include <nlohmann/json.hpp>
#include <algorithm>
#include "state-machine.cpp"
#include "workflow/replicated_journal.hpp"
using I=sqlite3_int64;
static constexpr I SAFE=9007199254740991LL, TIME=8640000000000000LL;
#if defined(RAFTDB_NATIVE_CLUSTER)
static constexpr int FORMAT=1380205109;
#define RAFTDB_FORMAT_SQL "PRAGMA application_id=1380205109;"
#else
static constexpr int FORMAT=1380205108;
#define RAFTDB_FORMAT_SQL "PRAGMA application_id=1380205108;"
#endif
static const double INF=std::numeric_limits<double>::infinity();
struct Statement {
 sqlite3_stmt* s=nullptr;
 Statement(sqlite3* db,const char* sql){if(sqlite3_prepare_v2(db,sql,-1,&s,nullptr)!=SQLITE_OK)throw std::runtime_error(sqlite3_errmsg(db));}
 ~Statement(){sqlite3_finalize(s);}
 void check(int rc){if(rc!=SQLITE_OK)throw std::runtime_error(sqlite3_errmsg(sqlite3_db_handle(s)));}
 void text(int i,const std::string& v){check(sqlite3_bind_text(s,i,v.data(),static_cast<int>(v.size()),SQLITE_TRANSIENT));}
 void integer(int i,I v){check(sqlite3_bind_int64(s,i,v));}
 void end(int i,double v){if(v==INF)check(sqlite3_bind_null(s,i));else integer(i,static_cast<I>(v));}
 bool row(){int rc=sqlite3_step(s);if(rc==SQLITE_ROW)return true;if(rc==SQLITE_DONE)return false;throw std::runtime_error(sqlite3_errmsg(sqlite3_db_handle(s)));}
 void done(){if(row())throw std::runtime_error("Unexpected SQL row");}
 I number(int i){return sqlite3_column_int64(s,i);}
 std::string str(int i){const auto* p=sqlite3_column_text(s,i);return p?std::string(reinterpret_cast<const char*>(p),sqlite3_column_bytes(s,i)):"";}
 bool null(int i){return sqlite3_column_type(s,i)==SQLITE_NULL;}
};
struct Db {
 sqlite3* db=nullptr;
 explicit Db(const std::string& path){
  int rc=sqlite3_open_v2(path.c_str(),&db,SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE,nullptr);
  if(rc!=SQLITE_OK){std::string err=db?sqlite3_errmsg(db):"SQLite open failed";if(db)sqlite3_close(db);db=nullptr;throw std::runtime_error(err);}
  sqlite3_busy_timeout(db,5000);
 }
 ~Db(){if(db)sqlite3_close(db);}
 void exec(const char* sql){char* err=nullptr;int rc=sqlite3_exec(db,sql,nullptr,nullptr,&err);if(rc!=SQLITE_OK){std::string e=err?err:sqlite3_errmsg(db);sqlite3_free(err);throw std::runtime_error(e);}}
 I scalar(const char* sql){Statement s(db,sql);if(!s.row())throw std::runtime_error("Missing scalar");return s.number(0);}
 void init(){
  exec("BEGIN IMMEDIATE");
  try{
   I id=scalar("PRAGMA application_id");
   if(id==0){
    if(scalar("SELECT COUNT(*) FROM sqlite_schema WHERE name NOT LIKE 'sqlite_%'")!=0)throw std::runtime_error("Refusing non-local database");
    exec(RAFTDB_FORMAT_SQL "PRAGMA user_version=1;"
     "CREATE TABLE temporal_transactions(tx INTEGER PRIMARY KEY,request_id INTEGER UNIQUE NOT NULL,recorded_at INTEGER NOT NULL,logical INTEGER NOT NULL CHECK(logical>=0));"
     "CREATE TABLE temporal_versions(version_id INTEGER PRIMARY KEY,relation TEXT NOT NULL,entity_key TEXT NOT NULL,valid_from INTEGER NOT NULL,valid_to INTEGER,tx_from INTEGER NOT NULL,tx_to INTEGER,value_json TEXT NOT NULL,CHECK(valid_to IS NULL OR valid_from<valid_to),CHECK(tx_to IS NULL OR tx_from<tx_to));"
     "CREATE INDEX temporal_lookup ON temporal_versions(relation,entity_key,tx_from,tx_to,valid_from,valid_to);"
     "CREATE INDEX temporal_current ON temporal_versions(relation,entity_key,valid_from) WHERE tx_to IS NULL;"
     "CREATE TABLE local_receipts(request_id INTEGER PRIMARY KEY,log_index INTEGER NOT NULL,command TEXT NOT NULL,outcome TEXT NOT NULL);");
   }else if(id!=FORMAT||scalar("PRAGMA user_version")!=1)throw std::runtime_error("Unsupported local database format");
   exec(raftdb::workflow::storage::migrate_operator_rows);
   // Keep endpoint checks indexed when the same SQLite file is reopened by a newer build.
   exec("CREATE INDEX IF NOT EXISTS ontology_assertion_subject ON temporal_versions("
        "json_extract(value_json,'$.subjectRelation'),json_extract(value_json,'$.value.subject')) "
        "WHERE relation='@ontology/assertions' AND tx_to IS NULL AND json_extract(value_json,'$.value.asserted')=1;"
        "CREATE INDEX IF NOT EXISTS ontology_assertion_object ON temporal_versions("
        "json_extract(value_json,'$.objectRelation'),json_extract(value_json,'$.value.object')) "
        "WHERE relation='@ontology/assertions' AND tx_to IS NULL AND json_extract(value_json,'$.value.asserted')=1;"
        "COMMIT");
  }catch(...){exec("ROLLBACK");throw;}
 }
};
struct Change {std::string relation,key,json;I from;double to;bool set;bool implicitFrom=false;};
struct Version {I id,tx,from;double to;std::string json;};
struct Host {
 Db& db;I request,revision=0,proposed,logical=0;std::string canonical,outcome="applied";Change change;
 std::vector<Version> rows;std::string error;bool open=false;I forcedRevision=0;std::vector<Change> changes;
 nlohmann::json body;I previous=0,at=0,proposedLogical=0;int operation=2,securityOp=-1;
 nlohmann::json inventoryBefore=nlohmann::json::array(),inventoryAfter=nlohmann::json::array();
 bool governedWorkflowAction=false;
 std::set<std::pair<std::string,std::string>> touched;
};
static Host* active=nullptr;
static i32 domain_execute(Host&,i32);static i32 domain_integrity(Host&);static i32 domain_replay(Host&);static i32 sql_generic_guard(Host&);
template<class F> static i32 guard(F fn){
 if(!active)return -1;
 try{return fn();}catch(const std::exception& e){active->error=e.what();return -1;}catch(...){active->error="Unknown native host error";return -1;}
}
static Host& h(){return *active;}
static void insert(double from,double to,const std::string& json){
 auto& c=h();Statement s(c.db.db,"INSERT INTO temporal_versions(relation,entity_key,valid_from,valid_to,tx_from,tx_to,value_json) VALUES(?,?,?,?,?,NULL,?)");
 s.text(1,c.change.relation);s.text(2,c.change.key);s.integer(3,static_cast<I>(from));s.end(4,to);s.integer(5,c.revision);s.text(6,json);s.done();
 c.touched.emplace(c.change.relation,c.change.key);
}
extern "C" i32 host_scan(){return guard([]{
 auto& c=h();c.rows.clear();Statement s(c.db.db,"SELECT version_id,tx_from,valid_from,valid_to,value_json FROM temporal_versions WHERE relation=? AND entity_key=? AND tx_to IS NULL AND (valid_to IS NULL OR valid_to>?) AND (? IS NULL OR valid_from<?) ORDER BY valid_from");
 s.text(1,c.change.relation);s.text(2,c.change.key);s.integer(3,c.change.from);s.end(4,c.change.to);s.end(5,c.change.to);
 while(s.row()){if(c.rows.size()>=20000)throw std::runtime_error("Local mutation scan limit");c.rows.push_back({s.number(0),s.number(1),s.number(2),s.null(3)?INF:double(s.number(3)),s.str(4)});}
 return static_cast<i32>(c.rows.size());
});}
extern "C" double host_row_from(i32 i){return h().rows.at(i).from;}
extern "C" double host_row_to(i32 i){return h().rows.at(i).to;}
extern "C" double host_row_tx(i32 i){return h().rows.at(i).tx;}
extern "C" i32 host_close_version(i32 i,i32 discard){return guard([&]{
 auto& c=h();Statement s(c.db.db,discard?"DELETE FROM temporal_versions WHERE version_id=?":"UPDATE temporal_versions SET tx_to=? WHERE version_id=?");
 if(!discard)s.integer(1,c.revision);s.integer(discard?1:2,c.rows.at(i).id);s.done();
 c.touched.emplace(c.change.relation,c.change.key);return 0;
});}
extern "C" i32 host_insert_fragment(i32 i,double a,double b){return guard([&]{insert(a,b,h().rows.at(i).json);return 0;});}
extern "C" i32 host_insert_replacement(){return guard([]{auto& c=h();insert(c.change.from,c.change.to,c.change.json);return 0;});}
extern "C" i32 host_tx_begin(){return guard([]{h().db.exec("BEGIN IMMEDIATE");h().open=true;return 0;});}
extern "C" i32 host_tx_finish(i32 commit){return guard([&]{h().db.exec(commit?"COMMIT":"ROLLBACK");h().open=false;return 0;});}
extern "C" i32 host_tx_prior(){return guard([]{
 auto& c=h();Statement s(c.db.db,"SELECT log_index,command,outcome FROM local_receipts WHERE request_id=?");s.integer(1,c.request);
 if(!s.row())return 0;c.revision=s.number(0);
 if(s.str(1)!=c.canonical){c.outcome="rejected: idempotency key conflict";return 1;}c.outcome=s.str(2);return 1;
});}
extern "C" i32 host_tx_record(){return guard([]{
 auto& c=h();I last=0,physical=c.proposed,l=c.proposedLogical;
 Statement s(c.db.db,"SELECT tx,recorded_at,logical FROM temporal_transactions ORDER BY tx DESC LIMIT 1");
 if(s.row()){last=s.number(0);if(s.number(1)>physical){physical=s.number(1);l=s.number(2)+1;}else if(s.number(1)==physical)l=std::max(l,s.number(2))+1;}
 if(last>=SAFE||l>SAFE)throw std::runtime_error("Revision or logical clock overflow");
 c.revision=c.forcedRevision?c.forcedRevision:last+1;if(c.revision<=last||c.revision>SAFE)throw std::runtime_error("Non-monotonic replicated revision");c.logical=l;c.previous=last;c.at=physical;
 Statement w(c.db.db,"INSERT INTO temporal_transactions VALUES(?,?,?,?)");w.integer(1,c.revision);w.integer(2,c.request);w.integer(3,physical);w.integer(4,l);w.done();return 0;
});}
extern "C" i32 host_tx_replay(){return guard([]{return domain_replay(h());});}
static std::string inventory_key(Host& c,int i){return c.body.at(i==0?"sku":"to").get<std::string>();}
static nlohmann::json inventory_row(Host& c,int i){
 Statement s(c.db.db,"SELECT value_json FROM temporal_versions WHERE relation='inventory' AND entity_key=? AND tx_to IS NULL AND valid_from<=? AND (valid_to IS NULL OR valid_to>?)");
 s.text(1,inventory_key(c,i));s.integer(2,c.at);s.integer(3,c.at);if(!s.row())return nullptr;
 auto v=nlohmann::json::parse(s.str(0));if(s.row())throw std::runtime_error("Overlapping inventory facts");return v;
}
extern "C" i32 host_tx_savepoint(i32 action){return guard([&]{if(action<0||action>2)return -1;auto& c=h();c.db.exec(action==0?"SAVEPOINT integrity_guard":action==1?"RELEASE integrity_guard":"ROLLBACK TO integrity_guard");if(action==0&&c.operation>=3){for(int i=0;i<(c.operation==6?2:1);++i)c.inventoryBefore.push_back(inventory_row(c,i));c.inventoryAfter=c.inventoryBefore;}return 0;});}
extern "C" i32 host_tx_execute(i32 op){
 auto& c=h();if(op!=2)return domain_execute(c,op);int sql=sql_generic_guard(c);if(sql)return sql;if(!c.changes.empty())return state_batch();
 return state_replace(c.revision,c.change.from,c.change.to,c.change.set?1:0);
}
extern "C" i32 host_tx_integrity(){return guard([]{return domain_integrity(h());});}
extern "C" i32 host_tx_reject_integrity(){if(h().outcome=="applied")h().outcome="rejected: temporal referential integrity";return 0;}
extern "C" i32 host_tx_receipt(i32){return guard([]{auto& c=h();Statement s(c.db.db,"INSERT INTO local_receipts VALUES(?,?,?,?)");s.integer(1,c.request);s.integer(2,c.revision);s.text(3,c.canonical);s.text(4,c.outcome);s.done();return 0;});}
// Inventory's current state is derived from its authoritative temporal
// facts. Stage both affected rows, then persist history within the savepoint.
extern "C" double host_tx_inventory_get(i32 i){const auto& v=h().inventoryAfter.at(i);return v.is_null()?-1:v.at("quantity").get<double>();}
extern "C" i32 host_tx_inventory_write(i32 i,i32 action,double qty){return guard([&]{
 auto& c=h();auto& v=c.inventoryAfter.at(i);
 if(action==0)v={{"sku",inventory_key(c,i)},{"label",c.body.at("label")},{"quantity",static_cast<I>(qty)}};
 else if(action==1)v=nullptr;
 else if(action==2&&!v.is_null())v["quantity"]=v["quantity"].get<I>()+static_cast<I>(qty);
 else return -1;return 0;
});}
extern "C" i32 host_tx_inventory_history(i32 n){return guard([&]{
 auto& c=h();for(int i=0;i<n;++i){const auto& v=c.inventoryAfter.at(i);if(v==c.inventoryBefore.at(i))continue;
  c.change={"inventory",inventory_key(c,i),v.is_null()?"":v.dump(),c.at,INF,!v.is_null()};
  if(state_replace(c.revision,c.at,INF,c.change.set?1:0)!=0)return -1;
 }return 0;
});}
extern "C" i32 host_tx_inventory_reject(i32 reason){h().outcome=reason==0?"rejected: missing item or quantity out of range":"rejected: invalid transfer";return 1;}
extern "C" i32 host_batch_count(){return static_cast<i32>(h().changes.size());}
extern "C" i32 host_batch_apply(i32 row){return guard([&]{auto& c=h();c.change=c.changes.at(row);if(c.change.implicitFrom)c.change.from=c.at;return state_replace(c.revision,c.change.from,c.change.to,c.change.set?1:0);});}
static I integer(const std::string& s,I min,I max){
 I v=0;auto r=std::from_chars(s.data(),s.data()+s.size(),v);
 if(r.ec!=std::errc()||r.ptr!=s.data()+s.size()||v<min||v>max)throw std::runtime_error("Invalid integer: "+s);return v;
}
static bool letter(char c){return (c>='a'&&c<='z')||(c>='A'&&c<='Z');}
static bool workflow_relation(const std::string& name){
 return name=="workflow_events"||name=="workflow_timers"||name=="workflow_activities";
}
static void validate_names(const std::string& relation,const std::string& key){
 if(relation.empty()||relation.size()>48||!letter(relation[0]))throw std::runtime_error("Invalid relation");
 std::string lower;
 for(char c:relation){if(!letter(c)&&!(c>='0'&&c<='9')&&c!='_')throw std::runtime_error("Invalid relation");lower+=c>='A'&&c<='Z'?c+32:c;}
 if(lower=="inventory"||lower=="securityidentity"||lower=="securitypolicy"||lower=="temporalconstraint"||lower=="sqlschema")throw std::runtime_error("Reserved relation");
 if(key.empty()||key.size()>100)throw std::runtime_error("Invalid key (1-100 UTF-8 bytes)");
}
static void validate_read_names(const std::string& relation,const std::string& key){
 if(relation=="inventory"){if(key.empty()||key.size()>100||key.find('\0')!=std::string::npos)throw std::runtime_error("Invalid key");return;}
 validate_names(relation,key);
}
static std::string quote(const std::string& s){
 std::string r="\"";const char* hex="0123456789abcdef";
 for(unsigned char c:s){if(c=='"'||c=='\\'){r+='\\';r+=char(c);}else if(c<32){r+="\\u00";r+=hex[c>>4];r+=hex[c&15];}else r+=char(c);}return r+"\"";
}
static std::string canonical_json(Db& db,const std::string& raw){
 if(raw.size()>65536)throw std::runtime_error("Local JSON limit");
 Statement v(db.db,"SELECT json_valid(?)");v.text(1,raw);if(!v.row()||v.number(0)!=1)throw std::runtime_error("Invalid JSON");
 Statement s(db.db,"SELECT json_type(?),json(?)");s.text(1,raw);s.text(2,raw);if(!s.row()||s.str(0)!="object")throw std::runtime_error("Expected JSON object");return s.str(1);
}
#include "native-query.h"
#include "native-select.h"
#if !defined(RAFTDB_NATIVE_CLUSTER)
#include "native-materialized-view.h"
#endif
static Host parse_temporal(Db& db,I request,const std::string& raw,bool replicated){
 using namespace native_query;
 require(raw.size()<(replicated?512u:65537u),"Command size invalid");auto j=parse(raw);
 require(j.is_object()&&j.at("op")=="temporal","Only temporal command supported");
 const bool typed=j.contains("valueFormat")&&j["valueFormat"]=="raftdb-scalar/v1";
 I recorded=instant(j.at("ts"));const auto& changes=j.at("changes");require(changes.is_array()&&!changes.empty()&&changes.size()<=8,"Expected 1–8 temporal changes");
 std::set<std::pair<std::string,std::string>> seen;std::vector<Change> batch;
 for(const auto& ch:changes){
  require(ch.is_object()&&ch.at("op").is_string()&&ch.at("table").is_string()&&ch.at("key").is_string(),"Invalid temporal change");
  auto op=ch.at("op").get<std::string>(),table=ch.at("table").get<std::string>(),k=ch.at("key").get<std::string>();validate_names(table,k);require(k.find('\0')==std::string::npos,"Invalid key");
  require(seen.emplace(table,k).second,"At most one change per entity");
  I from=ch.contains("from")?instant(ch.at("from")):recorded;double to=ch.contains("to")&&!ch.at("to").is_null()?double(instant(ch.at("to"))):INF;
  require((!ch.contains("to")||ch.at("to").is_null()||ch.contains("from"))&&from<to,"Invalid temporal span");
  bool set=op=="set";require(set||op=="delete","Invalid temporal operation");std::string v;
  if(set){
   const auto& row=ch.at("value");require(row.is_object(),"Expected JSON object");
   if(typed)typed_values::validate_tree(row);
   v=normalized(row).dump();
  }
  batch.push_back({table,k,v,from,to,set,!ch.contains("from")});
 }
 Host c{db,request,0,recorded,0,raw,"applied",batch.front()};c.changes=std::move(batch);c.body=j;if(j.contains("lc")){require(j["lc"].is_number_integer()&&j["lc"].get<double>()>=0&&j["lc"].get<double>()<=SAFE,"Invalid logical clock");c.proposedLogical=j["lc"].get<I>();}return c;
}
#include "native-domain.h"
#include "native-sql.h"
static void mutate(Db& db,Host& c,bool emit=true){
 if(active)throw std::runtime_error("Reentrant native state");active=&c;
 try{if(state_apply(c.operation,c.operation>=3?c.body.value("qty",0.0):0.0)!=0)throw std::runtime_error(c.error.empty()?"C++ state apply failed":c.error);active=nullptr;}
 catch(...){if(c.open){try{db.exec("ROLLBACK");}catch(...){}}active=nullptr;throw;}
 if(emit)std::cout<<"{\"revision\":"<<c.revision<<",\"outcome\":"<<quote(c.outcome)<<"}\n";
}
static void read(Db& db,const std::string& relation,const std::string& key,I revision,I at,bool history){
 // Historical operator clients can use an old workflow table name when
 // there is no application relation by that name. Public query and write
 // paths always resolve the application relation directly.
 std::string table=relation;
 if(relation.rfind("@operator/",0)==0&&workflow_relation(relation.substr(10))){
  if(key.empty()||key.size()>100||key.find('\0')!=std::string::npos)throw std::runtime_error("Invalid key");
 }else{
  validate_read_names(relation,key);
  if(workflow_relation(relation)){
   Statement existing(db.db,"SELECT 1 FROM temporal_versions WHERE relation=? LIMIT 1");
   existing.text(1,relation);
   if(!existing.row())table="@operator/"+relation;
  }
 }
 if(!history&&revision>db.scalar("SELECT COALESCE(MAX(tx),0) FROM temporal_transactions"))throw std::runtime_error("Revision unavailable");
 Statement s(db.db,history?"SELECT valid_from,valid_to,tx_from,tx_to,value_json FROM temporal_versions WHERE relation=? AND entity_key=? ORDER BY tx_from,valid_from,version_id":"SELECT valid_from,valid_to,tx_from,tx_to,value_json FROM temporal_versions WHERE relation=? AND entity_key=? AND tx_from<=? AND (tx_to IS NULL OR tx_to>?) AND valid_from<=? AND (valid_to IS NULL OR valid_to>?) ORDER BY valid_from");
 s.text(1,table);s.text(2,key);if(!history){s.integer(3,revision);s.integer(4,revision);s.integer(5,at);s.integer(6,at);}
 std::cout<<"[";bool first=true;while(s.row()){if(!first)std::cout<<",";first=false;
  std::cout<<"{\"validFrom\":"<<s.number(0)<<",\"validTo\":"<<(s.null(1)?"null":std::to_string(s.number(1)))<<",\"txFrom\":"<<s.number(2)<<",\"txTo\":"<<(!history||s.null(3)?"null":std::to_string(s.number(3)))<<",\"value\":"<<s.str(4)<<"}";}
 std::cout<<"]\n";
}
int main(int argc,char** argv){
 try{
  if(argc==2&&std::string(argv[1])=="--version"){std::cout<<"raftdb-local 0.1 (C++/SQLite; local operator only)\n";return 0;}
  if(argc<3)throw std::runtime_error("Usage: raftdb-local DB init|latest|set ID RECORDED REL KEY FROM TO JSON|delete ID RECORDED REL KEY FROM TO|get REL KEY REVISION VALID_AT|history REL KEY");
  std::string op=argv[2];Db db(argv[1]);db.init();
  if(op=="init"&&argc==3){std::cout<<"{\"status\":\"ready\"}\n";return 0;}
  if(op=="latest"&&argc==3){std::cout<<db.scalar("SELECT COALESCE(MAX(tx),0) FROM temporal_transactions")<<"\n";return 0;}
  if((op=="set"&&argc==10)||(op=="delete"&&argc==9)){
   I request=integer(argv[3],1,SAFE),recorded=integer(argv[4],-TIME,TIME),from=integer(argv[7],-TIME,TIME);double to=std::string(argv[8])=="null"?INF:double(integer(argv[8],-TIME,TIME));
   if(!(from<to))throw std::runtime_error("Invalid valid-time interval");
   std::string relation=argv[5],key=argv[6];validate_names(relation,key);bool set=op=="set";std::string value=set?canonical_json(db,argv[9]):"";
   std::string command="["+quote(op)+","+std::to_string(recorded)+","+quote(relation)+","+quote(key)+","+std::to_string(from)+","+(to==INF?"null":std::to_string(static_cast<I>(to)))+","+(set?value:"null")+"]";
   Host c{db,request,0,recorded,0,command,"applied",{relation,key,value,from,to,set}};mutate(db,c);return c.outcome=="applied"?0:2;
  }
  if(op=="apply"&&argc==5){auto c=parse_command(db,integer(argv[3],1,SAFE),argv[4],false);mutate(db,c);return c.outcome=="applied"?0:2;}
  if((op=="query"||op=="spill-query")&&argc==7){auto revision=integer(argv[3],0,SAFE),from=integer(argv[4],-TIME,TIME);double to=std::string(argv[5])=="null"?INF:double(integer(argv[5],-TIME,TIME));std::cout<<native_query::query(db,revision,from,to,false,argv[6],{},op=="spill-query").dump()<<"\n";return 0;}
  if(op=="secure-query"&&argc==8){auto subject=native_domain::sec_name(native_query::J(argv[3]));auto revision=integer(argv[4],0,SAFE),from=integer(argv[5],-TIME,TIME);double to=std::string(argv[6])=="null"?INF:double(integer(argv[6],-TIME,TIME));std::cout<<native_domain::secured_query(db,subject,revision,from,to,false,true,argv[7]).dump()<<"\n";return 0;}
  if(op=="secure-snapshot"&&argc==7){auto subject=native_domain::sec_name(native_query::J(argv[3]));auto revision=integer(argv[4],0,SAFE),at=integer(argv[5],-TIME,TIME);std::cout<<native_domain::secured_query(db,subject,revision,at,double(at)+1,true,true,argv[6]).dump()<<"\n";return 0;}
  if((op=="snapshot"||op=="spill-snapshot")&&argc==6){auto revision=integer(argv[3],0,SAFE),at=integer(argv[4],-TIME,TIME);std::cout<<native_query::query(db,revision,at,double(at)+1,true,argv[5],{},op=="spill-snapshot").dump()<<"\n";return 0;}
#if !defined(RAFTDB_NATIVE_CLUSTER)
  if((op=="view-refresh"&&argc==8)||(op=="view-refresh-snapshot"&&argc==7)){
   auto name=native_query::name(argv[3]);
   auto revision=integer(argv[4],0,SAFE),from=integer(argv[5],-TIME,TIME);
   bool snapshot=op=="view-refresh-snapshot";
   double to=snapshot?double(from)+1:std::string(argv[6])=="null"?INF:double(integer(argv[6],-TIME,TIME));
   auto result=native_materialized_view::refresh(db,name,{revision,double(from),to,snapshot},argv[snapshot?6:7]);
   std::cout<<result.dump()<<"\n";return 0;
  }
  if((op=="view-read"||op=="view-drop")&&argc==5){
   auto name=native_query::name(argv[3]);
   auto revision=integer(argv[4],0,SAFE);
   auto result=op=="view-read"?native_materialized_view::read(db,name,revision):native_materialized_view::drop(db,name,revision);
   std::cout<<result.dump()<<"\n";return 0;
  }
#endif
  if(op=="compile-select"&&argc==5){std::cout<<native_select::compile(argv[3],native_query::parse(argv[4])).dump()<<"\n";return 0;}
  if(op=="select"&&argc==8){auto revision=integer(argv[3],0,SAFE),from=integer(argv[4],-TIME,TIME);double to=std::string(argv[5])=="null"?INF:double(integer(argv[5],-TIME,TIME));auto plan=native_select::compile(argv[6],native_query::parse(argv[7]));std::cout<<native_query::query(db,revision,from,to,false,plan.dump()).dump()<<"\n";return 0;}
  if(op=="select-snapshot"&&argc==7){auto revision=integer(argv[3],0,SAFE),at=integer(argv[4],-TIME,TIME);auto plan=native_select::compile(argv[5],native_query::parse(argv[6]));std::cout<<native_query::query(db,revision,at,double(at)+1,true,plan.dump()).dump()<<"\n";return 0;}
  if(op=="secure-select"&&argc==9){auto subject=native_domain::sec_name(native_query::J(argv[3]));auto revision=integer(argv[4],0,SAFE),from=integer(argv[5],-TIME,TIME);double to=std::string(argv[6])=="null"?INF:double(integer(argv[6],-TIME,TIME));auto plan=native_select::compile(argv[7],native_query::parse(argv[8]));std::cout<<native_domain::secured_query(db,subject,revision,from,to,false,true,plan.dump()).dump()<<"\n";return 0;}
  if(op=="sql-query"&&argc==7){
   auto revision=integer(argv[3],0,SAFE),at=integer(argv[4],-TIME,TIME);
   std::cout<<native_sql::query(db,revision,at,argv[5],native_query::parse(argv[6])).dump()<<"\n";return 0;
  }
  if(op=="sql-plan"&&argc==9){
   auto revision=integer(argv[3],0,SAFE),at=integer(argv[4],-TIME,TIME),recorded=integer(argv[6],-TIME,TIME);
   double to=std::string(argv[5])=="null"?INF:double(integer(argv[5],-TIME,TIME));
   std::cout<<native_sql::plan(db,revision,at,to,recorded,argv[7],native_query::parse(argv[8])).dump()<<"\n";return 0;
  }
  if(op=="get"&&argc==7){read(db,argv[3],argv[4],integer(argv[5],0,SAFE),integer(argv[6],-TIME,TIME),false);return 0;}
  if(op=="history"&&argc==5){read(db,argv[3],argv[4],0,0,true);return 0;}
  throw std::runtime_error("Unsupported local command");
 }catch(const std::exception& e){std::cerr<<"raftdb-local: "<<e.what()<<"\n";return 1;}
}
