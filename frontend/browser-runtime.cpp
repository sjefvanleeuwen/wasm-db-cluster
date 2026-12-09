// One complete native C++ engine per Emscripten module instance.
// The only host responsibilities are clock, packet delivery and checkpoint I/O.
#include <array>
#include <deque>
#include <cstring>
#include <stdexcept>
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
static const char* reply(J value){response=J{{"result",std::move(value)},{"frames",drain()}}.dump();return response.c_str();}
static const char* failure(const char* msg){browserOut.clear();response=J{{"error",msg},{"fatal",faulted}}.dump();return response.c_str();}
static I revision(const J& j,const char* key){const auto& v=j.at(key);native_query::require(v.is_number_integer()&&v.get<double>()>=0&&v.get<double>()<=SAFE,"Invalid revision");return v.get<I>();}
static J status(){return {{"id",node->id},{"up",get(0,0)!=0},{"role",get(1,0)},{"term",get(2,0)},{"last",get(4,0)},{"commit",get(5,0)},{"applied",get(6,0)},{"base",get(16,0)},{"revision",native_domain::latest(node->db)},{"snapshotBytes",host_snapshot_size()},{"transport","browser-local"},{"runtime","unified-cpp-wasm"}};}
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
static J dispatch(const J& j){
 using namespace native_query;auto op=j.at("op").get<std::string>();
 if(op=="status")return status();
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
  if((peers!=3&&peers!=5&&peers!=7)||id<0||id>=peers)throw std::runtime_error("Invalid browser replica");
  faulted=false;browserOut.clear();clientOperations.clear();
  browserDb=std::make_unique<Db>("/raft.db");browserDb->init();browserDb->exec("PRAGMA journal_mode=DELETE;PRAGMA synchronous=FULL");
  browserNode=std::make_unique<NodeHost>(*browserDb,id,peers,12000);node=browserNode.get();node->configure();node->recover();return reply(status());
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
