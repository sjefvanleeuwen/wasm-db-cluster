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
 std::filesystem::remove(root+"/node0.hard-state");
 {
  NativeIdentityFence f(db,0,3,20000,"genesis","native-test");
  rejected([&]{f.observe_hard_state(3,1,2);});
 }
 std::filesystem::remove_all(root);
}
