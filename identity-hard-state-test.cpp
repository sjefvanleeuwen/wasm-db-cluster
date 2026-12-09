// Tests the independent local election/commit floor across restart.
#define RAFTDB_IDENTITY_LOG_EXPERIMENT
#include "native-identity-fence.h"
#include <cassert>
#include <functional>
#include <fstream>
#include <iterator>
#include <sys/wait.h>
static void rejected(const std::function<void()>& f){
 bool failed=false;try{f();}catch(const std::exception&){failed=true;}assert(failed);
}
int main(){
 char pattern[]="/tmp/raftdb-hard-state-XXXXXX";
 auto path=mkdtemp(pattern);assert(path);
 std::string root=path,db=root+"/node.sqlite";
 assert(setenv("RAFTDB_IDENTITY_DIR",root.c_str(),1)==0);
 assert(setenv("RAFTDB_IDENTITY_MODE","new",1)==0);
 {
  NativeIdentityFence f(db,0,3,20000,"genesis","native-test");
  f.observe_security_floor({1,1,1,1,1,1,1},0,127);
  f.observe_hard_state(0,-1,0);
  f.observe_hard_state(1,-1,0);
  f.observe_hard_state(1,2,0);
  f.observe_hard_state(1,2,1);
  rejected([&]{f.observe_hard_state(1,3,1);});
  rejected([&]{f.observe_hard_state(1,-1,1);});
  rejected([&]{f.observe_hard_state(0,-1,1);});
  rejected([&]{f.observe_hard_state(2,-1,0);});
  f.observe_hard_state(2,-1,1);
  f.observe_hard_state(2,0,1);
 }
 {std::ofstream out(db);out<<"test";}
 assert(setenv("RAFTDB_IDENTITY_MODE","resume",1)==0);
 {
  NativeIdentityFence f(db,0,3,20000,"genesis","native-test");
  rejected([&]{f.observe_hard_state(1,2,1);});
  rejected([&]{f.observe_hard_state(2,-1,1);});
  rejected([&]{f.observe_hard_state(2,1,1);});
  rejected([&]{f.observe_hard_state(2,0,0);});
  f.observe_hard_state(2,0,1);
  f.observe_hard_state(3,1,2);
 }
 // Offline recovery inspection cannot recreate a live database or
 // overwrite independent floor records.
 rejected([&]{NativeIdentityFence f(db,0,3,20000,"genesis","native-test",true);});
 std::filesystem::remove(db);
 rejected([&]{NativeIdentityFence f(db,0,3,20000,"genesis","native-test");});
 std::string nonce;
 {
  NativeIdentityFence f(db,0,3,20000,"genesis","native-test",true);
  auto floors=f.recovery_floors();assert(floors["hardState"]["term"]==3&&floors["hardState"]["vote"]==1&&!floors["hardState"].contains("token"));
  nonce=f.issue_recovery_nonce(100,120);assert(nonce.size()==64);
  rejected([&]{f.issue_recovery_nonce(101);});
  rejected([&]{f.observe_hard_state(4,0,3);});
  rejected([&]{f.observe_security_floor({2,2,2,2,2,2,2},1,127);});
  rejected([&]{NativeIdentityFence other(db,0,3,20000,"genesis","native-test",true);});
 }
 {
  NativeIdentityFence f(db,0,3,20000,"genesis","native-test",true);
  rejected([&]{f.consume_recovery_nonce(std::string(64,'a'),std::string(64,'b'),101);});
  rejected([&]{f.consume_recovery_nonce(nonce,std::string(64,'b'),99);});
  f.consume_recovery_nonce(nonce,std::string(64,'b'),101);
  rejected([&]{f.consume_recovery_nonce(nonce,std::string(64,'b'),101);});
  nonce=f.issue_recovery_nonce(102,1);
 }
 {
  NativeIdentityFence f(db,0,3,20000,"genesis","native-test",true);
  rejected([&]{f.consume_recovery_nonce(nonce,std::string(64,'b'),103);});
  auto fresh=f.issue_recovery_nonce(103,120);assert(fresh!=nonce);nonce=fresh;
 }
 // Simulate process death after the independent records are fsynced but
 // before the prepared database can be published. Never reopen the old floor.
 pid_t child=fork();assert(child>=0);
 if(!child){
  try{
   NativeIdentityFence f(db,0,3,20000,"genesis","native-test",true);
   f.authorize_recovery_publication(nonce,std::string(64,'c'),104,{3,1,1,1,1,1,1},3,127,4,-1,4);
   _exit(0);
  }catch(...){_exit(1);}
 }
 int status=0;assert(waitpid(child,&status,0)==child&&WIFEXITED(status)&&WEXITSTATUS(status)==0);
 assert(!std::filesystem::exists(db));
 {
  NativeIdentityFence f(db,0,3,20000,"genesis","native-test",true);
  auto floors=f.recovery_floors();assert(floors["hardState"]["commit"]==4&&floors["security"]["epochs"][0]=="3");
  assert(f.recovery_challenge()["consumed"]==true);
  rejected([&]{f.authorize_recovery_publication(nonce,std::string(64,'c'),105,{3,1,1,1,1,1,1},3,127,4,-1,4);});
 }
 rejected([&]{NativeIdentityFence f(db,0,3,20000,"genesis","native-test");});
 {std::ofstream out(db);out<<"test";}
 {
  NativeIdentityFence f(db,0,3,20000,"genesis","native-test");
  rejected([&]{f.observe_hard_state(3,1,2);});
  rejected([&]{f.observe_security_floor({1,1,1,1,1,1,1},0,127);});
 }
 std::filesystem::remove(root+"/node0.hard-state");
 {
  NativeIdentityFence f(db,0,3,20000,"genesis","native-test");
  rejected([&]{f.observe_hard_state(3,1,2);});
 }
 // Independent active map is immutable at equal epochs and cannot
 // silently downgrade to the older epochs-only floor.
 std::string bound=root+"/bound.sqlite";
 std::array<std::string,7> certs{},keys{};
 for(unsigned i=0;i<7;++i){certs[i]=std::string(64,char('1'+i));keys[i]=std::string(64,char('a'+i%6));}
 // Use distinct keys, including slot 6.
 keys[6]=std::string(64,'8');
 assert(setenv("RAFTDB_IDENTITY_MODE","new",1)==0);
 {
  NativeIdentityFence f(bound,1,3,20000,"genesis","native-test");
  f.observe_hard_state(1,-1,1);
  f.observe_security_floor({1,1,1,1,1,1,1},0,127,certs,keys);
 }
 {std::ofstream out(bound);out<<"test";}
 assert(setenv("RAFTDB_IDENTITY_MODE","resume",1)==0);
 {
  NativeIdentityFence f(bound,1,3,20000,"genesis","native-test");
  auto changed=certs;changed[1]=std::string(64,'9');
  rejected([&]{f.observe_security_floor({1,1,1,1,1,1,1},0,127,changed,keys);});
  rejected([&]{f.observe_security_floor({1,1,1,1,1,1,1},0,127);});
  auto changedKeys=keys;changedKeys[1]=std::string(64,'0');
  rejected([&]{f.observe_security_floor({1,2,1,1,1,1,1},0,127,changed,changedKeys);});
  changedKeys[1]=std::string(64,'d');
  f.observe_security_floor({1,2,1,1,1,1,1},0,127,changed,changedKeys);
 }
 std::filesystem::remove(bound);
 {
  NativeIdentityFence f(bound,1,3,20000,"genesis","native-test",true);
  auto state=f.recovery_floors();
  assert(state["security"]["epochs"][1]=="2");
  assert(state["security"]["activeCertificates"][1]==std::string(64,'9'));
  f.begin_recovery_publication(nlohmann::json{{"test","pending"}});
 }
 rejected([&]{NativeIdentityFence f(bound,1,3,20000,"genesis","native-test");});
 rejected([&]{NativeIdentityFence f(bound,1,3,20000,"genesis","native-test",true);});
 {
  NativeIdentityFence f(bound,1,3,20000,"genesis","native-test",true,true);
  assert(f.pending_recovery_publication()["test"]=="pending");
  rejected([&]{f.issue_recovery_nonce(200);});
  assert(!std::filesystem::exists(root+"/node1.recovery-challenge"));
  assert(f.issue_recovery_nonce(200,120,std::string(64,'a')).size()==64);
 }
 // Losing the identity binding must not allow a new token to be minted
 // over the surviving records, even with no local database.
 const auto binding=root+"/node1.identity";
 const auto savedBinding=binding+".saved";
 std::filesystem::rename(binding,savedBinding);
 assert(setenv("RAFTDB_IDENTITY_MODE","new",1)==0);
 rejected([&]{NativeIdentityFence f(bound,1,3,20000,"genesis","native-test");});
 assert(!std::filesystem::exists(binding));
 std::filesystem::rename(savedBinding,binding);
 assert(setenv("RAFTDB_IDENTITY_MODE","resume",1)==0);
 {
  NativeIdentityFence f(bound,1,3,20000,"genesis","native-test",true,true);
  assert(f.pending_recovery_publication()["test"]=="pending");
 }
 // Opt in from a healthy pre-mirror enrollment, then lose each copy in turn.
 const std::string mirroredDb=root+"/mirrored.sqlite",mirror=root+"/mirror";
 assert(mkdir(mirror.c_str(),0700)==0);
 const auto primaryHard=root+"/node2.hard-state",mirrorHard=mirror+"/node2.hard-state";
 const auto primarySecurity=root+"/node2.security-floor",mirrorSecurity=mirror+"/node2.security-floor";
 const std::array<std::uint64_t,7> initialEpochs{1,1,1,1,1,1,1},nextEpochs{1,1,2,1,1,1,1};
 assert(setenv("RAFTDB_IDENTITY_MODE","new",1)==0);
 {
  NativeIdentityFence f(mirroredDb,2,3,20000,"genesis","native-test");
  f.observe_hard_state(4,-1,8);
  f.observe_security_floor(initialEpochs,5,127);
 }
 {std::ofstream out(mirroredDb);out<<"test";}
 assert(setenv("RAFTDB_IDENTITY_MODE","resume",1)==0);
 assert(setenv("RAFTDB_IDENTITY_FLOOR_MIRROR_DIR",mirror.c_str(),1)==0);
 auto read=[](const std::string& path){
  std::ifstream in(path);
  assert(in);
  return std::string(std::istreambuf_iterator<char>(in),std::istreambuf_iterator<char>());
 };
 {
  NativeIdentityFence f(mirroredDb,2,3,20000,"genesis","native-test");
  assert(read(primaryHard)==read(mirrorHard)&&read(primarySecurity)==read(mirrorSecurity));
 }
 // Leave the primary one update behind, as after a process exit between
 // publishing the mirror and publishing the primary. Retain the newer vote.
 auto beforeVote=read(primaryHard);
 {
  NativeIdentityFence f(mirroredDb,2,3,20000,"genesis","native-test");
  f.observe_hard_state(4,1,9);
  f.observe_security_floor(nextEpochs,9,123);
 }
 {std::ofstream out(primaryHard);out<<beforeVote;}
 std::filesystem::remove(primarySecurity);
 {
  NativeIdentityFence f(mirroredDb,2,3,20000,"genesis","native-test");
  rejected([&]{f.observe_hard_state(4,-1,8);});
  rejected([&]{f.observe_hard_state(4,3,9);});
  rejected([&]{f.observe_security_floor(initialEpochs,5,127);});
  f.observe_hard_state(4,1,9);
  f.observe_security_floor(nextEpochs,9,123);
  assert(read(primaryHard)==read(mirrorHard)&&read(primarySecurity)==read(mirrorSecurity));
 }
 auto currentVote=read(mirrorHard);
 {std::ofstream out(mirrorHard);out<<beforeVote;}
 {
  NativeIdentityFence f(mirroredDb,2,3,20000,"genesis","native-test");
  rejected([&]{f.observe_hard_state(4,1,9);});
  assert(read(primaryHard)==currentVote);
 }
 std::filesystem::remove(mirrorHard);
 std::filesystem::remove(mirroredDb);
 {
  NativeIdentityFence f(mirroredDb,2,3,20000,"genesis","native-test",true);
  auto floors=f.recovery_floors();
  assert(floors["hardState"]["vote"]==1&&floors["security"]["allowed"]==123);
 }
 assert(unsetenv("RAFTDB_IDENTITY_FLOOR_MIRROR_DIR")==0);
 rejected([&]{NativeIdentityFence f(mirroredDb,2,3,20000,"genesis","native-test",true);});
 assert(setenv("RAFTDB_IDENTITY_FLOOR_MIRROR_DIR",mirror.c_str(),1)==0);
 std::filesystem::remove(primaryHard);
 {
  NativeIdentityFence f(mirroredDb,2,3,20000,"genesis","native-test",true);
  rejected([&]{f.recovery_floors();});
 }
 assert(setenv("RAFTDB_IDENTITY_MODE","new",1)==0);
 const auto newDb=root+"/new-mirrored.sqlite";
 {
  NativeIdentityFence f(newDb,3,3,20000,"genesis","native-test");
  f.observe_hard_state(1,-1,0);
  f.observe_security_floor(initialEpochs,0,127);
  assert(read(root+"/node3.hard-state")==read(mirror+"/node3.hard-state"));
  assert(read(root+"/node3.security-floor")==read(mirror+"/node3.security-floor"));
 }
 assert(setenv("RAFTDB_IDENTITY_MODE","resume",1)==0);
 {
  NativeIdentityFence f(newDb,3,3,20000,"genesis","native-test",true);
  f.issue_recovery_nonce(100,120);
  f.begin_recovery_publication(nlohmann::json{{"test","pending"}});
 }
 const auto mirrorBinding=mirror+"/node3.identity";
 const auto validBinding=read(mirrorBinding);
 auto conflict=nlohmann::json::parse(validBinding);
 conflict["pending"]=nullptr;
 {std::ofstream out(mirrorBinding);out<<conflict.dump();}
 rejected([&]{NativeIdentityFence f(newDb,3,3,20000,"genesis","native-test",true,true);});
 {std::ofstream out(mirrorBinding);out<<validBinding;}
 std::filesystem::remove(root+"/node3.identity");
 {
  NativeIdentityFence f(newDb,3,3,20000,"genesis","native-test",true,true);
  assert(f.pending_recovery_publication()["test"]=="pending");
  assert(read(root+"/node3.identity")==read(mirrorBinding));
 }
 std::filesystem::remove_all(root);
}
