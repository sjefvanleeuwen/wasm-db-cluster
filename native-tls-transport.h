#pragma once
// Native loopback mutual TLS transport. Worker threads own SSL sessions;
// only immutable validated frames enter the consensus thread's bounded queue.
#include <openssl/ssl.h>
#include <openssl/pem.h>
#include <openssl/x509v3.h>
#include <atomic>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <deque>
#include <array>
#include <vector>
#include <memory>
#include <string>
#include <stdexcept>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cerrno>
#include <poll.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
#include "identity-transport-policy.h"
#include <cstdlib>
#include <arpa/inet.h>
#endif
class NativeTlsTransport {
public:
 using Frame=std::array<unsigned char,552>;
 using Pin=std::array<unsigned char,32>;
private:
 static constexpr std::size_t QUEUE=4096,OUT_QUEUE=256;
 using Clock=std::chrono::steady_clock;
 struct Socket {
  int fd=-1;
  explicit Socket(int value=-1):fd(value){}
  ~Socket(){if(fd>=0)::close(fd);}
  Socket(const Socket&)=delete;Socket& operator=(const Socket&)=delete;
  int release(){int v=fd;fd=-1;return v;}
 };
 struct Session {
  Socket socket; SSL* ssl=nullptr;
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
  raft_identity::TransportGate::Ticket ticket=0;
#endif
  explicit Session(int fd):socket(fd){}
  ~Session(){if(ssl)SSL_free(ssl);}
 };
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
 struct Queued {Frame frame;raft_identity::TransportGate::Ticket ticket;};
#else
 using Queued=Frame;
#endif
 struct Peer {
  std::mutex mutex;std::condition_variable cv;std::deque<Queued> queue;std::thread thread;
 };
 struct Reader {
  std::thread thread;std::shared_ptr<std::atomic<bool>> done;
 };
 int id,n,port;
 SSL_CTX* ctx=nullptr;Socket listener;
 std::vector<Pin> pins;
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
 std::vector<Pin> keyPins,activePins,activeKeys;
 Pin localPin{},localKey{};
 std::mutex credentialMutex;
 raft_identity::TransportGate gate;
 std::string clusterProtocol;
 std::vector<unsigned char> alpnWire;
 std::vector<sockaddr_in> endpoints;
 bool explicitEndpoints=false;
#endif
 std::vector<std::unique_ptr<Peer>> peers;
 std::vector<Reader> readers;
 std::thread acceptor;
 std::atomic<bool> stopping{false};
 std::mutex incomingMutex;std::deque<Queued> incoming;
 std::atomic<unsigned long long> accepted{0},rejected{0},dropped{0};
 static int field(const Frame& f,int i){int v;std::memcpy(&v,f.data()+4*i,4);return v;}
 static bool nonblocking(int fd){int flags=fcntl(fd,F_GETFL,0);return flags>=0&&fcntl(fd,F_SETFL,flags|O_NONBLOCK)==0;}
 static void tune(int fd){int yes=1;setsockopt(fd,IPPROTO_TCP,TCP_NODELAY,&yes,sizeof yes);}
 static Pin digest(X509* cert){
  Pin p{};unsigned int len=0;
  if(!cert||X509_digest(cert,EVP_sha256(),p.data(),&len)!=1||len!=p.size())throw std::runtime_error("Invalid TLS certificate digest");
  return p;
 }
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
 static Pin keyDigest(X509* cert){
  Pin p{};unsigned len=0;
  if(!cert||X509_pubkey_digest(cert,EVP_sha256(),p.data(),&len)!=1||len!=p.size())throw std::runtime_error("Invalid TLS public key digest");
  return p;
 }
#endif
 static Pin readPin(const std::string& path
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
 ,Pin& keyPin
#endif
 ){

  std::unique_ptr<FILE,decltype(&fclose)> f(fopen(path.c_str(),"rb"),&fclose);
  if(!f)throw std::runtime_error("Missing pinned peer certificate: "+path);
  std::unique_ptr<X509,decltype(&X509_free)> x(PEM_read_X509(f.get(),nullptr,nullptr,nullptr),&X509_free);
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
  keyPin=keyDigest(x.get());
#endif
  return digest(x.get());
 }
 static sockaddr_in address(int p){sockaddr_in a{};a.sin_family=AF_INET;a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);a.sin_port=htons(p);return a;}
 sockaddr_in peer_address(int peer)const{
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
  if(explicitEndpoints)return endpoints.at(peer);
#endif
  return address(port+peer);
 }
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
 // Explicit IPv4 endpoints, one for each immutable slot. Discovery is
 // configuration only; a network address never proves node identity.
 void configure_endpoints(){
  const char* raw=std::getenv("RAFTDB_PEER_ENDPOINTS");if(!raw)return;
  std::string value=raw;if(value.empty()||value.size()>512)throw std::runtime_error("Invalid peer endpoints");
  std::size_t begin=0;
  while(begin<value.size()){
   auto end=value.find(',',begin);auto token=value.substr(begin,end==std::string::npos?end:end-begin);
   auto colon=token.find(':');if(colon==std::string::npos||colon!=token.rfind(':'))throw std::runtime_error("Expected IPv4:port peer endpoint");
   auto host=token.substr(0,colon),p=token.substr(colon+1);
   if(p.empty()||p.size()>5||p.find_first_not_of("0123456789")!=std::string::npos)throw std::runtime_error("Invalid peer port");
   unsigned number=static_cast<unsigned>(std::stoul(p));sockaddr_in a{};
   a.sin_family=AF_INET;a.sin_port=htons(number);
   if(number<1024||number>65535||inet_pton(AF_INET,host.c_str(),&a.sin_addr)!=1)throw std::runtime_error("Invalid peer endpoint");
   auto ip=ntohl(a.sin_addr.s_addr);
   if((ip>>24)==0||(ip>>24)>=224)throw std::runtime_error("Invalid unicast peer address");
   for(auto old:endpoints)if(old.sin_addr.s_addr==a.sin_addr.s_addr&&old.sin_port==a.sin_port)throw std::runtime_error("Duplicate peer endpoint");
   endpoints.push_back(a);if(endpoints.size()>static_cast<std::size_t>(n))throw std::runtime_error("Too many peer endpoints");
   if(end==std::string::npos)break;
   begin=end+1;if(begin==value.size())throw std::runtime_error("Empty peer endpoint");
  }
  if(endpoints.size()!=static_cast<std::size_t>(n))throw std::runtime_error("Expected one endpoint per slot");
  explicitEndpoints=true;
 }
#endif
 bool wait(int fd,short events,Clock::time_point deadline){
  while(!stopping&&Clock::now()<deadline){
   pollfd p{fd,events,0};int rc=poll(&p,1,50);
   if(rc>0)return (p.revents&events)!=0;
   if(rc<0&&errno!=EINTR)return false;
  }return false;
 }
 bool want(Session& s,int rc,Clock::time_point deadline){
  int e=SSL_get_error(s.ssl,rc);
  return e==SSL_ERROR_WANT_READ?wait(s.socket.fd,POLLIN,deadline):e==SSL_ERROR_WANT_WRITE?wait(s.socket.fd,POLLOUT,deadline):false;
 }
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
 static int select_cluster(SSL*,const unsigned char** out,unsigned char* outlen,const unsigned char* in,unsigned int inlen,void* arg){
  auto& t=*static_cast<NativeTlsTransport*>(arg);
  unsigned char* selected=nullptr;
  if(SSL_select_next_proto(&selected,outlen,t.alpnWire.data(),static_cast<unsigned>(t.alpnWire.size()),in,inlen)!=OPENSSL_NPN_NEGOTIATED)return SSL_TLSEXT_ERR_ALERT_FATAL;
  *out=selected;return SSL_TLSEXT_ERR_OK;
 }
 bool cluster_ok(SSL* ssl)const{
  const unsigned char* p=nullptr;unsigned len=0;SSL_get0_alpn_selected(ssl,&p,&len);
  return p&&len==clusterProtocol.size()&&std::memcmp(p,clusterProtocol.data(),len)==0;
 }
 bool valid(const Session& s,int peer)const{return gate.valid(s.ticket,id,peer);}
#endif
 bool handshake(Session& s,bool server){
  auto deadline=Clock::now()+std::chrono::seconds(2);
  while(!stopping&&Clock::now()<deadline){
   int rc=server?SSL_accept(s.ssl):SSL_connect(s.ssl);
   if(rc==1)return SSL_get_verify_result(s.ssl)==X509_V_OK&&SSL_version(s.ssl)==TLS1_3_VERSION
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
    &&cluster_ok(s.ssl)
#endif
    ;
   if(!want(s,rc,deadline))return false;
  }return false;
 }
 int identify(Session& s){
  std::unique_ptr<X509,decltype(&X509_free)> cert(SSL_get1_peer_certificate(s.ssl),&X509_free);
  if(!cert)return -1;
  Pin p=digest(cert.get());
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
  Pin key=keyDigest(cert.get());std::lock_guard<std::mutex> lock(credentialMutex);
  for(int i=0;i<n;++i)if(gate.valid(s.ticket,id,i)&&activePins[i]==p&&activeKeys[i]==key)return i;
#else
  for(int i=0;i<n;++i)if(i!=id&&pins[i]==p)return i;
#endif
  return -1;
 }
 bool transfer(Session& s,Frame& frame,bool write){
  auto deadline=Clock::now()+std::chrono::seconds(write?2:4);
  std::size_t offset=0;
  while(offset<frame.size()&&!stopping&&Clock::now()<deadline){
   std::size_t count=0;int rc=write?SSL_write_ex(s.ssl,frame.data()+offset,frame.size()-offset,&count):SSL_read_ex(s.ssl,frame.data()+offset,frame.size()-offset,&count);
   if(rc==1){if(!count)return false;offset+=count;}
   else if(!want(s,rc,deadline))return false;
  }return offset==frame.size();
 }
 std::unique_ptr<Session> connectPeer(int peer){
  auto s=std::make_unique<Session>(socket(AF_INET,SOCK_STREAM,0));
  if(s->socket.fd<0||!nonblocking(s->socket.fd))return {};
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
  s->ticket=gate.ticket();if(!valid(*s,peer))return {};
#endif
  tune(s->socket.fd);auto a=peer_address(peer);
  if(connect(s->socket.fd,reinterpret_cast<sockaddr*>(&a),sizeof a)!=0){
   if(errno!=EINPROGRESS||!wait(s->socket.fd,POLLOUT,Clock::now()+std::chrono::milliseconds(500)))return {};
   int error=0;socklen_t len=sizeof error;if(getsockopt(s->socket.fd,SOL_SOCKET,SO_ERROR,&error,&len)!=0||error)return {};
  }
  s->ssl=SSL_new(ctx);
  if(!s->ssl||SSL_set_fd(s->ssl,s->socket.fd)!=1)return {};
  if(!handshake(*s,false)||identify(*s)!=peer
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
     ||!valid(*s,peer)
#endif
     ){++rejected;return {};}
  return s;
 }
 void writer(int peer){
  auto& p=*peers[peer];std::unique_ptr<Session> s;
  while(!stopping){
   Queued queued{};
   {
    std::unique_lock<std::mutex> lock(p.mutex);
    p.cv.wait_for(lock,std::chrono::milliseconds(100),[&]{return stopping||!p.queue.empty();});
    if(stopping)break;if(p.queue.empty())continue;
    queued=p.queue.front();p.queue.pop_front();
   }
   try{
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
    if(s&&!valid(*s,peer))s.reset();
    if(!gate.valid(queued.ticket,id,peer)){++dropped;continue;}
    if(!s)s=connectPeer(peer);
    if(!s||s->ticket!=queued.ticket||!valid(*s,peer)||!transfer(*s,queued.frame,true)||!valid(*s,peer)){s.reset();++dropped;}
#else
    if(!s)s=connectPeer(peer);
    if(!s||!transfer(*s,queued,true)){s.reset();++dropped;}
#endif
   }catch(...){s.reset();++dropped;}
  }
 }
 void reader(int fd,std::shared_ptr<std::atomic<bool>> done){
  Session s(fd);s.ssl=SSL_new(ctx);
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
  s.ticket=gate.ticket();
#endif
  try{
   if(!s.ssl||SSL_set_fd(s.ssl,fd)!=1||!handshake(s,true)){++rejected;}
   else {
    int peer=identify(s);
    if(peer<0
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
       ||!valid(s,peer)
#endif
       )++rejected;
    else {
     Frame frame{};
     while(!stopping
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
           &&valid(s,peer)
#endif
           &&transfer(s,frame,false)){
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
      if(!valid(s,peer)){++rejected;break;}
#endif
      if(field(frame,1)!=peer||field(frame,2)!=id||field(frame,0)<1||field(frame,0)>6){++rejected;break;}
      std::lock_guard<std::mutex> lock(incomingMutex);
      if(incoming.size()>=QUEUE){++dropped;continue;}
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
      incoming.push_back({frame,s.ticket});
#else
      incoming.push_back(frame);
#endif
      ++accepted;
     }
    }
   }
  }catch(...){++rejected;}
  done->store(true);
 }
 void reap(){
  for(auto it=readers.begin();it!=readers.end();){
   if(it->done->load()){it->thread.join();it=readers.erase(it);}else ++it;
  }
 }
 void acceptLoop(){
  while(!stopping){
   reap();
   pollfd p{listener.fd,POLLIN,0};int rc=poll(&p,1,50);
   if(rc<=0||!(p.revents&POLLIN))continue;
   sockaddr_in a{};socklen_t size=sizeof a;Socket fd(accept(listener.fd,reinterpret_cast<sockaddr*>(&a),&size));
   if(fd.fd<0)continue;
   if(a.sin_family!=AF_INET||
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
      (!explicitEndpoints&&a.sin_addr.s_addr!=htonl(INADDR_LOOPBACK))||
#else
      a.sin_addr.s_addr!=htonl(INADDR_LOOPBACK)||
#endif
      readers.size()>=static_cast<std::size_t>(n*3)||!nonblocking(fd.fd)){++rejected;continue;}
   tune(fd.fd);auto done=std::make_shared<std::atomic<bool>>(false);
   try{
    readers.push_back(Reader{});readers.back().done=done;
    int acceptedFd=fd.fd;
    try{readers.back().thread=std::thread([this,acceptedFd,done]{reader(acceptedFd,done);});fd.release();}
    catch(...){readers.pop_back();throw;}
   }catch(...){++dropped;}
  }
 }
 void shutdown(){
  stopping=true;
  for(auto& p:peers)if(p)p->cv.notify_all();
  if(acceptor.joinable())acceptor.join();
  for(auto& p:peers)if(p&&p->thread.joinable())p->thread.join();
  for(auto& r:readers)if(r.thread.joinable())r.thread.join();
  if(ctx){SSL_CTX_free(ctx);ctx=nullptr;}
 }
public:
 NativeTlsTransport(int self,int count,int base,const std::string& ca,const std::string& cert,const std::string& key,const std::string& directory
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
 ,bool allowReplacement=false
#endif
 ):id(self),n(count),port(base){
  try{
   for(int i=0;i<n;++i){
    const auto path=directory+"/node"+std::to_string(i)+".pem";
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
    Pin keyPin{};auto pin=readPin(path,keyPin);
    for(const auto& old:keyPins)if(old==keyPin)throw std::runtime_error("Duplicate peer certificate public key");
    keyPins.push_back(keyPin);
#else
    auto pin=readPin(path);
#endif
    for(const auto& old:pins)if(old==pin)throw std::runtime_error("Duplicate peer certificate pin");
    pins.push_back(pin);
   }
   ctx=SSL_CTX_new(TLS_method());
   if(!ctx||SSL_CTX_set_min_proto_version(ctx,TLS1_3_VERSION)!=1||SSL_CTX_set_max_proto_version(ctx,TLS1_3_VERSION)!=1||
      SSL_CTX_load_verify_locations(ctx,ca.c_str(),nullptr)!=1||
      SSL_CTX_use_certificate_chain_file(ctx,cert.c_str())!=1||
      SSL_CTX_use_PrivateKey_file(ctx,key.c_str(),SSL_FILETYPE_PEM)!=1||
      SSL_CTX_check_private_key(ctx)!=1)throw std::runtime_error("TLS configuration or local certificate pin mismatch");
#if !defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
   if(digest(SSL_CTX_get0_certificate(ctx))!=pins[id])throw std::runtime_error("TLS configuration or local certificate pin mismatch");
#else
   localPin=digest(SSL_CTX_get0_certificate(ctx));localKey=keyDigest(SSL_CTX_get0_certificate(ctx));
   if(!allowReplacement&&(localPin!=pins[id]||localKey!=keyPins[id]))throw std::runtime_error("TLS configuration or local certificate pin mismatch");
   activePins=pins;activeKeys=keyPins;
#endif
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
   const char* configured=std::getenv("RAFTDB_CLUSTER_ID");std::string cluster=configured?configured:"";
   if(cluster.size()!=64||cluster.find_first_not_of("0123456789abcdef")!=std::string::npos||cluster.find_first_not_of('0')==std::string::npos)throw std::runtime_error("Invalid TLS cluster ID");
   configure_endpoints();
   const char* rotation=std::getenv("RAFTDB_ROTATION_EXPERIMENT");
   if(rotation&&std::string(rotation)!="1")throw std::runtime_error("Invalid rotation experiment mode");
   clusterProtocol=std::string(rotation?"raftdb/2/":"raftdb/1/")+cluster;
   alpnWire.push_back(static_cast<unsigned char>(clusterProtocol.size()));
   alpnWire.insert(alpnWire.end(),clusterProtocol.begin(),clusterProtocol.end());
   if(SSL_CTX_set_alpn_protos(ctx,alpnWire.data(),static_cast<unsigned>(alpnWire.size()))!=0)throw std::runtime_error("TLS cluster ALPN setup failed");
   SSL_CTX_set_alpn_select_cb(ctx,select_cluster,this);
#endif
   SSL_CTX_set_verify(ctx,SSL_VERIFY_PEER|SSL_VERIFY_FAIL_IF_NO_PEER_CERT,nullptr);
   SSL_CTX_set_session_cache_mode(ctx,SSL_SESS_CACHE_OFF);SSL_CTX_set_num_tickets(ctx,0);
   SSL_CTX_set_options(ctx,SSL_OP_NO_RENEGOTIATION);
   listener.fd=socket(AF_INET,SOCK_STREAM,0);int yes=1;
   if(listener.fd<0||setsockopt(listener.fd,SOL_SOCKET,SO_REUSEADDR,&yes,sizeof yes)!=0||!nonblocking(listener.fd))throw std::runtime_error("TLS listener setup failed");
   auto a=peer_address(id);
   if(bind(listener.fd,reinterpret_cast<sockaddr*>(&a),sizeof a)!=0||listen(listener.fd,n*3)!=0)throw std::runtime_error("TLS peer bind failed");
   peers.resize(n);for(int i=0;i<n;++i)if(i!=id)peers[i]=std::make_unique<Peer>();
   for(int i=0;i<n;++i)if(i!=id)peers[i]->thread=std::thread([this,i]{writer(i);});
   acceptor=std::thread([this]{acceptLoop();});
  }catch(...){shutdown();throw;}
 }
 ~NativeTlsTransport(){shutdown();}
 NativeTlsTransport(const NativeTlsTransport&)=delete;NativeTlsTransport& operator=(const NativeTlsTransport&)=delete;
 std::string manifest()const{
  static const char* hex="0123456789abcdef";std::string value="tls13:";
  for(const auto& pin:pins){for(auto b:pin){value+=hex[b>>4];value+=hex[b&15];}value+=':';}
  return value;
 }
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
 // Trusted publisher supplies exactly one active certificate/key pair per
 // enabled slot. The original manifest remains immutable for genesis.
 // A local certificate mismatch closes both directions of the local gate.
 // The host currently uses only publish_policy; replacement publication
 // must not be exposed until the replicated rotation protocol is ready.
 void publish_credentials(unsigned mask,const std::vector<Pin>& certificates,const std::vector<Pin>& keys){
  if(mask>=128||certificates.size()!=pins.size()||keys.size()!=pins.size()||(mask&~((1u<<n)-1)))throw std::runtime_error("Invalid TLS credential policy");
  for(int i=0;i<n;++i)if(mask&(1u<<i)){
   if(certificates[i]==Pin{}||keys[i]==Pin{})throw std::runtime_error("Missing active credential");
   for(int j=0;j<i;++j)if((mask&(1u<<j))&&(certificates[i]==certificates[j]||keys[i]==keys[j]))throw std::runtime_error("Duplicate active credential");
  }
  std::lock_guard<std::mutex> lock(credentialMutex);
  bool changed=activePins!=certificates||activeKeys!=keys;
  if(localPin!=certificates[id]||localKey!=keys[id])mask=0;
  // Copy into temporaries before publishing so allocation failures never
  // leave a partially changed pin/key map visible to a reader.
  auto nextPins=certificates,nextKeys=keys;
  gate.publish(mask,changed);
  activePins.swap(nextPins);activeKeys.swap(nextKeys);
 }
 void publish_policy(unsigned mask){publish_credentials(mask,pins,keyPins);}
 const Pin& local_certificate()const{return localPin;}
 const Pin& local_public_key()const{return localKey;}
 std::string key_manifest()const{
  static const char* hex="0123456789abcdef";std::string value="tls13:";
  for(const auto& pin:keyPins){for(auto b:pin){value+=hex[b>>4];value+=hex[b&15];}value+=':';}
  return value;
 }
#endif
 void send(const void* bytes,int len,int peer){
  if(len!=552||peer<0||peer>=n||peer==id)throw std::runtime_error("Invalid TLS frame");
  Frame f{};std::memcpy(f.data(),bytes,f.size());auto& p=*peers[peer];
  {std::lock_guard<std::mutex> lock(p.mutex);if(p.queue.size()>=OUT_QUEUE){++dropped;return;}
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
   auto ticket=gate.ticket();if(!gate.valid(ticket,id,peer)){++dropped;return;}
   p.queue.push_back({f,ticket});
#else
   p.queue.push_back(f);
#endif
  }p.cv.notify_one();
 }
 bool receive(Frame& frame){
  std::lock_guard<std::mutex> lock(incomingMutex);
  while(!incoming.empty()){
   auto queued=incoming.front();incoming.pop_front();
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
   if(!gate.valid(queued.ticket,id,field(queued.frame,1))){++dropped;continue;}
   frame=queued.frame;
#else
   frame=queued;
#endif
   return true;
  }
  return false;
 }
 unsigned long long received()const{return accepted.load();}
 unsigned long long denied()const{return rejected.load();}
 unsigned long long lost()const{return dropped.load();}
};
