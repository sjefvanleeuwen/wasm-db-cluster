#pragma once
// Host-side proof validation only. A successful proof is NOT admission.
// The caller must issue unpredictable single-use challenges, consume them
// atomically, authorize the administrator and commit the identity transition.
#include "identity-lifecycle.h"
#include <openssl/evp.h>
#include <openssl/rsa.h>
#include <openssl/x509v3.h>
#include <memory>
#include <vector>
#include <cstdint>
#include <ctime>
namespace raft_identity {
struct EnrollmentChallenge {
 Pin cluster{};
 unsigned slot=0;
 std::uint64_t expected=0;
 Action action=Action::enroll;
 Pin certificate{};
 Pin nonce{};
 std::uint64_t expires=0; // UTC epoch seconds
};
struct VerifiedCredential {Pin certificate{}, publicKey{};};
using ProofMessage=std::array<unsigned char,118>;
inline bool proof_message(const EnrollmentChallenge& c,ProofMessage& out){
 if(c.cluster==Pin{}||c.nonce==Pin{}||c.certificate==Pin{}||c.slot>=slots||
    (c.action!=Action::enroll&&c.action!=Action::stage)||!c.expires)return false;
 ProofMessage b{};b[0]='R';b[1]='I';b[2]='P';b[3]=1;
 b[4]=static_cast<unsigned char>(c.slot);b[5]=c.action==Action::enroll?1:2;
 for(unsigned k=0;k<8;++k)b[6+k]=static_cast<unsigned char>(c.expected>>(8*(7-k)));
 for(unsigned k=0;k<32;++k){b[14+k]=c.cluster[k];b[46+k]=c.certificate[k];b[78+k]=c.nonce[k];}
 for(unsigned k=0;k<8;++k)b[110+k]=static_cast<unsigned char>(c.expires>>(8*(7-k)));
 out=b;return true;
}
inline bool credential_fingerprints(X509* cert,VerifiedCredential& out){
 if(!cert)return false;
 VerifiedCredential result{};unsigned len=0;
 if(X509_digest(cert,EVP_sha256(),result.certificate.data(),&len)!=1||len!=32)return false;
 if(X509_pubkey_digest(cert,EVP_sha256(),result.publicKey.data(),&len)!=1||len!=32)return false;
 if(result.certificate==Pin{}||result.publicKey==Pin{})return false;
 out=result;return true;
}
inline bool verify_enrollment(X509_STORE* trust,X509* cert,const Pin& expectedCluster,
 const EnrollmentChallenge& challenge,const std::vector<unsigned char>& signature,
 std::uint64_t now,VerifiedCredential& out){
 ProofMessage message{};
 if(!trust||!cert||expectedCluster==Pin{}||challenge.cluster!=expectedCluster||
    !proof_message(challenge,message)||signature.empty()||signature.size()>8192||
    challenge.expires<=now||challenge.expires-now>300||
    now>static_cast<std::uint64_t>(std::numeric_limits<std::time_t>::max())||
    X509_check_ca(cert)!=0)return false;
 VerifiedCredential verified{};
 if(!credential_fingerprints(cert,verified)||verified.certificate!=challenge.certificate)return false;
 // A Raft peer is both a TLS server and client. Validate the configured CA
 // and both certificate purposes, at the trusted host-supplied time.
 for(int purpose:{X509_PURPOSE_SSL_CLIENT,X509_PURPOSE_SSL_SERVER}){
  std::unique_ptr<X509_STORE_CTX,decltype(&X509_STORE_CTX_free)> ctx(X509_STORE_CTX_new(),X509_STORE_CTX_free);
  if(!ctx||X509_STORE_CTX_init(ctx.get(),trust,cert,nullptr)!=1||
     X509_STORE_CTX_set_purpose(ctx.get(),purpose)!=1)return false;
  X509_VERIFY_PARAM_set_time(X509_STORE_CTX_get0_param(ctx.get()),static_cast<std::time_t>(now));
  if(X509_verify_cert(ctx.get())!=1)return false;
 }
 std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)> key(X509_get_pubkey(cert),EVP_PKEY_free);
 if(!key)return false;
 int type=EVP_PKEY_base_id(key.get()),bits=EVP_PKEY_bits(key.get());
 if(type!=EVP_PKEY_RSA&&type!=EVP_PKEY_RSA_PSS&&type!=EVP_PKEY_EC&&type!=EVP_PKEY_ED25519)return false;
 if(((type==EVP_PKEY_RSA||type==EVP_PKEY_RSA_PSS)&&bits<2048)||(type==EVP_PKEY_EC&&bits<256))return false;
 std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> md(EVP_MD_CTX_new(),EVP_MD_CTX_free);
 EVP_PKEY_CTX* pk=nullptr;
 if(!md||EVP_DigestVerifyInit(md.get(),&pk,type==EVP_PKEY_ED25519?nullptr:EVP_sha256(),nullptr,key.get())!=1)return false;
 if((type==EVP_PKEY_RSA||type==EVP_PKEY_RSA_PSS)&&
    (EVP_PKEY_CTX_set_rsa_padding(pk,RSA_PKCS1_PSS_PADDING)<=0||
     EVP_PKEY_CTX_set_rsa_pss_saltlen(pk,RSA_PSS_SALTLEN_DIGEST)<=0))return false;
 if(EVP_DigestVerify(md.get(),signature.data(),signature.size(),message.data(),message.size())!=1)return false;
 out=verified;return true;
}
}
