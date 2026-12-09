#pragma once
// Included only by the experimental native executable, after the database
// and staging helpers. Offline tooling for either native or Wasmer journals.
#include <sys/stat.h>
#include <sys/syscall.h>
#include <fstream>
static std::string recovery_hex(const unsigned char* p,std::size_t n){return raft_pipe::hex(p,n);}
static std::uint64_t recovery_decimal(const std::string& value){
 if(value.empty()||value.size()>20||value.find_first_not_of("0123456789")!=std::string::npos)throw std::runtime_error("Invalid recovery timestamp");
 auto result=std::stoull(value);if(std::to_string(result)!=value)throw std::runtime_error("Noncanonical recovery timestamp");
 return result;
}
static std::uint64_t recovery_now(){
#if defined(RAFTDB_RECOVERY_FAULT_TEST)
 if(const char* override=std::getenv("RAFTDB_TEST_RECOVERY_TIME"))return recovery_decimal(override);
#endif
 auto t=std::time(nullptr);if(t<=0)throw std::runtime_error("Recovery clock unavailable");return static_cast<std::uint64_t>(t);
}
static std::string recovery_read_private(const char* path){
 int fd=open(path,O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);
 if(fd<0)throw std::runtime_error("Cannot open recovery bundle");
 struct Guard{int fd;~Guard(){close(fd);}} g{fd};
 struct stat st{};if(fstat(fd,&st)||!S_ISREG(st.st_mode)||st.st_uid!=geteuid()||(st.st_mode&0077)||st.st_size<=0||st.st_size>8*1024*1024)throw std::runtime_error("Recovery bundle must be a private regular file within size limit");
 std::string result;char b[8192];for(;;){auto n=read(fd,b,sizeof b);if(n<0&&errno==EINTR)continue;if(n<0)throw std::runtime_error("Recovery bundle read failed");if(!n)break;result.append(b,n);if(result.size()>8*1024*1024)throw std::runtime_error("Recovery bundle size limit");}
 return result;
}
static std::vector<unsigned char> recovery_unhex(const nlohmann::json& j,std::size_t max){
 auto s=j.get<std::string>();if(s.empty()||s.size()%2||s.size()/2>max||s.find_first_not_of("0123456789abcdef")!=std::string::npos)throw std::runtime_error("Invalid recovery hex");
 std::vector<unsigned char> b(s.size()/2);for(std::size_t i=0;i<b.size();++i)b[i]=static_cast<unsigned char>(16*raft_pipe::nibble(s[2*i])+raft_pipe::nibble(s[2*i+1]));return b;
}
static auto recovery_cert_file(const std::string& path){
 std::unique_ptr<FILE,decltype(&fclose)> f(fopen(path.c_str(),"rb"),&fclose);
 std::unique_ptr<X509,decltype(&X509_free)> x(f?PEM_read_X509(f.get(),nullptr,nullptr,nullptr):nullptr,X509_free);
 if(!x)throw std::runtime_error("Cannot read recovery certificate");return x;
}
static auto recovery_key_file(const std::string& path,bool privateKey){
 std::unique_ptr<FILE,decltype(&fclose)> f(fopen(path.c_str(),"rb"),&fclose);
 auto noPassword=[](char*,int,int,void*)->int{return 0;};
 std::unique_ptr<EVP_PKEY,decltype(&EVP_PKEY_free)> k(f?(privateKey?PEM_read_PrivateKey(f.get(),nullptr,noPassword,nullptr):PEM_read_PUBKEY(f.get(),nullptr,nullptr,nullptr)):nullptr,EVP_PKEY_free);
 if(!k)throw std::runtime_error("Cannot read recovery key");return k;
}
static std::pair<std::string,std::string> recovery_genesis_manifests(const std::string& dir,unsigned emptySlots){
 std::string pins="tls13:",keys="tls13:";
 for(int i=0;i<7;++i){
  if(emptySlots&(1u<<i)){pins+=std::string(64,'0')+":";keys+=std::string(64,'0')+":";continue;}
  auto cert=recovery_cert_file(dir+"/node"+std::to_string(i)+".pem");raft_identity::VerifiedCredential p{};
  if(!raft_identity::credential_fingerprints(cert.get(),p))throw std::runtime_error("Invalid genesis certificate");
  pins+=recovery_hex(p.certificate.data(),32)+":";keys+=recovery_hex(p.publicKey.data(),32)+":";
 }
 return {pins,keys};
}
static void recovery_absent(const std::string& path){
 struct stat st{};if(lstat(path.c_str(),&st)==0||errno!=ENOENT)throw std::runtime_error("Recovery destination or sidecar exists");
}
// Hash the exact closed SQLite file, not just its application snapshot.
static std::string recovery_file_digest(const std::string& path){
 int fd=open(path.c_str(),O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK);
 if(fd<0)throw std::runtime_error("Recovery publication file unavailable");
 struct Guard{int fd;~Guard(){close(fd);}} g{fd};
 struct stat st{};if(fstat(fd,&st)||!S_ISREG(st.st_mode)||st.st_uid!=geteuid()||st.st_nlink!=1||(st.st_mode&0077)||st.st_size<=0||st.st_size>64*1024*1024)
  throw std::runtime_error("Invalid private recovery publication file");
 std::unique_ptr<EVP_MD_CTX,decltype(&EVP_MD_CTX_free)> md(EVP_MD_CTX_new(),EVP_MD_CTX_free);
 if(!md||EVP_DigestInit_ex(md.get(),EVP_sha256(),nullptr)!=1)throw std::runtime_error("Recovery file digest init failed");
 unsigned char b[8192];std::size_t total=0;
 for(;;){auto n=read(fd,b,sizeof b);if(n<0&&errno==EINTR)continue;if(n<0)throw std::runtime_error("Recovery file read failed");if(!n)break;
  total+=static_cast<std::size_t>(n);if(total>64u*1024u*1024u||EVP_DigestUpdate(md.get(),b,n)!=1)throw std::runtime_error("Recovery file digest failed");}
 raft_identity::Pin digest{};unsigned len=0;
 if(total!=static_cast<std::size_t>(st.st_size)||EVP_DigestFinal_ex(md.get(),digest.data(),&len)!=1||len!=digest.size())throw std::runtime_error("Recovery file digest failed");
 if(fsync(fd))throw std::runtime_error("Recovery file sync failed");
 return recovery_hex(digest.data(),digest.size());
}
static bool recovery_exists(const std::string& path){
 struct stat st{};if(lstat(path.c_str(),&st)==0)return true;if(errno!=ENOENT)throw std::runtime_error("Recovery path stat failed");return false;
}
// CI-only interruption points. Ordinary experimental builds do not expose
// a fault injection environment variable.
static void recovery_test_interrupt(const char* boundary){
#if defined(RAFTDB_RECOVERY_FAULT_TEST)
 const char* configured=std::getenv("RAFTDB_TEST_RECOVERY_INTERRUPT");
 if(configured&&std::string(configured)==boundary)_exit(86);
#else
 (void)boundary;
#endif
}
static raft_identity::RecoveryManifest recovery_manifest(const nlohmann::json& j){
 using namespace raft_identity;
 RecoveryMessage wire{};auto raw=recovery_unhex(j,wire.size());RecoveryManifest m{};
 if(raw.size()!=wire.size())throw std::runtime_error("Invalid recovery manifest length");
 std::copy(raw.begin(),raw.end(),wire.begin());
 if(!decode_recovery_message(wire,m))throw std::runtime_error("Invalid recovery manifest");
 return m;
}
static raft_identity::RecoveryManifest pending_recovery_manifest(
 const nlohmann::json& pending,int slot,const raft_identity::Pin& cluster){
 if(!pending.is_object()||pending.size()!=8)throw std::runtime_error("Invalid pending recovery publication");
 auto m=recovery_manifest(pending.at("manifest"));
 if(m.slot!=static_cast<unsigned>(slot)||m.cluster!=cluster)throw std::runtime_error("Invalid pending recovery target");
 return m;
}
static bool check_recovery_publication(const std::string& destination,const nlohmann::json& pending){
 auto scratch=pending.at("scratch").get<std::string>(),digest=pending.at("fileDigest").get<std::string>();
 auto prefix=destination+".recover-";
 if(scratch.rfind(prefix,0)!=0||scratch.size()!=prefix.size()+6||scratch.substr(prefix.size()).find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789")!=std::string::npos)
  throw std::runtime_error("Invalid pending scratch path");
 if(digest.size()!=64||digest.find_first_not_of("0123456789abcdef")!=std::string::npos)throw std::runtime_error("Invalid pending file digest");
 for(const char* suffix:{"-wal","-shm","-journal"}){recovery_absent(destination+suffix);recovery_absent(scratch+suffix);}
 bool published=recovery_exists(destination),prepared=recovery_exists(scratch);
 if(published==prepared||recovery_file_digest(published?destination:scratch)!=digest)throw std::runtime_error("Pending recovery file missing, ambiguous or changed");
 return published;
}
static void recovery_complete_publication(NativeIdentityFence& fence,const nlohmann::json& pending,int slot,const raft_identity::Pin& cluster){
 using namespace raft_identity;using J=nlohmann::json;namespace fs=std::filesystem;
 const auto m=pending_recovery_manifest(pending,slot,cluster);const auto now=recovery_now();
 if(now<m.issued||now>=m.expires)throw std::runtime_error("Pending recovery authorization expired or invalid");
 auto destination=fence.path(),scratch=pending.at("scratch").get<std::string>();
 const bool published=check_recovery_publication(destination,pending);
 RecoveryMessage wire{};
 if(!recovery_message(m,wire))throw std::runtime_error("Invalid pending manifest");
 auto parent=fs::path(destination).parent_path().string();
 int directory=open(parent.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
 if(directory<0)throw std::runtime_error("Recovery destination directory unavailable");
 struct Dir{int fd;~Dir(){close(fd);}} guard{directory};
 struct stat ds{};if(fstat(directory,&ds)||ds.st_uid!=geteuid()||(ds.st_mode&0022))throw std::runtime_error("Recovery destination requires an owner-controlled directory");
 std::array<std::uint64_t,slots> epochs{};std::array<std::string,slots> certs{},keys{};
 for(const char* name:{"epochs","activeCertificates","activeKeys"})if(!pending.at(name).is_array()||pending.at(name).size()!=slots)throw std::runtime_error("Invalid pending credential floor");
 for(unsigned i=0;i<slots;++i){
  auto value=pending.at("epochs")[i].get<std::string>();epochs[i]=std::stoull(value);
  if(std::to_string(epochs[i])!=value)throw std::runtime_error("Invalid pending epoch");
  certs[i]=pending.at("activeCertificates")[i].get<std::string>();keys[i]=pending.at("activeKeys")[i].get<std::string>();
 }
 if(!pending.at("allowed").is_number_integer()||pending.at("allowed").get<double>()<0||pending.at("allowed").get<double>()>127||
    !pending.at("vote").is_number_integer()||pending.at("vote").get<double>()< -1||pending.at("vote").get<double>()>=slots)
  throw std::runtime_error("Invalid pending hard state");
 unsigned allowed=pending.at("allowed").get<unsigned>();int vote=pending.at("vote").get<int>();
 if(epochs[slot]!=m.epoch||certs[slot]!=recovery_hex(m.certificate.data(),32)||keys[slot]!=recovery_hex(m.publicKey.data(),32)||(m.voters&~allowed)||!(allowed&(1u<<slot)))
  throw std::runtime_error("Pending credential binding mismatch");
 Pin manifestDigest{};if(!recovery_digest(wire.data(),wire.size(),manifestDigest))throw std::runtime_error("Recovery manifest digest failed");
 fence.authorize_recovery_publication(recovery_hex(m.nonce.data(),32),recovery_hex(manifestDigest.data(),32),now,epochs,m.configIndex,allowed,m.currentTerm,vote,m.checkpointIndex,certs,keys,m.firstEnrollment);
 recovery_test_interrupt("after-floors");
 if(!published){
#if defined(SYS_renameat2)
  if(syscall(SYS_renameat2,AT_FDCWD,scratch.c_str(),AT_FDCWD,destination.c_str(),1u)!=0)throw std::runtime_error("Atomic no-replace recovery publication failed");
#else
  throw std::runtime_error("Atomic no-replace recovery publication unsupported");
#endif
 }
 recovery_test_interrupt("after-rename");
 if(fsync(directory))throw std::runtime_error("Recovery destination sync failed");
 fence.finish_recovery_publication();
 std::cout<<J{{"published",true},{"slot",slot},{"checkpointIndex",m.checkpointIndex},{"voting",false},{"networkStarted",false}}.dump()<<"\n";
}
static void verify_recovery_renewal(const raft_identity::RecoveryManifest& prior,const raft_identity::RecoveryManifest& renewed,
 const raft_identity::RecoveryCheckpoint& checkpoint,const raft_identity::Registry& genesis,const std::string& genesisBinding,
 EVP_PKEY* authority,const std::vector<unsigned char>& authoritySignature,X509_STORE* trust,
 const std::vector<raft_identity::RecoveryEndorsement>& votes,X509* cert,EVP_PKEY* key,std::uint64_t now){
 using namespace raft_identity;
 auto expected=prior;expected.nonce=renewed.nonce;expected.issued=renewed.issued;expected.expires=renewed.expires;
 RecoveryMessage exact{},actual{};VerifiedCredential local{};
 const auto payload=checkpoint_payload(checkpoint);
 if(now<prior.expires||renewed.issued<prior.expires||renewed.nonce==prior.nonce||
    checkpoint.genesisBinding!=genesisBinding||!checkpoint.registry.extends(genesis)||
    checkpoint.index!=renewed.checkpointIndex||checkpoint.term!=renewed.checkpointTerm||checkpoint.currentTerm!=renewed.currentTerm||
    checkpoint.voters!=renewed.voters||checkpoint.configIndex!=renewed.configIndex||
    !recovery_message(expected,exact)||!recovery_message(renewed,actual)||exact!=actual||
    !cert||!key||X509_check_private_key(cert,key)!=1||!credential_fingerprints(cert,local)||
    local.certificate!=renewed.certificate||local.publicKey!=renewed.publicKey||
    !verify_recovery_attestation(renewed,checkpoint.registry,payload.data(),payload.size(),authority,authoritySignature,trust,votes,now))
  throw std::runtime_error("Recovery renewal authorization rejected");
 verify_recovery_leaf(cert,trust,now);
}
static int offline_recovery_main(int argc,char** argv){
 using namespace raft_identity;using J=nlohmann::json;
 std::string op=argv[1];
 if(op=="--recovery-manifest"||op=="--enrollment-manifest"||op=="--recovery-endorse"){
  bool manifest=op!="--recovery-endorse";
  if(argc!=(manifest?7:6))throw std::runtime_error("Usage: --recovery-manifest|--enrollment-manifest CHECKPOINT SLOT NONCE ISSUED EXPIRES; --recovery-endorse CHECKPOINT MANIFEST_HEX CERT KEY");
  RecoveryCheckpoint c{};if(!parse_recovery_checkpoint(recovery_read_private(argv[2]),c))throw std::runtime_error("Invalid local recovery checkpoint");
  RecoveryManifest m{};RecoveryMessage bytes{};
  auto now=recovery_now();
  if(manifest){
   unsigned slot=static_cast<unsigned>(integer(argv[3],0,6));
   auto issued=recovery_decimal(argv[5]),expires=recovery_decimal(argv[6]);
   if(now<issued||now>=expires||!checkpoint_manifest(c,slot,identity_pin(argv[4]),issued,expires,m,op=="--enrollment-manifest")||!recovery_message(m,bytes))throw std::runtime_error("Recovery manifest construction rejected");
   std::cout<<J{{"manifest",recovery_hex(bytes.data(),bytes.size())},{"slot",slot},{"checkpointIndex",m.checkpointIndex}}.dump()<<"\n";
  }else{
   auto raw=recovery_unhex(J(argv[3]),bytes.size());
   if(raw.size()!=bytes.size())throw std::runtime_error("Invalid recovery manifest length");
   std::copy(raw.begin(),raw.end(),bytes.begin());
   auto cert=recovery_cert_file(argv[4]);auto key=recovery_key_file(argv[5],true);
   std::vector<unsigned char> signature;
   if(!decode_recovery_message(bytes,m)||!endorse_recovery_checkpoint(c,m,cert.get(),key.get(),now,signature))throw std::runtime_error("Recovery endorsement rejected");
   int size=i2d_X509(cert.get(),nullptr);
   if(size<=0||size>16384)throw std::runtime_error("Recovery signer certificate size");
   std::vector<unsigned char> der(static_cast<std::size_t>(size));auto* out=der.data();
   if(i2d_X509(cert.get(),&out)!=size)throw std::runtime_error("Recovery signer certificate encoding failed");
   std::cout<<J{{"slot",c.source},{"certificateDer",recovery_hex(der.data(),der.size())},{"signature",recovery_hex(signature.data(),signature.size())}}.dump()<<"\n";
  }
  return 0;
 }
 bool firstEnrollment=op=="--enrollment-challenge"||op=="--enrollment-import";
 bool renew=op=="--recovery-renew"||op=="--recovery-renew-challenge";
 bool challenge=op=="--recovery-challenge"||op=="--enrollment-challenge"||op=="--recovery-renew-challenge";
 bool resume=op=="--recovery-resume";
 if(!firstEnrollment&&!challenge&&!resume&&!renew&&op!="--recovery-import")throw std::runtime_error("Unknown offline identity command");
 if(argc!=((challenge||resume)?8:13))
  throw std::runtime_error("Usage: --{recovery,enrollment}-challenge|--recovery-resume|--recovery-renew-challenge DB SLOT INITIAL PORT native|wasmer PIN_DIR; --{recovery,enrollment}-import|--recovery-renew DB SLOT INITIAL PORT native|wasmer PIN_DIR CA CERT KEY AUTHORITY_PUBLIC_KEY BUNDLE");
 const char* rotation=std::getenv("RAFTDB_ROTATION_EXPERIMENT"),*cluster=std::getenv("RAFTDB_CLUSTER_ID");
 if(!rotation||std::string(rotation)!="1"||!cluster)throw std::runtime_error("Offline recovery requires explicit rotation experiment and cluster");
 expected_cluster=identity_pin(cluster);
 int slot=static_cast<int>(integer(argv[3],0,6)),initial=static_cast<int>(integer(argv[4],3,7)),port=static_cast<int>(integer(argv[5],1024,65528));
 std::string runtime=argv[6];if(runtime!="native"&&runtime!="wasmer")throw std::runtime_error("Invalid recovery runtime");
 const auto emptySlots=configured_empty_slots(initial);
 if(firstEnrollment&&!(emptySlots&(1u<<slot)))throw std::runtime_error("Enrollment requires an empty genesis slot");
 auto manifests=recovery_genesis_manifests(argv[7],emptySlots);
 auto genesis=identity_genesis(manifests.first,manifests.second,initial,true);
 if(!membership_bootstrap((1u<<initial)-1))throw std::runtime_error("Invalid offline recovery genesis voters");
 NativeIdentityFence fence(argv[2],slot,initial,port,manifests.first+":"+manifests.second+":"+cluster,
  runtime+"-rotation-experiment",true,resume||renew,firstEnrollment,firstEnrollment&&challenge);
 if(resume){recovery_complete_publication(fence,fence.pending_recovery_publication(),slot,expected_cluster);return 0;}
 const auto now=recovery_now();
 RecoveryManifest prior{};J priorPublication;
 if(renew){
  priorPublication=fence.pending_recovery_publication();
  prior=pending_recovery_manifest(priorPublication,slot,expected_cluster);
  if(now<prior.expires)throw std::runtime_error("Only expired pending publications can be renewed");
  check_recovery_publication(fence.path(),priorPublication);
 }
 RecoveryFloor floor{};floor.cluster=expected_cluster;floor.slot=slot;floor.firstEnrollment=firstEnrollment;
 int floorVote=-1;
 J floors;
 if(firstEnrollment){
  floor.allowed=active_mask(genesis);
  for(unsigned i=0;i<slots;++i){
   const auto& record=genesis.records()[i];floor.epochs[i]=record.epoch;
   floor.certificates[i]=record.active;floor.keys[i]=genesis.public_key(record.active);
  }
 }else if(!renew){
  floors=fence.recovery_floors();
  const auto& sec=floors.at("security");const auto& hard=floors.at("hardState");
  floor.allowed=sec.at("allowed").get<unsigned>();
  for(unsigned i=0;i<slots;++i)floor.epochs[i]=std::stoull(sec.at("epochs")[i].get<std::string>());
  if(!floor.epochs[slot]||!(floor.allowed&(1u<<slot)))throw std::runtime_error("Offline recovery requires an eligible previous active credential");
  if(sec.contains("activeCertificates")){
   floor.previousCertificate=identity_pin(sec.at("activeCertificates")[slot].get<std::string>());
   floor.previousPublicKey=identity_pin(sec.at("activeKeys")[slot].get<std::string>());
   for(unsigned i=0;i<slots;++i)if(floor.epochs[i]){
    floor.certificates[i]=identity_pin(sec.at("activeCertificates")[i].get<std::string>());
    floor.keys[i]=identity_pin(sec.at("activeKeys")[i].get<std::string>());
   }
  }else{
   for(auto epoch:floor.epochs)if(epoch>1)throw std::runtime_error("Legacy rotated security floor requires explicit migration");
   floor.previousCertificate=genesis.records()[slot].active;floor.previousPublicKey=genesis.public_key(floor.previousCertificate);
  }
  floor.configIndex=sec.at("configIndex").get<unsigned>();floor.commit=hard.at("commit").get<unsigned>();floor.term=hard.at("term").get<unsigned>();
  floorVote=hard.at("vote").get<int>();
 }
 auto destination=fence.path();
 if(!renew)for(const char* suffix:{"","-wal","-shm","-journal"})recovery_absent(destination+suffix);
 if(challenge){
  auto nonce=fence.issue_recovery_nonce(now,300,renew?recovery_hex(prior.nonce.data(),32):std::string{});
  J result={{"nonce",nonce},{"issued",now},{"expires",now+300},{"slot",slot}};
  if(renew)result["firstEnrollment"]=prior.firstEnrollment;
  else if(!firstEnrollment)result["floors"]=floors;
  std::cout<<result.dump()<<"\n";return 0;
 }
 auto nonce=fence.recovery_challenge();
 if(nonce.at("consumed").get<bool>())throw std::runtime_error("Recovery challenge already consumed");
 floor.nonce=identity_pin(nonce.at("nonce").get<std::string>());
 auto bundle=J::parse(recovery_read_private(argv[12]));
 if(!bundle.is_object()||bundle.size()!=4)throw std::runtime_error("Invalid recovery bundle");
 const auto m=recovery_manifest(bundle.at("manifest"));
 RecoveryMessage wire{};
 if(!recovery_message(m,wire)||m.firstEnrollment!=(renew?prior.firstEnrollment:firstEnrollment)||m.slot!=static_cast<unsigned>(slot)||
    m.nonce!=floor.nonce||m.issued<nonce.at("issued").get<std::uint64_t>()||m.expires>nonce.at("expires").get<std::uint64_t>())
  throw std::runtime_error("Recovery manifest outside local challenge");
 auto authority=recovery_key_file(argv[11],false),key=recovery_key_file(argv[10],true);auto cert=recovery_cert_file(argv[9]);
 std::unique_ptr<X509_STORE,decltype(&X509_STORE_free)> trust(X509_STORE_new(),X509_STORE_free);
 if(!trust||X509_STORE_load_locations(trust.get(),argv[8],nullptr)!=1)throw std::runtime_error("Recovery CA unavailable");
 const auto& endorsements=bundle.at("endorsements");if(!endorsements.is_array()||endorsements.size()>slots)throw std::runtime_error("Invalid recovery endorsements");
 std::vector<std::unique_ptr<X509,decltype(&X509_free)>> voterCertificates;std::vector<RecoveryEndorsement> votes;
 for(const auto& item:endorsements){
  if(!item.is_object()||item.size()!=3||!item.at("slot").is_number_integer()||item.at("slot").get<double>()<0||item.at("slot").get<double>()>=slots)throw std::runtime_error("Invalid recovery signer");
  auto der=recovery_unhex(item.at("certificateDer"),16384);const unsigned char* p=der.data();
  std::unique_ptr<X509,decltype(&X509_free)> x(d2i_X509(nullptr,&p,static_cast<long>(der.size())),X509_free);
  if(!x||p!=der.data()+der.size())throw std::runtime_error("Invalid recovery signer certificate");
  votes.push_back({item.at("slot").get<unsigned>(),x.get(),recovery_unhex(item.at("signature"),8192)});voterCertificates.push_back(std::move(x));
 }
 auto exported=bundle.at("checkpoint").dump();RecoveryCheckpoint checkpoint{};
 if(!parse_recovery_checkpoint(exported,checkpoint))throw std::runtime_error("Invalid recovery checkpoint");
 auto sig=recovery_unhex(bundle.at("authoritySignature"),8192);
 const auto genesisBinding=emptySlots?genesis_binding(initial,manifests.first,manifests.second):std::string{};
 if(renew){
  verify_recovery_renewal(prior,m,checkpoint,genesis,genesisBinding,authority.get(),sig,trust.get(),votes,cert.get(),key.get(),now);
  if(recovery_now()>=m.expires)throw std::runtime_error("Recovery renewal expired before publication");
  fence.renew_recovery_publication(priorPublication.at("manifest").get<std::string>(),bundle.at("manifest").get<std::string>());
  priorPublication["manifest"]=bundle.at("manifest");
  recovery_test_interrupt("after-renewal");
  recovery_complete_publication(fence,priorPublication,slot,expected_cluster);
  return 0;
 }
 namespace fs=std::filesystem;
 auto parent=fs::path(destination).parent_path().string();
 int directory=open(parent.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
 if(directory<0)throw std::runtime_error("Recovery destination directory unavailable");
 struct Dir{int fd;~Dir(){close(fd);}} guard{directory};
 struct stat ds{};if(fstat(directory,&ds)||ds.st_uid!=geteuid()||(ds.st_mode&0022))throw std::runtime_error("Recovery destination requires an owner-controlled directory");
 std::string pattern=destination+".recover-XXXXXX";std::vector<char> temp(pattern.begin(),pattern.end());temp.push_back(0);
 int fd=mkstemp(temp.data());if(fd<0)throw std::runtime_error("Recovery scratch creation failed");close(fd);
 std::string scratch=temp.data();
 struct Scratch{std::string path;~Scratch(){if(!path.empty()){unlink(path.c_str());unlink((path+"-journal").c_str());unlink((path+"-wal").c_str());unlink((path+"-shm").c_str());}}} cleanup{scratch};
 {
  Db db(scratch);db.init();db.exec("PRAGMA journal_mode=DELETE;PRAGMA synchronous=FULL");
  stage_verified_recovery(db,exported,m,floor,floorVote,genesis,authority.get(),sig,trust.get(),votes,cert.get(),key.get(),now,genesisBinding);
  auto binding=std::string("identity-rotation-v1:")+cluster+":"+(runtime=="native"?"native-dynamic-v1:":"wasi-dynamic-v1:")+std::to_string(initial)+":"+manifests.first+":"+manifests.second;
  prepare_live_recovery(db,m,checkpoint.state,port,binding,fence.token());
 }
 fd=open(scratch.c_str(),O_RDONLY|O_NOFOLLOW|O_CLOEXEC);if(fd<0)throw std::runtime_error("Recovery scratch reopen failed");
 int sync=fsync(fd);close(fd);if(sync||fsync(directory))throw std::runtime_error("Recovery scratch sync failed");
 for(const char* suffix:{"-wal","-shm","-journal"})recovery_absent(scratch+suffix);
 for(const char* suffix:{"","-wal","-shm","-journal"})recovery_absent(destination+suffix);
 Pin digest{};if(!recovery_digest(wire.data(),wire.size(),digest))throw std::runtime_error("Recovery manifest digest failed");
 std::array<std::uint64_t,slots> epochs{};for(unsigned i=0;i<slots;++i)epochs[i]=checkpoint.registry.records()[i].epoch;
 int vote=m.currentTerm==floor.term?floorVote:-1;
 const auto publicationTime=recovery_now();if(publicationTime<m.issued||publicationTime>=m.expires)throw std::runtime_error("Recovery bundle expired before publication");
 std::array<std::string,slots> committedCertificates{},committedKeys{};
 for(unsigned i=0;i<slots;++i){
  const auto& r=checkpoint.registry.records()[i];
  committedCertificates[i]=recovery_hex(r.active.data(),32);
  committedKeys[i]=recovery_hex(checkpoint.registry.public_key(r.active).data(),32);
 }
 J pending={{"manifest",recovery_hex(wire.data(),wire.size())},{"scratch",scratch},{"fileDigest",recovery_file_digest(scratch)},
  {"epochs",J::array()},{"activeCertificates",committedCertificates},{"activeKeys",committedKeys},{"allowed",active_mask(checkpoint.registry)},{"vote",vote}};
 // Keep epoch values canonical decimal strings in the independent record.
 for(auto epoch:epochs)pending["epochs"].push_back(std::to_string(epoch));
 // The pending record is the authorization to resume this exact file only.
 // Keep scratch on any failure after attempting durable marker publication.
 cleanup.path.clear();
 fence.begin_recovery_publication(pending);
 recovery_test_interrupt("after-marker");
 recovery_complete_publication(fence,pending,slot,expected_cluster);
 return 0;
}
