// Portable freestanding C++17 execution kernels. Same source for native and WASM.
// Host supplies bounded typed arrays, never raw pointers into the database.
using u32=unsigned int;using i32=int;using u64=unsigned long long;
static_assert(sizeof(u32)==4&&sizeof(double)==8,"ABI");
constexpr i32 N=10000,H=32768,MAX_KEYS=16;
static double lhs[N],rhs[N],lf[N],lt[N],rf[N],rt[N],outFrom[N],outTo[N],nums[N];
static i32 lk[N],rk[N],outL[N],outR[N],idx[N],scratch[N],head[H],tail[H],slot[H],next[N],kinds[N],sortRanks[N*MAX_KEYS],directions[MAX_KEYS];
static double result[5];
static bool size_ok(i32 n){return n>=0&&n<=N;}
static u32 hash(i32 k){return (u32(k)*2654435761u)&(H-1);}
static i32 find_slot(i32 k){u32 p=hash(k);while(slot[p]&&slot[p]!=k)p=(p+1)&(H-1);return i32(p);}
extern "C" {
i32 qk_abi(){return 1;} i32 qk_capacity(){return N;}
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
}
