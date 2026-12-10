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
struct Change { unsigned slot; std::uint64_t expected; Action action; Pin pin{}, publicKey{}; };
// Canonical command payload, not a proof of authorization or commitment.
using Command=std::array<unsigned char,78>;
constexpr unsigned char legacyCommandVersion=2;
constexpr unsigned char replicatedCompletionVersion=3;
// Call after decoding; only version 3 guarantees a replicated receipt.
inline bool replicates_completion(const Command& bytes){
 return bytes[3]==replicatedCompletionVersion;
}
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
 if(c.slot>=slots||((action<=3)==(c.pin==Pin{}))||((action<=2)==(c.publicKey==Pin{})))return false;
 Command b{};b[0]='I';b[1]='D';b[2]='C';b[3]=replicatedCompletionVersion;
 b[4]=static_cast<unsigned char>(c.slot);b[5]=static_cast<unsigned char>(action);
 for(unsigned k=0;k<8;++k)b[6+k]=static_cast<unsigned char>(c.expected>>(8*(7-k)));
 for(unsigned k=0;k<32;++k){b[14+k]=c.pin[k];b[46+k]=c.publicKey[k];}
 out=b;return true;
}
inline bool decode(const Command& b,Change& out){
 if(b[0]!='I'||b[1]!='D'||b[2]!='C'||
    (b[3]!=legacyCommandVersion&&!replicates_completion(b))||b[4]>=slots||b[5]<1||b[5]>5)return false;
 Change c{};c.slot=b[4];
 constexpr Action actions[]={Action::enroll,Action::stage,Action::activate,Action::cancel,Action::revoke};
 c.action=actions[b[5]-1];
 for(unsigned k=0;k<8;++k)c.expected=(c.expected<<8)|b[6+k];
 for(unsigned k=0;k<32;++k){c.pin[k]=b[14+k];c.publicKey[k]=b[46+k];}
 Command canonical{};if(!encode(c,canonical))return false;
 canonical[3]=b[3];
 if(canonical!=b)return false;
 out=c;return true;
}
class Registry {
 std::array<Record,slots> records_{};
 static constexpr unsigned historyCapacity=256;
 std::array<Pin,historyCapacity> history_{},keys_{};
 unsigned historyCount_=0;
 Pin cluster_{};
 bool key_used(const Pin& p)const{
  for(unsigned i=0;i<historyCount_;++i)if(keys_[i]==p)return true;
  return false;
 }
 bool remember(const Pin& p,const Pin& key){
  if(empty(p)||empty(key)||used(p)||key_used(key)||historyCount_==historyCapacity)return false;
  history_[historyCount_]=p;keys_[historyCount_++]=key;return true;
 }
 static bool empty(const Pin& p){return p==Pin{};}
 bool used(const Pin& p) const {
  for(unsigned i=0;i<historyCount_;++i)if(history_[i]==p)return true;
  return false;
 }
public:
 const auto& records()const{return records_;}
 const Pin& cluster()const{return cluster_;}
 Pin public_key(const Pin& certificate)const{
  for(unsigned i=0;i<historyCount_;++i)if(history_[i]==certificate)return keys_[i];
  return {};
 }
 // Later snapshots must preserve committed credential history exactly.
 // This detects regressions relative to an already trusted local prefix,
 // not rollback of the complete host or a Byzantine snapshot sender.
 bool extends(const Registry& previous)const{
  if(cluster_!=previous.cluster_||historyCount_<previous.historyCount_)return false;
  for(unsigned i=0;i<previous.historyCount_;++i)
   if(history_[i]!=previous.history_[i]||keys_[i]!=previous.keys_[i])return false;
  for(unsigned i=0;i<slots;++i){
   const auto& a=previous.records_[i];const auto& b=records_[i];
   if(b.epoch<a.epoch||(a.revoked&&!b.revoked))return false;
   if(a.epoch==b.epoch&&(a.active!=b.active||a.staged!=b.staged||a.revoked!=b.revoked))return false;
  }
  return true;
 }
 // A challenge may be issued before the public key is verified. This is
 // a read-only eligibility check, not authorization or admission.
 bool eligible(unsigned slot,std::uint64_t epoch,Action action,const Pin& pin,unsigned voters)const{
  if(slot>=slots||voters>=128||empty(pin)||used(pin)||historyCount_==historyCapacity)return false;
  const auto& r=records_[slot];
  if(r.epoch!=epoch||epoch==std::numeric_limits<std::uint64_t>::max())return false;
  if(action==Action::enroll)return !r.epoch&&!(voters&(1u<<slot));
  return action==Action::stage&&r.epoch&&!r.revoked&&empty(r.staged);
 }
 // Explicit genesis, only on an empty registry. Pins are not proof of possession.
 bool bootstrap(const Pin& cluster,const std::array<Pin,slots>& pins,const std::array<Pin,slots>& keys,unsigned voters){
  if(empty(cluster)||!empty(cluster_)||historyCount_||voters>=128)return false;
  unsigned count=0;for(unsigned i=0;i<slots;++i)if(voters&(1u<<i))++count;
  if(count<3)return false;
  Registry next;next.cluster_=cluster;
  for(unsigned i=0;i<slots;++i){
   if(empty(pins[i])){if((voters&(1u<<i))||!empty(keys[i]))return false;continue;}
   if(!next.remember(pins[i],keys[i]))return false;
   next.records_[i].epoch=1;next.records_[i].active=pins[i];
  }
  *this=next;return true;
 }
 // Canonical fixed-width snapshot, independent of host padding and endianness.
 // Authenticity and cluster binding are the caller's responsibility.
 using Snapshot=std::array<unsigned char,4+slots*73+32+2+historyCapacity*64>;
 Snapshot snapshot()const{
  Snapshot out{};out[0]='I';out[1]='D';out[2]='R';out[3]=3;
  unsigned p=4;
  for(const auto& r:records_){
   for(int k=7;k>=0;--k)out[p++]=static_cast<unsigned char>(r.epoch>>(8*k));
   for(auto b:r.active)out[p++]=b;
   for(auto b:r.staged)out[p++]=b;
   out[p++]=r.revoked?1:0;
  }
  for(auto b:cluster_)out[p++]=b;
  out[p++]=static_cast<unsigned char>(historyCount_>>8);
  out[p++]=static_cast<unsigned char>(historyCount_);
  for(const auto& pin:history_)for(auto b:pin)out[p++]=b;
  for(const auto& key:keys_)for(auto b:key)out[p++]=b;
  return out;
 }
 bool restore(const Snapshot& in){
  if(in[0]!='I'||in[1]!='D'||in[2]!='R'||in[3]!=3)return false;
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
  for(auto& b:next.cluster_)b=in[p++];
  next.historyCount_=unsigned(in[p])<<8;++p;next.historyCount_|=in[p++];
  if(next.historyCount_>historyCapacity)return false;
  for(unsigned i=0;i<historyCapacity;++i){
   auto& pin=next.history_[i];for(auto& b:pin)b=in[p++];
   if(i>=next.historyCount_){if(!empty(pin))return false;continue;}
   if(empty(pin))return false;
   for(unsigned j=0;j<i;++j)if(next.history_[j]==pin)return false;
  }
  for(unsigned i=0;i<historyCapacity;++i){
   auto& key=next.keys_[i];for(auto& b:key)b=in[p++];
   if(i>=next.historyCount_){if(!empty(key))return false;continue;}
   if(empty(key))return false;
   for(unsigned j=0;j<i;++j)if(next.keys_[j]==key)return false;
  }
  for(const auto& r:next.records_){
   if(!empty(r.active)&&!next.used(r.active))return false;
   if(!empty(r.staged)&&!next.used(r.staged))return false;
  }
  if(!empty(cluster_)&&cluster_!=next.cluster_)return false;
  *this=next;return true;
 }
 // Membership and proof of possession are external prerequisites.
 // Enrollment/revocation/activation are deliberately forbidden for a voter.
 // Stage does not authorize the staged credential.
 bool apply_committed(const Command& bytes,unsigned committedVoters){
  Change c{};return decode(bytes,c)&&apply(c,committedVoters);
 }
 bool apply(const Change& c,unsigned committedVoters){
  Command canonical{};if(!encode(c,canonical)||committedVoters>=128)return false;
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
  if((c.action==Action::enroll||c.action==Action::stage)&&!remember(c.pin,c.publicKey))return false;
  ++next.epoch;r=next;return true;
 }
};
}
