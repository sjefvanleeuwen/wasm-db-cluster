// Real TLS transport test: cluster binding, policy changes, queued frames and
// explicitly configured endpoints. Run with independently generated CA/pins.
#define RAFTDB_IDENTITY_LOG_EXPERIMENT
#include "native-tls-transport.h"
#include <cassert>
#include <functional>
#include <csignal>
#include <iostream>
static bool until(const std::function<bool()>& fn){
 for(int i=0;i<200;++i){if(fn())return true;std::this_thread::sleep_for(std::chrono::milliseconds(20));}return false;
}
int main(int argc,char** argv){
 assert(argc==3);std::signal(SIGPIPE,SIG_IGN);
 std::string dir=argv[1];int port=std::stoi(argv[2]);
 std::string endpoints;
 for(int i=0;i<7;++i){
  if(i)endpoints+=",";
  // Slot 0 uses DNS; slot 4 deliberately routes to slot 0's address.
  // Correct certificate identity must still be checked for slot 4.
  auto host=i==0?std::string("localhost"):i==4?std::string("127.0.0.1"):"127.0.0."+std::to_string(i+1);
  endpoints+=host+":"+std::to_string(port);
 }
 assert(setenv("RAFTDB_PEER_ENDPOINTS",endpoints.c_str(),1)==0);
 auto make=[&](int i,char cluster,bool replacement=false){
  assert(setenv("RAFTDB_CLUSTER_ID",std::string(64,cluster).c_str(),1)==0);
  auto bind="127.0.0."+std::to_string(i+1)+":"+std::to_string(port);
  assert(setenv("RAFTDB_PEER_BIND",bind.c_str(),1)==0);
  auto prefix=dir+(replacement?"/transport-candidate":"/node"+std::to_string(i));
  return std::make_unique<NativeTlsTransport>(i,7,port,dir+"/ca.pem",prefix+".pem",prefix+".key",dir,replacement);
 };
 auto a=make(0,'1'),b=make(1,'1'),foreign=make(2,'2');
 auto frame=[](int from,int to){
  NativeTlsTransport::Frame f{};int header[]={3,from,to,1};
  std::memcpy(f.data(),header,sizeof header);return f;
 };
 auto ab=frame(0,1),ac=frame(0,2);
 a->send(ab.data(),ab.size(),1);
 assert(a->lost()==1); // No policy published yet.
 a->publish_policy(127);b->publish_policy(127);foreign->publish_policy(127);
 NativeTlsTransport::Frame received{};
 assert(until([&]{a->send(ab.data(),ab.size(),1);return b->receive(received);}));
 assert(received==ab);
 // Same CA and pinned certs, but distinct cluster ALPN must not interoperate.
 auto rejected=a->denied();
 assert(until([&]{a->send(ac.data(),ac.size(),2);return a->denied()>rejected;}));
 assert(!foreign->receive(received));
 // DNS/numeric alias points at a valid peer with the wrong slot identity.
 auto wrong=frame(1,4);auto wrongRejected=b->denied();
 assert(until([&]{b->send(wrong.data(),wrong.size(),4);return b->denied()>wrongRejected;}));
 assert(!a->receive(received));
 // A queued frame is not authorized solely because it was received earlier.
 auto count=b->received();
 assert(until([&]{a->send(ab.data(),ab.size(),1);return b->received()>count;}));
 b->publish_policy(125); // Deny local slot 1, all existing tickets invalidated.
 assert(!b->receive(received));
 auto lost=b->lost();auto ba=frame(1,0);b->send(ba.data(),ba.size(),0);assert(b->lost()>lost);
 a->publish_policy(125);lost=a->lost();a->send(ab.data(),ab.size(),1);assert(a->lost()>lost);
 // Re-enable only as a unit test of generation invalidation, not a lifecycle API.
 b->publish_policy(127);a->publish_policy(127);
 while(b->receive(received)){} // drain any legitimate fresh generation frames
 assert(until([&]{a->send(ab.data(),ab.size(),1);return b->receive(received);}));
 // Exercise a replacement policy independently of the live Raft API.
 // One active credential per slot, never a dual-voting overlap.
 using Pin=NativeTlsTransport::Pin;
 auto fingerprint=[&](const std::string& path,bool key){
  std::unique_ptr<FILE,decltype(&fclose)> f(fopen(path.c_str(),"rb"),&fclose);assert(f);
  std::unique_ptr<X509,decltype(&X509_free)> x(PEM_read_X509(f.get(),nullptr,nullptr,nullptr),&X509_free);assert(x);
  Pin p{};unsigned len=0;
  assert((key?X509_pubkey_digest(x.get(),EVP_sha256(),p.data(),&len):X509_digest(x.get(),EVP_sha256(),p.data(),&len))==1&&len==32);
  return p;
 };
 std::vector<Pin> certs,keys;
 for(int i=0;i<7;++i){
  auto path=dir+"/node"+std::to_string(i)+".pem";
  certs.push_back(fingerprint(path,false));keys.push_back(fingerprint(path,true));
 }
 certs[1]=fingerprint(dir+"/transport-candidate.pem",false);keys[1]=fingerprint(dir+"/transport-candidate.pem",true);
 auto duplicates=keys;duplicates[1]=duplicates[0];
 bool invalid=false;try{a->publish_credentials(127,certs,duplicates);}catch(const std::exception&){invalid=true;}
 assert(invalid);
 auto incoming=a->received();
 assert(until([&]{b->send(ba.data(),ba.size(),0);return a->received()>incoming;}));
 a->publish_credentials(127,certs,keys);
 assert(!a->receive(received)); // mask unchanged, old queue invalidated
 auto rejects=a->denied();
 assert(until([&]{a->send(ab.data(),ab.size(),1);return a->denied()>rejects;}));
 b->publish_credentials(127,certs,keys);
 lost=b->lost();b->send(ba.data(),ba.size(),0);assert(b->lost()>lost); // old local key denied
 b.reset();
 auto replacement=make(1,'1',true);
 replacement->publish_policy(127);lost=replacement->lost();
 replacement->send(ba.data(),ba.size(),0);assert(replacement->lost()>lost);
 replacement->publish_credentials(127,certs,keys);
 assert(until([&]{a->send(ab.data(),ab.size(),1);return replacement->receive(received);}));
 assert(received==ab);
 assert(until([&]{replacement->send(ba.data(),ba.size(),0);return a->receive(received);}));
 assert(received==ba);
 std::cout<<"PASS: cluster-bound mTLS, explicit endpoints, stale queue rejection and exclusive replacement pin policy\n";
}
