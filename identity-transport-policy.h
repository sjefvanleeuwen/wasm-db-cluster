#pragma once
// Local fail-closed generation gate. A trusted publisher may force a new
// generation even when the allowed slot mask is unchanged (credential change).
#include <atomic>
#include <cstdint>
#include <stdexcept>
namespace raft_identity {
class TransportGate {
 std::atomic<std::uint64_t> word_{0};
public:
 using Ticket=std::uint64_t;
 Ticket ticket()const{return word_.load();}
 // Single consensus/bridge thread publishes durable applied policy.
 // All previous tickets become invalid whenever the allowed mask changes.
 void publish(unsigned mask,bool force=false){
  if(mask>=128)throw std::runtime_error("Invalid transport policy mask");
  auto previous=ticket();
  if(!force&&(previous&127)==mask&&previous)return;
  if((previous>>7)==(UINT64_MAX>>7))throw std::runtime_error("Transport generation exhausted");
  word_.store(((previous>>7)+1)*128+mask);
 }
 static bool allows(Ticket t,int self,int peer){
  return t&&self>=0&&self<7&&peer>=0&&peer<7&&self!=peer&&
   (t&(std::uint64_t(1)<<self))&&(t&(std::uint64_t(1)<<peer));
 }
 bool valid(Ticket t,int self,int peer)const{return t==ticket()&&allows(t,self,peer);}
};
}
