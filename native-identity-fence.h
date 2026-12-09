#pragma once
// Local operator-owned identity registry, independent of the database volume.
// It prevents accidental blank-disk reinitialization and concurrent use of
// the same slot on this host. It is not a distributed epoch/rollback fence.
#include <nlohmann/json.hpp>
#include <openssl/rand.h>
#include <filesystem>
#include <cstdlib>
#include <cerrno>
#include <cstring>
#include <stdexcept>
#include <string>
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
#include <array>
#include <cstdint>
#endif
#include <fcntl.h>
#include <unistd.h>
#include <sys/file.h>
#include <sys/stat.h>
class NativeIdentityFence {
 using J=nlohmann::json;
 struct Fd{int v=-1;explicit Fd(int n=-1):v(n){}~Fd(){if(v>=0)::close(v);}Fd(const Fd&)=delete;Fd& operator=(const Fd&)=delete;};
 Fd directory,lease;
 std::string dbPath,tokenValue,modeValue;
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
 Fd mirrorDirectory, mirrorLease;
 J mirroredRegistry;
 std::string bindingRecord,securityRecord,hardStateRecord,recoveryRecord,pendingRecord;bool floorSeen=false,hardStateSeen=false,recoveryOnly=false,continuation=false,enrollmentOnly=false,creatingFloors=false;
 int hardTerm=-1,hardVote=-1,hardCommit=-1;
#endif
 static void fail(const char* msg){throw std::runtime_error(std::string("Identity fence: ")+msg);}
 static void private_file(int fd){
  struct stat st{};if(fstat(fd,&st)!=0||!S_ISREG(st.st_mode)||st.st_uid!=geteuid()||st.st_nlink!=1||(st.st_mode&0077))fail("registry file must be private, regular and owned by this user");
 }
 static std::string read_all(int fd,std::size_t limit=8192){
  std::string out;char b[1024];for(;;){ssize_t n=::read(fd,b,sizeof b);if(n<0&&errno==EINTR)continue;if(n<0)fail("registry read failed");if(!n)break;out.append(b,n);if(out.size()>limit)fail("registry record limit");}return out;
 }
 static void write_all(int fd,const std::string& text){
  std::size_t off=0;while(off<text.size()){ssize_t n=::write(fd,text.data()+off,text.size()-off);if(n<0&&errno==EINTR)continue;if(n<=0)fail("registry write failed");off+=n;}
  if(fsync(fd)!=0)fail("registry fsync failed");
 }
 static std::string random_token(){
  unsigned char bytes[32];if(RAND_bytes(bytes,sizeof bytes)!=1)fail("random token failed");
  const char* hex="0123456789abcdef";std::string t;for(unsigned char b:bytes){t+=hex[b>>4];t+=hex[b&15];}return t;
 }
 static bool valid_token(const std::string& t){return t.size()==64&&t.find_first_not_of("0123456789abcdef")==std::string::npos;}
public:
 NativeIdentityFence(const std::string& path,int id,int initial,int port,const std::string& pins,const std::string& runtime
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
 ,bool recoveryInspection=false,bool recoveryContinuation=false,bool firstEnrollment=false,bool createEnrollment=false
#endif
 ){
  namespace fs=std::filesystem;
  const char* root=std::getenv("RAFTDB_IDENTITY_DIR"),*mode=std::getenv("RAFTDB_IDENTITY_MODE");
  if(!root||!*root)fail("RAFTDB_IDENTITY_DIR is required for dynamic hosts");
  modeValue=mode?mode:"resume";
  if(modeValue!="new"&&modeValue!="adopt"&&modeValue!="resume")fail("invalid identity mode");
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
  if(modeValue=="adopt")fail("experimental security floor cannot be adopted");
  recoveryOnly=recoveryInspection;continuation=recoveryContinuation;enrollmentOnly=firstEnrollment;
  if((enrollmentOnly&&(!recoveryOnly||continuation))||(createEnrollment&&!enrollmentOnly))fail("invalid offline enrollment mode");
  if(continuation&&!recoveryOnly)fail("invalid recovery continuation mode");
  if(recoveryOnly&&modeValue!="resume")fail("recovery inspection requires existing enrollment");
#endif
  fs::path p=fs::absolute(path);if(p.filename().empty())fail("invalid database path");
  dbPath=(fs::canonical(p.parent_path())/p.filename()).string();
  directory.v=open(root,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
  struct stat ds{};if(directory.v<0||fstat(directory.v,&ds)!=0||ds.st_uid!=geteuid()||(ds.st_mode&0077))fail("registry directory must exist and be private (0700)");
  std::string slot="node"+std::to_string(id),lock=slot+".lock",record=slot+".identity";
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
  bindingRecord=record;securityRecord=slot+".security-floor";hardStateRecord=slot+".hard-state";recoveryRecord=slot+".recovery-challenge";pendingRecord=slot+".recovery-pending";
#endif
  lease.v=openat(directory.v,lock.c_str(),O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC,0600);
  if(lease.v<0)fail("cannot open slot lease");private_file(lease.v);
  if(flock(lease.v,LOCK_EX|LOCK_NB)!=0)fail("slot already in use");
  struct stat st{};bool exists=lstat(dbPath.c_str(),&st)==0;
  if(!exists&&errno!=ENOENT)fail("database stat failed");
  if(exists&&(!S_ISREG(st.st_mode)||st.st_nlink!=1||st.st_size<=0))fail("database must be a nonempty regular file");
  J binding={{"version",1},{"slot",id},{"initialVoters",initial},{"port",port},{"pins",pins},{"runtime",runtime},{"database",dbPath}};
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
  if(const char* mirror=std::getenv("RAFTDB_IDENTITY_FLOOR_MIRROR_DIR")){
   mirrorDirectory.v=open(mirror,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
   struct stat ms{};
   if(mirrorDirectory.v<0||fstat(mirrorDirectory.v,&ms)!=0||ms.st_uid!=geteuid()||(ms.st_mode&0077))
    fail("floor mirror directory must exist and be private (0700)");
   if(ms.st_dev==ds.st_dev&&ms.st_ino==ds.st_ino)fail("floor mirror must use a different directory");
   mirrorLease.v=openat(mirrorDirectory.v,lock.c_str(),O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC,0600);
   if(mirrorLease.v<0)fail("cannot open floor mirror lease");
   private_file(mirrorLease.v);
   if(flock(mirrorLease.v,LOCK_EX|LOCK_NB)!=0)fail("floor mirror slot already in use");
   binding["floorMirror"]=fs::canonical(mirror).string();
  }
  if(enrollmentOnly){
   if(exists)fail("offline enrollment requires absent database");
   for(const auto& floor:{securityRecord,hardStateRecord}){
    if(record_exists(directory.v,floor)||record_exists(mirrorDirectory.v,floor))
     fail("offline enrollment requires a slot without prior floors");
   }
  }
  if(mirrorDirectory.v>=0&&open_mirrored_registry(binding,exists))return;
#endif
  Fd existing(openat(directory.v,record.c_str(),O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK));
  if(existing.v>=0){
   private_file(existing.v);if(modeValue!="resume")fail("slot already enrolled; use resume");
   auto r=J::parse(read_all(existing.v));if(!r.is_object()||!r.contains("token")||!r["token"].is_string())fail("invalid identity record");
   tokenValue=r["token"].get<std::string>();r.erase("token");
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
   // An intact legacy enrollment may opt in on ordinary resume only.
   auto legacy=binding;
   legacy.erase("floorMirror");
   bool enableMirror=mirrorDirectory.v>=0&&!recoveryOnly&&r==legacy;
   if(!valid_token(tokenValue)||(r!=binding&&!enableMirror))fail("identity binding mismatch");
   check_registry_start(exists);
   if(enableMirror){
    initialize_floor_mirror();
   }
   if(mirrorDirectory.v>=0&&!recoveryOnly){
    // The full registry upgrade needs an intact binding and a healthy startup.
    // An old interrupted publication can finish using the original format.
    (void)validated_floors();
    initialize_mirrored_registry(binding,read_recovery_record(recoveryRecord,true));
   }
#else
   if(!valid_token(tokenValue)||r!=binding)fail("identity binding mismatch");
   if(!exists)fail("enrolled database missing; restore safely, never recreate the voter");
#endif
  }else{
   if(errno!=ENOENT)fail("cannot read identity record");
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
   if(createEnrollment||modeValue=="new"){
    // A surviving record proves this is not a blank registry for this slot.
    // Leave it intact rather than minting a new token that cannot match it.
    for(const auto& prior:{securityRecord,hardStateRecord,recoveryRecord,pendingRecord}){
     if(record_exists(directory.v,prior)||record_exists(mirrorDirectory.v,prior))
      fail("identity records exist without a slot binding");
    }
   }else
#endif
   if(modeValue=="resume")fail("slot not enrolled; explicit new or adopt required");
   if(modeValue=="new"&&exists)fail("new enrollment requires an absent database");
   if(modeValue=="adopt"&&!exists)fail("adoption requires the original database");
   tokenValue=random_token();
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
   if(mirrorDirectory.v>=0){initialize_mirrored_registry(binding,J());return;}
#endif
   binding["token"]=tokenValue;
   Fd out(openat(directory.v,record.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600));
   if(out.v<0)fail("identity enrollment failed");private_file(out.v);write_all(out.v,binding.dump()+"\n");
   if(fsync(directory.v)!=0)fail("registry directory fsync failed");
  }
 }
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
private:
 static bool record_exists(int dir,const std::string& name){
  if(dir<0)return false;
  struct stat status{};
  if(fstatat(dir,name.c_str(),&status,AT_SYMLINK_NOFOLLOW)==0)return true;
  if(errno!=ENOENT)fail("cannot stat identity record");
  return false;
 }
 J read_record(int dir,const std::string& name,bool optional){
  if(dir<0&&optional)return J();
  Fd fd(openat(dir,name.c_str(),O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK));
  if(fd.v<0){if(optional&&errno==ENOENT)return J();fail("recovery record unavailable");}
  private_file(fd.v);auto j=J::parse(read_all(fd.v));
  if(!j.is_object()||j.at("version")!=1||j.at("token")!=tokenValue)fail("invalid token-bound recovery record");
  return j;
 }
 J read_recovery_record(const std::string& name,bool optional=false){
  if(!mirroredRegistry.is_null()){
   auto record=mirroredRegistry.at(recovery_field(name));
   if(record.is_null()&&!optional)fail("recovery record unavailable");
   return record;
  }
  return read_record(directory.v,name,optional);
 }
 static void publish_record(int dir,const std::string& record,const J& j){
  std::string temp=record+"."+random_token()+".tmp";
  Fd out(openat(dir,temp.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600));
  if(out.v<0)fail("identity record creation failed");
  try{
   private_file(out.v);write_all(out.v,j.dump()+"\n");
   if(renameat(dir,temp.c_str(),dir,record.c_str())!=0||fsync(dir)!=0)fail("identity record publish failed");
  }catch(...){unlinkat(dir,temp.c_str(),0);throw;}
 }
 const char* recovery_field(const std::string& name)const{
  if(name==recoveryRecord)return "challenge";
  if(name==pendingRecord)return "pending";
  fail("unknown mirrored recovery record");
  return nullptr;
 }
 void check_registry_start(bool exists){
  const auto pending=read_recovery_record(pendingRecord,true);
  if(continuation&&pending.is_null())fail("no pending recovery publication");
  if(!continuation&&!pending.is_null())fail("pending recovery publication requires explicit continuation");
  if(recoveryOnly&&!continuation&&exists)fail("recovery inspection requires absent database");
  if(!exists&&!recoveryOnly)fail("enrolled database missing; restore safely, never recreate the voter");
 }
 static constexpr std::size_t registryLimit=32768;
 J read_binding(int dir){
  Fd fd(openat(dir,bindingRecord.c_str(),O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK));
  if(fd.v<0){if(errno==ENOENT)return J();fail("cannot read identity record");}
  private_file(fd.v);
  auto record=J::parse(read_all(fd.v,registryLimit));
  if(!record.is_object())fail("invalid identity record");
  return record;
 }
 static bool is_mirrored_registry(const J& record){
  return record.is_object()&&record.value("version",0)==2;
 }
 static std::string validate_registry(const J& record,J binding){
  if(!is_mirrored_registry(record)||record.size()!=5||!record.at("generation").is_number_unsigned())
   fail("invalid mirrored identity registry");
  const auto& savedBinding=record.at("binding");
  auto token=savedBinding.at("token").get<std::string>();
  binding["token"]=token;
  if(!valid_token(token)||savedBinding!=binding)fail("identity binding mismatch");
  for(const char* key:{"pending","challenge"}){
   const auto& value=record.at(key);
   if(!value.is_null()&&(!value.is_object()||value.at("version")!=1||value.at("token")!=token))
    fail("invalid mirrored recovery record");
  }
  return token;
 }
 bool open_mirrored_registry(const J& binding,bool exists){
  auto primary=read_binding(directory.v),mirror=read_binding(mirrorDirectory.v);
  if(!is_mirrored_registry(primary)&&mirror.is_null())return false;
  if(modeValue!="resume")fail("slot already enrolled; use resume");
  if(!primary.is_null())tokenValue=validate_registry(primary,binding);
  if(!mirror.is_null()){
   auto token=validate_registry(mirror,binding);
   if(!primary.is_null()){
    auto old=primary.at("generation").get<std::uint64_t>(),next=mirror.at("generation").get<std::uint64_t>();
    if(token!=tokenValue||next<old||next-old>1||(next==old&&mirror!=primary))
     fail("inconsistent mirrored identity registry");
   }
   tokenValue=std::move(token);
  }
  mirroredRegistry=mirror.is_null()?primary:mirror;
  // Restore both binding copies under the same slot leases. If a pending
  // publication survived, it continues to fence ordinary startup.
  if(mirror!=mirroredRegistry)publish_record(mirrorDirectory.v,bindingRecord,mirroredRegistry);
  else if(fsync(mirrorDirectory.v)!=0)fail("mirrored identity registry sync failed");
  if(primary!=mirroredRegistry)publish_record(directory.v,bindingRecord,mirroredRegistry);
  else if(fsync(directory.v)!=0)fail("primary identity registry sync failed");
  check_registry_start(exists);
  return true;
 }
 void initialize_mirrored_registry(J binding,const J& challenge){
  binding["token"]=tokenValue;
  mirroredRegistry={{"version",2},{"binding",std::move(binding)},{"generation",std::uint64_t{0}},
                    {"pending",nullptr},{"challenge",challenge}};
  // Write the primary v2 binding first to fence old binaries before the
  // mirrored registry can govern any recovery actions.
  publish_record(directory.v,bindingRecord,mirroredRegistry);
  publish_record(mirrorDirectory.v,bindingRecord,mirroredRegistry);
 }
 void publish_recovery_record(const J& j,const std::string& record){
  if(mirroredRegistry.is_null()){publish_record(directory.v,record,j);return;}
  auto generation=mirroredRegistry.at("generation").get<std::uint64_t>();
  if(generation==UINT64_MAX)fail("identity registry generation exhausted");
  auto next=mirroredRegistry;
  next["generation"]=generation+1;
  next[recovery_field(record)]=j;
  if(next.dump().size()>=registryLimit)fail("registry record limit");
  publish_record(mirrorDirectory.v,bindingRecord,next);
  publish_record(directory.v,bindingRecord,next);
  mirroredRegistry=std::move(next);
 }
 struct HardFloor {int term,vote,commit;};
 struct SecurityFloor {
  int config;
  unsigned allowed;
  std::array<std::uint64_t,7> epochs{};
  std::array<std::string,7> certificates{},keys{};
  bool bound;
 };
 static int floor_integer(const J& record,const char* key,int lo,int hi){
  const auto& value=record.at(key);
  if(!value.is_number_integer()||value.get<double>()<lo||value.get<double>()>hi)fail("invalid identity floor value");
  return value.get<int>();
 }
 static HardFloor parse_hard_floor(const J& record){
  if(record.size()!=5)fail("invalid hard-state floor record");
  HardFloor value{floor_integer(record,"term",0,2147483647),floor_integer(record,"vote",-1,6),
                 floor_integer(record,"commit",0,2147483646)};
  if(!value.term&&value.vote!=-1)fail("invalid hard-state vote");
  return value;
 }
 static SecurityFloor parse_security_floor(const J& record){
  const bool bound=record.size()==7;
  if((record.size()!=5&&!bound)||!record.at("epochs").is_array()||record.at("epochs").size()!=7)
   fail("invalid security floor record");
  SecurityFloor value{floor_integer(record,"configIndex",0,2147483647),
                      static_cast<unsigned>(floor_integer(record,"allowed",0,127)),{},{},{},bound};
  if(bound){
   if(!record.at("activeCertificates").is_array()||!record.at("activeKeys").is_array()||
      record.at("activeCertificates").size()!=7||record.at("activeKeys").size()!=7)fail("invalid active credential floor");
   value.certificates=record.at("activeCertificates").get<std::array<std::string,7>>();
   value.keys=record.at("activeKeys").get<std::array<std::string,7>>();
  }
  const std::string zero(64,'0');
  for(unsigned i=0;i<7;++i){
   auto epoch=record.at("epochs")[i].get<std::string>();
   if(epoch.empty()||epoch.size()>20||epoch.find_first_not_of("0123456789")!=std::string::npos)
    fail("invalid security floor epoch");
   value.epochs[i]=std::stoull(epoch);
   if(std::to_string(value.epochs[i])!=epoch)fail("invalid security floor epoch");
   if(bound&&(!valid_token(value.certificates[i])||!valid_token(value.keys[i])||
      (value.certificates[i]==zero)!=(value.keys[i]==zero)||
      (!value.epochs[i])!=(value.certificates[i]==zero)||(!value.epochs[i]&&(value.allowed&(1u<<i)))))
    fail("invalid active credential floor");
  }
  return value;
 }
 static void compare_floors(const HardFloor& previous,const HardFloor& next){
  if(next.term<previous.term||next.commit<previous.commit||
     (next.term==previous.term&&previous.vote!=-1&&next.vote!=previous.vote))
   fail("hard-state floor rollback or double vote");
 }
 static void compare_floors(const SecurityFloor& previous,const SecurityFloor& next){
  if(next.config<previous.config)fail("security floor rollback");
  if(previous.bound&&!next.bound)fail("active credential floor missing or downgraded");
  const auto added=next.allowed&~previous.allowed;
  for(unsigned i=0;i<7;++i){
   auto epoch=previous.epochs[i];
   if(epoch>next.epochs[i])fail("security floor epoch rollback");
   if((added&(1u<<i))&&(!next.bound||!previous.bound||epoch||!next.epochs[i]))fail("security floor pin reactivation");
   if(next.bound&&!previous.bound&&epoch>1)fail("legacy rotated security floor requires explicit migration");
   if(previous.bound&&epoch==next.epochs[i]&&
      (previous.certificates[i]!=next.certificates[i]||previous.keys[i]!=next.keys[i]))
    fail("active credential changed at same epoch");
  }
 }
 struct FloorCopies {
  J primary,mirror;
  const J& latest()const{return mirror.is_null()?primary:mirror;}
 };
 template<class Parse>
 FloorCopies read_floor_copies(const std::string& name,Parse parse,bool enablingMirror=false){
  FloorCopies copies{read_record(directory.v,name,true),read_record(mirrorDirectory.v,name,true)};
  if(!copies.primary.is_null()&&!copies.mirror.is_null()){
   // Mirrored writes always sync the mirror before publishing the primary.
   // During initial opt-in the primary still governs a legacy enrollment.
   auto primary=parse(copies.primary),mirror=parse(copies.mirror);
   if(enablingMirror)compare_floors(mirror,primary);
   else compare_floors(primary,mirror);
  }
  return copies;
 }
 void initialize_floor_mirror(){
  auto hard=read_floor_copies(hardStateRecord,parse_hard_floor,true);
  auto security=read_floor_copies(securityRecord,parse_security_floor,true);
  if(hard.primary.is_null()||security.primary.is_null())fail("enabling the mirror requires both original floors");
  if(parse_security_floor(security.primary).config>parse_hard_floor(hard.primary).commit)
   fail("invalid mirrored floor configuration index");
  publish_record(mirrorDirectory.v,hardStateRecord,hard.primary);
  publish_record(mirrorDirectory.v,securityRecord,security.primary);
 }
 void publish_floor(const std::string& name,const FloorCopies& copies,const J& next){
  // Both copies must be durable before the caller can enable transport.
  if(mirrorDirectory.v>=0){
   if(copies.mirror!=next)publish_record(mirrorDirectory.v,name,next);
   else if(fsync(mirrorDirectory.v)!=0)fail("floor mirror sync failed");
  }
  if(copies.primary!=next)publish_record(directory.v,name,next);
  else if(mirrorDirectory.v>=0&&fsync(directory.v)!=0)fail("primary floor sync failed");
 }
 void require_recovery_inspection(){
  if(!recoveryOnly)fail("offline recovery inspection required");
  if(!continuation){struct stat st{};if(lstat(dbPath.c_str(),&st)==0||errno!=ENOENT)fail("recovery database must remain absent");}
 }
 J validated_floors(bool allowMissing=false){
  auto security=read_floor_copies(securityRecord,parse_security_floor).latest();
  auto hard=read_floor_copies(hardStateRecord,parse_hard_floor).latest();
  if((security.is_null()||hard.is_null())&&!allowMissing)fail("recovery record unavailable");
  if(!security.is_null()){
   const auto state=parse_security_floor(security);
   if(hard.is_null()||state.config>parse_hard_floor(hard).commit)fail("invalid recovery floor configuration index");
   security.erase("token");
  }
  if(!hard.is_null()){(void)parse_hard_floor(hard);hard.erase("token");}
  return J{{"security",security},{"hardState",hard}};
 }
 J read_challenge(bool optional=false){
  auto record=read_recovery_record(recoveryRecord,optional);
  if(record.is_null()&&optional)return record;
  const bool rebuild=record.contains("rebuild");
  if(record.size()!=(rebuild?8:7)||(rebuild&&record.at("rebuild")!=true)||
     !record.at("issued").is_number_unsigned()||!record.at("expires").is_number_unsigned()||
     !record.at("consumed").is_boolean()||!valid_token(record.at("nonce").get<std::string>()))
   fail("invalid recovery challenge");
  return record;
 }
public:
 // Offline only: hold the same exclusive slot lease as a normal host.
 // These methods do not recreate or enable a database. The importer must
 // independently verify the signed manifest BEFORE consuming the nonce.
 J recovery_floors(){
  require_recovery_inspection();
  return validated_floors();
 }
 J rebuild_floors(bool firstEnrollment){
  require_recovery_inspection();
  if(!continuation)fail("offline publication continuation required");
  // First enrollment may have stopped before its initial floors were written.
  return validated_floors(firstEnrollment);
 }
 std::string issue_recovery_nonce(std::uint64_t now,unsigned ttl=120,const std::string& expiredPublicationNonce={},bool rebuild=false){
  require_recovery_inspection();
  if(continuation!=!expiredPublicationNonce.empty()||(rebuild&&!continuation))fail("pending publication requires explicit renewal or rebuild");
  if(!continuation&&!enrollmentOnly)(void)recovery_floors();
  if(!now||!ttl||ttl>300||now>UINT64_MAX-ttl)fail("invalid recovery challenge time");
  auto previous=read_challenge(true);
  if(!previous.is_null()){
   if(previous.at("issued").get<std::uint64_t>()>now)fail("recovery challenge clock rollback");
   if(!previous.at("consumed").get<bool>()&&previous.at("expires").get<std::uint64_t>()>now&&
      previous.at("nonce")!=expiredPublicationNonce)fail("recovery challenge already outstanding");
  }
  auto nonce=random_token();
  J record={{"version",1},{"token",tokenValue},{"nonce",nonce},{"issued",now},{"expires",now+ttl},{"consumed",false},{"manifestDigest",""}};
  if(rebuild)record["rebuild"]=true;
  publish_recovery_record(record,recoveryRecord);
  return nonce;
 }
 J recovery_challenge(){
  require_recovery_inspection();
  auto j=read_challenge();
  j.erase("token");return j;
 }
 // Trusted offline importer records the exact verified scratch digest before
 // consuming the authorization. Normal startup is blocked until completion.
 void begin_recovery_publication(J pending){
  require_recovery_inspection();
  if(continuation||!read_recovery_record(pendingRecord,true).is_null())fail("recovery publication already pending");
  if(!pending.is_object()||pending.contains("token")||pending.contains("version"))fail("invalid pending recovery publication");
  pending["version"]=1;pending["token"]=tokenValue;
  publish_recovery_record(pending,pendingRecord);
 }
 J pending_recovery_publication(){
  require_recovery_inspection();auto j=read_recovery_record(pendingRecord);
  j.erase("token");j.erase("version");return j;
 }
 void renew_recovery_publication(const std::string& previous,const std::string& renewed){
  auto pending=pending_recovery_publication();
  pending["manifest"]=renewed;
  replace_recovery_publication(previous,std::move(pending));
 }
 void replace_recovery_publication(const std::string& previous,J replacement){
  require_recovery_inspection();
  if(!continuation)fail("offline publication continuation required");
  if(read_recovery_record(pendingRecord).at("manifest")!=previous)fail("pending manifest changed");
  replacement["version"]=1;replacement["token"]=tokenValue;
  publish_recovery_record(replacement,pendingRecord);
 }
 void finish_recovery_publication(){
  if(!recoveryOnly)fail("offline recovery publication required");
  struct stat st{};if(lstat(dbPath.c_str(),&st)||!S_ISREG(st.st_mode)||st.st_nlink!=1||st.st_size<=0)fail("recovery publication destination missing");
  if(read_recovery_record(pendingRecord,true).is_null())fail("no pending recovery publication");
  if(!mirroredRegistry.is_null())publish_recovery_record(J(),pendingRecord);
  else if(unlinkat(directory.v,pendingRecord.c_str(),0)||fsync(directory.v))fail("recovery publication completion sync failed");
 }
 // Only after full bundle verification and durable preparation of the new
 // journal. On partial failure the nonce stays consumed; do not lower floors.
 void authorize_recovery_publication(const std::string& nonce,const std::string& digest,std::uint64_t now,
  const std::array<std::uint64_t,7>& epochs,int config,unsigned allowed,int term,int vote,int commit,
  const std::array<std::string,7>& certificates={},const std::array<std::string,7>& keys={},bool firstEnrollment=false){
  require_recovery_inspection();
  if(firstEnrollment!=enrollmentOnly&&!continuation)fail("publication does not match offline enrollment mode");
  auto challenge=recovery_challenge();
  if(challenge.at("consumed").get<bool>()){
   if(!continuation||challenge.at("nonce")!=nonce||challenge.at("manifestDigest")!=digest||
      challenge.at("issued").get<std::uint64_t>()>now||challenge.at("expires").get<std::uint64_t>()<=now)
    fail("recovery challenge expired or consumed");
  }else consume_recovery_nonce(nonce,digest,now);
  recoveryOnly=false;creatingFloors=firstEnrollment;
  try{
   observe_hard_state(term,vote,commit);
   observe_security_floor(epochs,config,allowed,certificates,keys);
  }catch(...){recoveryOnly=true;creatingFloors=false;throw;}
  recoveryOnly=true;creatingFloors=false;
 }
 void consume_recovery_nonce(const std::string& nonce,const std::string& manifestDigest,std::uint64_t now){
  require_recovery_inspection();
  if(!valid_token(nonce)||!valid_token(manifestDigest)||nonce==std::string(64,'0')||manifestDigest==std::string(64,'0'))fail("invalid recovery challenge proof binding");
  auto j=read_challenge();
  if(j.at("issued").get<std::uint64_t>()>now||j.at("consumed").get<bool>()||
     j.at("nonce")!=nonce||j.at("expires").get<std::uint64_t>()<=now)
   fail("recovery challenge expired or consumed");
  j["consumed"]=true;j["manifestDigest"]=manifestDigest;publish_recovery_record(j,recoveryRecord);
 }
 // A second independent record protects the local Raft term, vote and commit
 // boundary against database-only rollback. The SQLite journal is persisted
 // first; this record must be fsynced before any dependent network message.
 void observe_hard_state(int term,int vote,int commit){
  if(recoveryOnly)fail("recovery inspection cannot publish hard state");
  if(term<0||vote< -1||vote>=7||commit<0||commit>=2147483647||(!term&&vote!=-1)||hardStateRecord.empty())fail("invalid hard-state floor");
  const HardFloor current{term,vote,commit};
  if(hardStateSeen){
   compare_floors(HardFloor{hardTerm,hardVote,hardCommit},current);
   if(term==hardTerm&&vote==hardVote&&commit==hardCommit)return;
  }
  J next={{"version",1},{"token",tokenValue},{"term",term},{"vote",vote},{"commit",commit}};
  auto copies=read_floor_copies(hardStateRecord,parse_hard_floor);
  if(!copies.latest().is_null())compare_floors(parse_hard_floor(copies.latest()),current);
  else if(hardStateSeen||(modeValue!="new"&&!creatingFloors))fail("hard-state floor missing; cannot resume");
  publish_floor(hardStateRecord,copies,next);
  hardStateSeen=true;hardTerm=term;hardVote=vote;hardCommit=commit;
 }
 // Independent local high-water mark, not a distributed vote or term fence.
 // Store only security transitions. A restored journal must not regress any
 // observed epoch, membership revision or previously denied fixed pin.
 void observe_security_floor(const std::array<std::uint64_t,7>& epochs,int configIndex,unsigned allowed,
  const std::array<std::string,7>& certificates={},const std::array<std::string,7>& keys={}){
  if(recoveryOnly)fail("recovery inspection cannot publish security floor");
  if(configIndex<0||allowed>=128||securityRecord.empty())fail("invalid security floor");
  J values=J::array();for(auto epoch:epochs)values.push_back(std::to_string(epoch));
  J next={{"version",1},{"token",tokenValue},{"epochs",values},{"configIndex",configIndex},{"allowed",allowed}};
  bool bound=!certificates[0].empty()||!keys[0].empty();
  if(bound){
   for(unsigned i=0;i<7;++i){
    if(!valid_token(certificates[i])||!valid_token(keys[i])||
       (certificates[i]==std::string(64,'0'))!=(keys[i]==std::string(64,'0'))||
       ((!epochs[i])!=(certificates[i]==std::string(64,'0')))||(!epochs[i]&&(allowed&(1u<<i))))
     fail("invalid active credential floor");
   }
   next["activeCertificates"]=certificates;next["activeKeys"]=keys;
  }else for(unsigned i=0;i<7;++i)if(!certificates[i].empty()||!keys[i].empty())fail("partial active credential floor");
  auto copies=read_floor_copies(securityRecord,parse_security_floor);
  if(!copies.latest().is_null()){
   compare_floors(parse_security_floor(copies.latest()),SecurityFloor{configIndex,allowed,epochs,certificates,keys,bound});
  }else if(floorSeen||(modeValue!="new"&&!creatingFloors))fail("security floor missing; cannot resume");
  publish_floor(securityRecord,copies,next);
  floorSeen=true;
 }
#endif
 const std::string& token()const{return tokenValue;}
 const std::string& mode()const{return modeValue;}
 const std::string& path()const{return dbPath;}
};
