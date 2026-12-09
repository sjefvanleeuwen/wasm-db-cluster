// Raft v2: absolute log indexes, durable state, bounded retained suffix,
// and chunked InstallSnapshot. Host owns storage and application snapshots.
using U=unsigned;
const int N=7,L=256,PAYLOAD=512,MAX_SNAPSHOT=16*1024*1024,MAGIC=0x52414632;
struct Entry{int term,value,id;char payload[PAYLOAD];};
struct Node{int magic,nodeId,peers,up,role,term,vote,base,baseTerm,baseState,len,commit,applied,state,deadline,heartbeat,ballots;int next[N],match[N],offset[N];Entry log[L+1];};
struct Msg{int kind,from,to,term,a,b,c,d,e,f;char payload[PAYLOAD];};
static_assert(sizeof(Msg)==552,"wire layout");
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
 #if defined(__wasm__) && !defined(RAFTDB_LINKED_HOST)
extern "C" void *memset(void*p,int v,unsigned long z){auto*q=(unsigned char*)p;while(z--)*q++=(unsigned char)v;return p;}
extern "C" void *memcpy(void*p,const void*s,unsigned long z){auto*q=(unsigned char*)p;auto*r=(const unsigned char*)s;while(z--)*q++=*r++;return p;}
#endif
static int min(int a,int b){return a<b?a:b;}static int max(int a,int b){return a>b?a:b;}
static int randn(int k){rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;return rng%(U)k;}
static Entry& at(int k){return local.log[k-local.base];}
static int termAt(int k){return k>=local.base&&k<=local.len?at(k).term:-1;}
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
 int old=s.base,remaining=s.len-k;
 for(int j=1;j<=remaining;j++)s.log[j]=s.log[k-old+j];
 s.base=k;s.baseTerm=t;s.baseState=s.state;s.log[0]={t,0,0};
 for(int j=0;j<n;j++)s.offset[j]=0;
 save();event(19,self,k,remaining,t);return true;
}
static void apply(int i,bool autoCompact=true){
 auto&s=local;while(s.applied<s.commit){int k=++s.applied;auto x=at(k);bool duplicate=x.id&&host_seen(x.id);if(!duplicate){s.state+=x.value;if(x.id)host_mark(x.id);}event(10,i,k,s.state,x.id);}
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
static void advance(int i){auto&s=local;for(int k=s.len;k>s.commit;k--){if(termAt(k)!=s.term)continue;int votes=1;for(int j=0;j<n;j++)if(j!=i&&s.match[j]>=k)votes++;if(votes>n/2){s.commit=k;save();event(9,i,k,votes,s.term);apply(i);break;}}}
static void win(int i){auto&s=local;s.role=2;event(5,i,s.term);for(int j=0;j<n;j++){s.next[j]=s.len+1;s.match[j]=0;s.offset[j]=0;}if(s.len-s.base<L){s.log[++s.len-s.base]={s.term,0,0};save();}broadcast(i);}
static int count(int mask){int c=0;while(mask){c+=mask&1;mask>>=1;}return c;}
static void election(int i){auto&s=local;s.role=1;s.term++;s.vote=i;s.ballots=1<<i;timer(i);save();event(1,i,s.term);for(int j=0;j<n;j++)if(j!=i)send(1,i,j,s.term,s.len,termAt(s.len));}
static void receive(Msg m){
 int i=m.to,j=m.from;auto&s=local;
 if(!s.up||i!=self||j<0||j>=n||j==self||m.term<0||m.kind<1||m.kind>6)return;
 if(m.kind==1&&(m.a<0||m.b<0||m.b>m.term))return;
 if(m.kind==3&&(m.a<0||m.b<0||m.c<0||m.d<0||m.d>m.term))return;
 if(m.kind==4&&(m.b<0||m.a<0||m.a>1))return;
 if(m.kind==5&&(m.a<=0||m.b<=0||m.b>m.term||m.d<0||m.e<=0||m.e>MAX_SNAPSHOT||m.f<=0||m.f>PAYLOAD||m.d>m.e-m.f))return;
 if(m.kind==6&&(m.a<=0||m.b<0||m.b>MAX_SNAPSHOT||m.c<0||m.c>1))return;
 if(m.term>s.term)follower(i,m.term);
 if(m.kind==1){bool grant=m.term==s.term&&(s.vote==-1||s.vote==j)&&(m.b>termAt(s.len)||(m.b==termAt(s.len)&&m.a>=s.len));if(grant){s.vote=j;timer(i);save();}event(grant?2:3,i,j,m.term);send(2,i,j,s.term,grant);}
 else if(m.kind==2){if(m.term==s.term&&s.role==1&&m.a){s.ballots|=1<<j;event(4,i,j,count(s.ballots),s.term);if(count(s.ballots)>n/2)win(i);}}
 else if(m.kind==3){
  if(m.term<s.term){send(4,i,j,s.term,0,m.a);return;}if(s.role!=0)follower(i,m.term);timer(i);
  if(m.a<s.base||m.a>s.len||termAt(m.a)!=m.b){event(8,i,j,m.a);send(4,i,j,s.term,0,m.a,m.a<s.base?s.base+1:0);return;}
  int k=m.a;bool dirty=false;
  if(m.d){if(k==2147483647)return;k++;if(k-s.base>L){send(4,i,j,s.term,0,m.a);return;}
   if(k<=s.len&&termAt(k)!=m.d){if(k<=s.commit){bad(4,i,k);return;}event(11,i,k,s.len,j);s.len=k-1;dirty=true;}
   if(k>s.len){s.len=k;at(k)={m.d,m.e,m.f};memcpy(at(k).payload,m.payload,PAYLOAD);dirty=true;event(6,i,j,k,m.d);}
  }
  int commit=max(s.commit,min(m.c,k));if(commit!=s.commit){s.commit=commit;dirty=true;}
  if(dirty)save();apply(i);send(4,i,j,s.term,1,k);
 }
 else if(m.kind==4&&m.term==s.term&&s.role==2){
  if(m.a&&m.b<=s.len){s.match[j]=max(s.match[j],m.b);s.next[j]=max(s.next[j],s.match[j]+1);advance(i);}
  else if(!m.a&&m.b==s.next[j]-1&&s.next[j]>s.match[j]+1){if(m.c>s.next[j]&&m.c<=s.len+1)s.next[j]=m.c;else s.next[j]--;}
 }
 else if(m.kind==5){
  if(m.term<s.term)return;if(s.role!=0)follower(i,m.term);timer(i);
  if(m.a<=s.commit){if(m.a>=s.base&&termAt(m.a)!=m.b){bad(5,i,m.a);return;}send(6,i,j,s.term,m.a,m.e,1);return;}
  int offset=host_snapshot_receive(j,m.term,m.a,m.b,m.c,m.d,m.e,m.payload,m.f);
  if(offset<0||offset>m.e)return;
  if(offset<m.e){send(6,i,j,s.term,m.a,offset,0);return;}
  int remain=termAt(m.a)==m.b?s.len-m.a:0,old=s.base;
  for(int q=1;q<=remain;q++)s.log[q]=s.log[m.a-old+q];
  s.base=m.a;s.baseTerm=m.b;s.baseState=m.c;s.len=m.a+remain;s.applied=s.commit=m.a;s.state=m.c;s.log[0]={m.b,0,0};save();event(20,i,m.a,remain,m.b);send(6,i,j,s.term,m.a,m.e,1);
 }
 else if(m.kind==6&&m.term==s.term&&s.role==2&&m.a==s.base&&s.next[j]<=s.base){
  if(m.c){s.match[j]=max(s.match[j],s.base);s.next[j]=s.match[j]+1;s.offset[j]=0;advance(i);replicate(i,j);}
  else if(m.b<host_snapshot_size()){s.offset[j]=m.b;replicate(i,j);}
 }
}
#define API extern "C" __attribute__((visibility("default")))
API void init(int id,int nodes,int seed){self=id;n=nodes;now=0;rng=seed?(U)seed:1;memset(&local,0,sizeof local);local.magic=MAGIC;local.nodeId=id;local.peers=nodes;local.up=1;local.vote=-1;timer(self);save();}
API RaftPtr state_ptr(){return reinterpret_cast<RaftPtr>(&local);}
API int state_capacity(){return sizeof local;}
API int restore(int time,int bytes){
 auto&s=local;if(s.magic!=MAGIC||s.nodeId!=self||s.peers!=n||s.term<0||s.vote< -1||s.vote>=n||s.base<0||s.baseTerm<0||s.baseTerm>s.term||s.len<s.base||s.len-s.base>L||s.commit<s.base||s.commit>s.len||bytes!=sizeFor(s.len-s.base)||s.log[0].term!=s.baseTerm)return 0;
 for(int k=s.base+1;k<=s.len;k++)if(termAt(k)<termAt(k-1)||termAt(k)>s.term)return 0;
 now=time;s.up=1;s.role=0;s.ballots=0;s.applied=s.base;s.state=s.baseState;memset(s.next,0,sizeof s.next);memset(s.match,0,sizeof s.match);memset(s.offset,0,sizeof s.offset);timer(self);return 1;
}
API void replay(){apply(self,false);}
API int compact_log(){return local.up&&compact();}
API RaftPtr inbox_ptr(){return reinterpret_cast<RaftPtr>(&inbox);}
API void deliver(int time,int bytes){if(bytes!=sizeof(Msg)||time<now)return;now=time;receive(inbox);}
API void tick(int time){if(time<now)return;now=time;auto&s=local;if(!s.up)return;if(s.role==2){if(now>=s.heartbeat)broadcast(self);}else if(now>=s.deadline)election(self);}
API void crash(){auto&s=local;s.up=0;s.role=0;s.ballots=0;event(12,self);}
API void recover(int time){now=time;local.up=1;local.role=0;timer(self);event(13,self,local.term);}
static bool canSubmit(int id){auto&s=local;return s.up&&s.role==2&&id>0&&s.len-s.base<L&&s.len<2147483646;}
API int submit(int value,int id){auto&s=local;if(!s.up||s.role!=2||id<=0)return 0;if(host_seen(id))return id;for(int k=s.base+1;k<=s.len;k++)if(at(k).id==id)return id;if(!canSubmit(id))return 0;s.len++;at(s.len)={s.term,value,id};save();event(16,self,s.len,value,id);broadcast(self);return id;}
API RaftPtr command_ptr(){return reinterpret_cast<RaftPtr>(command);}
API RaftPtr payload_ptr(int k){return k>local.base&&k<=local.len?reinterpret_cast<RaftPtr>(at(k).payload):0;}
API int submit_command(int id,int size){auto&s=local;if(!s.up||s.role!=2||id<=0||size<=0||size>=PAYLOAD)return 0;if(host_seen(id))return id;for(int k=s.base+1;k<=s.len;k++)if(at(k).id==id)return id;if(!canSubmit(id))return 0;s.len++;auto&e=at(s.len);e={s.term,0,id};memcpy(e.payload,command,size);save();event(16,self,s.len,0,id);broadcast(self);return id;}
API void force_timeout(){if(local.up&&local.role!=2)local.deadline=now;}
API int get(int f,int j){auto&s=local;switch(f){case 0:return s.up;case 1:return s.role;case 2:return s.term;case 3:return s.vote;case 4:return s.len;case 5:return s.commit;case 6:return s.applied;case 7:return s.state;case 8:return max(0,s.deadline-now);case 9:return count(s.ballots);case 11:return termAt(j);case 12:return j>s.base&&j<=s.len?at(j).value:0;case 13:return j>s.base&&j<=s.len?at(j).id:0;case 14:return j>=0&&j<n?s.match[j]:0;case 15:return j>=0&&j<n?s.next[j]:0;case 16:return s.base;case 17:return s.len-s.base;}return 0;}
