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
#include <fcntl.h>
#include <unistd.h>
#include <sys/file.h>
#include <sys/stat.h>
class NativeIdentityFence {
 using J=nlohmann::json;
 struct Fd{int v=-1;explicit Fd(int n=-1):v(n){}~Fd(){if(v>=0)::close(v);}Fd(const Fd&)=delete;Fd& operator=(const Fd&)=delete;};
 Fd directory,lease;
 std::string dbPath,tokenValue,modeValue;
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
 NativeIdentityFence(const std::string& path,int id,int initial,int port,const std::string& pins,const std::string& runtime){
  namespace fs=std::filesystem;
  const char* root=std::getenv("RAFTDB_IDENTITY_DIR"),*mode=std::getenv("RAFTDB_IDENTITY_MODE");
  if(!root||!*root)fail("RAFTDB_IDENTITY_DIR is required for dynamic hosts");
  modeValue=mode?mode:"resume";
  if(modeValue!="new"&&modeValue!="adopt"&&modeValue!="resume")fail("invalid identity mode");
  fs::path p=fs::absolute(path);if(p.filename().empty())fail("invalid database path");
  dbPath=(fs::canonical(p.parent_path())/p.filename()).string();
  directory.v=open(root,O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
  struct stat ds{};if(directory.v<0||fstat(directory.v,&ds)!=0||ds.st_uid!=geteuid()||(ds.st_mode&0077))fail("registry directory must exist and be private (0700)");
  std::string slot="node"+std::to_string(id),lock=slot+".lock",record=slot+".identity";
  lease.v=openat(directory.v,lock.c_str(),O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC,0600);
  if(lease.v<0)fail("cannot open slot lease");private_file(lease.v);
  if(flock(lease.v,LOCK_EX|LOCK_NB)!=0)fail("slot already in use");
  struct stat st{};bool exists=lstat(dbPath.c_str(),&st)==0;
  if(!exists&&errno!=ENOENT)fail("database stat failed");
  if(exists&&(!S_ISREG(st.st_mode)||st.st_nlink!=1||st.st_size<=0))fail("database must be a nonempty regular file");
  J binding={{"version",1},{"slot",id},{"initialVoters",initial},{"port",port},{"pins",pins},{"runtime",runtime},{"database",dbPath}};
  Fd existing(openat(directory.v,record.c_str(),O_RDONLY|O_NOFOLLOW|O_CLOEXEC));
  if(existing.v>=0){
   private_file(existing.v);if(modeValue!="resume")fail("slot already enrolled; use resume");
   auto r=J::parse(read_all(existing.v));if(!r.is_object()||!r.contains("token")||!r["token"].is_string())fail("invalid identity record");
   tokenValue=r["token"].get<std::string>();r.erase("token");
   if(!valid_token(tokenValue)||r!=binding)fail("identity binding mismatch");
   if(!exists)fail("enrolled database missing; restore safely, never recreate the voter");
  }else{
   if(errno!=ENOENT)fail("cannot read identity record");
   if(modeValue=="resume")fail("slot not enrolled; explicit new or adopt required");
   if(modeValue=="new"&&exists)fail("new enrollment requires an absent database");
   if(modeValue=="adopt"&&!exists)fail("adoption requires the original database");
   tokenValue=random_token();binding["token"]=tokenValue;
   Fd out(openat(directory.v,record.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600));
   if(out.v<0)fail("identity enrollment failed");private_file(out.v);write_all(out.v,binding.dump()+"\n");
   if(fsync(directory.v)!=0)fail("registry directory fsync failed");
  }
 }
 const std::string& token()const{return tokenValue;}
 const std::string& mode()const{return modeValue;}
 const std::string& path()const{return dbPath;}
};
