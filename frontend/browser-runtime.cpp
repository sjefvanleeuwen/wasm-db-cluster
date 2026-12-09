// One complete native C++ engine per Emscripten module instance.
// The only host responsibilities are clock, packet delivery and checkpoint I/O.
#include <array>
#include <deque>
#include <cstring>
#include <stdexcept>
#include <cstdint>
#include <nlohmann/json.hpp>
static int browser_initial_peers=3;
static std::array<int,3> browser_snapshot_config(const std::string& raw,int index){
 auto j=nlohmann::json::parse(raw);if(!j.contains("membership"))return {(1<<browser_initial_peers)-1,0,0};
 auto m=j.at("membership");if(!m.is_array()||m.size()!=3)throw std::runtime_error("Invalid snapshot membership");for(auto& x:m)if(!x.is_number_integer())throw std::runtime_error("Invalid snapshot membership");
 auto a=m[0].get<int>(),b=m[1].get<int>(),i=m[2].get<int>();auto count=[](int v){int n=0;while(v>0){n+=v&1;v>>=1;}return n;};
 if(a<1||a>127||count(a)<3||b<0||b>127||(b&&(count(b)<3||count(a^b)!=1))||i<0||i>index)throw std::runtime_error("Invalid snapshot membership");return {a,b,i};
}
extern "C" int membership_bootstrap(int);extern "C" int membership_propose(int);extern "C" void force_timeout();
static std::deque<std::array<int,5>> browserEvents;
static void browser_event(int kind,int who,int a,int b,int d){if(browserEvents.size()>=256)browserEvents.pop_front();browserEvents.push_back({kind,who,a,b,d});}
static std::deque<std::array<unsigned char,552>> browserOut;
static void browser_send(const void* bytes,int len){
 if(len!=552)throw std::runtime_error("Invalid browser frame");
 if(browserOut.size()>=4096)return; // Raft retries bounded transport loss.
 std::array<unsigned char,552> frame{};std::memcpy(frame.data(),bytes,len);browserOut.push_back(frame);
}
#define RAFTDB_WASI_PIPE
#define RAFTDB_BROWSER
#include "../native-raft-runtime.cpp"
using J=native_query::J;
static std::unique_ptr<Db> browserDb;
static std::unique_ptr<NodeHost> browserNode;
static std::string response;
static bool faulted=false;
static J drain(){J out=J::array();while(!browserOut.empty()){auto& f=browserOut.front();out.push_back({{"to",raft_pipe::field(f,2)},{"hex",raft_pipe::hex(f.data(),f.size())}});browserOut.pop_front();}return out;}
static J drain_events(){J out=J::array();while(!browserEvents.empty()){out.push_back(browserEvents.front());browserEvents.pop_front();}return out;}
static const char* reply(J value){response=J{{"result",std::move(value)},{"frames",drain()},{"events",drain_events()}}.dump();return response.c_str();}
static const char* failure(const char* msg){browserOut.clear();response=J{{"error",msg},{"fatal",faulted}}.dump();return response.c_str();}
static I revision(const J& j,const char* key){const auto& v=j.at(key);native_query::require(v.is_number_integer()&&v.get<double>()>=0&&v.get<double>()<=SAFE,"Invalid revision");return v.get<I>();}
static J status(){return {{"id",node->id},{"up",get(0,0)!=0},{"role",get(1,0)},{"term",get(2,0)},{"vote",get(3,0)},{"last",get(4,0)},{"commit",get(5,0)},{"applied",get(6,0)},{"base",get(16,0)},{"revision",native_domain::latest(node->db)},{"voting",get(29,0)!=0},{"voters",get(18,0)},{"jointVoters",get(19,0)},{"committedVoters",get(20,0)},{"committedJoint",get(21,0)},{"configIndex",get(22,0)},{"committedConfigIndex",get(23,0)},{"snapshotBytes",host_snapshot_size()},{"transport","browser-local"},{"runtime","unified-cpp-wasm"}};}
static J receipt_json(int id){Statement s(node->db.db,"SELECT log_index,outcome FROM local_receipts WHERE request_id=?");s.integer(1,id);if(!s.row())return nullptr;return {{"revision",s.number(0)},{"outcome",s.str(1)}};}
static J submit_json(int request,const J& command){
 native_query::require(get(1,0)==2,"Not leader");auto raw=command.dump();parse(node->db,request,raw);
 auto old=receipt(request);native_query::require(old.empty()||old==raw,"Idempotency key conflict");
 if(old.empty())for(int k=get(16,0)+1;k<=get(4,0);++k)if(get(13,k)==request){
  const auto* p=reinterpret_cast<const char*>(payload_ptr(k));native_query::require(p&&std::string(p)==raw,"Pending request key conflict");
 }
 std::memcpy(reinterpret_cast<void*>(command_ptr()),raw.data(),raw.size());
 native_query::require(submit_command(request,int(raw.size()))==request,"Raft submit rejected");return {{"accepted",request}};
}
// Trusted local dashboard diagnostics; no arbitrary SQL against the journal.
static J diagnostic_rows(const char* sql){
 Statement s(node->db.db,sql);J out=J::array();while(s.row()){native_query::require(out.size()<10000,"Diagnostic row limit");J row=J::object();for(int i=0;i<sqlite3_column_count(s.s);++i)row[sqlite3_column_name(s.s,i)]=native_sql::sqlvalue(s.s,i);out.push_back(std::move(row));}return out;
}
static J temporal_facts(const J& j,bool history){
 using namespace native_query;auto table=name(j.at("table"));validate_read_names(table,"_");std::string key;
 if(j.contains("key")&&!j["key"].is_null()){key=j["key"].get<std::string>();validate_read_names(table,key);}
 I rev=0,at=0;if(!history){
  rev=revision(j,"revision");require(rev<=native_domain::latest(node->db),"Revision unavailable");at=instant(j.at("at"));
 }
 Statement s(node->db.db,history?
  "SELECT entity_key,valid_from,valid_to,tx_from,tx_to,value_json FROM temporal_versions WHERE relation=? AND (?='' OR entity_key=?) ORDER BY entity_key,tx_from,valid_from,version_id":
  "SELECT entity_key,valid_from,valid_to,tx_from,tx_to,value_json FROM temporal_versions WHERE relation=? AND (?='' OR entity_key=?) AND tx_from<=? AND (tx_to IS NULL OR tx_to>?) AND valid_from<=? AND (valid_to IS NULL OR valid_to>?) ORDER BY entity_key,valid_from");
 s.text(1,table);s.text(2,key);s.text(3,key);if(!history){s.integer(4,rev);s.integer(5,rev);s.integer(6,at);s.integer(7,at);}
 J out=J::array();while(s.row()){require(out.size()<10000,"Temporal diagnostic row limit");out.push_back({{"table",table},{"key",s.str(0)},{"validFrom",s.number(1)},{"validTo",s.null(2)?J():J(s.number(2))},{"txFrom",s.number(3)},{"txTo",!history||s.null(4)?J():J(s.number(4))},{"value",J::parse(s.str(5))}});}return out;
}
static J dashboard_inspect(){
 J result=status(),logs=J::array();int base=get(16,0),last=get(4,0);
 for(int k=base+1;k<=last;++k){const auto* p=reinterpret_cast<const char*>(payload_ptr(k));logs.push_back({{"index",k},{"term",get(11,k)},{"committed",k<=get(5,0)},{"payload",p?std::string(p):""}});}
 result["log"]=std::move(logs);
 I rev=native_domain::latest(node->db),at=native_domain::policy_time(node->db);
 auto rows=temporal_facts(J{{"table","inventory"},{"revision",rev},{"at",at}},false);J inventory=J::array();for(auto& r:rows)inventory.push_back(r["value"]);
 result["inventory"]=std::move(inventory);
 // Noncryptographic diagnostic fingerprint of complete application state,
 // not Raft metadata. Never use as an authorization or integrity boundary.
 auto snap=capture(node->db,int(rev),0,0);std::uint64_t hash=14695981039346656037ull;
 for(unsigned char b:snap.bytes){hash^=b;hash*=1099511628211ull;}
 result["fingerprint"]=std::to_string(hash)+":"+std::to_string(snap.bytes.size());result["sqliteVersion"]=sqlite3_libversion();return result;
}
static J dispatch(const J& j){
 using namespace native_query;auto op=j.at("op").get<std::string>();
 if(op=="status")return status();
 if(op=="membership-propose"){int mask=count(j.at("mask"),1,127);int index=membership_propose(mask);require(index>0,"Membership change not ready: stable leader, committed log and caught-up learner required");return {{"index",index}};}
 if(op=="membership-match"){return get(14,count(j.at("id"),0,6));}
 // Trusted browser lab control: trigger the normal Raft election path.
 // A learner/retired identity cannot become a candidate.
 if(op=="campaign"){require(get(29,0)!=0,"Non-voter cannot campaign");force_timeout();tick(node->logicalTime);return status();}
 if(op=="inspect")return dashboard_inspect();
 if(op=="facts"||op=="history")return temporal_facts(j,op=="history");
 if(op=="timeline")return diagnostic_rows("SELECT tx,request_id AS requestId,recorded_at AS recordedAt,logical FROM temporal_transactions ORDER BY tx");
 if(op=="resolve"){
  if(j.contains("revision")&&j.contains("knownAt"))throw std::runtime_error("Choose one transaction-time selector");
  if(j.contains("revision")){I rev=revision(j,"revision");require(rev<=native_domain::latest(node->db),"Revision unavailable");return rev;}
  if(j.contains("knownAt")){Statement s(node->db.db,"SELECT COALESCE(MAX(tx),0) FROM temporal_transactions WHERE recorded_at<=?");s.integer(1,instant(j.at("knownAt")));s.row();return s.number(0);}
  return native_domain::latest(node->db);
 }
 if(op=="explore"){
  auto kind=j.at("kind").get<std::string>();auto rev=native_domain::latest(node->db),at=native_domain::policy_time(node->db);
  if(kind=="inventory"||kind=="totals")return native_sql::query(node->db,rev,at,kind=="inventory"?"SELECT sku,label,quantity FROM inventory ORDER BY sku":"SELECT COUNT(*) AS items, COALESCE(SUM(quantity),0) AS total_quantity FROM inventory",J::array());
  if(kind=="audit")return diagnostic_rows("SELECT request_id,log_index,command,outcome FROM local_receipts ORDER BY log_index");
  if(kind=="schema")return diagnostic_rows("SELECT name,sql FROM sqlite_master WHERE type='table' ORDER BY name");
  throw std::runtime_error("Unknown explorer query");
 }
 if(op=="tick"){node->logicalTime=count(j.at("ms"),node->logicalTime,2000000000);tick(node->logicalTime);return nullptr;}
 if(op=="deliver"){auto f=raft_pipe::unhex(j.at("hex").get<std::string>());int from=raft_pipe::field(f,1),to=raft_pipe::field(f,2),kind=raft_pipe::field(f,0);
  require(from>=0&&from<node->n&&from!=node->id&&to==node->id&&kind>=1&&kind<=6,"Invalid browser frame");
  node->logicalTime=count(j.at("ms"),node->logicalTime,2000000000);
  std::memcpy(reinterpret_cast<void*>(inbox_ptr()),f.data(),FRAME);deliver(node->logicalTime,FRAME);return nullptr;}
 if(op=="submit")return submit_json(count(j.at("id"),1,999999999),j.at("command"));
 if(op=="receipt")return receipt_json(count(j.at("id"),1,2147483646));
 if(op=="compact"){bool ok=compact_log();return {{"compacted",ok},{"base",get(16,0)}};}
 if(op=="next-id"){
  I max=node->db.scalar("SELECT COALESCE(MAX(request_id),0) FROM local_receipts WHERE request_id<1000000000");
  for(int k=get(16,0)+1;k<=get(4,0);++k){I id=get(13,k);if(id<1000000000)max=std::max(max,id);}require(max<999999999,"Request ID exhausted");return max+1;
 }
 if(op=="client-begin")return client_begin(native_domain::sec_name(j.at("actor")),j.at("body"),instant(j.at("ts")),clientOperations);
 if(op=="client-poll"||op=="client-cancel")return client_poll(count(j.at("id"),1000000000,2147483646),clientOperations,op=="client-cancel");
 if(op=="compile-select")return native_select::compile(j.at("sql").get<std::string>(),j.value("params",J::array()));
 if(op=="query"||op=="snapshot"||op=="secure-query"||op=="secure-snapshot"||op=="select"||op=="select-snapshot"){
  bool snap=op=="snapshot"||op=="secure-snapshot"||op=="select-snapshot";
  auto rev=revision(j,"revision"),at=instant(j.at(snap?"at":"from"));
  double to=snap?double(at)+1:j.contains("to")&&!j["to"].is_null()?double(instant(j["to"])):INF;
  auto plan=(op=="select"||op=="select-snapshot")?native_select::compile(j.at("sql").get<std::string>(),j.value("params",J::array())):j.at("plan");
  if(op=="secure-query"||op=="secure-snapshot")return native_domain::secured_query(node->db,native_domain::sec_name(j.at("actor")),rev,at,to,snap,true,plan.dump());
  return native_query::query(node->db,rev,at,to,snap,plan.dump());
 }
 if(op=="sql-query"||op=="sql-plan"){
  auto rev=revision(j,"revision"),at=instant(j.at("at"));auto sql=j.at("sql").get<std::string>();auto params=j.value("params",J::array());
  if(op=="sql-query")return native_sql::query(node->db,rev,at,sql,params);
  double to=j.contains("to")&&!j["to"].is_null()?double(instant(j["to"])):INF;
  return native_sql::plan(node->db,rev,at,to,instant(j.at("ts")),sql,params);
 }
 if(op=="checkpoint"){
  // A browser checkpoint is the complete, committed SQLite image. JS stores
  // the images atomically in IndexedDB. This is not per-commit durability.
  require(sqlite3_get_autocommit(node->db.db)!=0,"Active transaction");
  return {{"revision",native_domain::latest(node->db)},{"bytes",node->db.scalar("PRAGMA page_count")*node->db.scalar("PRAGMA page_size")}};
 }
 throw std::runtime_error("Unknown browser engine operation");
}
extern "C" int br_abi(){return 1;}
extern "C" const char* br_open(int id,int peers){
 try{
  if(browserNode)throw std::runtime_error("Replica already open");
  if(peers<3||peers>7||id<0||id>=7)throw std::runtime_error("Invalid browser replica");
  browser_initial_peers=peers;if(!membership_bootstrap((1<<peers)-1))throw std::runtime_error("Invalid initial voters");
  faulted=false;browserOut.clear();browserEvents.clear();clientOperations.clear();
  browserDb=std::make_unique<Db>("/raft.db");browserDb->init();browserDb->exec("PRAGMA journal_mode=DELETE;PRAGMA synchronous=FULL");
  browserNode=std::make_unique<NodeHost>(*browserDb,id,7,12000);node=browserNode.get();node->configure();node->recover();return reply(status());
 }catch(const std::exception& e){faulted=true;node=nullptr;browserNode.reset();browserDb.reset();return failure(e.what());}
}
extern "C" const char* br_call(const char* raw){
 if(!node||faulted)return failure("Replica unavailable");
 std::string op;
 try{
  auto j=native_query::parse(raw?raw:"");native_query::require(j.is_object(),"Expected request object");op=j.at("op").get<std::string>();
  auto result=dispatch(j);if(node->fatal)throw std::runtime_error("Faulted Raft host");return reply(std::move(result));
 }catch(const std::exception& e){if(node->fatal||op=="tick"||op=="deliver")faulted=true;return failure(e.what());}
}
extern "C" void br_close(){node=nullptr;clientOperations.clear();browserOut.clear();browserNode.reset();browserDb.reset();faulted=false;}
