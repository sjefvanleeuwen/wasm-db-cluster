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
 for(int i=0;i<7;++i){if(i)endpoints+=",";endpoints+="127.0.0."+std::to_string(i+1)+":"+std::to_string(port);}
 assert(setenv("RAFTDB_PEER_ENDPOINTS",endpoints.c_str(),1)==0);
 auto make=[&](int i,char cluster){
  assert(setenv("RAFTDB_CLUSTER_ID",std::string(64,cluster).c_str(),1)==0);
  auto prefix=dir+"/node"+std::to_string(i);
  return std::make_unique<NativeTlsTransport>(i,7,port,dir+"/ca.pem",prefix+".pem",prefix+".key",dir);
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
 std::cout<<"PASS: cluster-bound mTLS, explicit endpoints and stale queue rejection\n";
}
