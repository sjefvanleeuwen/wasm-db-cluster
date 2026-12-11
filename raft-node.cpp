// Raft v2: absolute log indexes, durable state, bounded retained suffix,
// and chunked InstallSnapshot. Host owns storage and application snapshots.
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
#if !defined(RAFTDB_DYNAMIC_MEMBERSHIP) || !defined(RAFTDB_LINKED_HOST)
#error Identity log experiment requires linked dynamic membership host
#endif
#include "identity-lifecycle.h"
#endif
using U=unsigned;
const int N=7,L=256,PAYLOAD=512,MAX_SNAPSHOT=16*1024*1024,MAGIC=0x52414632;
struct Entry{int term,value,id;char payload[PAYLOAD];};
struct Node{int magic,nodeId,peers,up,role,term,vote,base,baseTerm,baseState,len,commit,applied,state,deadline,heartbeat,ballots;int next[N],match[N],offset[N];
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
 int baseOld,baseNew,baseConfigIndex;
#endif
 Entry log[L+1];};
struct Msg{int kind,from,to,term,a,b,c,d,e,f;char payload[PAYLOAD];};
static_assert(sizeof(Msg)==552,"wire layout");
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
static constexpr int DYNAMIC_MAGIC=0x52414633;
static int initialMask=7;
#endif
static Node local;static Msg inbox;static char command[PAYLOAD];static int n,self,now;static U rng;
#if defined(__wasm__) && !defined(RAFTDB_LINKED_HOST)
#define HOST(x) extern "C" __attribute__((import_module("host"),import_name(#x)))
#else
#include <cstring>
#define HOST(x) extern "C"
#endif
using RaftPtr=__UINTPTR_TYPE__;
HOST(send) void host_send(const void*,int);
HOST(event) void host_event(int,int,int,int,int);
HOST(persist) void host_persist(const void*,int);
HOST(seen) int host_seen(int);
HOST(mark) void host_mark(int);
HOST(snapshot_create) int host_snapshot_create(int,int,int);
HOST(snapshot_size) int host_snapshot_size();
HOST(snapshot_read) void host_snapshot_read(int,void*,int);
HOST(snapshot_receive) int host_snapshot_receive(int,int,int,int,int,int,int,const void*,int);
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
HOST(snapshot_membership) int host_snapshot_membership(int);
#endif
 #if defined(__wasm__) && !defined(RAFTDB_LINKED_HOST)
extern "C" void *memset(void*p,int v,unsigned long z){auto*q=(unsigned char*)p;while(z--)*q++=(unsigned char)v;return p;}
extern "C" void *memcpy(void*p,const void*s,unsigned long z){auto*q=(unsigned char*)p;auto*r=(const unsigned char*)s;while(z--)*q++=*r++;return p;}
#endif
static int min(int a,int b){return a<b?a:b;}static int max(int a,int b){return a>b?a:b;}
static int randn(int k){rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;return rng%(U)k;}
static Entry& at(int k){return local.log[k-local.base];}
static int termAt(int k){return k>=local.base&&k<=local.len?at(k).term:-1;}
static int count(int mask){int c=0;while(mask){c+=mask&1;mask>>=1;}return c;}
struct Config{int oldMask,newMask,index;};
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
// Membership entries have id=0 and a reserved value encoding. They never
// enter application arithmetic or the SQL state machine.
static constexpr int JOINT_TAG=-1000, FINAL_TAG=-20000;
static bool validMask(int m){return m>0&&m<128&&count(m)>=3;}
static bool jointValue(int v){return v<=JOINT_TAG&&v>FINAL_TAG;}
static bool finalValue(int v){return v<FINAL_TAG&&v>=FINAL_TAG-127;}
static bool configEntry(const Entry& e){return e.id==0&&(jointValue(e.value)||finalValue(e.value));}
static bool validConfig(Config c){return validMask(c.oldMask)&&(!c.newMask||(validMask(c.newMask)&&count(c.oldMask^c.newMask)==1))&&c.index>=0;}
static bool nextConfig(Config& c,const Entry& e,int k){
 if(!configEntry(e))return true;
 if(jointValue(e.value)){
  int code=JOINT_TAG-e.value,old=code>>7,next=code&127;
  if(c.newMask||old!=c.oldMask||!validMask(next)||count(old^next)!=1)return false;
  c={old,next,k};return true;
 }
 int next=FINAL_TAG-e.value;
 if(!c.newMask||next!=c.newMask)return false;
 c={next,0,k};return true;
}
static Config configAt(int k){
 Config c{local.baseOld,local.baseNew,local.baseConfigIndex};
 for(int j=local.base+1;j<=k&&j<=local.len;++j)if(!nextConfig(c,at(j),j))return {0,0,-1};
 return c;
}
#else
static bool configEntry(const Entry&){return false;}
static Config configAt(int){return {(1<<n)-1,0,0};}
#endif
static int members(Config c){return c.oldMask|c.newMask;}
static bool quorum(Config c,int votes){
 return c.oldMask&&count(votes&c.oldMask)>count(c.oldMask)/2&&(!c.newMask||count(votes&c.newMask)>count(c.newMask)/2);
}
// Reserved outside the joint/final membership encodings.
static constexpr int IDENTITY_TAG=-30000;
static bool identityEntry(const Entry& e){return e.id==0&&e.value==IDENTITY_TAG;}
static bool validIdentityEntry(const Entry& e){
 if(!identityEntry(e))return true;
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
 raft_identity::Command bytes{};memcpy(bytes.data(),e.payload,bytes.size());
 for(unsigned i=bytes.size();i<PAYLOAD;++i)if(e.payload[i])return false;
 raft_identity::Change c{};return raft_identity::decode(bytes,c);
#else
 return false;
#endif
}
static int sizeFor(int count){return __builtin_offsetof(Node,log)+(count+1)*sizeof(Entry);}
static void save(){host_persist(&local,sizeFor(local.len-local.base));}
static void event(int k,int a,int b=0,int c=0,int d=0){host_event(k,a,b,c,d);}
static void timer(int i){local.deadline=now+350+randn(301);}
static void bad(int reason,int i,int index){event(18,i,reason,index);}
static void send(int kind,int from,int to,int term,int a=0,int b=0,int c=0,int d=0,int e=0,int f=0,const char* payload=nullptr){Msg m={kind,from,to,term,a,b,c,d,e,f};if(payload)memcpy(m.payload,payload,PAYLOAD);host_send(&m,sizeof m);}
static void follower(int i,int term){auto&s=local;if(term>s.term){s.term=term;s.vote=-1;save();}if(s.role!=0)event(7,i,s.term);s.role=0;s.ballots=0;timer(i);}
static bool compact(){
 auto&s=local;if(s.applied!=s.commit||s.applied<=s.base)return false;
 int k=s.applied,t=termAt(k);
 if(!host_snapshot_create(k,t,s.state))return false;
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
 auto cfg=configAt(k);if(!validConfig(cfg))return false;
 s.baseOld=cfg.oldMask;s.baseNew=cfg.newMask;s.baseConfigIndex=cfg.index;
#endif
 int old=s.base,remaining=s.len-k;
 for(int j=1;j<=remaining;j++)s.log[j]=s.log[k-old+j];
 s.base=k;s.baseTerm=t;s.baseState=s.state;s.log[0]={t,0,0};
 for(int j=0;j<n;j++)s.offset[j]=0;
 save();event(19,self,k,remaining,t);return true;
}
static void apply(int i,bool autoCompact=true){
 auto&s=local;while(s.applied<s.commit){int k=++s.applied;auto x=at(k);bool duplicate=x.id&&host_seen(x.id);if(!duplicate&&!configEntry(x)&&!identityEntry(x)){s.state+=x.value;if(x.id)host_mark(x.id);}event(10,i,k,s.state,x.id);
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
 if(identityEntry(x))event(23,i,k,members(configAt(k)),0);
#endif
}
 if(autoCompact&&s.applied-s.base>=128)compact();
}
static void sendSnapshot(int i,int j){
 auto&s=local;int total=host_snapshot_size(),offset=s.offset[j];
 if(total<=0||total>MAX_SNAPSHOT)return;
 if(offset<0||offset>=total)offset=s.offset[j]=0;
 int bytes=min(PAYLOAD,total-offset);char payload[PAYLOAD]={};host_snapshot_read(offset,payload,bytes);
 send(5,i,j,s.term,s.base,s.baseTerm,s.baseState,offset,total,bytes,payload);
}
static void replicate(int i,int j){auto&s=local;int k=s.next[j];if(k<=s.base){sendSnapshot(i,j);return;}int p=k-1;if(k<=s.len){auto x=at(k);send(3,i,j,s.term,p,termAt(p),s.commit,x.term,x.value,x.id,x.payload);}else send(3,i,j,s.term,p,termAt(p),s.commit,0,0,0);}
static void broadcast(int i){for(int j=0;j<n;j++)if(j!=i)replicate(i,j);local.heartbeat=now+100;}
static void advance(int i){
 auto&s=local;for(int k=s.len;k>s.commit;k--){
  if(termAt(k)!=s.term)continue;
  int votes=1<<i;for(int j=0;j<n;j++)if(j!=i&&s.match[j]>=k)votes|=1<<j;
  if(quorum(configAt(s.len),votes)){s.commit=k;save();event(9,i,k,count(votes&members(configAt(s.len))),s.term);apply(i);break;}
 }
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
 // A final configuration may only follow a committed joint entry.
 // Commit the final entry under the new configuration, as in Raft joint consensus.
 auto latest=configAt(s.len),committed=configAt(s.commit);
 if(s.role==2&&latest.newMask&&committed.index==latest.index&&termAt(s.commit)==s.term&&s.len-s.base<L&&s.len<2147483646){
  s.log[++s.len-s.base]={s.term,FINAL_TAG-latest.newMask,0};save();event(22,i,s.len,latest.newMask);broadcast(i);
 }
 // A leader from the outgoing configuration may finish a committed joint
 // transition after failover. Replicate the final entry under the new
 // quorum, then announce its commit before stepping down.
 if(s.role==2&&!(members(configAt(s.commit))&(1<<i))){broadcast(i);follower(i,s.term);}
#endif
}
static void win(int i){auto&s=local;s.role=2;event(5,i,s.term);for(int j=0;j<n;j++){s.next[j]=s.len+1;s.match[j]=0;s.offset[j]=0;}if(s.len-s.base<L){s.log[++s.len-s.base]={s.term,0,0};save();}broadcast(i);}
static void election(int i){auto&s=local;auto cfg=configAt(s.len);if(!(members(cfg)&(1<<i))){timer(i);return;}s.role=1;s.term++;s.vote=i;s.ballots=1<<i;timer(i);save();event(1,i,s.term);for(int j=0;j<n;j++)if(j!=i&&(members(cfg)&(1<<j)))send(1,i,j,s.term,s.len,termAt(s.len));}
static void receive(Msg m){
 int i=m.to,j=m.from;auto&s=local;
 if(!s.up||i!=self||j<0||j>=n||j==self||m.term<0||m.kind<1||m.kind>6)return;
 if(m.kind==1&&(m.a<0||m.b<0||m.b>m.term))return;
 if(m.kind==3&&(m.a<0||m.b<0||m.c<0||m.d<0||m.d>m.term))return;
 if(m.kind==4&&(m.b<0||m.a<0||m.a>1))return;
 if(m.kind==5&&(m.a<=0||m.b<=0||m.b>m.term||m.d<0||m.e<=0||m.e>MAX_SNAPSHOT||m.f<=0||m.f>PAYLOAD||m.d>m.e-m.f))return;
 if(m.kind==6&&(m.a<=0||m.b<0||m.b>MAX_SNAPSHOT||m.c<0||m.c>1||m.d<0||m.d>MAX_SNAPSHOT))return;
 if((m.kind==1||m.kind==2)&&(!(members(configAt(s.len))&(1<<j))||!(members(configAt(s.len))&(1<<i))))return;
 if(m.term>s.term)follower(i,m.term);
 if(m.kind==1){bool grant=m.term==s.term&&(s.vote==-1||s.vote==j)&&(m.b>termAt(s.len)||(m.b==termAt(s.len)&&m.a>=s.len));if(grant){s.vote=j;timer(i);save();}event(grant?2:3,i,j,m.term);send(2,i,j,s.term,grant);}
 else if(m.kind==2){if(m.term==s.term&&s.role==1&&m.a){s.ballots|=1<<j;event(4,i,j,count(s.ballots),s.term);if(quorum(configAt(s.len),s.ballots))win(i);}}
 else if(m.kind==3){
  if(m.term<s.term){send(4,i,j,s.term,0,m.a);return;}if(s.role!=0)follower(i,m.term);timer(i);
  if(m.a<s.base||m.a>s.len||termAt(m.a)!=m.b){
   event(8,i,j,m.a);
   // Advertise the compacted boundary or the end of a missing suffix.
   int retry=m.a<s.base?s.base+1:m.a>s.len?s.len+1:0;
   send(4,i,j,s.term,0,m.a,retry);return;
  }
  int k=m.a;bool dirty=false;
  if(m.d){if(k==2147483647)return;k++;if(k-s.base>L){send(4,i,j,s.term,0,m.a);return;}
   if(k<=s.len&&termAt(k)!=m.d){if(k<=s.commit){bad(4,i,k);return;}event(11,i,k,s.len,j);s.len=k-1;dirty=true;}
   if(k>s.len){
   Entry candidate={m.d,m.e,m.f};memcpy(candidate.payload,m.payload,PAYLOAD);
   if(!validIdentityEntry(candidate)){bad(8,i,k);return;}
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
    Entry incoming={m.d,m.e,m.f};auto cfg=configAt(k-1);if(!nextConfig(cfg,incoming,k)){bad(6,i,k);return;}
#endif
    s.len=k;at(k)={m.d,m.e,m.f};memcpy(at(k).payload,m.payload,PAYLOAD);dirty=true;event(6,i,j,k,m.d);}
  }
  int commit=max(s.commit,min(m.c,k));if(commit!=s.commit){s.commit=commit;dirty=true;}
  if(dirty)save();apply(i);send(4,i,j,s.term,1,k);
 }
 else if(m.kind==4&&m.term==s.term&&s.role==2){
  if(m.a&&m.b<=s.len){s.match[j]=max(s.match[j],m.b);s.next[j]=max(s.next[j],s.match[j]+1);advance(i);}
  else if(!m.a&&m.b==s.next[j]-1&&s.next[j]>s.match[j]+1){
   if(m.c>s.next[j]&&m.c<=s.len+1)s.next[j]=m.c;
   else if(m.c>0&&m.c<s.next[j])s.next[j]=max(s.match[j]+1,m.c);
   else --s.next[j];
  }
 }
 else if(m.kind==5){
  if(m.term<s.term)return;if(s.role!=0)follower(i,m.term);timer(i);
  if(m.a<=s.commit){if(m.a>=s.base&&termAt(m.a)!=m.b){bad(5,i,m.a);return;}send(6,i,j,s.term,m.a,m.e,1,m.d+1);return;}
  int offset=host_snapshot_receive(j,m.term,m.a,m.b,m.c,m.d,m.e,m.payload,m.f);
  if(offset<0||offset>m.e)return;
  // Echo the chunk offset plus one. Zero identifies replies from older voters.
  if(offset<m.e){send(6,i,j,s.term,m.a,offset,0,m.d+1);return;}
  int remain=termAt(m.a)==m.b?s.len-m.a:0,old=s.base;
  for(int q=1;q<=remain;q++)s.log[q]=s.log[m.a-old+q];
  #if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
  s.baseOld=host_snapshot_membership(0);s.baseNew=host_snapshot_membership(1);s.baseConfigIndex=host_snapshot_membership(2);
  if(!validConfig({s.baseOld,s.baseNew,s.baseConfigIndex})||s.baseConfigIndex>m.a){bad(7,i,m.a);return;}
#endif
  s.base=m.a;s.baseTerm=m.b;s.baseState=m.c;s.len=m.a+remain;s.applied=s.commit=m.a;s.state=m.c;s.log[0]={m.b,0,0};save();event(20,i,m.a,remain,m.b);send(6,i,j,s.term,m.a,m.e,1,m.d+1);
 }
 else if(m.kind==6&&m.term==s.term&&s.role==2&&m.a==s.base&&s.next[j]<=s.base){
  const int total=host_snapshot_size(),offset=s.offset[j];
  if(total<=0)return;
  if(m.c&&m.b==total){s.match[j]=max(s.match[j],s.base);s.next[j]=s.match[j]+1;s.offset[j]=0;advance(i);replicate(i,j);}
  else if(!m.c&&m.b<total&&m.b!=offset&&(m.d==0||m.d==offset+1)){
   s.offset[j]=m.b;
   // A delayed reply may trail the active chunk. Current replies can also
   // request a genuine rewind when a follower has restarted. A legacy rewind
   // waits for the next heartbeat instead of feeding another reply loop.
   if(m.d!=0||m.b>offset)replicate(i,j);
  }
 }
}
#define API extern "C" __attribute__((visibility("default")))
API void init(int id,int nodes,int seed){self=id;n=nodes;now=0;rng=seed?(U)seed:1;memset(&local,0,sizeof local);local.magic=MAGIC;
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
 local.magic=DYNAMIC_MAGIC;local.baseOld=initialMask;local.baseNew=0;local.baseConfigIndex=0;
#endif
 local.nodeId=id;local.peers=nodes;local.up=1;local.vote=-1;timer(self);save();}
API RaftPtr state_ptr(){return reinterpret_cast<RaftPtr>(&local);}
API int state_capacity(){return sizeof local;}
API int restore(int time,int bytes){
 auto&s=local;
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
 // Upgrade a v2 fixed-browser journal in memory. All original log entries
 // and the original voter set are retained. The next durable write is v3.
 if(s.magic==MAGIC){
  constexpr int oldOffset=__builtin_offsetof(Node,log)-3*sizeof(int);
  if(s.nodeId!=self||s.peers<3||s.peers>7||s.peers!=count(initialMask)||s.base<0||s.len<s.base||s.len-s.base>L||bytes!=oldOffset+(s.len-s.base+1)*int(sizeof(Entry)))return 0;
  memmove(reinterpret_cast<char*>(&s)+__builtin_offsetof(Node,log),reinterpret_cast<char*>(&s)+oldOffset,bytes-oldOffset);
  bytes+=3*sizeof(int);s.magic=DYNAMIC_MAGIC;s.peers=n;s.baseOld=initialMask;s.baseNew=0;s.baseConfigIndex=0;
 }
 if(s.magic!=DYNAMIC_MAGIC||!validConfig({s.baseOld,s.baseNew,s.baseConfigIndex})||s.baseConfigIndex>s.base)return 0;
#else
 if(s.magic!=MAGIC)return 0;
#endif
 if(s.nodeId!=self||s.peers!=n||s.term<0||s.vote< -1||s.vote>=n||s.base<0||s.baseTerm<0||s.baseTerm>s.term||s.len<s.base||s.len-s.base>L||s.commit<s.base||s.commit>s.len||bytes!=sizeFor(s.len-s.base)||s.log[0].term!=s.baseTerm)return 0;
 for(int k=s.base+1;k<=s.len;k++)if(termAt(k)<termAt(k-1)||termAt(k)>s.term||!validIdentityEntry(at(k)))return 0;
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
 if(!validConfig(configAt(s.len))||!validConfig(configAt(s.commit)))return 0;
 if(!s.baseConfigIndex&&(s.baseOld!=initialMask||s.baseNew))return 0;
#endif
 now=time;s.up=1;s.role=0;s.ballots=0;s.applied=s.base;s.state=s.baseState;memset(s.next,0,sizeof s.next);memset(s.match,0,sizeof s.match);memset(s.offset,0,sizeof s.offset);timer(self);return 1;
}
API void replay(){apply(self,false);}
API int compact_log(){return local.up&&compact();}
API RaftPtr inbox_ptr(){return reinterpret_cast<RaftPtr>(&inbox);}
API void deliver(int time,int bytes){if(bytes!=sizeof(Msg)||time<now)return;now=time;receive(inbox);}
API void tick(int time){if(time<now)return;now=time;auto&s=local;if(!s.up)return;if(s.role==2){if(now>=s.heartbeat)broadcast(self);}else if(now>=s.deadline)election(self);}
API void crash(){auto&s=local;s.up=0;s.role=0;s.ballots=0;event(12,self);}
API void recover(int time){now=time;local.up=1;local.role=0;timer(self);event(13,self,local.term);}
static bool canSubmit(int id){auto&s=local;return s.up&&s.role==2&&(members(configAt(s.len))&(1<<self))&&id>0&&s.len-s.base<L&&s.len<2147483646;}
API int submit(int value,int id){auto&s=local;if(!s.up||s.role!=2||id<=0)return 0;if(host_seen(id))return id;for(int k=s.base+1;k<=s.len;k++)if(at(k).id==id)return id;if(!canSubmit(id))return 0;s.len++;at(s.len)={s.term,value,id};save();event(16,self,s.len,value,id);broadcast(self);return id;}
API RaftPtr command_ptr(){return reinterpret_cast<RaftPtr>(command);}
API RaftPtr payload_ptr(int k){return k>local.base&&k<=local.len?reinterpret_cast<RaftPtr>(at(k).payload):0;}
API int submit_command(int id,int size){auto&s=local;if(!s.up||s.role!=2||id<=0||size<=0||size>=PAYLOAD)return 0;if(host_seen(id))return id;for(int k=s.base+1;k<=s.len;k++)if(at(k).id==id)return id;if(!canSubmit(id))return 0;s.len++;auto&e=at(s.len);e={s.term,0,id};memcpy(e.payload,command,size);save();event(16,self,s.len,0,id);broadcast(self);return id;}
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
API int membership_bootstrap(int mask){if(!validMask(mask))return 0;initialMask=mask;return 1;}
API int membership_propose(int target){
 auto&s=local;auto cfg=configAt(s.len);
 if(!s.up||s.role!=2||!validMask(target)||cfg.newMask||configAt(s.commit).index!=cfg.index||s.commit!=s.len||termAt(s.commit)!=s.term||s.len-s.base>L-2||s.len>=2147483645)return 0;
 // One member at a time; don't remove the serving leader in this version.
 if(count(cfg.oldMask^target)!=1||!(target&(1<<self)))return 0;
 int added=target&~cfg.oldMask;for(int j=0;j<n;j++)if((added&(1<<j))&&s.match[j]<s.commit)return 0;
 s.log[++s.len-s.base]={s.term,JOINT_TAG-((cfg.oldMask<<7)|target),0};save();event(21,self,s.len,cfg.oldMask,target);broadcast(self);return s.len;
}
#endif
#if defined(RAFTDB_IDENTITY_LOG_EXPERIMENT)
// Experimental trusted-host entry point; no production caller is enabled.
// A newly activated certificate is not entitled to replication progress
// acknowledged by the previous certificate in the same slot.
// Offline serialization only. The caller must independently verify a
// recovery bundle and atomically install its snapshot and journal. This
// function neither changes the current Raft node nor persists or sends.
API int identity_recovery_journal(void* out,int capacity,int slot,int checkpoint,int checkpointTerm,int state,
 int voters,int configIndex,int term,int floorTerm,int floorVote,int floorCommit){
 if(!out||capacity<sizeFor(0)||slot<0||slot>=N||!validMask(voters)||(voters&(1<<slot))||
    checkpoint<=0||checkpoint>=2147483647||checkpointTerm<=0||term<checkpointTerm||term<floorTerm||
    floorTerm<0||floorVote< -1||floorVote>=N||(!floorTerm&&floorVote!=-1)||floorCommit<0||checkpoint<floorCommit||
    configIndex<0||configIndex>checkpoint||(!configIndex&&voters!=initialMask))return 0;
 Node recovered{};recovered.magic=DYNAMIC_MAGIC;recovered.nodeId=slot;recovered.peers=N;recovered.up=1;
 recovered.role=0;recovered.term=term;recovered.vote=term==floorTerm?floorVote:-1;
 recovered.base=recovered.len=recovered.commit=recovered.applied=checkpoint;
 recovered.baseTerm=checkpointTerm;recovered.baseState=recovered.state=state;
 recovered.baseOld=voters;recovered.baseNew=0;recovered.baseConfigIndex=configIndex;
 recovered.log[0]={checkpointTerm,0,0};
 memcpy(out,&recovered,sizeFor(0));return sizeFor(0);
}
API void identity_reset_peer(int peer){
 if(peer<0||peer>=n||peer==self)return;
 auto& s=local;s.match[peer]=0;s.next[peer]=s.len+1;s.offset[peer]=0;
 s.ballots&=~(1<<peer);
}
API int identity_propose(int size){
 auto& s=local;auto cfg=configAt(s.len);
 if(size!=int(raft_identity::Command{}.size())||!canSubmit(1)||cfg.newMask||
    s.commit!=s.len||s.applied!=s.commit||termAt(s.commit)!=s.term)return 0;
 Entry e={s.term,IDENTITY_TAG,0};memcpy(e.payload,command,size);
 if(!validIdentityEntry(e))return 0;
 at(++s.len)=e;save();broadcast(self);return s.len;
}
#endif
API void force_timeout(){if(local.up&&local.role!=2)local.deadline=now;}
API int get(int f,int j){auto&s=local;switch(f){case 0:return s.up;case 1:return s.role;case 2:return s.term;case 3:return s.vote;case 4:return s.len;case 5:return s.commit;case 6:return s.applied;case 7:return s.state;case 8:return max(0,s.deadline-now);case 9:return count(s.ballots);case 11:return termAt(j);case 12:return j>s.base&&j<=s.len?at(j).value:0;case 13:return j>s.base&&j<=s.len?at(j).id:0;case 14:return j>=0&&j<n?s.match[j]:0;case 15:return j>=0&&j<n?s.next[j]:0;case 30:return j>=0&&j<n?s.offset[j]:0;case 16:return s.base;case 17:return s.len-s.base;case 18:return configAt(s.len).oldMask;case 19:return configAt(s.len).newMask;case 20:return configAt(s.commit).oldMask;case 21:return configAt(s.commit).newMask;case 22:return configAt(s.len).index;case 23:return configAt(s.commit).index;
#if defined(RAFTDB_DYNAMIC_MEMBERSHIP)
case 26:return s.baseOld;case 27:return s.baseNew;case 28:return s.baseConfigIndex;case 29:return (members(configAt(s.len))&(1<<self))?1:0;
#endif
}return 0;}
