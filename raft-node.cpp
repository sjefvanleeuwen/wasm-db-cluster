// One isolated Raft node per WASM instance. No network or peer memory in the core.
// Freestanding C++17, no host imports. Time is virtual milliseconds.
using U=unsigned; const int N=7,L=256;
const int PAYLOAD=512;
struct Entry{int term,value,id; char payload[PAYLOAD];};
struct Node{int up,role,term,vote,len,commit,applied,state,deadline,heartbeat,ballots; int next[N],match[N]; Entry log[L+1];};
// Wire format: 10 signed 32-bit little-endian fields (40 bytes).
struct Msg{int kind,from,to,term,a,b,c,d,e,f; char payload[PAYLOAD];};
static_assert(sizeof(Msg)==552,"wire layout");
static Node local; static Msg inbox; static char command[PAYLOAD];
static int n,self,now; static U rng;
extern "C" __attribute__((import_module("host"),import_name("send"))) void host_send(const void*,int);
extern "C" __attribute__((import_module("host"),import_name("event"))) void host_event(int,int,int,int,int);
extern "C" void *memset(void*p,int v,unsigned long z){auto*q=(unsigned char*)p;while(z--)*q++=(unsigned char)v;return p;}
extern "C" void *memcpy(void*p,const void*s,unsigned long z){auto*q=(unsigned char*)p;auto*r=(const unsigned char*)s;while(z--)*q++=*r++;return p;}
static int min(int a,int b){return a<b?a:b;} static int max(int a,int b){return a>b?a:b;}
static int randn(int k){rng^=rng<<13;rng^=rng>>17;rng^=rng<<5;return rng%(U)k;}
static void event(int k,int a,int b=0,int c=0,int d=0){host_event(k,a,b,c,d);}
static void timer(int i){local.deadline=now+350+randn(301);}
static void bad(int reason,int i,int index){event(18,i,reason,index);}
static void send(int kind,int from,int to,int term,int a=0,int b=0,int c=0,int d=0,int e=0,int f=0,const char* payload=nullptr){Msg m={kind,from,to,term,a,b,c,d,e,f};if(payload)memcpy(m.payload,payload,PAYLOAD);host_send(&m,sizeof m);}
static void follower(int i,int term){auto &s=local;if(term>s.term){s.term=term;s.vote=-1;}if(s.role!=0)event(7,i,s.term);s.role=0;s.ballots=0;timer(i);}
static void apply(int i){auto&s=local;while(s.applied<s.commit){int k=++s.applied;auto x=s.log[k];bool duplicate=false;if(x.id)for(int j=1;j<k;j++)if(s.log[j].id==x.id){duplicate=true;break;}if(!duplicate)s.state+=x.value;event(10,i,k,s.state,x.id);}}
static void replicate(int i,int j){auto&s=local;int k=s.next[j],p=k-1; if(k<=s.len){auto x=s.log[k];send(3,i,j,s.term,p,s.log[p].term,s.commit,x.term,x.value,x.id,x.payload);}else send(3,i,j,s.term,p,s.log[p].term,s.commit,0,0,0);}
static void broadcast(int i){for(int j=0;j<n;j++)if(j!=i)replicate(i,j);local.heartbeat=now+100;}
static void advance(int i){auto&s=local;for(int k=s.len;k>s.commit;k--){if(s.log[k].term!=s.term)continue;int votes=1;for(int j=0;j<n;j++)if(j!=i&&s.match[j]>=k)votes++;if(votes>n/2){s.commit=k;event(9,i,k,votes,s.term);apply(i);break;}}}
static void win(int i){auto&s=local;s.role=2;event(5,i,s.term);for(int j=0;j<n;j++){s.next[j]=s.len+1;s.match[j]=0;}if(s.len<L)s.log[++s.len]={s.term,0,0};broadcast(i);}
static int count(int mask){int c=0;while(mask){c+=mask&1;mask>>=1;}return c;}
static void election(int i){auto&s=local;s.role=1;s.term++;s.vote=i;s.ballots=1<<i;timer(i);event(1,i,s.term);for(int j=0;j<n;j++)if(j!=i)send(1,i,j,s.term,s.len,s.log[s.len].term);}
static void receive(Msg m){int i=m.to,j=m.from;auto&s=local;if(!s.up||i!=self||j<0||j>=n||j==self||m.term<0)return; if(m.kind<1||m.kind>4)return; if(m.kind==1&&(m.a<0||m.a>L||m.b<0))return; if(m.kind==3&&(m.a<0||m.a>L||m.b<0||m.c<0||m.c>L||m.d<0||m.d>m.term))return; if(m.kind==4&&(m.b<0||m.b>L||m.a<0||m.a>1))return;if(m.term>s.term)follower(i,m.term);
 if(m.kind==1){bool grant=m.term==s.term&&(s.vote==-1||s.vote==j)&&(m.b>s.log[s.len].term||(m.b==s.log[s.len].term&&m.a>=s.len));if(grant){s.vote=j;timer(i);}event(grant?2:3,i,j,m.term);send(2,i,j,s.term,grant);}
 else if(m.kind==2){if(m.term==s.term&&s.role==1&&m.a){s.ballots|=1<<j;event(4,i,j,count(s.ballots),s.term);if(count(s.ballots)>n/2)win(i);}}
 else if(m.kind==3){if(m.term<s.term){send(4,i,j,s.term,0,m.a);return;}if(s.role!=0)follower(i,m.term);timer(i);if(m.a>s.len||s.log[m.a].term!=m.b){event(8,i,j,m.a);send(4,i,j,s.term,0,m.a);return;}int k=m.a;if(m.d){k++;if(k>L){send(4,i,j,s.term,0,m.a);return;}if(k<=s.len&&s.log[k].term!=m.d){if(k<=s.commit){bad(4,i,k);return;}event(11,i,k,s.len,j);s.len=k-1;}if(k>s.len){s.log[++s.len]={m.d,m.e,m.f};memcpy(s.log[s.len].payload,m.payload,PAYLOAD);event(6,i,j,k,m.d);}}if(m.c>s.commit){s.commit=max(s.commit,min(m.c,k));apply(i);}send(4,i,j,s.term,1,k);}
 else if(m.kind==4&&m.term==s.term&&s.role==2){if(m.a){s.match[j]=max(s.match[j],m.b);s.next[j]=max(s.next[j],s.match[j]+1);advance(i);}else if(m.b==s.next[j]-1&&s.next[j]>s.match[j]+1){s.next[j]--;}}
}
#define API extern "C" __attribute__((visibility("default")))
API void init(int id,int nodes,int seed){self=id;n=nodes;now=0;rng=seed?(U)seed:1;memset(&local,0,sizeof local);local.up=1;local.vote=-1;timer(self);}
API int inbox_ptr(){return (int)(unsigned long)&inbox;}
API void deliver(int time,int bytes){if(bytes!=sizeof(Msg)||time<now)return;now=time;receive(inbox);}
API void tick(int time){if(time<now)return;now=time;auto&s=local;if(!s.up)return;if(s.role==2){if(now>=s.heartbeat)broadcast(self);}else if(now>=s.deadline)election(self);}
API void crash(){auto&s=local;s.up=0;s.role=0;s.ballots=0;event(12,self);}
API void recover(int time){now=time;local.up=1;local.role=0;timer(self);event(13,self,local.term);}
API int submit(int value,int id){auto&s=local;if(!s.up||s.role!=2||s.len>=L||id<=0)return 0;for(int k=1;k<=s.len;k++)if(s.log[k].id==id)return id;s.log[++s.len]={s.term,value,id};event(16,self,s.len,value,id);broadcast(self);return id;}
API int command_ptr(){return (int)(unsigned long)command;}
API int payload_ptr(int k){return k>0&&k<=local.len?(int)(unsigned long)local.log[k].payload:0;}
API int submit_command(int id,int size){auto&s=local;if(!s.up||s.role!=2||s.len>=L||id<=0||size<=0||size>=PAYLOAD)return 0;for(int k=1;k<=s.len;k++)if(s.log[k].id==id)return id;auto &e=s.log[++s.len];e={s.term,0,id};memcpy(e.payload,command,size);event(16,self,s.len,0,id);broadcast(self);return id;}
API void force_timeout(){if(local.up&&local.role!=2)local.deadline=now;}
API int get(int f,int j){auto&s=local;switch(f){case 0:return s.up;case 1:return s.role;case 2:return s.term;case 3:return s.vote;case 4:return s.len;case 5:return s.commit;case 6:return s.applied;case 7:return s.state;case 8:return max(0,s.deadline-now);case 9:return count(s.ballots);case 11:return j>=0&&j<=L?s.log[j].term:0;case 12:return j>=0&&j<=L?s.log[j].value:0;case 13:return j>=0&&j<=L?s.log[j].id:0;case 14:return j>=0&&j<n?s.match[j]:0;case 15:return j>=0&&j<n?s.next[j]:0;}return 0;}
