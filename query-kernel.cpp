// Portable freestanding C++17 execution kernels. Same source for native and WASM.
// Host supplies bounded typed arrays, never raw pointers into the database.
using u32=unsigned int;using i32=int;using u64=unsigned long long;
#if defined(__wasm__) && !defined(RAFTDB_LINKED_HOST)
extern "C" void* memset(void* ptr,int value,__SIZE_TYPE__ n){
 auto* p=static_cast<volatile unsigned char*>(ptr);for(__SIZE_TYPE__ i=0;i<n;++i)p[i]=static_cast<unsigned char>(value);return ptr;
}
#endif
static_assert(sizeof(u32)==4&&sizeof(double)==8,"ABI");
constexpr i32 N=10000,H=32768,MAX_KEYS=16;
static double lhs[N],rhs[N],lf[N],lt[N],rf[N],rt[N],outFrom[N],outTo[N],nums[N];
static i32 lk[N],rk[N],outL[N],outR[N],idx[N],scratch[N],head[H],tail[H],slot[H],next[N],kinds[N],sortRanks[N*MAX_KEYS],directions[MAX_KEYS];
static double result[5];
// The truth stack is bounded independently of row count and AST node count.
static signed char truth[33][N];
static i32 truthDepth=0,coverOrder[N],coverScratch[N],pathNodes[N*9],pathLength[N];
static i32 sortedCount=0,sortWork=0,probeCursor=-1,probeWork=0;
static double probeFrom=0,probeTo=0;
static double planCounts[8],planRates[32],planCost[256],planRows[256];
static i32 planX[32],planY[32],planPrev[256],planAdded[256],planOrder[8];
static double planResult[3];
static double groupValues[N*MAX_KEYS],groupResults[N*MAX_KEYS],eventTimes[2*N],accInput[MAX_KEYS],accOutput[MAX_KEYS];
static i32 groupPresent[N*MAX_KEYS],groupFns[MAX_KEYS],groupResultPresent[N*MAX_KEYS],eventOrder[2*N],eventScratch[2*N],accPresent[MAX_KEYS],accOutputPresent[MAX_KEYS];
static u32 activeBits[(N+31)/32];
struct Acc { double sum,min,max; i32 count; };
static Acc accum[MAX_KEYS];
static i32 accMeasures=0,groupWork=0;
static i32 polAction[N],polTable[N],polSubject[N],polRole[N],polActual[N],polExpected[N],polCondition[N],polRoles[16];
static i32 polEffect[N],polColCount[N],polCols[N*32],polFields[N],polDecision[N];
constexpr i32 IN=20000;
static double intFrom[IN],intTo[IN],intGapFrom[IN+1],intGapTo[IN+1];
static i32 intKeys[IN],intOrder[IN],intScratch[IN],intWork=0;
static bool finite(double x){return x==x&&x<=1.7976931348623157e308&&x>=-1.7976931348623157e308;}
static void acc_add(Acc& a,double x,i32 fn){
 if(!a.count){a.min=x;a.max=x;}else{if(x<a.min)a.min=x;if(x>a.max)a.max=x;}
 if(fn==1||fn==2)a.sum+=x;++a.count;
}
static double acc_value(const Acc& a,i32 fn){return fn==0?a.count:fn==1?a.sum:fn==2?(a.count?a.sum/a.count:0):fn==3?a.min:a.max;}
template<class Less> static void order_indices(i32* order,i32* tmp,i32 n,Less less){
 for(i32 width=1;width<n;width*=2){
  for(i32 start=0;start<n;start+=2*width){
   i32 mid=start+width<n?start+width:n,end=start+2*width<n?start+2*width:n,i=start,j=mid,k=start;
   while(i<mid&&j<end)tmp[k++]=less(order[j],order[i])?order[j++]:order[i++];
   while(i<mid)tmp[k++]=order[i++];while(j<end)tmp[k++]=order[j++];
  }
  for(i32 i=0;i<n;++i)order[i]=tmp[i];
 }
}
static i32 append_span(i32& n,i32 left,i32 right,double from,double to){
 if(!(from<to))return 0;if(n==N)return -2;
 outL[n]=left;outR[n]=right;outFrom[n]=from;outTo[n]=to;++n;return 0;
}
static signed char compare_truth(i32 i,i32 op){
 if(op==6)return kinds[i]==2?1:0;
 if(kinds[i]!=1)return -1;
 double a=lhs[i],b=rhs[i];switch(op){case 0:return a==b;case 1:return a!=b;case 2:return a<b;case 3:return a<=b;case 4:return a>b;case 5:return a>=b;}return -1;
}
static bool size_ok(i32 n){return n>=0&&n<=N;}
static u32 hash(i32 k){return (u32(k)*2654435761u)&(H-1);}
static i32 find_slot(i32 k){u32 p=hash(k);while(slot[p]&&slot[p]!=k)p=(p+1)&(H-1);return i32(p);}
extern "C" {
i32 qk_abi(){return 6;} i32 qk_capacity(){return N;}
double* qk_lhs(){return lhs;} double* qk_rhs(){return rhs;}
i32* qk_kinds(){return kinds;} i32* qk_index(){return idx;}
double* qk_numbers(){return nums;} double* qk_result(){return result;}
i32* qk_left_keys(){return lk;} i32* qk_right_keys(){return rk;}
double* qk_left_from(){return lf;} double* qk_left_to(){return lt;}
double* qk_right_from(){return rf;} double* qk_right_to(){return rt;}
i32* qk_out_left(){return outL;} i32* qk_out_right(){return outR;}
double* qk_out_from(){return outFrom;} double* qk_out_to(){return outTo;}
i32* qk_sort_ranks(){return sortRanks;} i32* qk_sort_directions(){return directions;}
// kinds: 0 = unknown/noncomparable, 1 = comparable, 2 = is-null match.
// Comparison operands encode scalars or dictionary ranks; no coercion.
// Postfix evaluator: each leaf pushes three-valued comparison results;
// combine is binary AND/OR or unary NOT. The host validates the AST.
i32 qk_truth_reset(){truthDepth=0;return 0;}
i32 qk_truth_push(i32 n,i32 op){
 if(!size_ok(n)||op<0||op>6||truthDepth>=33)return -1;
 for(i32 i=0;i<n;++i)truth[truthDepth][i]=compare_truth(i,op);
 ++truthDepth;return 0;
}
i32 qk_truth_combine(i32 n,i32 op){
 if(!size_ok(n)||op<0||op>2||truthDepth<(op==2?1:2))return -1;
 if(op==2){for(i32 i=0;i<n;++i){auto& a=truth[truthDepth-1][i];if(a>=0)a=1-a;}return 0;}
 --truthDepth;
 for(i32 i=0;i<n;++i){auto& a=truth[truthDepth-1][i];auto b=truth[truthDepth][i];a=op==0?(a==0||b==0?0:a<0||b<0?-1:1):(a==1||b==1?1:a<0||b<0?-1:0);}
 return 0;
}
i32 qk_truth_finish(i32 n){
 if(!size_ok(n)||truthDepth!=1)return -1;i32 count=0;
 for(i32 i=0;i<n;++i)if(truth[0][i]==1)idx[count++]=i;truthDepth=0;return count;
}
i32 qk_filter(i32 n,i32 op){
 if(!size_ok(n)||op<0||op>6)return -1;
 i32 count=0;for(i32 i=0;i<n;++i){bool pass=false;
  if(op==6)pass=kinds[i]==2;
  else if(kinds[i]==1){const double a=lhs[i],b=rhs[i];switch(op){case 0:pass=a==b;break;case 1:pass=a!=b;break;case 2:pass=a<b;break;case 3:pass=a<=b;break;case 4:pass=a>b;break;case 5:pass=a>=b;break;}}
  if(pass)idx[count++]=i;
 }return count;
}
// Input is a dense sequence of non-null finite numbers, in logical row order.
i32 qk_aggregate(i32 n){
 if(!size_ok(n))return -1;double sum=0,min=0,max=0;
 for(i32 i=0;i<n;++i){double v=nums[i];if(i==0){min=v;max=v;}else{if(v<min)min=v;if(v>max)max=v;}sum+=v;}
 result[0]=double(n);result[1]=sum;result[2]=n?sum/n:0;result[3]=min;result[4]=max;return 0;
}
// Stable merge sort of dictionary ranks. NULL ordering is encoded in the ranks.
i32 qk_sort(i32 n,i32 columns){
 if(!size_ok(n)||columns<1||columns>MAX_KEYS)return -1;
 sortWork=0;for(i32 i=0;i<n;++i)idx[i]=i;
 for(i32 width=1;width<n;width*=2){
  for(i32 start=0;start<n;start+=2*width){
   i32 mid=start+width<n?start+width:n,end=start+2*width<n?start+2*width:n,i=start,j=mid,k=start;
   while(i<mid&&j<end){
    ++sortWork;i32 a=idx[i],b=idx[j],cmp=0;
    for(i32 c=0;c<columns;++c){i32 x=sortRanks[c*N+a],y=sortRanks[c*N+b];if(x!=y){cmp=(x<y?-1:1)*directions[c];break;}}
    scratch[k++]=cmp<=0?idx[i++]:idx[j++];
   }
   while(i<mid)scratch[k++]=idx[i++];while(j<end)scratch[k++]=idx[j++];
  }
  for(i32 i=0;i<n;++i)idx[i]=scratch[i];
 }return n;
}
// Hash equality join with half-open interval intersection. 0 key is NULL.
// Preserve probe order and build insertion order. Infinity is encoded as IEEE inf.
i32 qk_join(i32 a,i32 b){
 if(!size_ok(a)||!size_ok(b))return -1;
 for(i32 i=0;i<H;++i){slot[i]=0;head[i]=-1;tail[i]=-1;}
 for(i32 j=0;j<b;++j){if(rk[j]<0)return -1;if(!rk[j])continue;i32 p=find_slot(rk[j]);slot[p]=rk[j];next[j]=-1;if(head[p]<0)head[p]=j;else next[tail[p]]=j;tail[p]=j;}
 i32 count=0,work=0;
 for(i32 i=0;i<a;++i){if(lk[i]<0)return -1;if(!lk[i])continue;i32 p=find_slot(lk[i]);if(!slot[p])continue;
  for(i32 j=head[p];j>=0;j=next[j]){
   if(++work>1000000)return -3;double from=lf[i]>rf[j]?lf[i]:rf[j],to=lt[i]<rt[j]?lt[i]:rt[j];
   if(!(from<to))continue;if(count==N)return -2;
   outL[count]=i;outR[count]=j;outFrom[count]=from;outTo[count]=to;++count;
  }
 }return count;
}
// Merge equal-value intervals. Host dictionary IDs reflect first occurrence;
// sorted groups preserve reference order, including stable equal-boundary ties.
i32 qk_coalesce(i32 n){
 if(!size_ok(n))return -1;for(i32 i=0;i<n;++i){if(lk[i]<=0||!(lf[i]<lt[i]))return -1;idx[i]=i;}
 order_indices(idx,scratch,n,[](i32 a,i32 b){if(lk[a]!=lk[b])return lk[a]<lk[b];if(lf[a]!=lf[b])return lf[a]<lf[b];return lt[a]<lt[b];});
 i32 count=0,key=0;
 for(i32 i=0;i<n;++i){i32 j=idx[i];
  if(!count||lk[j]!=key||lf[j]>outTo[count-1]){key=lk[j];i32 rc=append_span(count,j,-1,lf[j],lt[j]);if(rc)return rc;}
  else if(lt[j]>outTo[count-1])outTo[count-1]=lt[j];
 }return count;
}
// Sorted union of matching coverage; gaps are emitted in increasing valid time.
static i32 coverage(i32 left,i32 n,i32 mode,i32& count){
 order_indices(coverOrder,coverScratch,n,[](i32 a,i32 b){if(rf[a]!=rf[b])return rf[a]<rf[b];return rt[a]<rt[b];});
 double cursor=lf[left],end=lt[left],coveredFrom=0,coveredTo=0;bool seen=false;
 for(i32 k=0;k<n;++k){i32 j=coverOrder[k];double a=rf[j]>lf[left]?rf[j]:lf[left],b=rt[j]<end?rt[j]:end;if(!(a<b))continue;
  if(mode==2){ // semi: union of coverage, preserving left bag multiplicity
   if(!seen){coveredFrom=a;coveredTo=b;seen=true;}
   else if(a<=coveredTo){if(b>coveredTo)coveredTo=b;}
   else {i32 rc=append_span(count,left,-1,coveredFrom,coveredTo);if(rc)return rc;coveredFrom=a;coveredTo=b;}
  }else{
   if(a>cursor){i32 rc=append_span(count,left,-1,cursor,a);if(rc)return rc;}
   if(b>cursor)cursor=b;
  }
 }
 if(mode==2){if(seen)return append_span(count,left,-1,coveredFrom,coveredTo);}
 else if(cursor<end)return append_span(count,left,-1,cursor,end);
 return 0;
}
// Modes: 0 left join (matches first then uncovered gaps), 1 anti/difference,
// 2 semi. Match keys are canonical dictionaries; zero is SQL NULL.
i32 qk_coverage_join(i32 a,i32 b,i32 mode){
 if(!size_ok(a)||!size_ok(b)||mode<0||mode>2)return -1;
 for(i32 i=0;i<H;++i){slot[i]=0;head[i]=-1;tail[i]=-1;}
 for(i32 j=0;j<b;++j){if(rk[j]<0||!(rf[j]<rt[j]))return -1;if(!rk[j])continue;i32 p=find_slot(rk[j]);slot[p]=rk[j];next[j]=-1;if(head[p]<0)head[p]=j;else next[tail[p]]=j;tail[p]=j;}
 i32 count=0,work=0;
 for(i32 i=0;i<a;++i){
  if(lk[i]<0||!(lf[i]<lt[i]))return -1;i32 n=0;
  if(lk[i]){i32 p=find_slot(lk[i]);if(slot[p])for(i32 j=head[p];j>=0;j=next[j]){
   if(++work>1000000)return -3;double from=lf[i]>rf[j]?lf[i]:rf[j],to=lt[i]<rt[j]?lt[i]:rt[j];
   if(!(from<to))continue;coverOrder[n++]=j;if(mode==0){i32 rc=append_span(count,i,j,from,to);if(rc)return rc;}
  }}
  i32 rc=coverage(i,n,mode,count);if(rc)return rc;
 }return count;
}
i32* qk_path_nodes(){return pathNodes;} i32* qk_path_length(){return pathLength;}
// Breadth-first traversal: dictionary vertex IDs, no cycles within a path.
// Edges and intermediate paths are intersected over valid time.
i32 qk_traverse(i32 n,i32 root,i32 depth,double from,double to){
 if(!size_ok(n)||root<=0||depth<1||depth>8||!(from<to))return -1;
 for(i32 i=0;i<H;++i){slot[i]=0;head[i]=-1;tail[i]=-1;}
 for(i32 j=0;j<n;++j){if(lk[j]<=0||rk[j]<=0||!(lf[j]<lt[j]))return -1;i32 p=find_slot(lk[j]);slot[p]=lk[j];next[j]=-1;if(head[p]<0)head[p]=j;else next[tail[p]]=j;tail[p]=j;}
 i32 count=0,work=0,begin=-1,end=0;
 for(i32 d=1;d<=depth;++d){
  i32 nextBegin=count;
  for(i32 i=begin;i<end;++i){
   i32 len=i<0?1:pathLength[i],node=i<0?root:pathNodes[i*9+len-1];
   double f=i<0?from:outFrom[i],t=i<0?to:outTo[i];i32 p=find_slot(node);if(!slot[p])continue;
   for(i32 j=head[p];j>=0;j=next[j]){
    if(++work>1000000)return -3;i32 dest=rk[j];bool cycle=false;
    for(i32 k=0;k<len;++k)if((i<0?root:pathNodes[i*9+k])==dest){cycle=true;break;}if(cycle)continue;
    double a=f>lf[j]?f:lf[j],b=t<lt[j]?t:lt[j];if(!(a<b))continue;
    if(count==N)return -2;i32 o=count;
    for(i32 k=0;k<len;++k)pathNodes[o*9+k]=i<0?root:pathNodes[i*9+k];pathNodes[o*9+len]=dest;pathLength[o]=len+1;
    i32 rc=append_span(count,i,j,a,b);if(rc)return rc;
   }
  }
  begin=nextBegin;end=count;if(begin==end)break;
 }return count;
}
i32 qk_sort_work(){return sortWork;}
// Persistent build index and resumable single-row probe. The host gives each
// suspended cursor its own WASM instance; no global cursor state is shared.
i32 qk_build(i32 b){
 if(!size_ok(b))return -1;
 for(i32 i=0;i<H;++i){slot[i]=0;head[i]=-1;tail[i]=-1;}
 for(i32 j=0;j<b;++j){if(rk[j]<0||!(rf[j]<rt[j]))return -1;if(!rk[j])continue;i32 p=find_slot(rk[j]);slot[p]=rk[j];next[j]=-1;if(head[p]<0)head[p]=j;else next[tail[p]]=j;tail[p]=j;}
 probeCursor=-1;return 0;
}
i32 qk_probe_start(i32 key,double from,double to){
 if(key<0||!(from<to))return -1;probeFrom=from;probeTo=to;probeCursor=-1;
 if(key){i32 p=find_slot(key);if(slot[p])probeCursor=head[p];}return 0;
}
i32 qk_probe_next(i32 budget){
 if(budget<0)return -1;probeWork=0;
 while(probeCursor>=0){
  if(probeWork==budget)return -3;
  ++probeWork;i32 j=probeCursor;probeCursor=next[j];double from=probeFrom>rf[j]?probeFrom:rf[j],to=probeTo<rt[j]?probeTo:rt[j];
  if(from<to){outR[0]=j;outFrom[0]=from;outTo[0]=to;return 1;}
 }return 0;
}
i32 qk_probe_work(){return probeWork;}
// Equality frequency estimate. Dictionary 0 represents nonmatching NULL.
double qk_estimate_pairs(i32 a,i32 b){
 if(!size_ok(a)||!size_ok(b))return -1;
 for(i32 i=0;i<H;++i){slot[i]=0;head[i]=0;}
 for(i32 j=0;j<b;++j){if(rk[j]<0)return -1;if(!rk[j])continue;i32 p=find_slot(rk[j]);slot[p]=rk[j];++head[p];}
 double pairs=0;for(i32 i=0;i<a;++i){if(lk[i]<0)return -1;if(lk[i]){i32 p=find_slot(lk[i]);if(slot[p])pairs+=head[p];}}
 return pairs;
}
double* qk_plan_counts(){return planCounts;} double* qk_plan_rates(){return planRates;}
i32* qk_plan_x(){return planX;} i32* qk_plan_y(){return planY;}
i32* qk_plan_order(){return planOrder;} double* qk_plan_result(){return planResult;}
// Left-deep connected subset dynamic program. Deterministic tie handling:
// visit masks and candidate indices in ascending order, retain first minimum.
i32 qk_plan(i32 n,i32 edges){
 if(n<2||n>8||edges<1||edges>32)return -1;
 for(i32 i=0;i<n;++i)if(!(planCounts[i]>=0&&planCounts[i]<=50000))return -1;
 for(i32 j=0;j<edges;++j)if(planX[j]<0||planX[j]>=n||planY[j]<0||planY[j]>=n||planX[j]==planY[j]||!(planRates[j]>=0&&planRates[j]<=1))return -1;
 const i32 all=(1<<n)-1;const double cap=9007199254740991.0; i32 states=0;
 for(i32 mask=0;mask<=all;++mask){
  planPrev[mask]=-1;planAdded[mask]=-1;planCost[mask]=0;double rows=1;
  for(i32 i=0;i<n;++i)if(mask&(1<<i))rows*=planCounts[i];
  for(i32 j=0;j<edges;++j)if((mask&(1<<planX[j]))&&(mask&(1<<planY[j])))rows*=planRates[j];
  planRows[mask]=rows>cap?cap:rows;
 }
 for(i32 i=0;i<n;++i){i32 mask=1<<i;planPrev[mask]=0;planAdded[mask]=i;planCost[mask]=planCounts[i];++states;}
 for(i32 mask=1;mask<=all;++mask){
  if(planPrev[mask]<0)continue;
  for(i32 i=0;i<n;++i)if(!(mask&(1<<i))){
   bool connected=false;for(i32 j=0;j<edges;++j)if((planX[j]==i&&(mask&(1<<planY[j])))||(planY[j]==i&&(mask&(1<<planX[j])))){connected=true;break;}
   if(!connected)continue;i32 next=mask|(1<<i);double cost=planCost[mask]+planRows[mask]+planCounts[i]+planRows[next];
   if(planPrev[next]<0||cost<planCost[next]){if(planPrev[next]<0)++states;planPrev[next]=mask;planAdded[next]=i;planCost[next]=cost;}
  }
 }
 if(planPrev[all]<0)return -2;
 i32 mask=all;for(i32 i=n-1;i>=0;--i){planOrder[i]=planAdded[mask];mask=planPrev[mask];}
 planResult[0]=planCost[all];planResult[1]=planRows[all];planResult[2]=states;return n;
}
double* qk_group_values(){return groupValues;} i32* qk_group_present(){return groupPresent;}
i32* qk_group_fns(){return groupFns;} double* qk_group_results(){return groupResults;}
i32* qk_group_result_present(){return groupResultPresent;} i32 qk_group_work(){return groupWork;}
// Group-local event sweep. Equal-time ends precede starts. An active bitset
// enumerates rows in original input order (preserving JS floating-point sum).
i32 qk_group(i32 n,i32 measures,i32 budget){
 if(!size_ok(n)||measures<1||measures>MAX_KEYS||budget<0)return -1;
 for(i32 m=0;m<measures;++m)if(groupFns[m]<0||groupFns[m]>4)return -1;
 for(i32 i=0;i<n;++i){
  if(!(lf[i]<lt[i]))return -1;eventTimes[2*i]=lf[i];eventTimes[2*i+1]=lt[i];
  eventOrder[2*i]=2*i;eventOrder[2*i+1]=2*i+1;
 }
 for(i32 i=0;i<(n+31)/32;++i)activeBits[i]=0;
 order_indices(eventOrder,eventScratch,2*n,[](i32 a,i32 b){if(eventTimes[a]!=eventTimes[b])return eventTimes[a]<eventTimes[b];return (a&1)>(b&1);});
 i32 count=0,active=0,pos=0;groupWork=0;
 while(pos<2*n){
  const double from=eventTimes[eventOrder[pos]];i32 end=pos;
  while(end<2*n&&eventTimes[eventOrder[end]]==from)++end;
  if(end==2*n)break; // last boundary has no following segment
  for(i32 j=pos;j<end;++j){
   i32 e=eventOrder[j],r=e/2;u32 bit=1u<<(r%32);
   if(e&1){activeBits[r/32]&=~bit;--active;}else{activeBits[r/32]|=bit;++active;}
  }
  groupWork+=end-pos+active*measures;if(groupWork>budget)return -3;
  if(active){
   if(count==N)return -2;
   Acc state[MAX_KEYS]={};
   for(i32 word=0;word<(n+31)/32;++word){u32 bits=activeBits[word];while(bits){
    i32 r=word*32+__builtin_ctz(bits);bits&=bits-1;
    for(i32 m=0;m<measures;++m){i32 at=m*N+r;if(groupPresent[at])acc_add(state[m],groupValues[at],groupFns[m]);}
   }}
   for(i32 m=0;m<measures;++m){i32 at=m*N+count,fn=groupFns[m];bool valid=fn==0||state[m].count>0;double v=acc_value(state[m],fn);if(valid&&!finite(v))return -4;groupResultPresent[at]=valid;groupResults[at]=valid?v:0;}
   outFrom[count]=from;outTo[count]=eventTimes[eventOrder[end]];++count;
  }pos=end;
 }return count;
}
// Isolated per-stream accumulator; one child WASM instance owns its state.
double* qk_acc_input(){return accInput;} i32* qk_acc_present(){return accPresent;}
double* qk_acc_output(){return accOutput;} i32* qk_acc_output_present(){return accOutputPresent;}
i32 qk_acc_reset(i32 measures){
 if(measures<1||measures>MAX_KEYS)return -1;
 for(i32 m=0;m<measures;++m){if(groupFns[m]<0||groupFns[m]>4)return -1;accum[m]={0,0,0,0};}
 accMeasures=measures;return 0;
}
i32 qk_acc_add(){
 if(!accMeasures)return -1;
 for(i32 m=0;m<accMeasures;++m)if(accPresent[m]){if(!finite(accInput[m])||accum[m].count>=100000)return -1;acc_add(accum[m],accInput[m],groupFns[m]);}
 return 0;
}
i32 qk_acc_finish(){
 if(!accMeasures)return -1;
 for(i32 m=0;m<accMeasures;++m){bool valid=groupFns[m]==0||accum[m].count>0;double v=acc_value(accum[m],groupFns[m]);if(valid&&!finite(v))return -4;accOutputPresent[m]=valid;accOutput[m]=valid?v:0;}
 return 0;
}
// Security rule evaluation: IDs are strict-equality dictionary codes.
// Missing values use 0; a wildcard table uses 0; identity roles are explicit.
i32* qk_policy_action(){return polAction;} i32* qk_policy_table(){return polTable;}
i32* qk_policy_subject(){return polSubject;} i32* qk_policy_role(){return polRole;}
i32* qk_policy_actual(){return polActual;} i32* qk_policy_expected(){return polExpected;}
i32* qk_policy_condition(){return polCondition;} i32* qk_policy_roles(){return polRoles;}
i32* qk_policy_effect(){return polEffect;} i32* qk_policy_col_count(){return polColCount;}
i32* qk_policy_cols(){return polCols;} i32* qk_policy_fields(){return polFields;}
i32* qk_policy_decisions(){return polDecision;}
i32 qk_policy_match(i32 n,i32 action,i32 table,i32 subject,i32 tenant,i32 rowTenant,i32 roles){
 if(!size_ok(n)||roles<0||roles>16||action<=0||table<=0||subject<=0||tenant<=0)return -1;
 if(tenant!=rowTenant)return 0;i32 count=0;
 for(i32 i=0;i<n;++i){
  if(polAction[i]!=action||(polTable[i]&&polTable[i]!=table))continue;
  bool match=polSubject[i]>0&&polSubject[i]==subject;
  if(polRole[i]>0)for(i32 j=0;j<roles;++j)if(polRole[i]==polRoles[j]){match=true;break;}
  if(!match)continue;
  if(polCondition[i]&&(!polActual[i]||!polExpected[i]||polActual[i]!=polExpected[i]))continue;
  idx[count++]=i;
 }return count;
}
// Bit 1 allow, bit 2 deny. Host may OR bits across bounded rule batches.
// No allow -> denied; explicit deny overrides every allow including wildcards.
i32 qk_policy_columns(i32 n,i32 fields){
 if(!size_ok(n)||!size_ok(fields))return -1;
 for(i32 j=0;j<fields;++j)polDecision[j]=0;
 for(i32 i=0;i<n;++i){
  if(polColCount[i]<-1||polColCount[i]>32||(polEffect[i]!=1&&polEffect[i]!=2))return -1;
  for(i32 j=0;j<fields;++j){
   bool match=polColCount[i]==-1;
   if(!match)for(i32 k=0;k<polColCount[i];++k)if(polCols[i*32+k]==polFields[j]){match=true;break;}
   if(match)polDecision[j]|=polEffect[i];
  }
 }return fields;
}
// Temporal surgery flags for already selected overlapping facts.
// SQL writes and transaction boundaries remain in the host until M3 storage port.
i32 qk_surgery(i32 n,double from,double to){
 if(!size_ok(n)||!(from<to))return -1;
 for(i32 i=0;i<n;++i){
  if(!(lf[i]<lt[i])||!(lf[i]<to&&from<lt[i]))return -1;
  idx[i]=(lf[i]<from?1:0)|(to<lt[i]?2:0);
 }return n;
}
i32 qk_integrity_capacity(){return IN;} double* qk_integrity_from(){return intFrom;} double* qk_integrity_to(){return intTo;}
i32* qk_integrity_keys(){return intKeys;} double* qk_integrity_gap_from(){return intGapFrom;} double* qk_integrity_gap_to(){return intGapTo;}
i32 qk_integrity_work(){return intWork;}
static bool integrity_input(i32 n){
 if(n<0||n>IN)return false;
 for(i32 i=0;i<n;++i)if(intKeys[i]<0||!(intFrom[i]<intTo[i]))return false;
 return true;
}
static void integrity_sort(i32 n){
 for(i32 i=0;i<n;++i)intOrder[i]=i;
 order_indices(intOrder,intScratch,n,[](i32 a,i32 b){if(intKeys[a]!=intKeys[b])return intKeys[a]<intKeys[b];if(intFrom[a]!=intFrom[b])return intFrom[a]<intFrom[b];return intTo[a]<intTo[b];});
}
// Return 0 valid, 1 violation, negative invalid input / exceeded budget.
i32 qk_integrity_unique(i32 n,i32 budget){
 if(!integrity_input(n)||budget<0)return -1;intWork=0;integrity_sort(n);
 i32 key=0;double end=0;
 for(i32 i=0;i<n;++i){i32 j=intOrder[i];if(!intKeys[j])continue;
  if(++intWork>budget)return -3;
  if(intKeys[j]==key&&intFrom[j]<end)return 1;
  key=intKeys[j];end=intTo[j];
 }return 0;
}
// Parent and child rows share a dictionary; parents occupy [0,parents).
// Sort parents only, preserving child validation order and existing quota.
i32 qk_integrity_fk(i32 parents,i32 children,i32 budget){
 if(parents<0||children<0||parents>IN||children>IN-parents||!integrity_input(parents+children)||budget<0)return -1;
 intWork=0;integrity_sort(parents);
 for(i32 i=parents;i<parents+children;++i){
  i32 key=intKeys[i];if(!key)continue;
  i32 lo=0,hi=parents;while(lo<hi){i32 mid=lo+(hi-lo)/2;if(intKeys[intOrder[mid]]<key)lo=mid+1;else hi=mid;}
  double cursor=intFrom[i],end=intTo[i];
  for(i32 k=lo;k<parents&&intKeys[intOrder[k]]==key;++k){
   if(++intWork>budget)return -3;i32 j=intOrder[k];
   if(intFrom[j]>cursor)break;if(intTo[j]>cursor)cursor=intTo[j];if(cursor>=end)break;
  }if(cursor<end)return 1;
 }return 0;
}
// Given a child's span and matching parent spans, return uncovered subspans.
// Inputs sorted in C++; the caller retains recursive cascade orchestration.
i32 qk_integrity_gaps(i32 n,double from,double to,i32 budget){
 if(!integrity_input(n)||!(from<to)||budget<0)return -1;
 intWork=0;integrity_sort(n);double cursor=from;i32 count=0;
 for(i32 k=0;k<n;++k){i32 j=intOrder[k];if(++intWork>budget)return -3;
  double a=intFrom[j],b=intTo[j];if(b<=cursor)continue;if(a>=to)break;
  if(a>cursor){intGapFrom[count]=cursor;intGapTo[count]=a<to?a:to;++count;}
  if(b>cursor)cursor=b;if(cursor>=to)break;
 }
 if(cursor<to){intGapFrom[count]=cursor;intGapTo[count]=to;++count;}
 return count;
}
}
