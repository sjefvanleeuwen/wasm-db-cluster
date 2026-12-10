// Test the real dynamic C++ Raft code, independent of browser timing.
#include <cassert>
#include <cstdio>
#include <vector>
#include <array>
#define RAFTDB_LINKED_HOST
#define RAFTDB_DYNAMIC_MEMBERSHIP
#include "raft-node.cpp"
static std::vector<unsigned char> journal;
static std::array<int,3> snapshotConfig{};
static int snapshots=0;
static Msg lastSent{};
static int framesSent=0,snapshotBytes=0;
extern "C" void host_send(const void* bytes,int size){
 assert(size==sizeof lastSent);std::memcpy(&lastSent,bytes,sizeof lastSent);++framesSent;
}
extern "C" void host_event(int kind,int,int,int,int){assert(kind!=18);}
extern "C" void host_persist(const void* p,int n){auto b=static_cast<const unsigned char*>(p);journal.assign(b,b+n);}
extern "C" int host_seen(int){return 0;}
extern "C" void host_mark(int){}
extern "C" int host_snapshot_create(int,int,int){snapshotConfig={get(20,0),get(21,0),get(23,0)};++snapshots;return 1;}
extern "C" int host_snapshot_size(){return snapshotBytes;}
extern "C" void host_snapshot_read(int,void*,int){}
extern "C" int host_snapshot_receive(int,int,int,int,int,int offset,int,const void*,int bytes){return offset+bytes;}
extern "C" int host_snapshot_membership(int i){return snapshotConfig.at(i);}
static void start(int id,int mask){
 assert(membership_bootstrap(mask));init(id,7,42);local.term=2;local.role=2;
 local.len=local.commit=local.applied=1;local.log[1]={2,0,0};local.state=0;
 for(int i=0;i<7;++i){local.next[i]=2;local.match[i]=0;}
}
static void verify_snapshot_ack_progress(){
 snapshotBytes=3*PAYLOAD;
 start(1,7);local.role=0;
 receive(Msg{5,0,1,2,129,2,0,0,snapshotBytes,PAYLOAD});
 const auto first=lastSent;
 assert(first.kind==6&&first.a==129&&first.b==PAYLOAD&&first.c==0&&first.d==1);

 start(0,7);local.base=local.len=local.applied=local.commit=129;local.baseTerm=2;
 local.log[0]={2,0,0};local.next[1]=2;
 sendSnapshot(0,1);
 assert(lastSent.kind==5&&lastSent.d==0);
 receive(first);
 assert(local.offset[1]==PAYLOAD&&lastSent.kind==5&&lastSent.d==PAYLOAD);
 auto second=first;second.b=2*PAYLOAD;second.d=PAYLOAD+1;
 receive(second);
 assert(local.offset[1]==2*PAYLOAD&&lastSent.d==2*PAYLOAD);
 const auto sent=framesSent;
 for(int i=0;i<100;++i){receive(first);receive(second);}
 assert(framesSent==sent&&local.offset[1]==2*PAYLOAD);

 // A restarted receiver can request a rewind using the current chunk reply.
 auto rewind=second;rewind.b=0;rewind.d=2*PAYLOAD+1;
 receive(rewind);
 assert(local.offset[1]==0&&framesSent==sent+1&&lastSent.d==0);
 receive(rewind);
 assert(local.offset[1]==0&&framesSent==sent+1);

 // An older receiver can still advance. An ambiguous rewind waits for
 // the next heartbeat, which avoids multiplying duplicate legacy replies.
 auto legacy=first;legacy.d=0;
 receive(legacy);
 assert(local.offset[1]==PAYLOAD&&framesSent==sent+2&&lastSent.d==PAYLOAD);
 receive(legacy);
 legacy.b=0;receive(legacy);
 assert(local.offset[1]==0&&framesSent==sent+2);
 sendSnapshot(0,1);
 assert(lastSent.d==0&&framesSent==sent+3);

 auto completed=legacy;completed.c=1;completed.b=snapshotBytes-1;
 receive(completed);assert(local.match[1]==0&&framesSent==sent+3);
 completed.b=snapshotBytes;receive(completed);
 assert(local.match[1]==129&&local.next[1]==130&&lastSent.kind==3);
 snapshotBytes=0;
}
int main(){
 unsigned combinations=0;
 for(int old=1;old<128;++old)if(validMask(old))for(int bit=0;bit<7;++bit){
  int next=old^(1<<bit);if(!validMask(next))continue;
  Config a{old,0,0},b{old,next,1},c{next,0,2};
  for(int x=0;x<128;++x){
   assert(quorum(b,x)==(quorum(a,x)&&quorum(c,x)));
   if(!quorum(b,x))continue;
   for(int y=0;y<128;++y)if(quorum(a,y)||quorum(c,y)){assert(x&y);++combinations;}
  }
 }
 start(0,7);
 local.len=2;local.log[2]={2,JOINT_TAG-((7<<7)|15),0};
 local.match[1]=2;advance(0);assert(local.commit==1&&local.len==2);
 local.match[3]=2;advance(0);assert(local.commit==2&&local.len==3&&get(18,0)==15&&get(21,0)==15);
 local.match[1]=3;advance(0);assert(local.commit==2);
 local.match[3]=3;advance(0);assert(local.commit==3&&get(20,0)==15&&!get(21,0)&&local.state==0);
 assert(compact_log());assert(snapshots==1&&snapshotConfig[0]==15&&snapshotConfig[2]==3);
 auto saved=journal;init(0,7,42);std::memcpy(reinterpret_cast<void*>(state_ptr()),saved.data(),saved.size());assert(restore(100,int(saved.size())));assert(get(20,0)==15&&get(23,0)==3);
 // An outgoing leader elected during a joint configuration must not step
 // down merely because it has appended (not committed) the final entry.
 start(0,31);local.len=local.commit=local.applied=2;local.log[2]={2,JOINT_TAG-((31<<7)|30),0};
 advance(0);assert(local.role==2&&local.len==3&&local.commit==2);
 assert(!canSubmit(123));local.match[1]=local.match[2]=3;advance(0);assert(local.role==2&&local.commit==2);
 local.match[3]=3;advance(0);assert(local.commit==3&&local.role==0&&!get(29,0));
 // A new leader initially probes its own log tail. A returning replica
 // that missed compaction lets the leader skip the absent suffix in one reply.
 start(1,7);local.role=0;
 receive(Msg{3,0,1,2,130,2,130});
 const auto missingSuffix=lastSent;
 assert(missingSuffix.kind==4&&missingSuffix.a==0&&missingSuffix.b==130&&missingSuffix.c==2);
 start(0,7);local.base=129;local.len=local.applied=local.commit=130;
 local.next[1]=131;
 receive(missingSuffix);
 assert(local.next[1]==2&&local.match[1]==0);
 receive(missingSuffix);assert(local.next[1]==2); // Ignore stale probes.
 // Preserve a previously confirmed match even if an old or invalid hint
 // claims the follower has lost more entries.
 local.next[1]=131;local.match[1]=120;
 receive(missingSuffix);assert(local.next[1]==121&&local.match[1]==120);
 // Build a real v2 journal byte layout (old header without three membership
 // fields). Restore it without rewriting its term, vote, base or suffix.
 start(0,7);local.magic=MAGIC;local.peers=3;local.vote=2;local.len=local.commit=local.applied=2;local.log[2]={2,17,5};
 constexpr int legacyOffset=__builtin_offsetof(Node,log)-3*sizeof(int);
 std::vector<unsigned char> legacy(legacyOffset+3*sizeof(Entry));
 std::memcpy(legacy.data(),&local,legacyOffset);std::memcpy(legacy.data()+legacyOffset,local.log,3*sizeof(Entry));
 init(0,7,42);std::memcpy(reinterpret_cast<void*>(state_ptr()),legacy.data(),legacy.size());
 assert(restore(200,int(legacy.size())));assert(local.magic==DYNAMIC_MAGIC&&local.peers==7&&local.vote==2&&get(20,0)==7&&get(13,2)==5&&get(12,2)==17);
 // Wrong bootstrap identity and damaged membership metadata fail closed.
 auto bad=legacy;init(0,7,42);assert(membership_bootstrap(15));std::memcpy(reinterpret_cast<void*>(state_ptr()),bad.data(),bad.size());assert(!restore(200,int(bad.size())));
 assert(membership_bootstrap(7));init(0,7,42);local.baseOld=15;assert(!restore(200,sizeFor(0)));
 verify_snapshot_ack_progress();
 std::printf("PASS: dynamic C++ quorum intersection (%u pairs), dual-majority commit, outgoing leader finalization, snapshot configuration and v2 journal migration\n",combinations);
 std::puts("PASS: snapshot chunk acknowledgments, duplicate suppression, restart rewind and legacy interoperability");
}
