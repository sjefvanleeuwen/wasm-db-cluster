// Portable freestanding C++17 execution kernels. Same source for native and WASM.
// Host supplies bounded typed arrays, never raw pointers into the database.
using u32=unsigned int;using i32=int;using u64=unsigned long long;
static_assert(sizeof(u32)==4&&sizeof(double)==8,"ABI");
constexpr i32 N=10000,H=32768,MAX_KEYS=16;
static double lhs[N],rhs[N],lf[N],lt[N],rf[N],rt[N],outFrom[N],outTo[N],nums[N];
static i32 lk[N],rk[N],outL[N],outR[N],idx[N],scratch[N],head[H],tail[H],slot[H],next[N],kinds[N],sortRanks[N*MAX_KEYS],directions[MAX_KEYS];
static double result[5];
// The truth stack is bounded independently of row count and AST node count.
static signed char truth[33][N];
static i32 truthDepth=0,coverOrder[N],coverScratch[N],pathNodes[N*9],pathLength[N];
static i32 sortedCount=0;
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
i32 qk_abi(){return 2;} i32 qk_capacity(){return N;}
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
 for(i32 i=0;i<n;++i)idx[i]=i;
 for(i32 width=1;width<n;width*=2){
  for(i32 start=0;start<n;start+=2*width){
   i32 mid=start+width<n?start+width:n,end=start+2*width<n?start+2*width:n,i=start,j=mid,k=start;
   while(i<mid&&j<end){
    i32 a=idx[i],b=idx[j],cmp=0;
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
}
