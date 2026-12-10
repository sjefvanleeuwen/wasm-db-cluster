#pragma once
// Host-side IPv4 DNS discovery; only writer threads resolve remote names.
// DNS is untrusted routing information, never a credential or membership.
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <algorithm>
#include <cctype>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>
namespace raft_identity {
inline bool unicast_ipv4(in_addr a){
 auto first=ntohl(a.s_addr)>>24;
 return first!=0&&first<224;
}
struct PeerEndpoint {
 using Clock=std::chrono::steady_clock;
 std::string host;
 unsigned port=0;
 bool numeric=false;
 std::vector<sockaddr_in> cached;
 Clock::time_point refresh{};
 std::size_t cursor=0;
 static PeerEndpoint parse(const std::string& value){
  auto colon=value.find(':');
  if(colon==std::string::npos||colon!=value.rfind(':'))throw std::runtime_error("Expected host:port peer endpoint");
  PeerEndpoint e;e.host=value.substr(0,colon);auto p=value.substr(colon+1);
  if(e.host.empty()||e.host.size()>253||p.empty()||p.size()>5||p.find_first_not_of("0123456789")!=std::string::npos)throw std::runtime_error("Invalid peer endpoint");
  e.port=static_cast<unsigned>(std::stoul(p));if(e.port<1024||e.port>65535)throw std::runtime_error("Invalid peer port");
  in_addr ip{};
  if(inet_pton(AF_INET,e.host.c_str(),&ip)==1){
   if(!unicast_ipv4(ip))throw std::runtime_error("Invalid unicast peer address");
   e.numeric=true;sockaddr_in a{};a.sin_family=AF_INET;a.sin_port=htons(e.port);a.sin_addr=ip;e.cached.push_back(a);return e;
  }
  if(e.host.find_first_not_of("0123456789.")==std::string::npos)throw std::runtime_error("Invalid IPv4 peer address");
  for(char& c:e.host){
   if(c>='A'&&c<='Z')c=static_cast<char>(c-'A'+'a');
   if(!((c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='-'||c=='.'))throw std::runtime_error("Invalid DNS peer name");
  }
  if(e.host.back()=='.')e.host.pop_back();
  std::size_t start=0;
  while(start<e.host.size()){
   auto end=e.host.find('.',start);auto label=e.host.substr(start,end==std::string::npos?end:end-start);
   if(label.empty()||label.size()>63||label.front()=='-'||label.back()=='-')throw std::runtime_error("Invalid DNS peer label");
   if(end==std::string::npos)break;
   start=end+1;if(start==e.host.size())throw std::runtime_error("Empty DNS peer label");
  }
  if(e.host.empty())throw std::runtime_error("Invalid DNS peer name");
  return e;
 }
 // Bounded positive and negative cache; no stale results after failed refresh.
 // libc resolver latency depends on the system resolver configuration.
 sockaddr_in next(){
  if(!numeric&&Clock::now()>=refresh){
   cached.clear();cursor=0;
   addrinfo hints{};hints.ai_family=AF_INET;hints.ai_socktype=SOCK_STREAM;hints.ai_protocol=IPPROTO_TCP;hints.ai_flags=AI_NUMERICSERV;
   addrinfo* raw=nullptr;auto service=std::to_string(port);
   int rc=getaddrinfo(host.c_str(),service.c_str(),&hints,&raw);
   std::unique_ptr<addrinfo,decltype(&freeaddrinfo)> results(raw,freeaddrinfo);
   if(rc==0)for(auto p=raw;p&&cached.size()<8;p=p->ai_next){
    if(p->ai_family!=AF_INET||p->ai_addrlen!=sizeof(sockaddr_in)||!p->ai_addr)continue;
    auto a=*reinterpret_cast<const sockaddr_in*>(p->ai_addr);
    if(!unicast_ipv4(a.sin_addr))continue;
    bool duplicate=false;for(auto old:cached)if(old.sin_addr.s_addr==a.sin_addr.s_addr)duplicate=true;
    if(!duplicate)cached.push_back(a);
   }
   refresh=Clock::now()+std::chrono::seconds(cached.empty()?2:5);
  }
  if(cached.empty())throw std::runtime_error("Peer DNS resolution unavailable");
  auto a=cached[cursor%cached.size()];cursor=(cursor+1)%cached.size();return a;
 }
};
inline std::vector<PeerEndpoint> parse_peer_endpoints(const std::string& raw,int count){
 if(raw.empty()||raw.size()>2048||count<3||count>7)throw std::runtime_error("Invalid peer endpoints");
 std::vector<PeerEndpoint> out;std::size_t start=0;
 while(start<raw.size()){
  auto end=raw.find(',',start);auto e=PeerEndpoint::parse(raw.substr(start,end==std::string::npos?end:end-start));
  for(const auto& old:out)if(old.host==e.host&&old.port==e.port)throw std::runtime_error("Duplicate peer endpoint");
  out.push_back(std::move(e));if(out.size()>static_cast<std::size_t>(count))throw std::runtime_error("Too many peer endpoints");
  if(end==std::string::npos)break;
  start=end+1;if(start==raw.size())throw std::runtime_error("Empty peer endpoint");
 }
 if(out.size()!=static_cast<std::size_t>(count))throw std::runtime_error("Expected one endpoint per slot");
 return out;
}
}
