// Proof of possession regression tests using real OpenSSL signatures and CA.
#include "identity-recovery-checkpoint.h"
#include <cassert>
#include <string>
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
static std::vector<unsigned char> sign(EVP_PKEY* key,const RecoveryManifest& manifest){
 RecoveryMessage message{};assert(recovery_message(manifest,message));
 std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> md(EVP_MD_CTX_new(),EVP_MD_CTX_free);
 assert(md&&EVP_DigestSignInit(md.get(),nullptr,EVP_sha256(),nullptr,key)==1);
 std::size_t n=0;assert(EVP_DigestSign(md.get(),nullptr,&n,message.data(),message.size())==1);
 std::vector<unsigned char> signature(n);
 assert(EVP_DigestSign(md.get(),signature.data(),&n,message.data(),message.size())==1);
 signature.resize(n);return signature;
}
int main(){
 auto caKey=key(),authority=key(),untrustedAuthority=key();
 auto ca=cert(caKey.get(),nullptr,caKey.get(),true,1);
 std::unique_ptr<X509_STORE,decltype(&X509_STORE_free)> trust(X509_STORE_new(),X509_STORE_free);
 assert(trust&&X509_STORE_add_cert(trust.get(),ca.get())==1);
 std::vector<Key> keys;std::vector<Cert> certificates;
 std::array<Pin,slots> pins{},keyPins{};
 for(unsigned i=0;i<5;++i){
  keys.push_back(key());certificates.push_back(cert(keys.back().get(),ca.get(),caKey.get(),false,2+i));
  VerifiedCredential fp{};assert(credential_fingerprints(certificates.back().get(),fp));
  if(i<4){pins[i]=fp.certificate;keyPins[i]=fp.publicKey;}
 }
 Registry registry;Pin cluster{},nonce{};cluster[0]=1;nonce[0]=2;
 assert(registry.bootstrap(cluster,pins,keyPins,15));
 RecoveryFloor floor{};floor.cluster=cluster;floor.nonce=nonce;floor.slot=3;floor.allowed=15;
 floor.previousCertificate=pins[3];floor.previousPublicKey=keyPins[3];floor.epochs={1,1,1,1,0,0,0};
 floor.configIndex=2;floor.commit=8;floor.term=4;
 VerifiedCredential replacement{};assert(credential_fingerprints(certificates[4].get(),replacement));
 assert(registry.apply({3,1,Action::stage,replacement.certificate,replacement.publicKey},7));
 assert(registry.apply({3,2,Action::activate,replacement.certificate},7));
 std::string snapshot="example checkpoint bytes";
 RecoveryManifest manifest{};manifest.cluster=cluster;manifest.nonce=nonce;manifest.slot=3;manifest.voters=7;
 manifest.epoch=3;manifest.certificate=replacement.certificate;manifest.publicKey=replacement.publicKey;
 manifest.configIndex=9;manifest.checkpointIndex=10;manifest.checkpointTerm=4;manifest.currentTerm=5;
 auto now=static_cast<std::uint64_t>(std::time(nullptr));manifest.issued=now;manifest.expires=now+120;
 assert(recovery_digest(snapshot.data(),snapshot.size(),manifest.snapshotDigest));
 auto encoded=registry.snapshot();assert(recovery_digest(encoded.data(),encoded.size(),manifest.registryDigest));
 auto rootSig=sign(authority.get(),manifest);
 std::vector<RecoveryEndorsement> endorsements={{0,certificates[0].get(),sign(keys[0].get(),manifest)},{1,certificates[1].get(),sign(keys[1].get(),manifest)}};
 auto verify=[&](const RecoveryManifest& m,const RecoveryFloor& f,const Registry& r,const std::string& snap,EVP_PKEY* root,const std::vector<unsigned char>& sig,const std::vector<RecoveryEndorsement>& votes,std::uint64_t time){
  return verify_recovery_bundle(m,f,r,snap.data(),snap.size(),root,sig,trust.get(),votes,time);
 };
 assert(verify(manifest,floor,registry,snapshot,authority.get(),rootSig,endorsements,now));
 assert(!verify(manifest,floor,registry,snapshot+"!",authority.get(),rootSig,endorsements,now));
 assert(!verify(manifest,floor,registry,snapshot,untrustedAuthority.get(),rootSig,endorsements,now));
 assert(!verify(manifest,floor,registry,snapshot,authority.get(),rootSig,endorsements,now+120));
 auto votes=endorsements;votes.pop_back();
 assert(!verify(manifest,floor,registry,snapshot,authority.get(),rootSig,votes,now));
 votes=endorsements;votes[1]=votes[0];
 assert(!verify(manifest,floor,registry,snapshot,authority.get(),rootSig,votes,now));
 votes=endorsements;votes[1].certificate=certificates[2].get();
 assert(!verify(manifest,floor,registry,snapshot,authority.get(),rootSig,votes,now));
 votes=endorsements;votes[1].signature[0]^=1;
 assert(!verify(manifest,floor,registry,snapshot,authority.get(),rootSig,votes,now));
 auto local=floor;local.term=6;
 assert(!verify(manifest,local,registry,snapshot,authority.get(),rootSig,endorsements,now));
 local=floor;local.commit=11;
 assert(!verify(manifest,local,registry,snapshot,authority.get(),rootSig,endorsements,now));
 local=floor;local.epochs[3]=3;
 assert(!verify(manifest,local,registry,snapshot,authority.get(),rootSig,endorsements,now));
 local=floor;local.nonce[1]=3;
 assert(!verify(manifest,local,registry,snapshot,authority.get(),rootSig,endorsements,now));
 local=floor;local.previousPublicKey=replacement.publicKey;
 assert(!verify(manifest,local,registry,snapshot,authority.get(),rootSig,endorsements,now));
 auto m=manifest;m.voters=15;RecoveryMessage bytes{};assert(!recovery_message(m,bytes));
 m=manifest;m.checkpointIndex=11;
 assert(!verify(m,floor,registry,snapshot,authority.get(),rootSig,endorsements,now));
 using J=nlohmann::json;
 auto payload=J{{"v",1},{"index",10},{"term",4},{"state",0},{"transactions",J::array()},
  {"versions",J::array()},{"receipts",J::array()},{"membership",{7,0,9}},{"identityRegistry",registry.snapshot()}};
 auto exported=J{{"format","raftdb-recovery-checkpoint-v1"},{"sourceSlot",0},{"currentTerm",5},{"snapshot",payload.dump()}};
 RecoveryCheckpoint checkpoint{};assert(parse_recovery_checkpoint(exported.dump(),checkpoint));
 RecoveryManifest fromExport{};assert(checkpoint_manifest(checkpoint,3,nonce,now,now+120,fromExport));
 RecoveryMessage wire{};assert(recovery_message(fromExport,wire));
 RecoveryManifest decoded{};assert(decode_recovery_message(wire,decoded));
 RecoveryMessage reencoded{};assert(recovery_message(decoded,reencoded)&&reencoded==wire);
 auto corrupt=wire;corrupt[3]=9;assert(!decode_recovery_message(corrupt,decoded));
 assert(!checkpoint_manifest(checkpoint,0,nonce,now,now+120,decoded));
 std::vector<unsigned char> endorsement;
 assert(endorse_recovery_checkpoint(checkpoint,fromExport,certificates[0].get(),keys[0].get(),now,endorsement));
 assert(recovery_signature(keys[0].get(),wire,endorsement));
 assert(!endorse_recovery_checkpoint(checkpoint,fromExport,certificates[1].get(),keys[1].get(),now,endorsement));
 assert(!endorse_recovery_checkpoint(checkpoint,fromExport,certificates[0].get(),keys[1].get(),now,endorsement));
 assert(!endorse_recovery_checkpoint(checkpoint,fromExport,certificates[0].get(),keys[0].get(),now+120,endorsement));
 exported["sourceSlot"]=1;RecoveryCheckpoint second{};assert(parse_recovery_checkpoint(exported.dump(),second));
 std::vector<unsigned char> secondSig;assert(endorse_recovery_checkpoint(second,fromExport,certificates[1].get(),keys[1].get(),now,secondSig));
 std::vector<unsigned char> authoritySig;assert(sign_recovery_message(authority.get(),wire,authoritySig));
 std::vector<RecoveryEndorsement> signedExports={{0,certificates[0].get(),endorsement},{1,certificates[1].get(),secondSig}};
 assert(verify(fromExport,floor,registry,checkpoint.snapshot,authority.get(),authoritySig,signedExports,now));
 for(auto key:{"identityCompletions","replicatedIdentityCompletions"}){
  payload[key]={2,10};
  exported["snapshot"]=payload.dump();
  assert(parse_recovery_checkpoint(exported.dump(),second));
  assert(checkpoint_manifest(second,3,nonce,now,now+120,decoded)&&decoded.snapshotDigest!=fromExport.snapshotDigest);
  for(const auto& invalid:{J{{"index",2}},J{2,11},J{2,2},J{3,2},J{2.0}}){
   payload[key]=invalid;
   exported["snapshot"]=payload.dump();
   assert(!parse_recovery_checkpoint(exported.dump(),second));
  }
  payload.erase(key);
 }
 payload["identityCompletions"]={2};payload["replicatedIdentityCompletions"]={10};
 exported["snapshot"]=payload.dump();assert(parse_recovery_checkpoint(exported.dump(),second));
 payload.erase("identityCompletions");payload.erase("replicatedIdentityCompletions");
 payload["state"]=1;exported["snapshot"]=payload.dump();assert(parse_recovery_checkpoint(exported.dump(),second));
 assert(!endorse_recovery_checkpoint(second,fromExport,certificates[1].get(),keys[1].get(),now,secondSig));
 payload["membership"]={7,15,9};exported["snapshot"]=payload.dump();assert(!parse_recovery_checkpoint(exported.dump(),second));
}

