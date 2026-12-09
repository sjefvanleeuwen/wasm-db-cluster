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
 std::string securityRecord,hardStateRecord,recoveryRecord,pendingRecord;bool floorSeen=false,hardStateSeen=false,recoveryOnly=false,continuation=false,enrollmentOnly=false,creatingFloors=false;
 int hardTerm=-1,hardVote=-1,hardCommit=-1;
#endif
 static void fail(const char* msg){throw std::runtime_error(std::string("Identity fence: ")+msg);}
 static void private_file(int fd){
  struct stat st{};if(fstat(fd,&st)!=0||!S_ISREG(st.st_mode)||st.st_uid!=geteuid()||st.st_nlink!=1||(st.st_mode&0077))fail("registry file must be private, regular and owned by this user");
 }
 static std::string read_all(int fd){
  std::string out;char b[1024];for(;;){ssize_t n=::read(fd,b,sizeof b);if(n<0&&errno==EINTR)continue;if(n<0)fail("registry read failed");if(!n)break;out.append(b,n);if(out.size()>8192)fail("registry record limit");}return out;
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
  securityRecord=slot+".security-floor";hardStateRecord=slot+".hard-state";recoveryRecord=slot+".recovery-challenge";pendingRecord=slot+".recovery-pending";
#endif
  lease.v=openat(directory.v,lock.c_str(),O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC,0600);
  if(lease.v<0)fail("cannot open slot lease");private_file(lease.v);
  if(flock(lease.v,LOCK_EX|LOCK_NB)!=0)fail("slot already in use");
  struct stat st{};bool exists=lstat(dbPath.c_str(),&st)==0;
  if(!exists&&errno!=ENOENT)fail("database stat failed");
  if(exists&&(!S_ISREG(st.st_mode)||st.st_nlink!=1||st.st_size<=0))fail("database must be a nonempty regular file");
  J binding={{"version",1},{"slot",id},{"initialVoters",initial},{"port",port},{"pins",pins},{"runtime",runtime},{"database",dbPath}};
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
  if(enrollmentOnly){
   if(exists)fail("offline enrollment requires absent database");
   for(const auto& floor:{securityRecord,hardStateRecord}){
    struct stat status{};
    if(fstatat(directory.v,floor.c_str(),&status,AT_SYMLINK_NOFOLLOW)==0||errno!=ENOENT)
     fail("offline enrollment requires a slot without prior floors");
   }
  }
#endif
  Fd existing(openat(directory.v,record.c_str(),O_RDONLY|O_NOFOLLOW|O_CLOEXEC));
  if(existing.v>=0){
   private_file(existing.v);if(modeValue!="resume")fail("slot already enrolled; use resume");
   auto r=J::parse(read_all(existing.v));if(!r.is_object()||!r.contains("token")||!r["token"].is_string())fail("invalid identity record");
   tokenValue=r["token"].get<std::string>();r.erase("token");
   if(!valid_token(tokenValue)||r!=binding)fail("identity binding mismatch");
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
   auto pending=read_recovery_record(pendingRecord,true);
   if(continuation&&pending.is_null())fail("no pending recovery publication");
   if(!continuation&&!pending.is_null())fail("pending recovery publication requires explicit continuation");
   if(recoveryOnly&&!continuation&&exists)fail("recovery inspection requires absent database");
   if(!exists&&!recoveryOnly)fail("enrolled database missing; restore safely, never recreate the voter");
#else
   if(!exists)fail("enrolled database missing; restore safely, never recreate the voter");
#endif
  }else{
   if(errno!=ENOENT)fail("cannot read identity record");
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
   if(createEnrollment||modeValue=="new"){
    // A surviving record proves this is not a blank registry for this slot.
    // Leave it intact rather than minting a new token that cannot match it.
    for(const auto& prior:{securityRecord,hardStateRecord,recoveryRecord,pendingRecord}){
     struct stat status{};
     if(fstatat(directory.v,prior.c_str(),&status,AT_SYMLINK_NOFOLLOW)==0||errno!=ENOENT)
      fail("identity records exist without a slot binding");
    }
   }else
#endif
   if(modeValue=="resume")fail("slot not enrolled; explicit new or adopt required");
   if(modeValue=="new"&&exists)fail("new enrollment requires an absent database");
   if(modeValue=="adopt"&&!exists)fail("adoption requires the original database");
   tokenValue=random_token();binding["token"]=tokenValue;
   Fd out(openat(directory.v,record.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600));
   if(out.v<0)fail("identity enrollment failed");private_file(out.v);write_all(out.v,binding.dump()+"\n");
   if(fsync(directory.v)!=0)fail("registry directory fsync failed");
  }
 }
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
private:
 J read_recovery_record(const std::string& name,bool optional=false){
  Fd fd(openat(directory.v,name.c_str(),O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK));
  if(fd.v<0){if(optional&&errno==ENOENT)return J();fail("recovery record unavailable");}
  private_file(fd.v);auto j=J::parse(read_all(fd.v));
  if(!j.is_object()||j.at("version")!=1||j.at("token")!=tokenValue)fail("invalid token-bound recovery record");
  return j;
 }
 void publish_recovery_record(const J& j,const std::string& record){
  std::string temp=record+"."+random_token()+".tmp";
  Fd out(openat(directory.v,temp.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600));
  if(out.v<0)fail("recovery challenge creation failed");
  try{
   private_file(out.v);write_all(out.v,j.dump()+"\n");
   if(renameat(directory.v,temp.c_str(),directory.v,record.c_str())!=0||fsync(directory.v)!=0)fail("recovery challenge publish failed");
  }catch(...){unlinkat(directory.v,temp.c_str(),0);throw;}
 }
 void require_recovery_inspection(){
  if(!recoveryOnly)fail("offline recovery inspection required");
  if(!continuation){struct stat st{};if(lstat(dbPath.c_str(),&st)==0||errno!=ENOENT)fail("recovery database must remain absent");}
 }
public:
 // Offline only: hold the same exclusive slot lease as a normal host.
 // These methods do not recreate or enable a database. The importer must
 // independently verify the signed manifest BEFORE consuming the nonce.
 J recovery_floors(){
  require_recovery_inspection();
  auto security=read_recovery_record(securityRecord),hard=read_recovery_record(hardStateRecord);
  auto integer=[](const J& j,const char* key,int lo,int hi){
   const auto& v=j.at(key);
   if(!v.is_number_integer()||v.get<double>()<lo||v.get<double>()>hi)fail("invalid recovery floor value");
   return v.get<int>();
  };
  if((security.size()!=5&&security.size()!=7)||hard.size()!=5||!security.at("epochs").is_array()||security.at("epochs").size()!=7)
   fail("invalid recovery floor shape");
  int term=integer(hard,"term",0,2147483647),vote=integer(hard,"vote",-1,6),commit=integer(hard,"commit",0,2147483646);
  if(!term&&vote!=-1)fail("invalid recovery floor vote");
  integer(security,"configIndex",0,commit);integer(security,"allowed",0,127);
  for(const auto& v:security.at("epochs")){
   auto text=v.get<std::string>();
   if(text.empty()||text.size()>20||text.find_first_not_of("0123456789")!=std::string::npos||
      std::to_string(std::stoull(text))!=text)fail("invalid recovery floor epoch");
  }
  if(security.size()==7){
   if(!security.at("activeCertificates").is_array()||!security.at("activeKeys").is_array()||
      security.at("activeCertificates").size()!=7||security.at("activeKeys").size()!=7)fail("invalid recovery credential map");
   for(unsigned i=0;i<7;++i){
    auto cert=security.at("activeCertificates")[i].get<std::string>(),key=security.at("activeKeys")[i].get<std::string>();
    if(!valid_token(cert)||!valid_token(key)||(cert==std::string(64,'0'))!=(key==std::string(64,'0'))||
       ((security.at("epochs")[i]=="0")!=(cert==std::string(64,'0'))))fail("invalid recovery credential map");
   }
  }
  security.erase("token");hard.erase("token");
  return J{{"security",security},{"hardState",hard}};
 }
 std::string issue_recovery_nonce(std::uint64_t now,unsigned ttl=120,const std::string& expiredPublicationNonce={}){
  require_recovery_inspection();
  if(continuation!=!expiredPublicationNonce.empty())fail("pending publication requires explicit renewal");
  if(!continuation&&!enrollmentOnly)(void)recovery_floors();
  if(!now||!ttl||ttl>300||now>UINT64_MAX-ttl)fail("invalid recovery challenge time");
  // The importer only requests a renewal after checking the expired pending
  // manifest and its exact file. A lost challenge can be replaced there, but
  // publication still requires fresh signatures, a new nonce and the floors.
  auto previous=read_recovery_record(recoveryRecord,true);
  if(!previous.is_null()){
   if(previous.size()!=7||!previous.at("consumed").is_boolean()||!previous.at("expires").is_number_unsigned()||!previous.at("issued").is_number_unsigned()||
      !valid_token(previous.at("nonce").get<std::string>()))fail("invalid recovery challenge");
   if(previous.at("issued").get<std::uint64_t>()>now)fail("recovery challenge clock rollback");
   if(!previous.at("consumed").get<bool>()&&previous.at("expires").get<std::uint64_t>()>now&&
      previous.at("nonce")!=expiredPublicationNonce)fail("recovery challenge already outstanding");
  }
  auto nonce=random_token();
  publish_recovery_record(J{{"version",1},{"token",tokenValue},{"nonce",nonce},{"issued",now},{"expires",now+ttl},{"consumed",false},{"manifestDigest",""}},recoveryRecord);
  return nonce;
 }
 J recovery_challenge(){
  require_recovery_inspection();
  auto j=read_recovery_record(recoveryRecord);
  if(j.size()!=7||!j.at("issued").is_number_unsigned()||!j.at("expires").is_number_unsigned()||
     !j.at("consumed").is_boolean()||!valid_token(j.at("nonce").get<std::string>()))fail("invalid recovery challenge");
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
  require_recovery_inspection();
  if(!continuation)fail("offline publication continuation required");
  auto pending=read_recovery_record(pendingRecord);
  if(pending.at("manifest")!=previous)fail("pending manifest changed");
  pending["manifest"]=renewed;
  publish_recovery_record(pending,pendingRecord);
 }
 void finish_recovery_publication(){
  if(!recoveryOnly)fail("offline recovery publication required");
  struct stat st{};if(lstat(dbPath.c_str(),&st)||!S_ISREG(st.st_mode)||st.st_nlink!=1||st.st_size<=0)fail("recovery publication destination missing");
  if(read_recovery_record(pendingRecord,true).is_null())fail("no pending recovery publication");
  if(unlinkat(directory.v,pendingRecord.c_str(),0)||fsync(directory.v))fail("recovery publication completion sync failed");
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
  auto j=read_recovery_record(recoveryRecord);
  if(j.size()!=7||!j.at("issued").is_number_unsigned()||j.at("issued").get<std::uint64_t>()>now||!j.at("consumed").is_boolean()||j.at("consumed").get<bool>()||
     j.at("nonce")!=nonce||!j.at("expires").is_number_unsigned()||j.at("expires").get<std::uint64_t>()<=now)
   fail("recovery challenge expired or consumed");
  j["consumed"]=true;j["manifestDigest"]=manifestDigest;publish_recovery_record(j,recoveryRecord);
 }
 // A second independent record protects the local Raft term, vote and commit
 // boundary against database-only rollback. The SQLite journal is persisted
 // first; this record must be fsynced before any dependent network message.
 void observe_hard_state(int term,int vote,int commit){
  if(recoveryOnly)fail("recovery inspection cannot publish hard state");
  if(term<0||vote< -1||vote>=7||commit<0||commit>=2147483647||(!term&&vote!=-1)||hardStateRecord.empty())fail("invalid hard-state floor");
  auto compare=[&](int previousTerm,int previousVote,int previousCommit){
   if(term<previousTerm||commit<previousCommit||(term==previousTerm&&previousVote!=-1&&vote!=previousVote))
    fail("hard-state floor rollback or double vote");
  };
  if(hardStateSeen){
   compare(hardTerm,hardVote,hardCommit);
   if(term==hardTerm&&vote==hardVote&&commit==hardCommit)return;
  }
  J next={{"version",1},{"token",tokenValue},{"term",term},{"vote",vote},{"commit",commit}};
  Fd existing(openat(directory.v,hardStateRecord.c_str(),O_RDONLY|O_NOFOLLOW|O_CLOEXEC));
  if(existing.v>=0){
   private_file(existing.v);auto old=J::parse(read_all(existing.v));
   if(!old.is_object()||old.size()!=5||old.at("version")!=1||old.at("token")!=tokenValue)fail("invalid hard-state floor record");
   auto bounded=[&](const char* name,int lo,int hi){
    const auto& v=old.at(name);if(!v.is_number_integer()||v.get<double>()<lo||v.get<double>()>hi)fail("invalid hard-state floor value");
    return v.get<int>();
   };
   int previousTerm=bounded("term",0,2147483647),previousVote=bounded("vote",-1,6),previousCommit=bounded("commit",0,2147483646);
   if(!previousTerm&&previousVote!=-1)fail("invalid hard-state vote");
   compare(previousTerm,previousVote,previousCommit);
   if(old==next){hardStateSeen=true;hardTerm=term;hardVote=vote;hardCommit=commit;return;}
  }else if(errno!=ENOENT||hardStateSeen||(modeValue!="new"&&!creatingFloors))fail("hard-state floor missing; cannot resume");
  std::string temp=hardStateRecord+"."+random_token()+".tmp";
  Fd out(openat(directory.v,temp.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600));
  if(out.v<0)fail("hard-state floor creation failed");
  try{
   private_file(out.v);write_all(out.v,next.dump()+"\n");
   if(renameat(directory.v,temp.c_str(),directory.v,hardStateRecord.c_str())!=0||fsync(directory.v)!=0)fail("hard-state floor publish failed");
   hardStateSeen=true;hardTerm=term;hardVote=vote;hardCommit=commit;
  }catch(...){unlinkat(directory.v,temp.c_str(),0);throw;}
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
  Fd existing(openat(directory.v,securityRecord.c_str(),O_RDONLY|O_NOFOLLOW|O_CLOEXEC));
  if(existing.v>=0){
   private_file(existing.v);auto old=J::parse(read_all(existing.v));
   if(!old.is_object()||(old.size()!=5&&old.size()!=7)||old.at("version")!=1||old.at("token")!=tokenValue||!old.at("epochs").is_array()||old.at("epochs").size()!=7||
      !old.at("configIndex").is_number_integer()||!old.at("allowed").is_number_integer())fail("invalid security floor record");
   auto revision=old.at("configIndex").get<long long>(),mask=old.at("allowed").get<long long>();
   if(revision<0||revision>configIndex||mask<0||mask>=128)fail("security floor rollback");
   const auto added=allowed&~static_cast<unsigned>(mask);
   bool previousBound=old.size()==7;
   if(previousBound&&(!bound||!old.at("activeCertificates").is_array()||!old.at("activeKeys").is_array()||
     old.at("activeCertificates").size()!=7||old.at("activeKeys").size()!=7))fail("active credential floor missing or downgraded");
   for(unsigned i=0;i<7;++i){
    auto text=old.at("epochs")[i].get<std::string>();
    if(text.empty()||text.size()>20||text.find_first_not_of("0123456789")!=std::string::npos)fail("invalid security floor epoch");
    auto epoch=std::stoull(text);if(std::to_string(epoch)!=text||epoch>epochs[i])fail("security floor epoch rollback");
    if((added&(1u<<i))&&(!bound||!previousBound||epoch||!epochs[i]))fail("security floor pin reactivation");
    if(bound&&!previousBound&&epoch>1)fail("legacy rotated security floor requires explicit migration");
    if(previousBound){
     auto cert=old.at("activeCertificates")[i].get<std::string>(),key=old.at("activeKeys")[i].get<std::string>();
     if(!valid_token(cert)||!valid_token(key))fail("invalid previous active credential floor");
     if(epoch==epochs[i]&&(cert!=certificates[i]||key!=keys[i]))fail("active credential changed at same epoch");
    }
   }
   floorSeen=true;if(old==next)return;
  }else{
   if(errno!=ENOENT||floorSeen||(modeValue!="new"&&!creatingFloors))fail("security floor missing; cannot resume");
  }
  std::string temp=securityRecord+"."+random_token()+".tmp";
  Fd out(openat(directory.v,temp.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600));
  if(out.v<0)fail("security floor creation failed");
  try{
   private_file(out.v);write_all(out.v,next.dump()+"\n");
   if(renameat(directory.v,temp.c_str(),directory.v,securityRecord.c_str())!=0||fsync(directory.v)!=0)fail("security floor publish failed");
   floorSeen=true;
  }catch(...){unlinkat(directory.v,temp.c_str(),0);throw;}
 }
#endif
 const std::string& token()const{return tokenValue;}
 const std::string& mode()const{return modeValue;}
 const std::string& path()const{return dbPath;}
};
