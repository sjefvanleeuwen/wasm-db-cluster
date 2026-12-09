// Trusted loopback-only native Raft lab. One OS process per node.
// The existing secured distributed WASM host remains the production candidate.
#define RAFTDB_NATIVE_CLUSTER
#define main unused_local_main
#include "native-runtime.cpp"
#undef main
#include "workflow/replicated_temporal.hpp"
#include <chrono>
#include <poll.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>
#include <fcntl.h>
#include <cerrno>
#include <sstream>
#include <array>
#include <csignal>
#include "native-tls-transport.h"
extern "C" {
 void init(int,int,int); std::uintptr_t state_ptr();int state_capacity();int restore(int,int);void replay();
 std::uintptr_t inbox_ptr();void deliver(int,int);void tick(int);std::uintptr_t command_ptr();
 std::uintptr_t payload_ptr(int);int submit_command(int,int);int get(int,int);int compact_log();
}
static constexpr int FRAME=552, PAYLOAD_BYTES=512, SNAPSHOT_LIMIT=16*1024*1024;
struct Snapshot {
 int index=0,term=0,state=0;
 std::string bytes;
};
struct Stage {
 int sender=-1,leaderTerm=0,index=0,term=0,state=0,total=0;
 std::string bytes;
};
// Native format contains only application records, never node configuration
// or the Raft journal itself. Preserve original IDs and complete history.
static void snapshot_header(Db& db,const Snapshot& snap){
 if(snap.index<=0||snap.term<=0||snap.bytes.empty()||snap.bytes.size()>SNAPSHOT_LIMIT)throw std::runtime_error("Invalid snapshot bounds");
 Statement valid(db.db,"SELECT json_valid(?)");valid.text(1,snap.bytes);if(!valid.row()||valid.number(0)!=1)throw std::runtime_error("Malformed snapshot JSON");
 Statement s(db.db,R"SQL(WITH p(j) AS (VALUES(?)) SELECT
 json_type(j),json_type(j,'$.v'),json_extract(j,'$.v'),
 json_type(j,'$.index'),json_extract(j,'$.index'),
 json_type(j,'$.term'),json_extract(j,'$.term'),
 json_type(j,'$.state'),json_extract(j,'$.state'),
 json_type(j,'$.transactions'),json_type(j,'$.versions'),json_type(j,'$.receipts') FROM p)SQL");
 s.text(1,snap.bytes);
 if(!s.row()||s.str(0)!="object"||s.str(1)!="integer"||s.number(2)!=1||s.str(3)!="integer"||s.number(4)!=snap.index||s.str(5)!="integer"||s.number(6)!=snap.term||s.str(7)!="integer"||s.number(8)!=snap.state||s.str(9)!="array"||s.str(10)!="array"||s.str(11)!="array")throw std::runtime_error("Snapshot boundary or format mismatch");
}
static Snapshot capture(Db& db,int index,int term,int state){
 Statement s(db.db,R"SQL(SELECT json_object('v',1,'index',?,'term',?,'state',?,
 'transactions',json((SELECT json_group_array(json_array(tx,request_id,recorded_at,logical)) FROM (SELECT * FROM temporal_transactions ORDER BY tx))),
 'versions',json((SELECT json_group_array(json_array(version_id,relation,entity_key,valid_from,valid_to,tx_from,tx_to,value_json)) FROM (SELECT * FROM temporal_versions ORDER BY version_id))),
 'receipts',json((SELECT json_group_array(json_array(request_id,log_index,command,outcome)) FROM (SELECT * FROM local_receipts ORDER BY request_id)))))SQL");
 s.integer(1,index);s.integer(2,term);s.integer(3,state);
 if(!s.row())throw std::runtime_error("Snapshot capture failed");
 return Snapshot{index,term,state,s.str(0)};
}
// Validate typed row shape before using SQLite's affinity conversions.
static void verify_rows(Db& db,const Snapshot& snap,const char* path,int width,const char* types){
 Statement s(db.db,"SELECT value,type FROM json_each(?,?)");s.text(1,snap.bytes);s.text(2,path);
 std::string sql="SELECT json_array_length(?)";
 for(int i=0;i<width;++i)sql+=",json_type(?,'$["+std::to_string(i)+"]')";
 while(s.row()){
  if(s.str(1)!="array")throw std::runtime_error("Invalid snapshot row");
  auto row=s.str(0);Statement v(db.db,sql.c_str());for(int i=1;i<=width+1;++i)v.text(i,row);
  if(!v.row()||v.number(0)!=width)throw std::runtime_error("Invalid snapshot row width");
  for(int i=0;i<width;++i){auto kind=v.str(i+1);char t=types[i];if((t=='i'&&kind!="integer")||(t=='s'&&kind!="text")||(t=='n'&&kind!="null"&&kind!="integer"))throw std::runtime_error("Invalid snapshot field type");}
 }
}
static void install_application(Db& db,const Snapshot& snap){
 snapshot_header(db,snap);
 verify_rows(db,snap,"$.transactions",4,"iiii");
 verify_rows(db,snap,"$.versions",8,"issinins");
 verify_rows(db,snap,"$.receipts",4,"iiss");
 db.exec("DELETE FROM temporal_versions;DELETE FROM temporal_transactions;DELETE FROM local_receipts");
 const char* inserts[]={
 "INSERT INTO temporal_transactions SELECT json_extract(value,'$[0]'),json_extract(value,'$[1]'),json_extract(value,'$[2]'),json_extract(value,'$[3]') FROM json_each(?,'$.transactions') ORDER BY key",
 "INSERT INTO temporal_versions SELECT json_extract(value,'$[0]'),json_extract(value,'$[1]'),json_extract(value,'$[2]'),json_extract(value,'$[3]'),json_extract(value,'$[4]'),json_extract(value,'$[5]'),json_extract(value,'$[6]'),json_extract(value,'$[7]') FROM json_each(?,'$.versions') ORDER BY key",
 "INSERT INTO local_receipts SELECT json_extract(value,'$[0]'),json_extract(value,'$[1]'),json_extract(value,'$[2]'),json_extract(value,'$[3]') FROM json_each(?,'$.receipts') ORDER BY key"};
 for(auto q:inserts){Statement s(db.db,q);s.text(1,snap.bytes);s.done();}
 if(db.scalar("SELECT COALESCE(MAX(tx),0) FROM temporal_transactions")>snap.index||
    db.scalar("SELECT COUNT(*) FROM temporal_transactions WHERE tx<1 OR request_id<1 OR recorded_at NOT BETWEEN -8640000000000000 AND 8640000000000000 OR logical>9007199254740991")||
    db.scalar("SELECT COUNT(*) FROM local_receipts r LEFT JOIN temporal_transactions t ON t.tx=r.log_index AND t.request_id=r.request_id WHERE t.tx IS NULL OR r.outcome NOT IN ('applied','workflow-duplicate','workflow-conflict','workflow-invalid','workflow-missing','workflow-finished')")||
    db.scalar("SELECT COUNT(*) FROM temporal_transactions t LEFT JOIN local_receipts r ON r.log_index=t.tx AND r.request_id=t.request_id WHERE r.request_id IS NULL")||
    db.scalar("SELECT COUNT(*) FROM temporal_versions v LEFT JOIN temporal_transactions a ON a.tx=v.tx_from LEFT JOIN temporal_transactions b ON b.tx=v.tx_to WHERE a.tx IS NULL OR (v.tx_to IS NOT NULL AND b.tx IS NULL) OR v.valid_from NOT BETWEEN -8640000000000000 AND 8640000000000000 OR (v.valid_to IS NOT NULL AND v.valid_to NOT BETWEEN -8640000000000000 AND 8640000000000000) OR NOT json_valid(v.value_json)")||
    db.scalar("SELECT COUNT(*) FROM temporal_versions WHERE json_type(value_json)!='object'"))
   throw std::runtime_error("Invalid snapshot application history");
}
struct NodeHost {
 Db& db;int id,n,port,fd=-1;bool initializing=false,fatal=false,installPending=false,snapshotDirty=false;
 Snapshot snapshot;Stage stage;
 std::unique_ptr<NativeTlsTransport> tls;
 std::chrono::steady_clock::time_point start=std::chrono::steady_clock::now();
 NodeHost(Db& d,int i,int count,int p):db(d),id(i),n(count),port(p){}
 ~NodeHost(){if(fd>=0)::close(fd);}
 int now(){auto ms=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now()-start).count();if(ms>2000000000)throw std::runtime_error("Restart required before clock overflow");return static_cast<int>(ms);}
 void open(){
  fd=socket(AF_INET,SOCK_DGRAM,0);if(fd<0)throw std::runtime_error("UDP socket failed");
  sockaddr_in a{};a.sin_family=AF_INET;a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);a.sin_port=htons(port+id);
  if(bind(fd,reinterpret_cast<sockaddr*>(&a),sizeof a)!=0)throw std::runtime_error("Loopback bind failed");
  int flags=fcntl(fd,F_GETFL,0);if(flags<0||fcntl(fd,F_SETFL,flags|O_NONBLOCK)<0)throw std::runtime_error("Nonblocking socket failed");
 }
 void configure(){
  db.exec("BEGIN IMMEDIATE");
  try{
   db.exec("CREATE TABLE IF NOT EXISTS native_raft_config(singleton INTEGER PRIMARY KEY CHECK(singleton=1),node_id INTEGER,peers INTEGER,base_port INTEGER);CREATE TABLE IF NOT EXISTS native_raft_state(singleton INTEGER PRIMARY KEY CHECK(singleton=1),data BLOB NOT NULL);CREATE TABLE IF NOT EXISTS native_raft_snapshot(singleton INTEGER PRIMARY KEY CHECK(singleton=1),base_index INTEGER NOT NULL,base_term INTEGER NOT NULL,base_state INTEGER NOT NULL,payload TEXT NOT NULL)");
   Statement q(db.db,"SELECT node_id,peers,base_port FROM native_raft_config");
   if(q.row()){if(q.number(0)!=id||q.number(1)!=n||q.number(2)!=port)throw std::runtime_error("Native Raft identity mismatch");}
   else{if(db.scalar("SELECT COUNT(*) FROM temporal_transactions")!=0)throw std::runtime_error("Refusing nonempty application without Raft configuration");Statement s(db.db,"INSERT INTO native_raft_config VALUES(1,?,?,?)");s.integer(1,id);s.integer(2,n);s.integer(3,port);s.done();}
   db.exec("CREATE TABLE IF NOT EXISTS native_raft_transport(singleton INTEGER PRIMARY KEY CHECK(singleton=1),manifest TEXT NOT NULL)");
   const std::string manifest=tls?tls->manifest():"udp-lab";
   Statement mode(db.db,"SELECT manifest FROM native_raft_transport WHERE singleton=1");
   if(mode.row()){if(mode.str(0)!=manifest)throw std::runtime_error("Native transport mode or peer pin mismatch");}
   else {
    // Pre-transport-manifest journals originated in the UDP-only lab.
    if(tls&&db.scalar("SELECT COUNT(*) FROM native_raft_state")!=0)throw std::runtime_error("Explicit migration required for existing UDP database");
    Statement w(db.db,"INSERT INTO native_raft_transport VALUES(1,?)");w.text(1,manifest);w.done();
   }
   db.exec("COMMIT");
  }catch(...){db.exec("ROLLBACK");throw;}
 }
 void recover(){
  std::vector<unsigned char> data;
  {Statement s(db.db,"SELECT data FROM native_raft_state WHERE singleton=1");if(s.row()){const auto* p=static_cast<const unsigned char*>(sqlite3_column_blob(s.s,0));int n=sqlite3_column_bytes(s.s,0);if(n<=0||n>state_capacity())throw std::runtime_error("Invalid Raft state size");data.assign(p,p+n);}}
  if(data.empty()&&db.scalar("SELECT COUNT(*) FROM local_receipts")!=0)throw std::runtime_error("Missing Raft journal");
  initializing=!data.empty();init(id,n,static_cast<int>(0x9e3779b9u*(id+1)));initializing=false;
  if(!data.empty()){
   std::memcpy(reinterpret_cast<void*>(state_ptr()),data.data(),data.size());if(!restore(now(),static_cast<int>(data.size())))throw std::runtime_error("Invalid native Raft state");
   int base=get(16,0);
   {Statement s(db.db,"SELECT base_index,base_term,base_state,payload FROM native_raft_snapshot WHERE singleton=1");
    if(s.row()){snapshot={static_cast<int>(s.number(0)),static_cast<int>(s.number(1)),static_cast<int>(s.number(2)),s.str(3)};
     if(!base||snapshot.index!=base||snapshot.term!=get(11,base)||snapshot.state!=get(7,0))throw std::runtime_error("Durable snapshot boundary mismatch");
     snapshot_header(db,snapshot);
    }else if(base)throw std::runtime_error("Missing compacted snapshot");
   }
   if(db.scalar("SELECT COALESCE(MAX(tx),0) FROM temporal_transactions")>get(5,0))throw std::runtime_error("Application ahead of committed Raft state");
   // Application tables and the installed base are committed together.
   // Preserve later applied receipts and replay the retained committed suffix.
   replay();
  }
 }
};
static NodeHost* node=nullptr;
static int field(const void* bytes,int i){int v;std::memcpy(&v,static_cast<const unsigned char*>(bytes)+i*4,4);return v;}
extern "C" void host_send(const void* bytes,int len){
 if(!node||len!=FRAME||field(bytes,1)!=node->id)throw std::runtime_error("Invalid outgoing Raft frame");
 int to=field(bytes,2);if(to<0||to>=node->n||to==node->id)throw std::runtime_error("Invalid outgoing peer");
 if(node->tls){node->tls->send(bytes,len,to);return;}
 sockaddr_in a{};a.sin_family=AF_INET;a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);a.sin_port=htons(node->port+to);
 auto rc=sendto(node->fd,bytes,len,0,reinterpret_cast<sockaddr*>(&a),sizeof a);
 if(rc<0&&errno!=EAGAIN&&errno!=EWOULDBLOCK&&errno!=ENOBUFS&&errno!=EINTR)throw std::runtime_error("Loopback send failed");
}
extern "C" void host_persist(const void* bytes,int len){
 if(node->initializing)return;
 auto& c=*node;
 try{
  if(len<=0||len>state_capacity())throw std::runtime_error("Invalid journal size");
  c.db.exec("BEGIN IMMEDIATE");
  try{
   if(c.snapshotDirty){
    if(c.snapshot.index!=get(16,0)||c.snapshot.term!=get(11,get(16,0)))throw std::runtime_error("Snapshot/raft boundary mismatch");
    if(c.installPending)install_application(c.db,c.snapshot);
    Statement snap(c.db.db,"INSERT INTO native_raft_snapshot VALUES(1,?,?,?,?) ON CONFLICT(singleton) DO UPDATE SET base_index=excluded.base_index,base_term=excluded.base_term,base_state=excluded.base_state,payload=excluded.payload");
    snap.integer(1,c.snapshot.index);snap.integer(2,c.snapshot.term);snap.integer(3,c.snapshot.state);snap.text(4,c.snapshot.bytes);snap.done();
   }
   Statement s(c.db.db,"INSERT INTO native_raft_state VALUES(1,?) ON CONFLICT(singleton) DO UPDATE SET data=excluded.data");
   s.check(sqlite3_bind_blob(s.s,1,bytes,len,SQLITE_TRANSIENT));s.done();
   c.db.exec("COMMIT");
  }catch(...){try{c.db.exec("ROLLBACK");}catch(...){}throw;}
  c.snapshotDirty=false;c.installPending=false;
 }catch(...){c.fatal=true;throw;}
}
static std::string receipt(int request){
 Statement s(node->db.db,"SELECT command FROM local_receipts WHERE request_id=?");s.integer(1,request);return s.row()?s.str(0):"";
}
extern "C" int host_seen(int request){return !receipt(request).empty();}
extern "C" void host_mark(int){} // the application receipt is written atomically with the mutation
extern "C" int host_snapshot_create(int index,int term,int state){
 auto& c=*node;
 try{
  Snapshot next=capture(c.db,index,term,state);
  if(next.bytes.size()>SNAPSHOT_LIMIT)return 0;
  snapshot_header(c.db,next);
  c.snapshot=std::move(next);c.snapshotDirty=true;c.installPending=false;return 1;
 }catch(...){c.fatal=true;throw;}
}
extern "C" int host_snapshot_size(){return static_cast<int>(node->snapshot.bytes.size());}
extern "C" void host_snapshot_read(int offset,void* out,int len){
 auto& s=node->snapshot.bytes;if(offset<0||len<0||static_cast<std::size_t>(offset)+len>s.size())throw std::runtime_error("Snapshot read out of bounds");
 std::memcpy(out,s.data()+offset,len);
}
extern "C" int host_snapshot_receive(int sender,int leaderTerm,int index,int term,int state,int offset,int total,const void* bytes,int len){
 auto& c=*node;auto& p=c.stage;
 if(total<=0||total>SNAPSHOT_LIMIT||offset<0||len<=0||len>PAYLOAD_BYTES||offset>total-len)return -1;
 if(p.sender!=sender||p.leaderTerm!=leaderTerm||p.index!=index||p.term!=term||p.state!=state||p.total!=total){
  if(offset!=0)return 0;
  p=Stage{sender,leaderTerm,index,term,state,total,{}};
  p.bytes.reserve(total);
 }
 if(offset!=static_cast<int>(p.bytes.size()))return static_cast<int>(p.bytes.size());
 p.bytes.append(static_cast<const char*>(bytes),len);
 if(static_cast<int>(p.bytes.size())!=total)return static_cast<int>(p.bytes.size());
 Snapshot next{index,term,state,std::move(p.bytes)};p=Stage{};
 try{snapshot_header(c.db,next);}catch(...){return -1;}
 // Do not install here: Raft updates base/commit next, then invokes persist.
 // Persist atomically installs application, snapshot and new Raft journal.
 c.snapshot=std::move(next);c.snapshotDirty=true;c.installPending=true;
 return total;
}
// Only a single validated temporal set/delete per Raft entry is enabled.
static Host parse(Db& db,int request,const std::string& raw){
 if(raw.empty()||raw.size()>=PAYLOAD_BYTES||raw.find('\0')!=std::string::npos)throw std::runtime_error("Command size invalid");
 Statement v(db.db,"SELECT json_valid(?)");v.text(1,raw);if(!v.row()||v.number(0)!=1)throw std::runtime_error("Invalid JSON");
 Statement s(db.db,R"SQL(WITH c(j) AS (VALUES(?)) SELECT
 json_type(j),json_extract(j,'$.op'),json_type(j,'$.ts'),json_extract(j,'$.ts'),
 json_type(j,'$.changes'),json_array_length(j,'$.changes'),json_type(j,'$.changes[0]'),
 json_extract(j,'$.changes[0].op'),json_type(j,'$.changes[0].table'),json_extract(j,'$.changes[0].table'),
 json_type(j,'$.changes[0].key'),json_extract(j,'$.changes[0].key'),
 json_type(j,'$.changes[0].from'),json_extract(j,'$.changes[0].from'),
 json_type(j,'$.changes[0].to'),json_extract(j,'$.changes[0].to'),
 json_type(j,'$.changes[0].value'),json_extract(j,'$.changes[0].value') FROM c)SQL");
 s.text(1,raw);if(!s.row()||s.str(0)!="object"||s.str(1)!="temporal"||s.str(2)!="integer"||s.str(4)!="array"||s.number(5)!=1||s.str(6)!="object"||s.str(8)!="text"||s.str(10)!="text"||s.str(12)!="integer")throw std::runtime_error("Only single explicit temporal mutations supported");
 I recorded=s.number(3),from=s.number(13);
 if(recorded<-TIME||recorded>TIME||from<-TIME||from>TIME)throw std::runtime_error("Timestamp out of range");
 double to=INF;if(s.str(14)=="integer"){I t=s.number(15);if(t<-TIME||t>TIME)throw std::runtime_error("Timestamp out of range");to=double(t);}else if(!s.null(14)&&s.str(14)!="null")throw std::runtime_error("Invalid end time");
 if(!(from<to))throw std::runtime_error("Invalid span");
 std::string relation=s.str(9),key=s.str(11),op=s.str(7),json;validate_names(relation,key);
 std::string lower;for(char ch:relation)lower+=ch>='A'&&ch<='Z'?ch+32:ch;if(lower=="workflow_events"||lower=="workflow_timers"||lower=="workflow_activities")throw std::runtime_error("Reserved workflow relation");
 if(key.find('\0')!=std::string::npos||relation.find('\0')!=std::string::npos)throw std::runtime_error("NUL in identifier");
 bool set=op=="set";if(!set&&op!="delete")throw std::runtime_error("Invalid operation");
 if(set){if(s.str(16)!="object")throw std::runtime_error("Expected object");json=canonical_json(db,s.str(17));}
 // Reject duplicate fields anywhere to avoid divergent JSON interpretations.
 Statement unique(db.db,"SELECT 1 FROM json_tree(?) WHERE key IS NOT NULL GROUP BY parent,key HAVING COUNT(*)>1 LIMIT 1");unique.text(1,raw);if(unique.row())throw std::runtime_error("Duplicate JSON key");
 return Host{db,request,0,recorded,0,raw,"applied",{relation,key,json,from,to,set}};
}
extern "C" void host_event(int kind,int,int index,int,int request){
 if(kind==18)throw std::runtime_error("Raft invariant violation");
 if(kind!=10||request==0)return;
 const auto* p=reinterpret_cast<const char*>(payload_ptr(index));if(!p)throw std::runtime_error("Missing committed command");
 std::size_t len=0;while(len<PAYLOAD_BYTES&&p[len])++len;if(len==0||len>=PAYLOAD_BYTES)throw std::runtime_error("Invalid committed command");
 std::string raw(p,len);
 {Statement op(node->db.db,"SELECT CASE WHEN json_valid(?) THEN json_extract(?,'$.op') ELSE '' END");op.text(1,raw);op.text(2,raw);if(op.row()&&op.str(0)=="activity"){workflow_replication::apply_activity(node->db,request,index,raw);return;}}
 if(workflow_replication::is_command(node->db,raw)){workflow_replication::apply(node->db,request,index,raw);return;}
 auto c=parse(node->db,request,raw);c.forcedRevision=index;mutate(node->db,c,false);
 if(c.outcome!="applied")throw std::runtime_error("Replicated request conflict");
}
static void receive_frames(){
 if(node->tls){NativeTlsTransport::Frame frame{};for(int i=0;i<256&&node->tls->receive(frame);++i){std::memcpy(reinterpret_cast<void*>(inbox_ptr()),frame.data(),FRAME);deliver(node->now(),FRAME);}return;}
 for(int i=0;i<256;++i){
  std::array<unsigned char,FRAME+1> frame{};sockaddr_in a{};socklen_t n=sizeof a;
  auto size=recvfrom(node->fd,frame.data(),frame.size(),0,reinterpret_cast<sockaddr*>(&a),&n);
  if(size<0){if(errno==EAGAIN||errno==EWOULDBLOCK)return;if(errno==EINTR)continue;throw std::runtime_error("Loopback receive failed");}
  if(size!=FRAME||a.sin_family!=AF_INET||a.sin_addr.s_addr!=htonl(INADDR_LOOPBACK))continue;
  int from=field(frame.data(),1),to=field(frame.data(),2);
  if(from<0||from>=node->n||from==node->id||to!=node->id||ntohs(a.sin_port)!=node->port+from)continue;
  std::memcpy(reinterpret_cast<void*>(inbox_ptr()),frame.data(),FRAME);deliver(node->now(),FRAME);
 }
}
#include "workflow/native_scheduler.inc"
#include "workflow/native_metrics.inc"
static bool automatic_scheduler=false;
static void command_line(const std::string& line){
 try{
  std::istringstream input(line);std::string op;input>>op;
  if(op=="status"){
   std::cout<<"{\"id\":"<<node->id<<",\"role\":"<<get(1,0)<<",\"term\":"<<get(2,0)<<",\"last\":"<<get(4,0)<<",\"commit\":"<<get(5,0)<<",\"applied\":"<<get(6,0)<<",\"base\":"<<get(16,0)<<",\"snapshotBytes\":"<<host_snapshot_size()<<",\"transport\":"<<quote(node->tls?"mtls13":"udp-lab")<<",\"tlsReceived\":"<<(node->tls?node->tls->received():0)<<",\"tlsRejected\":"<<(node->tls?node->tls->denied():0)<<",\"tlsDropped\":"<<(node->tls?node->tls->lost():0)<<",\"revision\":"<<node->db.scalar("SELECT COALESCE(MAX(tx),0) FROM temporal_transactions")<<"}\n";
  }else if(op=="workflow-simulate"){
   std::string instance,rev,at,event;input>>instance>>rev>>at;std::vector<std::string> events;while(input>>event){if(events.size()>=100)throw std::runtime_error("Simulation event limit");workflow_replication::name(event);events.push_back(event);}workflow_simulate(node->db,instance,integer(rev,0,SAFE),integer(at,-TIME,TIME),events);
  }else if(op=="workflow-metrics"){
   std::string id,version,rev,at;input>>id>>version>>rev>>at;workflow_metrics(node->db,id,version,integer(rev,0,SAFE),integer(at,-TIME,TIME));
  }else if(op=="scheduler-tick"){
   std::string now;input>>now;int id=scheduler_tick(integer(now,-TIME,TIME));std::cout<<"{\"accepted\":"<<id<<"}\n";
  }else if(op=="scheduler-on"||op=="scheduler-off"){
   automatic_scheduler=op=="scheduler-on";std::cout<<"{\"enabled\":"<<(automatic_scheduler?"true":"false")<<"}\n";
  }else if(op=="ready-activities"){
   std::string at,limit;input>>at>>limit;workflow_replication::ready_activities(node->db,integer(at,-TIME,TIME),integer(limit,1,100));
  }else if(op=="due-timers"){
   std::string at,limit;input>>at>>limit;workflow_replication::due_timers(node->db,integer(at,-TIME,TIME),integer(limit,1,100));
  }else if(op=="compact"){
   const int ok=compact_log();std::cout<<"{\"compacted\":"<<(ok?"true":"false")<<",\"base\":"<<get(16,0)<<"}\n";
  }else if(op=="submit"){
   std::string id,raw;input>>id;std::getline(input,raw);auto first=raw.find_first_not_of(" \t");if(first==std::string::npos)throw std::runtime_error("Missing command");raw.erase(0,first);
   int request=static_cast<int>(integer(id,1,1999999999));if(get(1,0)!=2)throw std::runtime_error("Not leader");
   {Statement kind(node->db.db,"SELECT CASE WHEN json_valid(?) THEN json_extract(?,'$.op') ELSE '' END");kind.text(1,raw);kind.text(2,raw);if(kind.row()&&kind.str(0)=="activity")workflow_replication::parse_activity(node->db,raw);else if(workflow_replication::is_command(node->db,raw))workflow_replication::parse(node->db,raw);else parse(node->db,request,raw);}
   std::string existing=receipt(request);
   if(!existing.empty()&&existing!=raw)throw std::runtime_error("Idempotency key conflict");
   if(existing.empty())for(int k=get(16,0)+1;k<=get(4,0);++k)if(get(13,k)==request){
    const auto* p=reinterpret_cast<const char*>(payload_ptr(k));if(!p||std::string(p)!=raw)throw std::runtime_error("Pending request key conflict");
   }
   std::memcpy(reinterpret_cast<void*>(command_ptr()),raw.data(),raw.size());
   int r=submit_command(request,static_cast<int>(raw.size()));if(!r)throw std::runtime_error("Raft submit rejected (leader/log capacity)");
   // Acceptance is not commitment. The operator must check receipt.
   std::cout<<"{\"accepted\":"<<r<<"}\n";
  }else if(op=="receipt"){
   std::string id;input>>id;Statement s(node->db.db,"SELECT log_index,outcome FROM local_receipts WHERE request_id=?");s.integer(1,integer(id,1,2147483646));
   if(s.row())std::cout<<"{\"revision\":"<<s.number(0)<<",\"outcome\":"<<quote(s.str(1))<<"}\n";else std::cout<<"null\n";
  }else if(op=="get"){
   std::string relation,key,rev,at;input>>relation>>key>>rev>>at;read(node->db,relation,key,integer(rev,0,SAFE),integer(at,-TIME,TIME),false);
  }else throw std::runtime_error("Unknown command");
 }catch(const std::exception& e){std::cout<<"{\"error\":"<<quote(e.what())<<"}\n";}
 std::cout.flush();
}
int main(int argc,char** argv){
 try{
  if(argc!=5&&(argc!=10||std::string(argv[5])!="--tls"))throw std::runtime_error("Usage: raftdb-raft-local DB NODE_ID PEERS BASE_PORT [--tls CA CERT KEY PIN_DIRECTORY]");
  std::signal(SIGPIPE,SIG_IGN);
  int n=static_cast<int>(integer(argv[3],3,7));if(n!=3&&n!=5&&n!=7)throw std::runtime_error("Expected 3, 5 or 7 nodes");
  int id=static_cast<int>(integer(argv[2],0,n-1)),port=static_cast<int>(integer(argv[4],1024,65535-n));
  Db db(argv[1]);db.init();db.exec("PRAGMA synchronous=FULL");NodeHost host(db,id,n,port);node=&host;if(argc==10)host.tls=std::make_unique<NativeTlsTransport>(id,n,port,argv[6],argv[7],argv[8],argv[9]);else host.open();host.configure();host.recover();
  std::cout<<"{\"ready\":"<<id<<"}\n"<<std::flush;
  std::string pending;bool running=true;int next_schedule=0;
  while(running){
   pollfd fds[2]={{host.fd,POLLIN,0},{STDIN_FILENO,POLLIN,0}};
   int rc=poll(fds,2,10);if(rc<0&&errno!=EINTR)throw std::runtime_error("poll failed");
   if(host.tls||(rc>0&&fds[0].revents&POLLIN))receive_frames();
   tick(host.now());
   if(automatic_scheduler&&host.now()>=next_schedule){
    next_schedule=host.now()+250;
    auto now=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    scheduler_tick(now);
   }
   if(rc>0&&fds[1].revents&(POLLIN|POLLHUP)){
    char bytes[2048];auto count=::read(STDIN_FILENO,bytes,sizeof bytes);
    if(count==0){running=false;continue;}if(count<0){if(errno==EINTR)continue;throw std::runtime_error("stdin failed");}
    pending.append(bytes,count);std::size_t at;
    while((at=pending.find('\n'))!=std::string::npos){auto line=pending.substr(0,at);pending.erase(0,at+1);if(line.size()>2048)throw std::runtime_error("Operator command too large");command_line(line);if(host.fatal)throw std::runtime_error("Faulted native Raft host");}
    if(pending.size()>2048)throw std::runtime_error("Operator command too large");
   }
  }node=nullptr;return 0;
 }catch(const std::exception& e){std::cerr<<"raftdb-raft-local: "<<e.what()<<"\n";return 1;}
}
