#pragma once
// Deterministic identity lifecycle state. Not a transport authorization mechanism.
// Inputs must originate from committed, authorized consensus operations.
#include <array>
#include <cstdint>
#include <limits>
namespace raft_identity {
using Pin=std::array<unsigned char,32>;
constexpr unsigned slots=7;
struct Record {
 std::uint64_t epoch=0;
 Pin active{}, staged{};
 bool revoked=false;
};
enum class Action { enroll, stage, activate, cancel, revoke };
struct Change { unsigned slot; std::uint64_t expected; Action action; Pin pin{}; };
// Canonical command payload, not a proof of authorization or commitment.
using Command=std::array<unsigned char,46>;
inline bool encode(const Change& c,Command& out){
 unsigned action=0;
 switch(c.action){
  case Action::enroll:action=1;break;
  case Action::stage:action=2;break;
  case Action::activate:action=3;break;
  case Action::cancel:action=4;break;
  case Action::revoke:action=5;break;
  default:return false;
 }
 if(c.slot>=slots||((action<=3)==(c.pin==Pin{})))return false;
 Command b{};b[0]='I';b[1]='D';b[2]='C';b[3]=1;
 b[4]=static_cast<unsigned char>(c.slot);b[5]=static_cast<unsigned char>(action);
 for(unsigned k=0;k<8;++k)b[6+k]=static_cast<unsigned char>(c.expected>>(8*(7-k)));
 for(unsigned k=0;k<32;++k)b[14+k]=c.pin[k];
 out=b;return true;
}
inline bool decode(const Command& b,Change& out){
 if(b[0]!='I'||b[1]!='D'||b[2]!='C'||b[3]!=1||b[4]>=slots||b[5]<1||b[5]>5)return false;
 Change c{};c.slot=b[4];
 constexpr Action actions[]={Action::enroll,Action::stage,Action::activate,Action::cancel,Action::revoke};
 c.action=actions[b[5]-1];
 for(unsigned k=0;k<8;++k)c.expected=(c.expected<<8)|b[6+k];
 for(unsigned k=0;k<32;++k)c.pin[k]=b[14+k];
 Command canonical{};if(!encode(c,canonical)||canonical!=b)return false;
 out=c;return true;
}
class Registry {
 std::array<Record,slots> records_{};
 static bool empty(const Pin& p){return p==Pin{};}
 bool used(const Pin& p) const {
  for(const auto& r:records_)if(r.active==p||r.staged==p)return true;
  return false;
 }
public:
 const auto& records()const{return records_;}
 // Canonical fixed-width snapshot, independent of host padding and endianness.
 // Authenticity and cluster binding are the caller's responsibility.
 using Snapshot=std::array<unsigned char,4+slots*73>;
 Snapshot snapshot()const{
  Snapshot out{};out[0]='I';out[1]='D';out[2]='R';out[3]=1;
  unsigned p=4;
  for(const auto& r:records_){
   for(int k=7;k>=0;--k)out[p++]=static_cast<unsigned char>(r.epoch>>(8*k));
   for(auto b:r.active)out[p++]=b;
   for(auto b:r.staged)out[p++]=b;
   out[p++]=r.revoked?1:0;
  }
  return out;
 }
 bool restore(const Snapshot& in){
  if(in[0]!='I'||in[1]!='D'||in[2]!='R'||in[3]!=1)return false;
  Registry next;unsigned p=4;
  for(auto& r:next.records_){
   for(unsigned k=0;k<8;++k)r.epoch=(r.epoch<<8)|in[p++];
   for(auto& b:r.active)b=in[p++];
   for(auto& b:r.staged)b=in[p++];
   auto flag=in[p++];if(flag>1)return false;r.revoked=flag!=0;
   if(!r.epoch){if(!empty(r.active)||!empty(r.staged)||r.revoked)return false;}
   else if(empty(r.active)||(r.revoked&&!empty(r.staged))||
           (!empty(r.staged)&&(r.epoch<2||r.staged==r.active))||
           (r.revoked&&r.epoch<2))return false;
  }
  for(unsigned i=0;i<slots;++i)for(unsigned j=i+1;j<slots;++j){
   const auto& a=next.records_[i];const auto& b=next.records_[j];
   if((!empty(a.active)&&(a.active==b.active||a.active==b.staged))||
      (!empty(a.staged)&&(a.staged==b.active||a.staged==b.staged)))return false;
  }
  records_=next.records_;return true;
 }
 // Membership and proof of possession are external prerequisites.
 // Enrollment/revocation/activation are deliberately forbidden for a voter.
 // Stage does not authorize the staged credential.
 bool apply_committed(const Command& bytes,unsigned committedVoters){
  Change c{};return decode(bytes,c)&&apply(c,committedVoters);
 }
 bool apply(const Change& c,unsigned committedVoters){
  if(c.slot>=slots||committedVoters>=128)return false;
  auto& r=records_[c.slot];
  if(r.epoch!=c.expected||r.epoch==std::numeric_limits<std::uint64_t>::max())return false;
  bool voter=(committedVoters&(1u<<c.slot))!=0;
  auto next=r;
  switch(c.action){
   case Action::enroll:
    if(voter||r.epoch||empty(c.pin)||used(c.pin))return false;
    next.active=c.pin;break;
   case Action::stage:
    if(!r.epoch||r.revoked||!empty(r.staged)||empty(c.pin)||used(c.pin))return false;
    next.staged=c.pin;break;
   case Action::activate:
    if(voter||!r.epoch||r.revoked||empty(r.staged)||c.pin!=r.staged)return false;
    next.active=r.staged;next.staged={};break;
   case Action::cancel:
    if(!r.epoch||r.revoked||empty(r.staged)||!empty(c.pin))return false;
    next.staged={};break;
   case Action::revoke:
    if(voter||!r.epoch||r.revoked||!empty(c.pin))return false;
    next.revoked=true;next.staged={};break;
   default:return false;
  }
  ++next.epoch;r=next;return true;
 }
};
}
