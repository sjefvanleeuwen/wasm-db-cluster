// Tests the independent local election/commit floor across restart.
#define RAFTDB_IDENTITY_LOG_EXPERIMENT
#include "native-identity-fence.h"
#include <cassert>
#include <functional>
#include <fstream>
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
  auto fresh=f.issue_recovery_nonce(103,120);assert(fresh!=nonce);
 }
 assert(!std::filesystem::exists(db));
 {std::ofstream out(db);out<<"test";}
 std::filesystem::remove(root+"/node0.hard-state");
 {
  NativeIdentityFence f(db,0,3,20000,"genesis","native-test");
  rejected([&]{f.observe_hard_state(3,1,2);});
 }
 std::filesystem::remove_all(root);
}
