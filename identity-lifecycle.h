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
class Registry {
 std::array<Record,slots> records_{};
 static bool empty(const Pin& p){return p==Pin{};}
 bool used(const Pin& p) const {
  for(const auto& r:records_)if(r.active==p||r.staged==p)return true;
  return false;
 }
public:
 const auto& records()const{return records_;}
 // Membership and proof of possession are external prerequisites.
 // Enrollment/revocation/activation are deliberately forbidden for a voter.
 // Stage does not authorize the staged credential.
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
