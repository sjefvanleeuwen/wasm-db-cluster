#pragma once
// Offline tooling for trusted local checkpoint exports. A donor export is
// NOT a quorum certificate and must not be used as an authority attestation.
#include "identity-recovery-proof.h"
#include "raft-pipe-codec.h"
#include <nlohmann/json.hpp>
#include <string>
namespace raft_identity {
struct RecoveryCheckpoint {
 unsigned source=0,voters=0;
 std::uint32_t index=0,term=0,currentTerm=0,configIndex=0;
 int state=0;
 Registry registry;
 std::string snapshot,genesisBinding;
};
inline bool parse_recovery_checkpoint(const std::string& raw,RecoveryCheckpoint& out){
 using J=nlohmann::json;
 try{
  if(raw.empty()||raw.size()>4u*1024u*1024u)return false;
  auto j=J::parse(raw);
  if(!j.is_object()||j.size()!=(j.contains("genesisBinding")?5:4)||j.at("format")!="raftdb-recovery-checkpoint-v1")return false;
  auto bounded=[](const J& v,int lo,int hi){
   if(!v.is_number_integer()||v.get<double>()<lo||v.get<double>()>hi)throw std::runtime_error("Checkpoint integer range");
   return v.get<int>();
  };
  RecoveryCheckpoint c{};
  if(j.contains("genesisBinding")){
   c.genesisBinding=j.at("genesisBinding").get<std::string>();
   constexpr std::size_t manifestSize=6+65*slots;
   const auto& binding=c.genesisBinding;
   if(binding.size()!=3+2*manifestSize||binding[0]<'3'||binding[0]>'7'||binding[1]!=':'||binding[2+manifestSize]!=':'||
      !raft_pipe::valid_manifest(binding.substr(2,manifestSize),slots)||
      !raft_pipe::valid_manifest(binding.substr(3+manifestSize),slots))return false;
  }
  c.source=bounded(j.at("sourceSlot"),0,6);c.currentTerm=bounded(j.at("currentTerm"),1,2147483647);
  c.snapshot=j.at("snapshot").get<std::string>();
  if(c.snapshot.empty()||c.snapshot.size()>1024u*1024u)return false;
  auto p=J::parse(c.snapshot);
  if(!p.is_object()||p.at("v")!=1||
     !p.at("transactions").is_array()||!p.at("versions").is_array()||!p.at("receipts").is_array())return false;
  c.index=bounded(p.at("index"),1,2147483646);c.term=bounded(p.at("term"),1,2147483647);
  std::size_t fields=9;
  for(const char* key:{"identityCompletions","replicatedIdentityCompletions"}){
   auto field=p.find(key);
   if(field==p.end())continue;
   ++fields;
   if(!field->is_array())return false;
   int previous=1;
   for(const auto& item:*field){
    const int index=bounded(item,2,static_cast<int>(c.index));
    if(index<=previous)return false;
    previous=index;
   }
  }
  if(p.size()!=fields)return false;
  c.state=bounded(p.at("state"),std::numeric_limits<int>::min(),std::numeric_limits<int>::max());
  auto membership=p.at("membership");if(!membership.is_array()||membership.size()!=3)return false;
  c.voters=bounded(membership[0],1,127);
  c.configIndex=bounded(membership[2],c.genesisBinding.empty()?1:0,static_cast<int>(c.index));
  if(!c.configIndex&&c.voters!=((1u<<(c.genesisBinding[0]-'0'))-1))return false;
  if(bounded(membership[1],0,127)!=0||population(c.voters)<3||!(c.voters&(1u<<c.source))||c.term>c.currentTerm)return false;
  const auto& data=p.at("identityRegistry");Registry::Snapshot bytes{};
  if(!data.is_array()||data.size()!=bytes.size())return false;
  for(unsigned i=0;i<bytes.size();++i)bytes[i]=static_cast<unsigned char>(bounded(data[i],0,255));
  if(!c.registry.restore(bytes)||c.registry.cluster()==Pin{}||(c.voters&~active_mask(c.registry)))return false;
  out=std::move(c);return true;
 }catch(const std::exception&){return false;}
}
// Sparse deployments bind the signed snapshot digest to the exact genesis.
inline std::string checkpoint_payload(const RecoveryCheckpoint& c){
 return c.genesisBinding.empty()?c.snapshot:c.genesisBinding+":"+c.snapshot;
}
inline bool checkpoint_manifest(const RecoveryCheckpoint& c,unsigned target,const Pin& nonce,std::uint64_t issued,std::uint64_t expires,RecoveryManifest& out,bool firstEnrollment=false){
 if(target>=slots||c.source>=slots||!(c.voters&(1u<<c.source))||(c.voters&(1u<<target))||
    (firstEnrollment&&c.genesisBinding.empty()))return false;
 const auto& r=c.registry.records()[target];
 if(!r.epoch||r.revoked||r.staged!=Pin{})return false;
 RecoveryManifest m{};m.firstEnrollment=firstEnrollment;m.cluster=c.registry.cluster();m.nonce=nonce;m.slot=target;m.voters=c.voters;
 m.epoch=r.epoch;m.certificate=r.active;m.publicKey=c.registry.public_key(r.active);
 m.configIndex=c.configIndex;m.checkpointIndex=c.index;m.checkpointTerm=c.term;m.currentTerm=c.currentTerm;
 m.issued=issued;m.expires=expires;
 auto registry=c.registry.snapshot();
 const auto payload=checkpoint_payload(c);
 if(!recovery_digest(payload.data(),payload.size(),m.snapshotDigest)||
    !recovery_digest(registry.data(),registry.size(),m.registryDigest))return false;
 RecoveryMessage encoded{};if(!recovery_message(m,encoded))return false;
 out=m;return true;
}
inline bool sign_recovery_message(EVP_PKEY* key,const RecoveryMessage& message,std::vector<unsigned char>& signature){
 if(!key)return false;
 const int type=EVP_PKEY_base_id(key),bits=EVP_PKEY_bits(key);
 if(type!=EVP_PKEY_RSA&&type!=EVP_PKEY_RSA_PSS&&type!=EVP_PKEY_EC&&type!=EVP_PKEY_ED25519)return false;
 if(((type==EVP_PKEY_RSA||type==EVP_PKEY_RSA_PSS)&&bits<2048)||(type==EVP_PKEY_EC&&bits<256))return false;
 std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> md(EVP_MD_CTX_new(),EVP_MD_CTX_free);
 EVP_PKEY_CTX* ctx=nullptr;
 if(!md||EVP_DigestSignInit(md.get(),&ctx,type==EVP_PKEY_ED25519?nullptr:EVP_sha256(),nullptr,key)!=1)return false;
 if((type==EVP_PKEY_RSA||type==EVP_PKEY_RSA_PSS)&&
    (EVP_PKEY_CTX_set_rsa_padding(ctx,RSA_PKCS1_PSS_PADDING)<=0||
     EVP_PKEY_CTX_set_rsa_pss_saltlen(ctx,RSA_PSS_SALTLEN_DIGEST)<=0))return false;
 std::size_t size=0;if(EVP_DigestSign(md.get(),nullptr,&size,message.data(),message.size())!=1||!size||size>8192)return false;
 std::vector<unsigned char> result(size);
 if(EVP_DigestSign(md.get(),result.data(),&size,message.data(),message.size())!=1||!size||size>result.size())return false;
 result.resize(size);signature=std::move(result);return true;
}
inline bool endorse_recovery_checkpoint(const RecoveryCheckpoint& c,const RecoveryManifest& m,X509* cert,EVP_PKEY* key,
 std::uint64_t now,std::vector<unsigned char>& signature){
 RecoveryManifest expected{};RecoveryMessage actual{},canonical{};
 if(now<m.issued||now>=m.expires||!checkpoint_manifest(c,m.slot,m.nonce,m.issued,m.expires,expected,m.firstEnrollment)||
    !recovery_message(expected,canonical)||!recovery_message(m,actual)||canonical!=actual||!cert||!key||
    X509_check_private_key(cert,key)!=1)return false;
 VerifiedCredential fp{};
 if(!credential_fingerprints(cert,fp)||fp.certificate!=c.registry.records()[c.source].active||
    fp.publicKey!=c.registry.public_key(fp.certificate))return false;
 return sign_recovery_message(key,actual,signature);
}
}
