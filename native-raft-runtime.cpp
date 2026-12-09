// Trusted loopback-only native Raft lab. One OS process per node.
// The existing secured distributed WASM host remains the production candidate.
#define RAFTDB_NATIVE_CLUSTER
#define main unused_local_main
#include "native-runtime.cpp"
#undef main
#include <chrono>
#include <poll.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <unistd.h>
#include <fcntl.h>
#include <cerrno>
#include <sstream>
#include <array>
extern "C" {
 void init(int,int,int); std::uintptr_t state_ptr();int state_capacity();int restore(int,int);void replay();
 std::uintptr_t inbox_ptr();void deliver(int,int);void tick(int);std::uintptr_t command_ptr();
 std::uintptr_t payload_ptr(int);int submit_command(int,int);int get(int,int);
}
static constexpr int FRAME=552, PAYLOAD_BYTES=512;
struct NodeHost {
 Db& db;int id,n,port,fd=-1;bool initializing=false;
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
   db.exec("CREATE TABLE IF NOT EXISTS native_raft_config(singleton INTEGER PRIMARY KEY CHECK(singleton=1),node_id INTEGER,peers INTEGER,base_port INTEGER);CREATE TABLE IF NOT EXISTS native_raft_state(singleton INTEGER PRIMARY KEY CHECK(singleton=1),data BLOB NOT NULL)");
   Statement q(db.db,"SELECT node_id,peers,base_port FROM native_raft_config");
   if(q.row()){if(q.number(0)!=id||q.number(1)!=n||q.number(2)!=port)throw std::runtime_error("Native Raft identity mismatch");}
   else{if(db.scalar("SELECT COUNT(*) FROM temporal_transactions")!=0)throw std::runtime_error("Refusing nonempty application without Raft configuration");Statement s(db.db,"INSERT INTO native_raft_config VALUES(1,?,?,?)");s.integer(1,id);s.integer(2,n);s.integer(3,port);s.done();}
   db.exec("COMMIT");
  }catch(...){db.exec("ROLLBACK");throw;}
 }
 void recover(){
  std::vector<unsigned char> data;
  {Statement s(db.db,"SELECT data FROM native_raft_state WHERE singleton=1");if(s.row()){const auto* p=static_cast<const unsigned char*>(sqlite3_column_blob(s.s,0));int n=sqlite3_column_bytes(s.s,0);if(n<=0||n>state_capacity())throw std::runtime_error("Invalid Raft state size");data.assign(p,p+n);}}
  if(data.empty()&&db.scalar("SELECT COUNT(*) FROM local_receipts")!=0)throw std::runtime_error("Missing Raft journal");
  initializing=!data.empty();init(id,n,static_cast<int>(0x9e3779b9u*(id+1)));initializing=false;
  if(!data.empty()){std::memcpy(reinterpret_cast<void*>(state_ptr()),data.data(),data.size());if(!restore(now(),static_cast<int>(data.size()))||get(16,0)!=0)throw std::runtime_error("Invalid or unsupported native Raft state");if(db.scalar("SELECT COALESCE(MAX(tx),0) FROM temporal_transactions")>get(5,0))throw std::runtime_error("Application ahead of committed Raft state");replay();}
 }
};
static NodeHost* node=nullptr;
static int field(const void* bytes,int i){int v;std::memcpy(&v,static_cast<const unsigned char*>(bytes)+i*4,4);return v;}
extern "C" void host_send(const void* bytes,int len){
 if(!node||len!=FRAME||field(bytes,1)!=node->id)throw std::runtime_error("Invalid outgoing Raft frame");
 int to=field(bytes,2);if(to<0||to>=node->n||to==node->id)throw std::runtime_error("Invalid outgoing peer");
 sockaddr_in a{};a.sin_family=AF_INET;a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);a.sin_port=htons(node->port+to);
 auto rc=sendto(node->fd,bytes,len,0,reinterpret_cast<sockaddr*>(&a),sizeof a);
 if(rc<0&&errno!=EAGAIN&&errno!=EWOULDBLOCK&&errno!=ENOBUFS&&errno!=EINTR)throw std::runtime_error("Loopback send failed");
}
extern "C" void host_persist(const void* bytes,int len){
 if(node->initializing)return;
 if(len<=0||len>state_capacity())throw std::runtime_error("Invalid journal size");
 Statement s(node->db.db,"INSERT INTO native_raft_state VALUES(1,?) ON CONFLICT(singleton) DO UPDATE SET data=excluded.data");
 s.check(sqlite3_bind_blob(s.s,1,bytes,len,SQLITE_TRANSIENT));s.done();
}
static std::string receipt(int request){
 Statement s(node->db.db,"SELECT command FROM local_receipts WHERE request_id=?");s.integer(1,request);return s.row()?s.str(0):"";
}
extern "C" int host_seen(int request){return !receipt(request).empty();}
extern "C" void host_mark(int){} // the application receipt is written atomically with the mutation
extern "C" int host_snapshot_create(int,int,int){return 0;} // no compaction in this bounded initial host
extern "C" int host_snapshot_size(){return 0;}
extern "C" void host_snapshot_read(int,void*,int){throw std::runtime_error("Snapshots unsupported");}
extern "C" int host_snapshot_receive(int,int,int,int,int,int,int,const void*,int){return -1;}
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
 auto c=parse(node->db,request,std::string(p,len));c.forcedRevision=index;mutate(node->db,c,false);
 if(c.outcome!="applied")throw std::runtime_error("Replicated request conflict");
}
static void receive_frames(){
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
static void command_line(const std::string& line){
 try{
  std::istringstream input(line);std::string op;input>>op;
  if(op=="status"){
   std::cout<<"{\"id\":"<<node->id<<",\"role\":"<<get(1,0)<<",\"term\":"<<get(2,0)<<",\"last\":"<<get(4,0)<<",\"commit\":"<<get(5,0)<<",\"applied\":"<<get(6,0)<<",\"revision\":"<<node->db.scalar("SELECT COALESCE(MAX(tx),0) FROM temporal_transactions")<<"}\n";
  }else if(op=="submit"){
   std::string id,raw;input>>id;std::getline(input,raw);auto first=raw.find_first_not_of(" \t");if(first==std::string::npos)throw std::runtime_error("Missing command");raw.erase(0,first);
   int request=static_cast<int>(integer(id,1,2147483646));if(get(1,0)!=2)throw std::runtime_error("Not leader");
   auto validated=parse(node->db,request,raw);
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
  if(argc!=5)throw std::runtime_error("Usage: raftdb-raft-local DB NODE_ID PEERS BASE_UDP_PORT");
  int n=static_cast<int>(integer(argv[3],3,7));if(n!=3&&n!=5&&n!=7)throw std::runtime_error("Expected 3, 5 or 7 nodes");
  int id=static_cast<int>(integer(argv[2],0,n-1)),port=static_cast<int>(integer(argv[4],1024,65535-n));
  Db db(argv[1]);db.init();db.exec("PRAGMA synchronous=FULL");NodeHost host(db,id,n,port);node=&host;host.open();host.configure();host.recover();
  std::cout<<"{\"ready\":"<<id<<"}\n"<<std::flush;
  std::string pending;bool running=true;
  while(running){
   pollfd fds[2]={{host.fd,POLLIN,0},{STDIN_FILENO,POLLIN,0}};
   int rc=poll(fds,2,10);if(rc<0&&errno!=EINTR)throw std::runtime_error("poll failed");
   if(rc>0&&fds[0].revents&POLLIN)receive_frames();
   tick(host.now());
   if(rc>0&&fds[1].revents&(POLLIN|POLLHUP)){
    char bytes[2048];auto count=::read(STDIN_FILENO,bytes,sizeof bytes);
    if(count==0){running=false;continue;}if(count<0){if(errno==EINTR)continue;throw std::runtime_error("stdin failed");}
    pending.append(bytes,count);std::size_t at;
    while((at=pending.find('\n'))!=std::string::npos){auto line=pending.substr(0,at);pending.erase(0,at+1);if(line.size()>2048)throw std::runtime_error("Operator command too large");command_line(line);}
    if(pending.size()>2048)throw std::runtime_error("Operator command too large");
   }
  }node=nullptr;return 0;
 }catch(const std::exception& e){std::cerr<<"raftdb-raft-local: "<<e.what()<<"\n";return 1;}
}
