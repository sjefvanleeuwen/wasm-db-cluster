#include "identity-peer-discovery.h"
#include <cassert>
#include <functional>
using namespace raft_identity;
static void rejects(const std::function<void()>& f){
 bool bad=false;try{f();}catch(const std::exception&){bad=true;}assert(bad);
}
int main(){
 auto numeric=PeerEndpoint::parse("127.0.0.2:4000");
 assert(numeric.numeric&&ntohs(numeric.next().sin_port)==4000);
 auto dns=PeerEndpoint::parse("LOCALHOST:4001");
 assert(!dns.numeric&&dns.host=="localhost");
 assert((ntohl(dns.next().sin_addr.s_addr)>>24)==127);
 dns.refresh=PeerEndpoint::Clock::time_point{};
 assert((ntohl(dns.next().sin_addr.s_addr)>>24)==127);
 auto list=parse_peer_endpoints("localhost:4001,127.0.0.2:4001,peer-3.example:4002",3);
 assert(list.size()==3&&!list[2].numeric);
 for(const auto* input:{"0.0.0.0:4000","224.0.0.1:4000","127.1:4000","x..y:4000","x..:4000","-x:4000","x-:4000","x:0","x:65536","x:80","x:1:2","x_:4000","x/:4000","http://x:4000"})rejects([&]{PeerEndpoint::parse(input);});
 rejects([&]{parse_peer_endpoints("LOCALHOST:4001,localhost:4001,x:4000",3);});
 rejects([&]{parse_peer_endpoints("x:4001,y:4001",3);});
 rejects([&]{parse_peer_endpoints("x:4001,y:4001,z:4001,",3);});
}
