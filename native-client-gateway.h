#pragma once
// Loopback HTTPS candidate. Only the consensus thread touches SQLite/Raft.
// One bounded HTTP session per node; no raw operator forwarding or SQL endpoint.
#include <openssl/evp.h>
#include <openssl/rsa.h>
#include <ctime>
#include <cctype>
#include <cstdint>
#include <map>
#include <set>
#include <sstream>
#include <charconv>
#include <nlohmann/json.hpp>
#include "native-ontology-read-cursors.h"
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
#include "native-identity-dashboard.h"
#endif
class NativeClientGateway {
public:
 using J=nlohmann::json;using Clock=std::chrono::steady_clock;
 struct Request{std::string actor,token;J body;Clock::time_point deadline;std::mutex mutex;std::condition_variable cv;bool done=false;int status=503;J response={{"error","Unavailable"}};};
private:
 static J gateway_parse(const std::string& raw){
  if(raw.size()>65536)throw std::runtime_error("JSON input limit");
  std::vector<std::set<std::string>> stack;
  return J::parse(raw,[&](int depth,J::parse_event_t event,J& parsed){
   if(depth>40)throw std::runtime_error("JSON depth limit");
   if(event==J::parse_event_t::object_start)stack.emplace_back();
   if(event==J::parse_event_t::key&&(stack.empty()||!stack.back().insert(parsed.get<std::string>()).second))throw std::runtime_error("Duplicate JSON key");
   if(event==J::parse_event_t::object_end)stack.pop_back();return true;
  });
 }
 static std::string gateway_subject(const J& v){
  if(!v.is_string())throw std::runtime_error("Invalid subject");auto s=v.get<std::string>();
  auto alnum=[](char c){return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9');};
  if(s.empty()||s.size()>48||!alnum(s[0]))throw std::runtime_error("Invalid subject");for(char c:s)if(!alnum(c)&&c!='_'&&c!='-')throw std::runtime_error("Invalid subject");return s;
 }
 SSL_CTX* ctx=nullptr;EVP_PKEY* key=nullptr;int listener=-1;std::thread worker;std::atomic<bool> stop{false};
 std::mutex mutex;std::shared_ptr<Request> queued;std::string issuer,audience,kid;
 OntologyReadCursors ontology_cursors;
 static std::string decode(const std::string& s){
  if(s.empty()||s.size()%4==1)throw std::runtime_error("Invalid token encoding");
  const std::string chars="ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  std::string out;unsigned bits=0;int n=0;
  for(char c:s){auto k=chars.find(c);if(k==std::string::npos)throw std::runtime_error("Invalid token encoding");bits=(bits<<6)|unsigned(k);n+=6;if(n>=8){n-=8;out.push_back(char((bits>>n)&255));}}
  if(n&&(bits&((1u<<n)-1)))throw std::runtime_error("Noncanonical token encoding");return out;
 }
 static bool waitfd(int fd,short events,Clock::time_point deadline){
  while(Clock::now()<deadline){pollfd p{fd,events,0};int n=poll(&p,1,50);if(n>0)return bool(p.revents&events);if(n<0&&errno!=EINTR)return false;}return false;
 }
 static bool sslwait(SSL* s,int rc,int fd,Clock::time_point deadline){int e=SSL_get_error(s,rc);return e==SSL_ERROR_WANT_READ?waitfd(fd,POLLIN,deadline):e==SSL_ERROR_WANT_WRITE?waitfd(fd,POLLOUT,deadline):false;}
 static void send_http(SSL* s,int fd,int status,const char* contentType,const std::string& body,const char* extra=""){
  std::string message="HTTP/1.1 "+std::to_string(status)+(status==200?" OK":status==202?" Accepted":" Error")+
   "\r\nContent-Type: "+contentType+"\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n"+extra+
   "Connection: close\r\nContent-Length: "+std::to_string(body.size())+"\r\n\r\n"+body;
  auto deadline=Clock::now()+std::chrono::seconds(2);
  for(size_t offset=0;offset<message.size()&&Clock::now()<deadline;){int rc=SSL_write(s,message.data()+offset,int(message.size()-offset));if(rc>0)offset+=rc;else if(!sslwait(s,rc,fd,deadline))break;}
  // Signal the end of the response before closing the TCP socket.
  for(;;){int rc=SSL_shutdown(s);if(rc>=0||!sslwait(s,rc,fd,deadline))break;}
 }
 static void send_response(SSL* s,int fd,int status,const J& response){
  auto body=response.dump();if(body.size()>4*1024*1024){status=413;body="{\"error\":\"Response limit\"}";}
  send_http(s,fd,status,"application/json",body);
 }
 void serve(int fd){
  struct Close{int fd;~Close(){::close(fd);}}close{fd};
  std::unique_ptr<SSL,decltype(&SSL_free)> s(SSL_new(ctx),&SSL_free);if(!s)return;
  SSL_set_fd(s.get(),fd);SSL_set_accept_state(s.get());
  auto deadline=Clock::now()+std::chrono::seconds(3);
  for(;;){int rc=SSL_accept(s.get());if(rc==1)break;if(!sslwait(s.get(),rc,fd,deadline))return;}
  std::string bytes;
  auto more=[&](size_t limit){char b[4096];while(Clock::now()<deadline&&!stop){int rc=SSL_read(s.get(),b,sizeof b);if(rc>0){bytes.append(b,rc);return bytes.size()<=limit;}if(!sslwait(s.get(),rc,fd,deadline))return false;}return false;};
  size_t end;
  while((end=bytes.find("\r\n\r\n"))==std::string::npos)if(!more(16384))return;
  try{
   if(end>12288)throw std::runtime_error("Header limit");
   std::istringstream input(bytes.substr(0,end));std::string line;std::getline(input,line);
   const bool execute=line=="POST /v1/execute HTTP/1.1\r";
   bool membership=false,html=false,script=false;
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
   membership=line=="GET /v1/membership HTTP/1.1\r";
   html=line=="GET /identity HTTP/1.1\r";
   script=line=="GET /identity.js HTTP/1.1\r";
#endif
   if(!execute&&!membership&&!html&&!script)throw std::runtime_error("Unsupported endpoint");
   std::map<std::string,std::string> headers;
   while(std::getline(input,line)){if(!line.empty()&&line.back()=='\r')line.pop_back();auto pos=line.find(':');if(pos==std::string::npos||!pos)throw std::runtime_error("Invalid header");auto name=line.substr(0,pos);for(char& c:name)c=char(std::tolower(static_cast<unsigned char>(c)));auto value=line.substr(pos+1);auto first=value.find_first_not_of(" \t");if(first==std::string::npos)throw std::runtime_error("Empty header");if(!headers.emplace(name,value.substr(first)).second)throw std::runtime_error("Duplicate header");}
   if(headers.count("transfer-encoding")||(execute&&!headers.count("content-length")))throw std::runtime_error("Invalid framing");
   size_t len=0;
   if(auto found=headers.find("content-length");found!=headers.end()){
    auto& length=found->second;auto parsed=std::from_chars(length.data(),length.data()+length.size(),len);
    if(parsed.ec!=std::errc()||parsed.ptr!=length.data()+length.size()||len>65536||(!execute&&len))
     throw std::runtime_error("Body limit");
   }
   while(bytes.size()<end+4+len)if(!more(end+4+len))return;
   if(bytes.size()!=end+4+len)throw std::runtime_error("Invalid body framing");
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
   if(html||script){
    constexpr char policy[]="Content-Security-Policy: default-src 'none'; script-src 'self'; style-src 'unsafe-inline'; "
     "connect-src 'self'; frame-ancestors 'none'; base-uri 'none'; form-action 'none'\r\nReferrer-Policy: no-referrer\r\n";
    send_http(s.get(),fd,200,html?"text/html; charset=utf-8":"text/javascript; charset=utf-8",
              html?raftdb_identity_dashboard::html:raftdb_identity_dashboard::script,policy);
    return;
   }
#endif
   auto a=headers.find("authorization");if(a==headers.end()||a->second.rfind("Bearer ",0)!=0){send_response(s.get(),fd,401,{{"error","Unauthorized"}});return;}
   std::string token=a->second.substr(7),actor;try{actor=verify(token);}catch(...){send_response(s.get(),fd,401,{{"error","Unauthorized"}});return;}
   auto body=membership?J{{"op","membershipStatus"}}:gateway_parse(bytes.substr(end+4));
   if(!body.is_object())throw std::runtime_error("Invalid request");
   const bool ontology_read=body.value("op",std::string())=="ontologyEntityRead";
   const auto selection=ontology_read?ontology_cursors.prepare(body,actor):std::string();
   auto q=std::make_shared<Request>();q->actor=actor;q->token=token;q->body=std::move(body);q->deadline=Clock::now()+std::chrono::seconds(4);
   {std::lock_guard<std::mutex> g(mutex);queued=q;}
   std::unique_lock<std::mutex> g(q->mutex);q->cv.wait_until(g,q->deadline,[&]{return q->done||stop;});
   auto status=q->done?q->status:503;auto result=q->done?q->response:J{{"error","Quorum unavailable; retry with same idempotency key"}};g.unlock();
   if(ontology_read&&status==200)ontology_cursors.publish(actor,selection,result);
   send_response(s.get(),fd,status,result);
  }catch(...){send_response(s.get(),fd,400,{{"error","Invalid request"}});}
 }
 void loop(){while(!stop){pollfd p{listener,POLLIN,0};if(poll(&p,1,50)<=0)continue;int fd=accept(listener,nullptr,nullptr);if(fd<0)continue;int flags=fcntl(fd,F_GETFL,0);if(flags<0||fcntl(fd,F_SETFL,flags|O_NONBLOCK)<0){::close(fd);continue;}try{serve(fd);}catch(...){}}}
public:
 NativeClientGateway(int port,const char* cert,const char* privateKey,const char* publicKey,const char* iss,const char* aud,const char* k):issuer(iss),audience(aud),kid(k){
  try{
   if(issuer.empty()||audience.empty()||kid.empty())throw std::runtime_error("JWT configuration required");
   std::unique_ptr<FILE,decltype(&fclose)> f(fopen(publicKey,"rb"),&fclose);if(!f)throw std::runtime_error("Missing JWT public key");key=PEM_read_PUBKEY(f.get(),nullptr,nullptr,nullptr);if(!key||EVP_PKEY_base_id(key)!=EVP_PKEY_RSA||EVP_PKEY_bits(key)<2048)throw std::runtime_error("RSA verification key required");
   ctx=SSL_CTX_new(TLS_server_method());if(!ctx||SSL_CTX_set_min_proto_version(ctx,TLS1_3_VERSION)!=1||SSL_CTX_use_certificate_chain_file(ctx,cert)!=1||SSL_CTX_use_PrivateKey_file(ctx,privateKey,SSL_FILETYPE_PEM)!=1||SSL_CTX_check_private_key(ctx)!=1)throw std::runtime_error("Invalid HTTPS TLS credentials");
   listener=socket(AF_INET,SOCK_STREAM,0);if(listener<0)throw std::runtime_error("HTTPS socket failed");int yes=1;setsockopt(listener,SOL_SOCKET,SO_REUSEADDR,&yes,sizeof yes);sockaddr_in a{};a.sin_family=AF_INET;a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);a.sin_port=htons(port);if(bind(listener,reinterpret_cast<sockaddr*>(&a),sizeof a)||listen(listener,8))throw std::runtime_error("HTTPS bind failed");worker=std::thread([this]{loop();});
  }catch(...){if(listener>=0)::close(listener);if(ctx)SSL_CTX_free(ctx);if(key)EVP_PKEY_free(key);throw;}
 }
 ~NativeClientGateway(){stop=true;if(worker.joinable())worker.join();if(listener>=0)::close(listener);SSL_CTX_free(ctx);EVP_PKEY_free(key);}
 std::string verify(const std::string& token)const{
  if(token.size()>8192)throw std::runtime_error("JWT size");
  auto a=token.find('.'),b=a==std::string::npos?a:token.find('.',a+1);if(a==std::string::npos||b==std::string::npos||token.find('.',b+1)!=std::string::npos)throw std::runtime_error("JWT shape");
  auto h=gateway_parse(decode(token.substr(0,a)));auto p=gateway_parse(decode(token.substr(a+1,b-a-1)));auto sig=decode(token.substr(b+1));
  if(!h.is_object()||!p.is_object()||h.value("alg","")!="RS256"||h.value("kid","")!=kid||(h.contains("typ")&&h.at("typ")!="JWT")||h.contains("crit")||h.contains("jku")||h.contains("jwk")||h.contains("x5u")||h.contains("x5c"))throw std::runtime_error("JWT header");
  std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> m(EVP_MD_CTX_new(),&EVP_MD_CTX_free);EVP_PKEY_CTX* pk=nullptr;
  if(!m||EVP_DigestVerifyInit(m.get(),&pk,EVP_sha256(),nullptr,key)!=1||EVP_PKEY_CTX_set_rsa_padding(pk,RSA_PKCS1_PADDING)!=1||EVP_DigestVerify(m.get(),reinterpret_cast<const unsigned char*>(sig.data()),sig.size(),reinterpret_cast<const unsigned char*>(token.data()),b)!=1)throw std::runtime_error("JWT signature");
  if(p.value("iss","")!=issuer)throw std::runtime_error("JWT issuer");auto aud=p.at("aud");bool ok=aud==audience;if(aud.is_array()){ok=false;for(auto& x:aud)if(x==audience)ok=true;}if(!ok)throw std::runtime_error("JWT audience");
  auto now=std::time(nullptr);auto time=[&](const char* n){auto v=p.at(n);if(!v.is_number_integer())throw std::runtime_error("JWT time");return v.get<std::int64_t>();};
  if(time("exp")<=now||(p.contains("nbf")&&time("nbf")>now)||(p.contains("iat")&&time("iat")>now))throw std::runtime_error("JWT expired or premature");
  return gateway_subject(p.at("sub"));
 }
 std::shared_ptr<Request> take(){std::lock_guard<std::mutex> g(mutex);auto q=queued;queued.reset();return q;}
 static void finish(const std::shared_ptr<Request>& q,int code,J result){std::lock_guard<std::mutex> g(q->mutex);q->status=code;q->response=std::move(result);q->done=true;q->cv.notify_one();}
};
