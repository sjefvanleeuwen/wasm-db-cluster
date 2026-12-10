// Standalone test of the actual experimental Raft entry and replay path.
#include <cassert>
#include <vector>
#include <cstring>
#define RAFTDB_LINKED_HOST
#define RAFTDB_DYNAMIC_MEMBERSHIP
#define RAFTDB_IDENTITY_LOG_EXPERIMENT
#include "raft-node.cpp"
static std::vector<unsigned char> journal;
static raft_identity::Registry registry;
static int committed=0;
extern "C" void host_send(const void*,int){}
extern "C" void host_event(int kind,int,int index,int voters,int){
 assert(kind!=18);
 if(kind==23){
  raft_identity::Command bytes{};
  std::memcpy(bytes.data(),reinterpret_cast<const void*>(payload_ptr(index)),bytes.size());
  assert(registry.apply_committed(bytes,static_cast<unsigned>(voters)));
  ++committed;
 }
}
extern "C" void host_persist(const void* p,int n){auto b=static_cast<const unsigned char*>(p);journal.assign(b,b+n);}
extern "C" int host_seen(int){return 0;}
extern "C" void host_mark(int){}
extern "C" int host_snapshot_create(int,int,int){return 0;}
extern "C" int host_snapshot_size(){return 0;}
extern "C" void host_snapshot_read(int,void*,int){}
extern "C" int host_snapshot_receive(int,int,int,int,int,int,int,const void*,int){return -1;}
extern "C" int host_snapshot_membership(int){return 0;}
int main(){
 using namespace raft_identity;
 assert(membership_bootstrap(7));init(0,7,42);
 local.term=2;local.role=2;local.len=local.commit=local.applied=1;local.log[1]={2,0,0};
 Pin pin{},key{};pin[0]=42;key[0]=43;Command bytes{};
 assert(encode({3,0,Action::enroll,pin,key},bytes));
 std::memcpy(reinterpret_cast<void*>(command_ptr()),bytes.data(),bytes.size());
 assert(identity_propose(int(bytes.size())-1)==0);
 assert(identity_propose(int(bytes.size()))==2);
 assert(committed==0&&local.commit==1);
 assert(identity_propose(int(bytes.size()))==0);
 local.match[1]=2;advance(0);
 assert(committed==1&&local.commit==2&&local.state==0);
 assert(registry.records()[3].active==pin&&registry.public_key(pin)==key);
 local.match[3]=2;local.next[3]=3;local.offset[3]=256;local.ballots|=1<<3;
 identity_reset_peer(3);
 assert(local.match[3]==0&&local.next[3]==local.len+1&&local.offset[3]==0&&!(local.ballots&(1<<3)));
 auto expected=registry.snapshot();auto saved=journal;
 registry=Registry{};committed=0;init(0,7,42);
 std::memcpy(reinterpret_cast<void*>(state_ptr()),saved.data(),saved.size());
 assert(restore(100,int(saved.size())));replay();
 assert(committed==1&&registry.snapshot()==expected&&local.state==0);
 // A corrupted command must not be accepted as a durable journal.
 at(2).payload[0]=0;
 assert(!restore(100,int(saved.size())));
 std::vector<unsigned char> seeded(state_capacity());
 auto before=journal;
 assert(!identity_recovery_journal(seeded.data(),int(seeded.size()),3,10,4,0,15,9,5,4,1,8));
 assert(!identity_recovery_journal(seeded.data(),int(seeded.size()),3,7,4,0,7,6,5,4,1,8));
 assert(!identity_recovery_journal(seeded.data(),int(seeded.size()),3,10,4,0,7,9,3,4,1,8));
 assert(!identity_recovery_journal(seeded.data(),int(seeded.size()),4,10,4,17,15,0,5,5,2,8));
 assert(identity_recovery_journal(seeded.data(),int(seeded.size()),3,10,4,17,7,0,5,5,2,8));
 int length=identity_recovery_journal(seeded.data(),int(seeded.size()),3,10,4,17,7,9,5,5,2,8);
 assert(length>0&&journal==before); // offline serializer does not mutate or persist
 init(3,7,43);std::memcpy(reinterpret_cast<void*>(state_ptr()),seeded.data(),length);
 assert(restore(100,length));replay();
 assert(get(16,0)==10&&get(5,0)==10&&get(6,0)==10&&get(7,0)==17);
 assert(get(2,0)==5&&get(3,0)==2&&get(20,0)==7&&get(23,0)==9&&!get(29,0));
 tick(2000);assert(get(1,0)==0&&get(2,0)==5&&get(3,0)==2);
 length=identity_recovery_journal(seeded.data(),int(seeded.size()),3,10,4,17,7,9,6,5,2,8);
 assert(length>0);std::memcpy(reinterpret_cast<void*>(state_ptr()),seeded.data(),length);
 assert(restore(2000,length)&&get(3,0)==-1&&get(2,0)==6);
}
