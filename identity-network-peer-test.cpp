// Cross-network-namespace integration: DNS routes two independent processes
// to their non-loopback interfaces while mTLS authenticates the fixed slots.
#define RAFTDB_IDENTITY_LOG_EXPERIMENT
#include "native-tls-transport.h"
#include <cassert>
#include <csignal>
#include <iostream>
static NativeTlsTransport::Frame frame(int from,int to,int marker){
 NativeTlsTransport::Frame f{};int header[]={3,from,to,1,marker};
 std::memcpy(f.data(),header,sizeof header);return f;
}
static int marker(const NativeTlsTransport::Frame& f){
 int v;std::memcpy(&v,f.data()+4*sizeof(int),sizeof v);return v;
}
int main(int argc,char** argv){
 if(argc!=4)return 2;
 std::signal(SIGPIPE,SIG_IGN);int id=std::stoi(argv[1]),port=std::stoi(argv[3]);
 if(id!=0&&id!=1)return 2;
 std::string dir=argv[2],prefix=dir+"/node"+std::to_string(id);
 NativeTlsTransport tls(id,7,port,dir+"/ca.pem",prefix+".pem",prefix+".key",dir);
 tls.publish_policy(127);
 using Clock=std::chrono::steady_clock;
 auto deadline=Clock::now()+std::chrono::seconds(20);
 bool hello=false,ack=false,done=false;
 while(Clock::now()<deadline){
  NativeTlsTransport::Frame incoming{};
  while(tls.receive(incoming)){
   if(id==1&&marker(incoming)==101)hello=true;
   else if(id==0&&marker(incoming)==202)ack=true;
   else if(id==1&&marker(incoming)==303)done=true;
   else if(id==0&&marker(incoming)==404)done=true;
  }
  if(id==0){
   auto outgoing=frame(0,1,ack?303:101);
   tls.send(outgoing.data(),outgoing.size(),1);
   if(done){std::cout<<"PASS: namespace 0 DNS/mTLS round trip\n";return 0;}
  }else if(hello){
   auto outgoing=frame(1,0,done?404:202);
   tls.send(outgoing.data(),outgoing.size(),0);
   if(done){
    // Give the worker repeated opportunities to send the final ack.
    for(int i=0;i<10;++i){std::this_thread::sleep_for(std::chrono::milliseconds(100));tls.send(outgoing.data(),outgoing.size(),0);}
    std::cout<<"PASS: namespace 1 DNS/mTLS round trip\n";return 0;
   }
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
 }
 std::cerr<<"Network namespace exchange timed out: accepted="<<tls.received()<<" rejected="<<tls.denied()<<" dropped="<<tls.lost()<<"\n";
 return 1;
}
