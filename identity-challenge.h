#pragma once
// Process-local, single-use enrollment challenges. No persistence is intended:
// restarting a host invalidates every outstanding challenge. The caller must
// establish current administrative authorization and commit any mutation.
#include "identity-enrollment.h"
#include <openssl/rand.h>
#include <chrono>
#include <map>
#include <mutex>
#include <string>
namespace raft_identity {
class ChallengeStore {
 using Clock=std::chrono::steady_clock;
 struct Entry {
  EnrollmentChallenge challenge;
  std::string actor;
  Clock::time_point deadline;
 };
 std::mutex mutex_;
 std::map<Pin,Entry> entries_;
 Pin cluster_;
 static constexpr std::size_t capacity=256;
 void prune(std::uint64_t now,Clock::time_point tick){
  for(auto it=entries_.begin();it!=entries_.end();){
   if(it->second.challenge.expires<=now||it->second.deadline<=tick)it=entries_.erase(it);
   else ++it;
  }
 }
public:
 explicit ChallengeStore(const Pin& cluster):cluster_(cluster){}
 // Caller must supply the authenticated actor, not a caller-controlled label.
 bool issue(const std::string& actor,unsigned slot,std::uint64_t expected,Action action,
  const Pin& certificate,std::uint64_t now,EnrollmentChallenge& out,unsigned ttl=120){
  if(actor.empty()||actor.size()>128||cluster_==Pin{}||slot>=slots||certificate==Pin{}||
     (action!=Action::enroll&&action!=Action::stage)||!ttl||ttl>300||
     now>std::numeric_limits<std::uint64_t>::max()-ttl)return false;
  std::lock_guard<std::mutex> lock(mutex_);
  auto tick=Clock::now();prune(now,tick);
  if(entries_.size()>=capacity)return false;
  EnrollmentChallenge c{cluster_,slot,expected,action,certificate,{},now+ttl};
  for(unsigned attempt=0;attempt<4;++attempt){
   if(RAND_bytes(c.nonce.data(),static_cast<int>(c.nonce.size()))!=1)return false;
   if(c.nonce==Pin{}||entries_.count(c.nonce))continue;
   entries_.emplace(c.nonce,Entry{c,actor,tick+std::chrono::seconds(ttl)});
   out=c;return true;
  }
  return false;
 }
 // Consume before expensive cryptographic verification. A failed proof also
 // consumes the challenge. Wrong actors cannot consume another actor's nonce.
 bool consume(const std::string& actor,const Pin& nonce,std::uint64_t now,
  EnrollmentChallenge& out){
  std::lock_guard<std::mutex> lock(mutex_);
  prune(now,Clock::now());
  auto it=entries_.find(nonce);
  if(it==entries_.end()||it->second.actor!=actor)return false;
  out=it->second.challenge;entries_.erase(it);return true;
 }
 bool verify_once(const std::string& actor,const Pin& nonce,X509_STORE* trust,X509* cert,
  const std::vector<unsigned char>& signature,std::uint64_t now,
  EnrollmentChallenge& consumed,VerifiedCredential& verified){
  EnrollmentChallenge c{};
  if(!consume(actor,nonce,now,c))return false;
  VerifiedCredential result{};
  if(!verify_enrollment(trust,cert,cluster_,c,signature,now,result))return false;
  consumed=c;verified=result;return true;
 }
};
}
