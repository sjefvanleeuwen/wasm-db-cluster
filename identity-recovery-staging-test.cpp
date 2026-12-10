// Link the actual native snapshot installer and Raft journal serializer.
#define RAFTDB_RECOVERY_STAGING_TEST
#include "native-raft-runtime.cpp"
#include <cassert>
#include <functional>
#include <openssl/ec.h>
using namespace raft_identity;
using Key=std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)>;
using Cert=std::unique_ptr<X509,decltype(&X509_free)>;
static Key test_key(){
 std::unique_ptr<EVP_PKEY_CTX,decltype(&EVP_PKEY_CTX_free)> c(EVP_PKEY_CTX_new_id(EVP_PKEY_EC,nullptr),EVP_PKEY_CTX_free);
 assert(c&&EVP_PKEY_keygen_init(c.get())==1&&EVP_PKEY_CTX_set_ec_paramgen_curve_nid(c.get(),NID_X9_62_prime256v1)==1);
 EVP_PKEY* p=nullptr;assert(EVP_PKEY_keygen(c.get(),&p)==1);return Key(p,EVP_PKEY_free);
}
static void test_extension(X509* cert,int nid,const char* value){
 auto* e=X509V3_EXT_conf_nid(nullptr,nullptr,nid,const_cast<char*>(value));
 assert(e&&X509_add_ext(cert,e,-1)==1);X509_EXTENSION_free(e);
}
static Cert test_cert(EVP_PKEY* k,X509* issuer,EVP_PKEY* signer,bool ca,long serial){
 Cert x(X509_new(),X509_free);assert(x);
 assert(X509_set_version(x.get(),2)==1&&ASN1_INTEGER_set(X509_get_serialNumber(x.get()),serial)==1);
 assert(X509_gmtime_adj(X509_getm_notBefore(x.get()),-60)&&X509_gmtime_adj(X509_getm_notAfter(x.get()),3600));
 assert(X509_set_pubkey(x.get(),k)==1);
 auto* name=X509_get_subject_name(x.get());const char* cn=ca?"Raft test CA":"Raft node";
 assert(X509_NAME_add_entry_by_txt(name,"CN",MBSTRING_ASC,reinterpret_cast<const unsigned char*>(cn),-1,-1,0)==1);
 assert(X509_set_issuer_name(x.get(),issuer?X509_get_subject_name(issuer):name)==1);
 test_extension(x.get(),NID_basic_constraints,ca?"critical,CA:TRUE":"critical,CA:FALSE");
 test_extension(x.get(),NID_key_usage,ca?"critical,keyCertSign,cRLSign":"critical,digitalSignature");
 if(!ca)test_extension(x.get(),NID_ext_key_usage,"serverAuth,clientAuth");
 assert(X509_sign(x.get(),signer,EVP_sha256())>0);return x;
}

static void rejected(const std::function<void()>& f){
 bool failed=false;try{f();}catch(const std::exception&){failed=true;}assert(failed);
}
int main(){
 auto caKey=test_key(),authority=test_key();auto ca=test_cert(caKey.get(),nullptr,caKey.get(),true,1);
 std::unique_ptr<X509_STORE,decltype(&X509_STORE_free)> trust(X509_STORE_new(),X509_STORE_free);
 assert(trust&&X509_STORE_add_cert(trust.get(),ca.get())==1);
 std::vector<Key> keys;std::vector<Cert> certificates;std::array<Pin,slots> pins{},keyPins{};
 for(unsigned i=0;i<5;++i){
  keys.push_back(test_key());certificates.push_back(test_cert(keys.back().get(),ca.get(),caKey.get(),false,2+i));
  VerifiedCredential fp{};assert(credential_fingerprints(certificates.back().get(),fp));
  if(i<4){pins[i]=fp.certificate;keyPins[i]=fp.publicKey;}
 }
 Registry genesis;Pin cluster{},nonce{};cluster[0]=1;nonce[0]=2;
 assert(genesis.bootstrap(cluster,pins,keyPins,15));auto registry=genesis;
 RecoveryFloor floor{};floor.cluster=cluster;floor.nonce=nonce;floor.slot=3;floor.allowed=15;
 floor.previousCertificate=pins[3];floor.previousPublicKey=keyPins[3];floor.epochs={1,1,1,1,0,0,0};
 floor.configIndex=2;floor.commit=8;floor.term=5;
 VerifiedCredential replacement{};assert(credential_fingerprints(certificates[4].get(),replacement));
 assert(registry.apply({3,1,Action::stage,replacement.certificate,replacement.publicKey},7));
 assert(registry.apply({3,2,Action::activate,replacement.certificate},7));
 using J=nlohmann::json;
 const J fence={{"op","secFence"},{"actor","root"},{"identityIntent",{
  {"op","identityActivate"},{"slot",3},{"expectedEpoch","2"},
  {"stagedFingerprint",raft_pipe::hex(replacement.certificate.data(),replacement.certificate.size())}}}};
 J payload={{"v",1},{"index",10},{"term",4},{"state",0},
  {"transactions",J::array({J::array({6,100,1100,0}),J::array({8,101,1101,0})})},
  {"versions",J::array({J::array({1,"facts","A",0,nullptr,8,nullptr,"{\"v\":1}"})})},
  {"receipts",J::array({J::array({100,6,fence.dump(),"applied"}),J::array({101,8,"{}","applied"})})},
  {"membership",{7,0,9}},{"identityRegistry",registry.snapshot()},{"replicatedIdentityCompletions",{7}}};
 auto now=static_cast<std::uint64_t>(std::time(nullptr));
 auto prepare=[&](Db& db,const J& p,bool wrongKey=false){
  auto exported=J{{"format","raftdb-recovery-checkpoint-v1"},{"sourceSlot",0},{"currentTerm",5},{"snapshot",p.dump()}}.dump();
  RecoveryCheckpoint c{};RecoveryManifest m{};RecoveryMessage bytes{};
  assert(parse_recovery_checkpoint(exported,c)&&checkpoint_manifest(c,3,nonce,now,now+120,m)&&recovery_message(m,bytes));
  std::vector<unsigned char> rootSig,a,b;
  assert(sign_recovery_message(authority.get(),bytes,rootSig));
  assert(endorse_recovery_checkpoint(c,m,certificates[0].get(),keys[0].get(),now,a));
  c.source=1;assert(endorse_recovery_checkpoint(c,m,certificates[1].get(),keys[1].get(),now,b));
  std::vector<RecoveryEndorsement> votes={{0,certificates[0].get(),a},{1,certificates[1].get(),b}};
  stage_verified_recovery(db,exported,m,floor,2,genesis,authority.get(),rootSig,trust.get(),votes,certificates[4].get(),keys[wrongKey?3:4].get(),now);
 };
 Db db(":memory:");db.init();
 rejected([&]{prepare(db,payload,true);});assert(db.scalar("SELECT COUNT(*) FROM temporal_transactions")==0);
 auto malformed=payload;malformed["versions"][0][5]=7;
 rejected([&]{prepare(db,malformed);});
 assert(db.scalar("PRAGMA application_id")==FORMAT&&db.scalar("SELECT COUNT(*) FROM temporal_transactions")==0);
 assert(db.scalar("SELECT COUNT(*) FROM sqlite_schema WHERE name='recovery_staging'")==0);
 prepare(db,payload);
 assert(db.scalar("PRAGMA application_id")==1380205110);
 assert(db.scalar("SELECT COUNT(*) FROM temporal_transactions")==2&&db.scalar("SELECT COUNT(*) FROM temporal_versions")==1);
 assert(db.scalar("SELECT COUNT(*) FROM local_receipts")==2);
 assert(db.scalar("SELECT replicated FROM identity_operation_completions WHERE proposal_index=7")==1);
 assert(db.scalar("SELECT COUNT(*) FROM sqlite_schema WHERE name LIKE 'native_raft_%'")==0);
 rejected([&]{db.init();});rejected([&]{prepare(db,payload);});
 Statement s(db.db,"SELECT journal FROM recovery_staging");assert(s.row());
 auto* raw=sqlite3_column_blob(s.s,0);auto size=sqlite3_column_bytes(s.s,0);
 assert(raw&&size>0&&size<=state_capacity());

 // Migrate an audit table created before receipts became part of the shared
 // checkpoint. Preserve its local evidence when a different voter compacts.
 Db legacy(":memory:");legacy.init();
 legacy.exec("CREATE TABLE identity_operation_completions(proposal_index INTEGER PRIMARY KEY)");
 auto older=payload;older.erase("replicatedIdentityCompletions");older["identityCompletions"]={7};
 install_application(legacy,Snapshot{10,4,0,older.dump()});
 assert(legacy.scalar("SELECT replicated FROM identity_operation_completions WHERE proposal_index=7")==0);
 older.erase("identityCompletions");older["index"]=11;
 install_application(legacy,Snapshot{11,4,0,older.dump()});
 assert(legacy.scalar("SELECT replicated FROM identity_operation_completions WHERE proposal_index=7")==0);
 // Actual kernel restore was independently verified by the kernel test;
 // staging does not instantiate a host or call network/persistence callbacks.
}
