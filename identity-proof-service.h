#pragma once
// Shared native/sidecar proof service. Never authorizes a request itself.
// Caller must first obtain a fresh committed security-admin fence.
#include "identity-challenge.h"
#include "identity-admin-input.h"
#include "raft-pipe-codec.h"
#include <nlohmann/json.hpp>
namespace raft_identity {
using ProofJson=nlohmann::json;
inline Pin proof_pin(const std::string& hex){
 Pin p{};if(hex.size()!=64)throw std::runtime_error("Invalid fingerprint length");
 for(unsigned i=0;i<32;++i){int a=raft_pipe::nibble(hex[i*2]),b=raft_pipe::nibble(hex[i*2+1]);if(a<0||b<0)throw std::runtime_error("Invalid fingerprint hex");p[i]=static_cast<unsigned char>(16*a+b);}
 if(p==Pin{})throw std::runtime_error("Zero fingerprint");return p;
}
inline std::vector<unsigned char> proof_bytes(const ProofJson& j,std::size_t limit){
 auto text=j.get<std::string>();if(text.empty()||text.size()%2||text.size()/2>limit)throw std::runtime_error("Invalid proof input length");
 std::vector<unsigned char> out(text.size()/2);
 for(std::size_t i=0;i<out.size();++i){int a=raft_pipe::nibble(text[i*2]),b=raft_pipe::nibble(text[i*2+1]);if(a<0||b<0)throw std::runtime_error("Invalid proof hex");out[i]=static_cast<unsigned char>(16*a+b);}
 return out;
}
struct ProofResult {int status;ProofJson body;Change change{};bool propose=false;};
class ProofService {
 Pin cluster_;
 ChallengeStore challenges_;
 std::unique_ptr<X509_STORE,decltype(&X509_STORE_free)> trust_{X509_STORE_new(),X509_STORE_free};
 static ProofResult error(int status,const char* message){return {status,{{"error",message}}};}
public:
 ProofService(const Pin& cluster,const std::string& ca):cluster_(cluster),challenges_(cluster){
  if(cluster==Pin{}||!trust_||X509_STORE_load_locations(trust_.get(),ca.c_str(),nullptr)!=1)throw std::runtime_error("Enrollment CA unavailable");
 }
 ProofResult execute(const std::string& actor,const ProofJson& b,const Registry& registry,unsigned voters,bool joint,int revision){
  if(registry.cluster()!=cluster_||joint)return error(409,"Identity configuration changed");
  auto wall=std::time(nullptr);if(wall<=0)return error(503,"Clock unavailable");auto now=static_cast<std::uint64_t>(wall);
  auto op=b.at("op").get<std::string>();
  if(op=="identityChallenge"){
   auto slot=admin_slot(b.at("slot"));auto epoch=admin_epoch(b.at("expectedEpoch"));
   auto action=admin_proof_action(b.at("action"));
   auto pin=proof_pin(b.at("certificateFingerprint").get<std::string>());
   if(!registry.eligible(slot,epoch,action,pin,voters))return error(409,"Credential transition not currently eligible");
   EnrollmentChallenge issued{};
   if(!challenges_.issue(actor,slot,epoch,action,pin,now,issued))return error(503,"Challenge unavailable");
   ProofMessage message{};if(!proof_message(issued,message))throw std::runtime_error("Invalid issued challenge");
   return {200,{{"nonce",raft_pipe::hex(issued.nonce.data(),32)},{"message",raft_pipe::hex(message.data(),message.size())},
    {"expires",issued.expires},{"authorizationRevision",revision},{"proofOnly",true},{"admissionEnabled",false}}};
  }
  if(op!="identityVerify"&&op!="identityStage"&&op!="identityEnroll")return error(400,"Unsupported proof operation");
  auto certBytes=proof_bytes(b.at("certificateDer"),16384),signature=proof_bytes(b.at("signature"),8192);
  auto nonce=proof_pin(b.at("nonce").get<std::string>());
  EnrollmentChallenge consumed{};
  if(!challenges_.consume(actor,nonce,now,consumed))return error(403,"Challenge unavailable");
  if((op=="identityStage"&&consumed.action!=Action::stage)||(op=="identityEnroll"&&consumed.action!=Action::enroll))
   return error(409,"Challenge action does not match the proposal");
  const unsigned char* cursor=certBytes.data();
  std::unique_ptr<X509,decltype(&X509_free)> cert(d2i_X509(nullptr,&cursor,static_cast<long>(certBytes.size())),X509_free);
  VerifiedCredential verified{};
  if(!cert||cursor!=certBytes.data()+certBytes.size()||!verify_enrollment(trust_.get(),cert.get(),cluster_,consumed,signature,now,verified))return error(403,"Certificate proof rejected");
  Change change{consumed.slot,consumed.expected,consumed.action,verified.certificate,verified.publicKey};
  auto proposed=registry;if(!proposed.apply(change,voters))return error(409,"Credential transition no longer eligible or key already used");
  return {200,{{"proofVerified",true},{"admissionEnabled",false},{"committed",false},
   {"certificateFingerprint",raft_pipe::hex(verified.certificate.data(),32)},
   {"publicKeyFingerprint",raft_pipe::hex(verified.publicKey.data(),32)},
   {"authorizationRevision",revision}},change,op!="identityVerify"};
 }
};
}
