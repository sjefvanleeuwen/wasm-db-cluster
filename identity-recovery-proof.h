#pragma once
// Offline recovery proof primitive. No snapshot importer, signing endpoint,
// nonce persistence, trust-anchor provisioning or voting admission is provided.
// The external recovery authority must attest the CURRENT committed configuration,
// independently of the untrusted recovery package. Peer signatures alone are
// insufficient to establish the latest configuration after disk loss.
#include "identity-enrollment.h"
#include "identity-rotation-policy.h"
#include <cstddef>
namespace raft_identity {
struct RecoveryManifest {
 Pin cluster{},nonce{},snapshotDigest{},registryDigest{},certificate{},publicKey{};
 unsigned slot=0,voters=0;
 std::uint64_t epoch=0,issued=0,expires=0;
 std::uint32_t configIndex=0,checkpointIndex=0,checkpointTerm=0,currentTerm=0;
 bool firstEnrollment=false;
};
struct RecoveryFloor {
 Pin cluster{},nonce{},previousCertificate{},previousPublicKey{};
 unsigned slot=0,allowed=0;
 std::array<std::uint64_t,slots> epochs{};
 std::array<Pin,slots> certificates{},keys{};
 std::uint32_t configIndex=0,commit=0,term=0;
 bool firstEnrollment=false;
};
struct RecoveryEndorsement {
 unsigned slot;
 X509* certificate;
 std::vector<unsigned char> signature;
};
using RecoveryMessage=std::array<unsigned char,238>;
inline unsigned population(unsigned mask){unsigned n=0;for(;mask;mask>>=1)n+=mask&1;return n;}
inline bool recovery_message(const RecoveryManifest& m,RecoveryMessage& out){
 if(m.slot>=slots||m.voters>=128||population(m.voters)<3||(m.voters&(1u<<m.slot))||
    !m.epoch||(m.firstEnrollment&&m.epoch!=1)||!m.issued||m.expires<=m.issued||m.expires-m.issued>300||
    m.configIndex>m.checkpointIndex||!m.checkpointIndex||m.checkpointIndex>=2147483647u||
    !m.checkpointTerm||m.checkpointTerm>m.currentTerm||m.currentTerm>2147483647u||
    m.cluster==Pin{}||m.nonce==Pin{}||m.snapshotDigest==Pin{}||m.registryDigest==Pin{}||
    m.certificate==Pin{}||m.publicKey==Pin{})return false;
 RecoveryMessage b{};unsigned p=0;
 b[p++]='R';b[p++]='I';b[p++]='R';b[p++]=m.firstEnrollment?2:1;
 b[p++]=static_cast<unsigned char>(m.slot);b[p++]=static_cast<unsigned char>(m.voters);
 auto u64=[&](std::uint64_t v){for(int k=7;k>=0;--k)b[p++]=static_cast<unsigned char>(v>>(8*k));};
 auto u32=[&](std::uint32_t v){for(int k=3;k>=0;--k)b[p++]=static_cast<unsigned char>(v>>(8*k));};
 for(const auto* pin:{&m.cluster,&m.nonce,&m.snapshotDigest,&m.registryDigest,&m.certificate,&m.publicKey})for(auto v:*pin)b[p++]=v;
 u64(m.epoch);u64(m.issued);u64(m.expires);
 u32(m.configIndex);u32(m.checkpointIndex);u32(m.checkpointTerm);u32(m.currentTerm);
 if(p!=b.size())return false;
 out=b;return true;
}
inline bool decode_recovery_message(const RecoveryMessage& bytes,RecoveryManifest& out){
 if(bytes[0]!='R'||bytes[1]!='I'||bytes[2]!='R'||(bytes[3]!=1&&bytes[3]!=2))return false;
 RecoveryManifest m{};m.firstEnrollment=bytes[3]==2;unsigned p=4;m.slot=bytes[p++];m.voters=bytes[p++];
 for(auto* pin:{&m.cluster,&m.nonce,&m.snapshotDigest,&m.registryDigest,&m.certificate,&m.publicKey})for(auto& v:*pin)v=bytes[p++];
 auto u64=[&](){std::uint64_t v=0;for(int k=0;k<8;++k)v=(v<<8)|bytes[p++];return v;};
 auto u32=[&](){std::uint32_t v=0;for(int k=0;k<4;++k)v=(v<<8)|bytes[p++];return v;};
 m.epoch=u64();m.issued=u64();m.expires=u64();m.configIndex=u32();m.checkpointIndex=u32();m.checkpointTerm=u32();m.currentTerm=u32();
 RecoveryMessage canonical{};if(p!=bytes.size()||!recovery_message(m,canonical)||canonical!=bytes)return false;
 out=m;return true;
}
inline bool recovery_digest(const void* bytes,std::size_t size,Pin& out){
 unsigned len=0;return bytes&&size&&EVP_Digest(bytes,size,out.data(),&len,EVP_sha256(),nullptr)==1&&len==out.size();
}
inline bool recovery_signature(EVP_PKEY* key,const RecoveryMessage& msg,const std::vector<unsigned char>& signature){
 if(!key||signature.empty()||signature.size()>8192)return false;
 int type=EVP_PKEY_base_id(key),bits=EVP_PKEY_bits(key);
 if(type!=EVP_PKEY_RSA&&type!=EVP_PKEY_RSA_PSS&&type!=EVP_PKEY_EC&&type!=EVP_PKEY_ED25519)return false;
 if(((type==EVP_PKEY_RSA||type==EVP_PKEY_RSA_PSS)&&bits<2048)||(type==EVP_PKEY_EC&&bits<256))return false;
 std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> md(EVP_MD_CTX_new(),EVP_MD_CTX_free);
 EVP_PKEY_CTX* ctx=nullptr;
 if(!md||EVP_DigestVerifyInit(md.get(),&ctx,type==EVP_PKEY_ED25519?nullptr:EVP_sha256(),nullptr,key)!=1)return false;
 if((type==EVP_PKEY_RSA||type==EVP_PKEY_RSA_PSS)&&
    (EVP_PKEY_CTX_set_rsa_padding(ctx,RSA_PKCS1_PSS_PADDING)<=0||
     EVP_PKEY_CTX_set_rsa_pss_saltlen(ctx,RSA_PSS_SALTLEN_DIGEST)<=0))return false;
 return EVP_DigestVerify(md.get(),signature.data(),signature.size(),msg.data(),msg.size())==1;
}
inline bool verify_recovery_attestation(const RecoveryManifest& m,const Registry& registry,
 const void* snapshot,std::size_t snapshotSize,EVP_PKEY* trustedAuthority,
 const std::vector<unsigned char>& authoritySignature,X509_STORE* trust,
 const std::vector<RecoveryEndorsement>& endorsements,std::uint64_t now){
 RecoveryMessage message{};
 if(!trustedAuthority||!trust||!recovery_message(m,message)||m.cluster!=registry.cluster()||
    now<m.issued||now>=m.expires||now>static_cast<std::uint64_t>(std::numeric_limits<std::time_t>::max())||
    snapshotSize>16u*1024u*1024u||endorsements.size()>slots)return false;
 Pin actual{},registryHash{};
 const auto encodedRegistry=registry.snapshot();
 if(!recovery_digest(snapshot,snapshotSize,actual)||actual!=m.snapshotDigest||
    !recovery_digest(encodedRegistry.data(),encodedRegistry.size(),registryHash)||registryHash!=m.registryDigest)return false;
 const auto allowed=active_mask(registry);
 if((m.voters&~allowed)||!(allowed&(1u<<m.slot)))return false;
 const auto& target=registry.records()[m.slot];
 if(target.epoch!=m.epoch||target.active!=m.certificate||registry.public_key(target.active)!=m.publicKey||target.staged!=Pin{})return false;
 // Authority signature is mandatory and must be from an independently
 // configured key, never a public key supplied by the bundle.
 if(!recovery_signature(trustedAuthority,message,authoritySignature))return false;
 unsigned seen=0;
 for(const auto& e:endorsements){
  if(e.slot>=slots||!(m.voters&(1u<<e.slot))||(seen&(1u<<e.slot))||!e.certificate||X509_check_ca(e.certificate)!=0)return false;
  VerifiedCredential verified{};const auto& voter=registry.records()[e.slot];
  if(!credential_fingerprints(e.certificate,verified)||verified.certificate!=voter.active||
     verified.publicKey!=registry.public_key(voter.active))return false;
  std::unique_ptr<X509_STORE_CTX,decltype(&X509_STORE_CTX_free)> verify(X509_STORE_CTX_new(),X509_STORE_CTX_free);
  if(!verify||X509_STORE_CTX_init(verify.get(),trust,e.certificate,nullptr)!=1||
     X509_STORE_CTX_set_purpose(verify.get(),X509_PURPOSE_SSL_CLIENT)!=1)return false;
  X509_VERIFY_PARAM_set_time(X509_STORE_CTX_get0_param(verify.get()),static_cast<std::time_t>(now));
  if(X509_verify_cert(verify.get())!=1)return false;
  std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)> key(X509_get_pubkey(e.certificate),EVP_PKEY_free);
  if(!key||EVP_PKEY_eq(key.get(),trustedAuthority)==1||!recovery_signature(key.get(),message,e.signature))return false;
  seen|=1u<<e.slot;
 }
 return population(seen)>population(m.voters)/2;
}
inline bool extends_recovery_floor(const RecoveryManifest& m,const RecoveryFloor& floor,const Registry& registry){
 if(m.slot>=slots||m.cluster!=floor.cluster||m.slot!=floor.slot||floor.allowed>=128||
    m.configIndex<floor.configIndex||m.checkpointIndex<floor.commit||m.currentTerm<floor.term)return false;
 const auto allowed=active_mask(registry);
 for(unsigned i=0;i<slots;++i){
  const auto& r=registry.records()[i];
  if(r.epoch<floor.epochs[i]||((allowed&~floor.allowed)&(1u<<i)&&floor.epochs[i]))return false;
  if(floor.certificates[i]!=Pin{}){
   if(registry.public_key(floor.certificates[i])!=floor.keys[i])return false;
   if(r.epoch==floor.epochs[i]&&(r.active!=floor.certificates[i]||registry.public_key(r.active)!=floor.keys[i]))return false;
  }else if(floor.keys[i]!=Pin{})return false;
 }
 return true;
}
inline bool verify_recovery_bundle(const RecoveryManifest& m,const RecoveryFloor& floor,const Registry& registry,
 const void* snapshot,std::size_t snapshotSize,EVP_PKEY* trustedAuthority,
 const std::vector<unsigned char>& authoritySignature,X509_STORE* trust,
 const std::vector<RecoveryEndorsement>& endorsements,std::uint64_t now){
 if(!extends_recovery_floor(m,floor,registry)||m.nonce!=floor.nonce||
    m.firstEnrollment!=floor.firstEnrollment||m.epoch<=floor.epochs[m.slot])return false;
 if(m.firstEnrollment){
  if(floor.previousCertificate!=Pin{}||floor.previousPublicKey!=Pin{}||floor.epochs[m.slot]||
     (floor.allowed&(1u<<m.slot)))return false;
 }else if(floor.previousCertificate==Pin{}||floor.previousPublicKey==Pin{}||
    m.certificate==floor.previousCertificate||m.publicKey==floor.previousPublicKey||
    registry.public_key(floor.previousCertificate)!=floor.previousPublicKey)return false;
 return verify_recovery_attestation(m,registry,snapshot,snapshotSize,trustedAuthority,authoritySignature,trust,endorsements,now);
}
}
