// Proof of possession regression tests using real OpenSSL signatures and CA.
#include "identity-challenge.h"
#include <thread>
#include <atomic>
#include <cassert>
#include <openssl/ec.h>
using namespace raft_identity;
using Key=std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)>;
using Cert=std::unique_ptr<X509,decltype(&X509_free)>;
static Key key(){
 std::unique_ptr<EVP_PKEY_CTX,decltype(&EVP_PKEY_CTX_free)> c(EVP_PKEY_CTX_new_id(EVP_PKEY_EC,nullptr),EVP_PKEY_CTX_free);
 assert(c&&EVP_PKEY_keygen_init(c.get())==1&&EVP_PKEY_CTX_set_ec_paramgen_curve_nid(c.get(),NID_X9_62_prime256v1)==1);
 EVP_PKEY* p=nullptr;assert(EVP_PKEY_keygen(c.get(),&p)==1);return Key(p,EVP_PKEY_free);
}
static void extension(X509* cert,int nid,const char* value){
 auto* e=X509V3_EXT_conf_nid(nullptr,nullptr,nid,const_cast<char*>(value));
 assert(e&&X509_add_ext(cert,e,-1)==1);X509_EXTENSION_free(e);
}
static Cert cert(EVP_PKEY* k,X509* issuer,EVP_PKEY* signer,bool ca,long serial){
 Cert x(X509_new(),X509_free);assert(x);
 assert(X509_set_version(x.get(),2)==1&&ASN1_INTEGER_set(X509_get_serialNumber(x.get()),serial)==1);
 assert(X509_gmtime_adj(X509_getm_notBefore(x.get()),-60)&&X509_gmtime_adj(X509_getm_notAfter(x.get()),3600));
 assert(X509_set_pubkey(x.get(),k)==1);
 auto* name=X509_get_subject_name(x.get());const char* cn=ca?"Raft test CA":"Raft node";
 assert(X509_NAME_add_entry_by_txt(name,"CN",MBSTRING_ASC,reinterpret_cast<const unsigned char*>(cn),-1,-1,0)==1);
 assert(X509_set_issuer_name(x.get(),issuer?X509_get_subject_name(issuer):name)==1);
 extension(x.get(),NID_basic_constraints,ca?"critical,CA:TRUE":"critical,CA:FALSE");
 extension(x.get(),NID_key_usage,ca?"critical,keyCertSign,cRLSign":"critical,digitalSignature");
 if(!ca)extension(x.get(),NID_ext_key_usage,"serverAuth,clientAuth");
 assert(X509_sign(x.get(),signer,EVP_sha256())>0);return x;
}
static std::vector<unsigned char> sign(EVP_PKEY* k,const EnrollmentChallenge& c){
 ProofMessage message{};assert(proof_message(c,message));
 std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> m(EVP_MD_CTX_new(),EVP_MD_CTX_free);
 assert(m&&EVP_DigestSignInit(m.get(),nullptr,EVP_sha256(),nullptr,k)==1);
 size_t n=0;assert(EVP_DigestSign(m.get(),nullptr,&n,message.data(),message.size())==1);
 std::vector<unsigned char> s(n);assert(EVP_DigestSign(m.get(),s.data(),&n,message.data(),message.size())==1);s.resize(n);return s;
}
int main(){
 auto caKey=key(),leafKey=key(),otherKey=key();
 auto ca=cert(caKey.get(),nullptr,caKey.get(),true,1);
 auto leaf=cert(leafKey.get(),ca.get(),caKey.get(),false,2);
 auto reissued=cert(leafKey.get(),ca.get(),caKey.get(),false,3);
 std::unique_ptr<X509_STORE,decltype(&X509_STORE_free)> trust(X509_STORE_new(),X509_STORE_free),empty(X509_STORE_new(),X509_STORE_free);
 assert(trust&&empty&&X509_STORE_add_cert(trust.get(),ca.get())==1);
 VerifiedCredential fp{},again{},verified{};
 assert(credential_fingerprints(leaf.get(),fp)&&credential_fingerprints(reissued.get(),again));
 assert(fp.certificate!=again.certificate&&fp.publicKey==again.publicKey);
 auto now=static_cast<std::uint64_t>(std::time(nullptr));
 EnrollmentChallenge c{};c.cluster[0]=1;c.slot=3;c.nonce[0]=9;c.certificate=fp.certificate;c.expires=now+120;
 auto proof=sign(leafKey.get(),c);
 auto verify=[&](const EnrollmentChallenge& q,const std::vector<unsigned char>& sig){
  return verify_enrollment(trust.get(),leaf.get(),c.cluster,q,sig,now,verified);
 };
 assert(verify(c,proof)&&verified.certificate==fp.certificate&&verified.publicKey==fp.publicKey);
 assert(!verify(c,sign(otherKey.get(),c)));
 auto changed=c;changed.slot=4;assert(!verify(changed,proof));
 changed=c;changed.expected=1;assert(!verify(changed,proof));
 changed=c;changed.action=Action::stage;assert(!verify(changed,proof));
 changed=c;changed.nonce[1]=7;assert(!verify(changed,proof));
 changed=c;changed.cluster[0]=2;assert(!verify(changed,sign(leafKey.get(),changed)));
 changed=c;changed.expires=now;assert(!verify(changed,sign(leafKey.get(),changed)));
 changed=c;changed.expires=now+301;assert(!verify(changed,sign(leafKey.get(),changed)));
 assert(!verify_enrollment(empty.get(),leaf.get(),c.cluster,c,proof,now,verified));
 assert(!verify_enrollment(trust.get(),reissued.get(),c.cluster,c,proof,now,verified));
 ChallengeStore challenges(c.cluster);
 EnrollmentChallenge issued{},consumed{};
 assert(challenges.issue("admin",3,0,Action::enroll,fp.certificate,now,issued));
 auto signedChallenge=sign(leafKey.get(),issued);
 assert(!challenges.verify_once("other",issued.nonce,trust.get(),leaf.get(),signedChallenge,now,consumed,verified));
 assert(challenges.verify_once("admin",issued.nonce,trust.get(),leaf.get(),signedChallenge,now,consumed,verified));
 assert(!challenges.verify_once("admin",issued.nonce,trust.get(),leaf.get(),signedChallenge,now,consumed,verified));
 assert(challenges.issue("admin",3,0,Action::enroll,fp.certificate,now,issued));
 assert(!challenges.verify_once("admin",issued.nonce,trust.get(),leaf.get(),sign(otherKey.get(),issued),now,consumed,verified));
 assert(!challenges.verify_once("admin",issued.nonce,trust.get(),leaf.get(),sign(leafKey.get(),issued),now,consumed,verified));
 assert(challenges.issue("admin",3,0,Action::enroll,fp.certificate,now,issued,1));
 assert(!challenges.consume("admin",issued.nonce,now+1,consumed));
 assert(!challenges.issue("admin",3,0,Action::enroll,fp.certificate,now,issued,301));
 assert(challenges.issue("admin",3,0,Action::stage,fp.certificate,now,issued));
 std::atomic<int> wins{0};
 auto attempt=[&]{EnrollmentChallenge local{};if(challenges.consume("admin",issued.nonce,now,local))++wins;};
 std::thread a(attempt),b(attempt);a.join();b.join();assert(wins==1);
 for(unsigned i=0;i<256;++i)assert(challenges.issue("admin",3,0,Action::stage,fp.certificate,now,issued));
 assert(!challenges.issue("admin",3,0,Action::stage,fp.certificate,now,issued));
 assert(challenges.issue("admin",3,0,Action::stage,fp.certificate,now+120,issued));
 ChallengeStore restarted(c.cluster);
 assert(!restarted.consume("admin",issued.nonce,now+120,consumed));
}
