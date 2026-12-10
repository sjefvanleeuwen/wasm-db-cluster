// Trusted C++ adapter for a WASI preview 1 Raft guest. Network sockets and
// certificate keys remain outside the guest; no SQL or consensus here.
#include "native-tls-transport.h"
#include "raft-pipe-codec.h"
#include "native-client-gateway.h"
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
#include "identity-proof-service.h"
#endif
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
#include "native-identity-fence.h"
#endif
#include <nlohmann/json.hpp>
#include <iostream>
#include <charconv>
#include <csignal>
#include <cstdlib>
#include <sys/wait.h>
#include <sys/types.h>
#include <unistd.h>
#include <fcntl.h>
using J=nlohmann::json;
using Clock=std::chrono::steady_clock;
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
#if !defined(RAFTDB_DYNAMIC_MEMBERSHIP)
#error Experimental identity sidecar requires dynamic membership
#endif
static std::pair<std::string,std::string> local_credential(const std::string& path){
 std::unique_ptr<FILE,decltype(&fclose)> f(fopen(path.c_str(),"rb"),&fclose);
 if(!f)throw std::runtime_error("Missing local certificate");
 std::unique_ptr<X509,decltype(&X509_free)> x(PEM_read_X509(f.get(),nullptr,nullptr,nullptr),&X509_free);
 raft_identity::VerifiedCredential verified{};
 if(!raft_identity::credential_fingerprints(x.get(),verified))throw std::runtime_error("Invalid local credential");
 return {raft_pipe::hex(verified.certificate.data(),32),raft_pipe::hex(verified.publicKey.data(),32)};
}
static std::string cluster_id(){
 const char* raw=std::getenv("RAFTDB_CLUSTER_ID");std::string value=raw?raw:"";
 if(value.size()!=64||value.find_first_not_of("0123456789abcdef")!=std::string::npos||value.find_first_not_of('0')==std::string::npos)throw std::runtime_error("Invalid RAFTDB_CLUSTER_ID");
 return value;
}
#endif
static int integer(const char* s,int lo,int hi){int v=0;auto end=s+std::strlen(s);auto r=std::from_chars(s,end,v);if(r.ec!=std::errc()||r.ptr!=end||v<lo||v>hi)throw std::runtime_error("Invalid integer");return v;}
static void nonblock(int fd){int flags=fcntl(fd,F_GETFL,0);if(flags<0||fcntl(fd,F_SETFL,flags|O_NONBLOCK)<0)throw std::runtime_error("Nonblocking pipe failed");}
static void cloexec(int fd){if(fcntl(fd,F_SETFD,FD_CLOEXEC)<0)throw std::runtime_error("Pipe close-on-exec failed");}
static std::string manifest(const std::string& dir,int n,bool keys=false,unsigned emptySlots=0){
 std::string out="tls13:";for(int i=0;i<n;++i){
  if(emptySlots&(1u<<i)){out+=std::string(64,'0')+":";continue;}
  auto path=dir+"/node"+std::to_string(i)+".pem";std::unique_ptr<FILE,decltype(&fclose)> f(fopen(path.c_str(),"rb"),&fclose);if(!f)throw std::runtime_error("Missing pin");
  std::unique_ptr<X509,decltype(&X509_free)> x(PEM_read_X509(f.get(),nullptr,nullptr,nullptr),&X509_free);unsigned char digest[32];unsigned len=0;
  if(!x||(keys?X509_pubkey_digest(x.get(),EVP_sha256(),digest,&len):X509_digest(x.get(),EVP_sha256(),digest,&len))!=1||len!=32)throw std::runtime_error("Invalid pin");out+=raft_pipe::hex(digest,32)+":";
 }return out;
}
struct Child {
 int input=-1,output=-1;pid_t pid=-1;std::string buffered;
 ~Child(){if(input>=0)::close(input);if(output>=0)::close(output);if(pid>0){kill(pid,SIGTERM);int status;while(waitpid(pid,&status,0)<0&&errno==EINTR){}}}
 void spawn(const std::string& runner,char** argv,const std::string& pins
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
 ,const NativeIdentityFence& fence
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
 ,const std::string& keys,const std::pair<std::string,std::string>& local,bool rotation
#endif
#endif
 ){
  int in[2],out[2];if(pipe(in)!=0)throw std::runtime_error("Pipe failed");if(pipe(out)!=0){::close(in[0]);::close(in[1]);throw std::runtime_error("Pipe failed");}
  pid=fork();if(pid<0){for(int f:in)::close(f);for(int f:out)::close(f);throw std::runtime_error("fork failed");}
  if(pid==0){
   if(dup2(in[0],STDIN_FILENO)<0||dup2(out[1],STDOUT_FILENO)<0)_exit(126);
   for(int f:in)::close(f);for(int f:out)::close(f);
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
   execlp(runner.c_str(),runner.c_str(),fence.path().c_str(),argv[2],argv[3],argv[4],pins.c_str(),fence.mode().c_str(),fence.token().c_str(),std::getenv("RAFTDB_CLUSTER_ID"),keys.c_str(),local.first.c_str(),local.second.c_str(),rotation?"1":"0",static_cast<char*>(nullptr));
#else
   execlp(runner.c_str(),runner.c_str(),fence.path().c_str(),argv[2],argv[3],argv[4],pins.c_str(),fence.mode().c_str(),fence.token().c_str(),static_cast<char*>(nullptr));
#endif
#else
   execlp(runner.c_str(),runner.c_str(),argv[1],argv[2],argv[3],argv[4],pins.c_str(),static_cast<char*>(nullptr));
#endif
   _exit(127);
  }
  ::close(in[0]);::close(out[1]);input=in[1];output=out[0];cloexec(input);cloexec(output);nonblock(input);nonblock(output);
 }
 static void waitfd(int fd,short events,Clock::time_point deadline){
  while(Clock::now()<deadline){pollfd p{fd,events,0};int n=poll(&p,1,50);if(n>0){if(p.revents&events)return;if(p.revents&(POLLERR|POLLHUP|POLLNVAL))throw std::runtime_error("Guest pipe closed");}if(n<0&&errno!=EINTR)throw std::runtime_error("Guest poll failed");}throw std::runtime_error("Guest response deadline");
 }
 void write_line(const std::string& s,Clock::time_point deadline){
  if(s.size()>131072)throw std::runtime_error("Bridge command limit");auto line=s+"\n";size_t off=0;
  while(off<line.size()){auto n=::write(input,line.data()+off,line.size()-off);if(n>0){off+=n;continue;}if(n<0&&(errno==EAGAIN||errno==EWOULDBLOCK||errno==EINTR)){waitfd(input,POLLOUT,deadline);continue;}throw std::runtime_error("Guest write failed");}
 }
 std::string read_line(Clock::time_point deadline){
  for(;;){auto pos=buffered.find('\n');if(pos!=std::string::npos){auto line=buffered.substr(0,pos);buffered.erase(0,pos+1);return line;}
   if(buffered.size()>4*1024*1024+4096)throw std::runtime_error("Guest response limit");
   char b[8192];auto n=::read(output,b,sizeof b);if(n>0){buffered.append(b,n);continue;}if(n==0)throw std::runtime_error("Guest exited");if(errno==EAGAIN||errno==EWOULDBLOCK||errno==EINTR){waitfd(output,POLLIN,deadline);continue;}throw std::runtime_error("Guest read failed");
  }
 }
};
int main(int argc,char** argv){
 try{
  if((argc!=10&&argc!=18)||std::string(argv[5])!="--tls"||(argc==18&&std::string(argv[10])!="--api"))throw std::runtime_error("WASI sidecar transport mode requires --tls CA CERT KEY PIN_DIRECTORY");
  std::signal(SIGPIPE,SIG_IGN);int n=integer(argv[3],3,7);
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
  n=7; // all slots have pinned certs, only the guest decides voting membership
#else
  if(n!=3&&n!=5&&n!=7)throw std::runtime_error("Invalid peers");
#endif
  int id=integer(argv[2],0,n-1),port=integer(argv[4],1024,65535-n);
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
  const auto emptySlots=raft_identity::configured_empty_slots(integer(argv[3],3,7));
  const auto pins=manifest(argv[9],n,false,emptySlots);
#else
  const auto pins=manifest(argv[9],n);
#endif
  const char* env=std::getenv("RAFTDB_WASI_GUEST");std::string runner=env?env:
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
   "./wasmer-dynamic-guest.sh";
#else
   "./wasmer-raft-guest.sh";
#endif
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
  const auto cluster=cluster_id();
  const auto keys=manifest(argv[9],n,true,emptySlots);const auto local=local_credential(argv[7]);
  const char* rotationEnv=std::getenv("RAFTDB_ROTATION_EXPERIMENT");
  if(rotationEnv&&std::string(rotationEnv)!="1")throw std::runtime_error("Invalid rotation experiment mode");
  bool rotation=rotationEnv!=nullptr;
  const char* mode=std::getenv("RAFTDB_IDENTITY_MODE");
  if((!rotation||(mode&&std::string(mode)!="resume"))&&
     (local.first!=pins.substr(6+65*id,64)||local.second!=keys.substr(6+65*id,64)))throw std::runtime_error("TLS configuration or local certificate pin mismatch");
  NativeIdentityFence fence(argv[1],id,integer(argv[3],3,7),port,pins+":"+keys+":"+cluster,rotation?"wasmer-rotation-experiment":"wasmer-identity-experiment");
#else
  NativeIdentityFence fence(argv[1],id,integer(argv[3],3,7),port,pins,"wasmer");
#endif
  Child child;child.spawn(runner,argv,pins,fence
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
  ,keys,local,rotation
#endif
  );
#else
  Child child;child.spawn(runner,argv,pins);
#endif
  NativeTlsTransport tls(id,n,port,argv[6],argv[7],argv[8],argv[9]
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
  ,rotation&&fence.mode()=="resume",integer(argv[3],3,7)
#endif
  );if(tls.manifest()!=pins)throw std::runtime_error("Pin manifest changed");
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
  if(tls.key_manifest()!=keys||raft_pipe::hex(tls.local_certificate().data(),32)!=local.first||raft_pipe::hex(tls.local_public_key().data(),32)!=local.second)throw std::runtime_error("Public-key or local credential manifest changed");
#endif
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
  bool transportFault=false;
#endif
  auto exchange=[&](const std::string& line,bool bridge,bool first=false){
   auto deadline=Clock::now()+std::chrono::seconds(first?20:5);if(!first)child.write_line(line,deadline);
   for(int i=0;i<1024;++i){auto s=child.read_line(deadline);
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
    if(s.rfind("@identity-hard-state ",0)==0){
     try{
      auto state=J::parse(s.substr(21));
      if(!state.is_object()||state.size()!=3)throw std::runtime_error("Invalid guest hard-state floor");
      auto bounded=[&](const char* name,int lo,int hi){
       const auto& v=state.at(name);
       if(!v.is_number_integer()||v.get<double>()<lo||v.get<double>()>hi)throw std::runtime_error("Invalid guest hard-state value");
       return v.get<int>();
      };
      fence.observe_hard_state(bounded("term",0,2147483647),bounded("vote",-1,6),bounded("commit",0,2147483646));
     }catch(...){transportFault=true;tls.publish_policy(0);throw;}
     continue;
    }
    if(s.rfind("@identity-policy ",0)==0){
     try{
      auto policy=J::parse(s.substr(17));
      if(!policy.is_object()||policy.size()!=(rotation?8:3)||!policy.at("allowed").is_number_integer()||!policy.at("configIndex").is_number_integer()||
         !policy.at("epochs").is_array()||policy.at("epochs").size()!=7)throw std::runtime_error("Invalid guest security floor");
      auto mask=policy.at("allowed").get<long long>(),config=policy.at("configIndex").get<long long>();
      if(mask<0||mask>=128||config<0||config>2147483646)throw std::runtime_error("Invalid guest security floor range");
      std::array<std::uint64_t,7> epochs{};
      for(unsigned k=0;k<epochs.size();++k){
       auto value=policy.at("epochs")[k].get<std::string>();
       if(value.empty()||value.size()>20||value.find_first_not_of("0123456789")!=std::string::npos)throw std::runtime_error("Invalid guest security epoch");
       epochs[k]=std::stoull(value);if(std::to_string(epochs[k])!=value)throw std::runtime_error("Noncanonical guest security epoch");
      }
      std::array<std::string,7> committedCertificates{},committedKeys{};
      if(rotation){
       if(!policy.at("committedCertificates").is_array()||!policy.at("committedKeys").is_array()||
          policy.at("committedCertificates").size()!=7||policy.at("committedKeys").size()!=7)throw std::runtime_error("Invalid guest committed credential map");
       for(unsigned k=0;k<7;++k){
        committedCertificates[k]=policy.at("committedCertificates")[k].get<std::string>();
        committedKeys[k]=policy.at("committedKeys")[k].get<std::string>();
       }
      }
      fence.observe_security_floor(epochs,static_cast<int>(config),static_cast<unsigned>(mask),committedCertificates,committedKeys);
      if(rotation){
       if(!policy.at("localEnabled").is_boolean()||!policy.at("certificates").is_array()||!policy.at("keys").is_array()||
          policy.at("certificates").size()!=7||policy.at("keys").size()!=7)throw std::runtime_error("Invalid guest active credential map");
       std::vector<raft_identity::Pin> certificates,publicKeys;
       auto pin=[](const J& j){auto value=j.get<std::string>();return value==std::string(64,'0')?raft_identity::Pin{}:raft_identity::proof_pin(value);};
       for(unsigned k=0;k<7;++k){certificates.push_back(pin(policy.at("certificates")[k]));publicKeys.push_back(pin(policy.at("keys")[k]));}
       tls.publish_credentials(policy.at("localEnabled").get<bool>()?static_cast<unsigned>(mask):0,certificates,publicKeys);
      }else tls.publish_policy(static_cast<unsigned>(mask));
     }catch(...){transportFault=true;tls.publish_policy(0);throw;}
     continue;
    }
#endif
    if(s.rfind("@send ",0)==0){auto f=raft_pipe::unhex(s.substr(6));int from=raft_pipe::field(f,1),to=raft_pipe::field(f,2);if(from!=id||to<0||to>=n||to==id)throw std::runtime_error("Guest sender mismatch");tls.send(f.data(),f.size(),to);continue;}
    auto j=J::parse(s);if(bridge&&(!j.is_object()||j.value("bridgeAck",false)!=true))throw std::runtime_error("Guest bridge protocol failure");
    return j;
   }throw std::runtime_error("Guest frame budget");
  };
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
  raft_identity::ProofService enrollmentProofs(raft_identity::proof_pin(cluster),argv[6]);
#endif
  auto ready=exchange("",false,true);if(ready!=J{{"ready",id}})throw std::runtime_error("Guest not ready");
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
  auto membership=exchange("membership",false);if(!membership.is_object()||membership.value("slots",0)!=7||membership.value("bootstrap",0)!=integer(argv[3],3,7))throw std::runtime_error("Dynamic guest mismatch");
#endif
  std::unique_ptr<NativeClientGateway> api;
  if(argc==18)api=std::make_unique<NativeClientGateway>(integer(argv[11],1024,65535),argv[12],argv[13],argv[14],argv[15],argv[16],argv[17]);
  struct Pending {std::shared_ptr<NativeClientGateway::Request> request;int id;};std::vector<Pending> clients;
  auto finish=[](const std::shared_ptr<NativeClientGateway::Request>& q,const J& r){NativeClientGateway::finish(q,r.at("status").get<int>(),r.at("body"));};
  std::cout<<ready.dump()<<"\n"<<std::flush;
  auto started=Clock::now(),last=started;std::string pending;
  for(;;){
   auto now=Clock::now();if(now-last>=std::chrono::milliseconds(15)){
    auto ms=std::chrono::duration_cast<std::chrono::milliseconds>(now-started).count();if(ms>2000000000)throw std::runtime_error("Restart required before clock overflow");
    exchange("@tick "+std::to_string(ms),true);last=now;
   }
   NativeTlsTransport::Frame frame{};for(int i=0;i<16&&tls.receive(frame);++i)exchange("@frame "+raft_pipe::hex(frame.data(),frame.size()),true);
   if(api){
    if(auto q=api->take()){
     if(Clock::now()>=q->deadline)NativeClientGateway::finish(q,503,{{"error","Leader/quorum unavailable"}});
     else {
      auto ts=std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
      auto line="@api-start "+J{{"actor",q->actor},{"ts",ts},{"body",q->body}}.dump();
      if(line.size()>131072)NativeClientGateway::finish(q,400,{{"error","Request limit"}});
      else {auto r=exchange(line,false);if(r.contains("pending"))clients.push_back({q,r.at("pending").get<int>()});else finish(q,r);}
     }
    }
    for(auto it=clients.begin();it!=clients.end();){
     auto q=it->request;bool expired=Clock::now()>=q->deadline,verified=false;
     if(!expired)try{verified=api->verify(q->token)==q->actor;}catch(...){}
     auto r=exchange(std::string(expired||!verified?"@api-cancel ":"@api-poll ")+std::to_string(it->id),false);
     if(!expired&&!verified)r=J{{"status",401},{"body",{{"error","Unauthorized"}}}};
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
     if(!expired&&verified&&r.value("proofTicket",false)){
      try{
       using namespace raft_identity;
       Registry::Snapshot bytes{};const auto& data=r.at("registry");
       if(r.at("actor")!=q->actor||!data.is_array()||data.size()!=bytes.size())throw std::runtime_error("Invalid proof ticket");
       for(unsigned k=0;k<bytes.size();++k){
        if(!data[k].is_number_integer()||data[k].get<double>()<0||data[k].get<double>()>255)throw std::runtime_error("Invalid proof ticket registry");
        bytes[k]=data[k].get<unsigned char>();
       }
       Registry registry;if(!registry.restore(bytes))throw std::runtime_error("Invalid proof ticket state");
       int rev=r.at("revision").get<int>(),term=r.at("term").get<int>();
       auto proof=enrollmentProofs.execute(q->actor,q->body,registry,r.at("voters").get<unsigned>(),r.at("joint").get<bool>(),rev);
       bool authorized=false;try{authorized=api->verify(q->token)==q->actor;}catch(...){}
       if(Clock::now()>=q->deadline)r=J{{"status",503},{"body",{{"error","Request expired"}}}};
       else if(!authorized)r=J{{"status",401},{"body",{{"error","Unauthorized"}}}};
       else if(proof.propose&&proof.status==200){
        Command command{};if(!encode(proof.change,command))throw std::runtime_error("Invalid proof command");
        auto stage=J{{"actor",q->actor},{"nonce",q->body.at("nonce")},{"revision",rev},{"term",term},{"command",raft_pipe::hex(command.data(),command.size())}};
        r=exchange("@identity-stage "+stage.dump(),false);
       }else r=J{{"status",proof.status},{"body",std::move(proof.body)}};
      }catch(...){if(transportFault)throw;r=J{{"status",400},{"body",{{"error","Invalid identity proof operation"}}}};}
     }
#endif
     if(r.contains("pending"))++it;else{finish(q,r);it=clients.erase(it);}
    }
   }
   pollfd p{STDIN_FILENO,POLLIN,0};int rc=poll(&p,1,5);
   if(rc<0&&errno!=EINTR)throw std::runtime_error("Operator poll failed");
   if(rc>0&&(p.revents&(POLLIN|POLLHUP))){
    char b[2048];auto count=::read(STDIN_FILENO,b,sizeof b);if(count==0)return 0;if(count<0){if(errno==EINTR)continue;throw std::runtime_error("Operator read failed");}
    pending.append(b,count);size_t pos;
    while((pos=pending.find('\n'))!=std::string::npos){
     auto line=pending.substr(0,pos);pending.erase(0,pos+1);
     if(line.empty()||line[0]=='@'){std::cout<<"{\"error\":\"Reserved bridge command\"}\n"<<std::flush;continue;}
     auto j=exchange(line,false);if(line=="status"&&j.is_object()){j["transport"]="mtls13";j["runtime"]="wasi";j["tlsReceived"]=tls.received();j["tlsRejected"]=tls.denied();j["tlsDropped"]=tls.lost();}
     std::cout<<j.dump()<<"\n"<<std::flush;
    }if(pending.size()>2048)throw std::runtime_error("Operator line limit");
   }
  }
 }catch(const std::exception& e){std::cerr<<"raftdb-wasi-sidecar: "<<e.what()<<"\n";return 1;}
}
