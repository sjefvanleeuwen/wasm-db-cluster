// Portable C++ temporal mutation sequencer. Host operations are synchronous
// SQLite bindings; the surrounding replicated transaction belongs to the caller.
using i32=int;
#if defined(__wasm__) && !defined(RAFTDB_LINKED_HOST)
#define IMPORT(name) __attribute__((import_module("sqlite_host"),import_name(#name)))
#else
#define IMPORT(name)
#endif
// Bounded JSON envelope decoder: parses JSON syntax and extracts the
// top-level operation, ignoring nested fields with the same name.
// Semantic validation of command bodies is still performed by the host.
static unsigned char commandBytes[512];
struct JsonEnvelope {
 const unsigned char* p; i32 n,i=0,tokens=0;
 void ws(){while(i<n&&(p[i]==' '||p[i]=='\n'||p[i]=='\r'||p[i]=='\t'))++i;}
 bool take(unsigned char c){ws();if(i<n&&p[i]==c){++i;return true;}return false;}
 static i32 hex(unsigned char c){return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:c>='A'&&c<='F'?c-'A'+10:-1;}
 bool string(char* out=nullptr,i32 cap=0){
  if(!take('"'))return false;i32 count=0;bool fits=true;
  while(i<n){unsigned int c=p[i++];if(c=='"'){if(out&&cap>0)out[fits?count:0]=0;return true;}
   if(c<32)return false;
   if(c=='\\'){
    if(i==n)return false;c=p[i++];
    if(c=='u'){c=0;for(i32 k=0;k<4;++k){if(i==n)return false;i32 h=hex(p[i++]);if(h<0)return false;c=(c<<4)|h;}}
    else if(c=='b')c=8;else if(c=='f')c=12;else if(c=='n')c=10;else if(c=='r')c=13;else if(c=='t')c=9;else if(c!='"'&&c!='\\'&&c!='/')return false;
   }
   if(out){if(c==0||c>127||count>=cap-1)fits=false;else if(fits)out[count++]=char(c);}
  }return false;
 }
 static bool eq(const char* a,const char* b){while(*a&&*b&&*a==*b){++a;++b;}return *a==*b;}
 bool literal(const char* s){while(*s){if(i==n||p[i++]!=static_cast<unsigned char>(*s++))return false;}return true;}
 bool number(){
  if(i<n&&p[i]=='-')++i;if(i==n)return false;
  if(p[i]=='0')++i;else{if(p[i]<'1'||p[i]>'9')return false;while(i<n&&p[i]>='0'&&p[i]<='9')++i;}
  if(i<n&&p[i]=='.'){++i;i32 start=i;while(i<n&&p[i]>='0'&&p[i]<='9')++i;if(i==start)return false;}
  if(i<n&&(p[i]=='e'||p[i]=='E')){++i;if(i<n&&(p[i]=='+'||p[i]=='-'))++i;i32 start=i;while(i<n&&p[i]>='0'&&p[i]<='9')++i;if(i==start)return false;}return true;
 }
 bool value(i32 depth){
  ws();if(i==n||depth>32||++tokens>512)return false;unsigned char c=p[i];
  if(c=='"')return string();
  if(c=='{'){++i;if(take('}'))return true;do{if(!string()||!take(':')||!value(depth+1))return false;}while(take(','));return take('}');}
  if(c=='['){++i;if(take(']'))return true;do{if(!value(depth+1))return false;}while(take(','));return take(']');}
  if(c=='t')return literal("true");if(c=='f')return literal("false");if(c=='n')return literal("null");return number();
 }
 // Locate a last-occurring named field in a bounded JSON object. The
 // source remains unchanged; spans can be used to parse nested objects.
 bool field(const char* name,i32& begin,i32& end){
  begin=end=-1;i=0;tokens=0;
  if(!take('{'))return false;if(take('}'))return true;
  do{char key[64];if(!string(key,64)||!take(':'))return false;ws();i32 start=i;
   if(!value(1))return false;if(eq(key,name)){begin=start;end=i;}
  }while(take(','));return take('}');
 }
 i32 decode(){
  if(!take('{')||take('}'))return -1;i32 op=-1;
  do{char key[32];if(!string(key,32)||!take(':'))return -1;
   if(eq(key,"op")){
    char val[32];if(!string(val,32))return -1;
    const char* names[]={"secBootstrap","secFence","secConstraint","secIdentity","secPolicy","secWrite","sqlSchema","sqlPatch","temporal","put","delete","adjust","transfer"};
    op=-1;for(i32 j=0;j<13;++j)if(eq(val,names[j])){op=j;break;}
   }else if(!value(1))return -1;
  }while(take(','));
  if(!take('}'))return -1;ws();return i==n?op:-1;
 }
};
// Structural validation of command bodies. Host schema checks still
// validate canonical values, temporal identifiers, policies and SQL DDL.
static bool field_type(const unsigned char* p,i32 n,const char* key,unsigned char type,bool optional=false){
 JsonEnvelope j{p,n};i32 a,b;if(!j.field(key,a,b))return false;if(a<0)return optional;
 if(type=='#')return p[a]=='-'||(p[a]>='0'&&p[a]<='9');
 if(type=='?')return true;
 return p[a]==type;
}
static bool field_string(const unsigned char* p,i32 n,const char* key,char* out,i32 cap){
 JsonEnvelope j{p,n};i32 a,b;if(!j.field(key,a,b)||a<0||p[a]!='"')return false;
 JsonEnvelope s{p+a,b-a};return s.string(out,cap);
}
static bool sku(const char* s){i32 n=0;for(;*s;++s,++n){char c=*s;if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='_'))return false;}return n>=1&&n<=24;}
static bool body_changes(const unsigned char* p,i32 n){
 JsonEnvelope j{p,n};i32 a,b;if(!j.field("changes",a,b)||a<0||p[a]!='[')return false;
 JsonEnvelope list{p+a,b-a};if(!list.take('[')||list.take(']'))return false;i32 count=0;
 do{list.ws();i32 start=list.i;if(!list.value(1)||++count>8)return false;
  const unsigned char* c=list.p+start;i32 size=list.i-start;char op[16];
  if(!field_string(c,size,"op",op,16)||!field_type(c,size,"table",'"')||!field_type(c,size,"key",'"'))return false;
  if(JsonEnvelope::eq(op,"set")){if(!field_type(c,size,"value",'{'))return false;}
  else if(!JsonEnvelope::eq(op,"delete"))return false;
 }while(list.take(','));return list.take(']');
}
extern "C" {
unsigned char* state_command_buffer(){return commandBytes;}
i32 state_command_capacity(){return 511;}
i32 state_decode(i32 n){if(n<1||n>511)return -1;JsonEnvelope j{commandBytes,n};return j.decode();}
i32 state_validate_body(i32 n,i32 op,double qty){
 if(n<1||n>511||op<0||op>12)return -1;
 JsonEnvelope j{commandBytes,n};if(j.decode()!=op)return -1;
 const auto* p=commandBytes;
 if(op==0)return field_type(p,n,"subject",'"')&&field_type(p,n,"tenant",'"')?0:-1;
 if(op>=1&&op<=5){
  if(!field_type(p,n,"actor",'"'))return -1;
  if(op==1)return 0;
  if(op==5)return body_changes(p,n)?0:-1;
  // Metadata values may be absent (equivalent to revocation) or null/object.
  return field_type(p,n,op==3?"subject":"key",'"')?0:-1;
 }
 if(op==6)return field_type(p,n,"base",'#')&&field_type(p,n,"schema",'{')?0:-1;
 if(op==7)return field_type(p,n,"base",'#')&&body_changes(p,n)?0:-1;
 if(op==8)return body_changes(p,n)?0:-1;
 char source[26],target[26];if(!field_string(p,n,"sku",source,26)||!sku(source))return -1;
 if(op==10)return 0;
 if(!field_type(p,n,"qty",'#')||!(qty>=-1000000.0&&qty<=1000000.0)||double(static_cast<i32>(qty))!=qty)return -1;
 if(op==9)return qty>=0&&field_type(p,n,"label",'"')?0:-1;
 if(op==11)return 0;
 return qty>0&&field_string(p,n,"to",target,26)&&sku(target)&&!JsonEnvelope::eq(source,target)?0:-1;
}
IMPORT(scan) i32 host_scan();
IMPORT(row_from) double host_row_from(i32 row);
IMPORT(row_to) double host_row_to(i32 row);
IMPORT(row_tx) double host_row_tx(i32 row);
IMPORT(close_version) i32 host_close_version(i32 row,i32 discard);
IMPORT(insert_fragment) i32 host_insert_fragment(i32 row,double from,double to);
IMPORT(insert_replacement) i32 host_insert_replacement();
// Transaction host protocol: callbacks return 0 success, negative fatal.
// Outcome codes: 0 applied, 1 rejected, 2 replay of stored request.
IMPORT(tx_begin) i32 host_tx_begin();
IMPORT(tx_finish) i32 host_tx_finish(i32 commit);
IMPORT(tx_prior) i32 host_tx_prior();
IMPORT(tx_record) i32 host_tx_record();
IMPORT(tx_replay) i32 host_tx_replay();
IMPORT(tx_savepoint) i32 host_tx_savepoint(i32 action);
IMPORT(tx_execute) i32 host_tx_execute(i32 op);
IMPORT(tx_integrity) i32 host_tx_integrity();
IMPORT(tx_receipt) i32 host_tx_receipt(i32 recordClient);
IMPORT(tx_reject_integrity) i32 host_tx_reject_integrity();
IMPORT(tx_inventory_get) double host_tx_inventory_get(i32 item);
IMPORT(tx_inventory_write) i32 host_tx_inventory_write(i32 item,i32 action,double quantity);
IMPORT(tx_inventory_history) i32 host_tx_inventory_history(i32 items);
IMPORT(tx_inventory_reject) i32 host_tx_inventory_reject(i32 reason);
// Security host callbacks load pinned facts and apply parameterized mutations.
IMPORT(sec_bootstrapped) i32 host_sec_bootstrapped();
IMPORT(sec_identity) i32 host_sec_identity();
IMPORT(sec_admin) i32 host_sec_admin();
IMPORT(sec_metadata) i32 host_sec_metadata(i32 op);
IMPORT(sec_count) i32 host_sec_count();
IMPORT(sec_managed) i32 host_sec_managed(i32 change);
IMPORT(sec_before) i32 host_sec_before(i32 change);
IMPORT(sec_before_allowed) i32 host_sec_before_allowed(i32 row);
IMPORT(sec_kind) i32 host_sec_kind(i32 change);
IMPORT(sec_after_allowed) i32 host_sec_after_allowed(i32 change);
IMPORT(sec_apply) i32 host_sec_apply(i32 managed);
IMPORT(sec_reject) i32 host_sec_reject(i32 reason);
IMPORT(batch_count) i32 host_batch_count();
IMPORT(batch_apply) i32 host_batch_apply(i32 row);
IMPORT(cascade_rules) i32 host_cascade_rules();
IMPORT(cascade_prepare) i32 host_cascade_prepare(i32 rule);
IMPORT(cascade_child) i32 host_cascade_child(i32 child);
IMPORT(cascade_delete) i32 host_cascade_delete(i32 gap);
IMPORT(sql_savepoint) i32 host_sql_savepoint(i32 action);
IMPORT(sql_mutate) i32 host_sql_mutate();
IMPORT(sql_boundaries) i32 host_sql_boundaries();
IMPORT(sql_validate) i32 host_sql_validate(i32 boundary);
i32 state_abi(){return 4;}
// to = +infinity means open-ended; tx is an exact safe integer.
// The host preserves the original rows while mutations occur.
i32 state_replace(double tx,double from,double to,i32 replacement){
 if(!(tx>=1&&tx<=9007199254740991.0)||!(from<to)||(replacement!=0&&replacement!=1))return -1;
 i32 n=host_scan();if(n<0)return -2;
 // Validate the entire selection before performing any mutation.
 for(i32 i=0;i<n;++i){double a=host_row_from(i),b=host_row_to(i),oldTx=host_row_tx(i);if(!(a<b&&a<to&&from<b&&oldTx>=1&&oldTx<=tx))return -1;}
 for(i32 i=0;i<n;++i){
  double a=host_row_from(i),b=host_row_to(i);i32 discard=host_row_tx(i)==tx?1:0;
  if(host_close_version(i,discard)!=0)return -2;
  if(a<from&&host_insert_fragment(i,a,from)!=0)return -2;
  if(to<b&&host_insert_fragment(i,to,b)!=0)return -2;
 }
 if(replacement&&host_insert_replacement()!=0)return -2;
 return 0;
}
// Native transaction protocol. C++ owns replay/receipt ordering, savepoint
// lifecycle, inventory arithmetic and commit/rollback decisions.
// Domain-specific validation and SQL operations are narrow host callbacks.
static i32 tx_abort(){host_tx_finish(0);return -2;}
static i32 inventory(i32 op,double qty){
 constexpr double MAX=1000000000.0;
 if(op==3)return host_tx_inventory_write(0,0,qty); // put
 if(op==4)return host_tx_inventory_write(0,1,0); // delete
 double a=host_tx_inventory_get(0);
 if(op==5){
  if(!(a>=0&&a+qty>=0&&a+qty<=MAX))return host_tx_inventory_reject(0);
  return host_tx_inventory_write(0,2,qty);
 }
 if(op==6){
  double b=host_tx_inventory_get(1);
  if(!(a>=qty&&b>=0&&b+qty<=MAX))return host_tx_inventory_reject(1);
  if(host_tx_inventory_write(0,2,-qty)!=0||host_tx_inventory_write(1,2,qty)!=0)return -1;
  return 0;
 }return -1;
}
i32 state_apply(i32 op,double qty){
 if(op<0||op>6)return -1;
 if(host_tx_begin()!=0)return -2;
 i32 prior=host_tx_prior();if(prior<0)return tx_abort();
 if(prior==1)return host_tx_finish(1)==0?0:tx_abort();
 if(host_tx_record()!=0)return tx_abort();
 i32 replay=host_tx_replay();if(replay<0)return tx_abort();
 if(replay==1){
  if(host_tx_receipt(0)!=0)return tx_abort();
  return host_tx_finish(1)==0?0:tx_abort();
 }
 if(host_tx_savepoint(0)!=0)return tx_abort();
 i32 outcome=op<=2?host_tx_execute(op):inventory(op,qty);
 if(outcome<0||outcome>1)return tx_abort();
 if(outcome==0&&op>=3&&host_tx_inventory_history(op==6?2:1)!=0)return tx_abort();
 if(outcome==0){
  i32 check=host_tx_integrity();if(check<0||check>1)return tx_abort();
  if(check==1){
   if(host_tx_savepoint(2)!=0||host_tx_reject_integrity()!=0)return tx_abort();
   outcome=1;
  }
 }
 if(host_tx_savepoint(1)!=0)return tx_abort();
 if(host_tx_receipt(1)!=0)return tx_abort();
 return host_tx_finish(1)==0?0:tx_abort();
}
// 0 bootstrap, 1 fence, 2 constraint, 3 identity, 4 policy, 5 write.
i32 state_security(i32 op){
 if(op<0||op>5)return -1;
 if(op==0){i32 initialized=host_sec_bootstrapped();if(initialized<0)return -1;if(initialized)return host_sec_reject(1);return host_sec_metadata(op);}
 i32 identity=host_sec_identity();if(identity<0)return -1;if(!identity)return host_sec_reject(0);
 if(op==1)return 0;
 if(op<=4){i32 admin=host_sec_admin();if(admin<0)return -1;if(!admin)return host_sec_reject(0);return host_sec_metadata(op);}
 const i32 n=host_sec_count();if(n<1||n>8)return -1;i32 managed=0,generic=0;
 for(i32 i=0;i<n;++i){i32 kind=host_sec_managed(i);if(kind<0)return -1;if(kind==2)return host_sec_reject(0);if(kind==1)++managed;else ++generic;}
 if(managed&&generic)return host_sec_reject(2);
 // All before/after checks precede any mutation. Denial must be atomic.
 for(i32 i=0;i<n;++i){
  const i32 count=host_sec_before(i);if(count==-2)return host_sec_reject(0);if(count<0)return -1;
  for(i32 j=0;j<count;++j){i32 allowed=host_sec_before_allowed(j);if(allowed<0)return -1;if(!allowed)return host_sec_reject(0);}
  i32 kind=host_sec_kind(i);if(kind==0){if(!count)return host_sec_reject(0);}
  else if(kind==1){i32 allowed=host_sec_after_allowed(i);if(allowed<0)return -1;if(!allowed)return host_sec_reject(0);}
  else return -1;
 }
 return host_sec_apply(managed?1:0);
}
i32 state_batch(){
 const i32 n=host_batch_count();if(n<1||n>8)return -1;
 for(i32 i=0;i<n;++i)if(host_batch_apply(i)!=0)return -2;
 return 0;
}
// Recursive cascade convergence is deterministic and bounded. Host prepares
// a stable rule/child view, checks coverage and authorizes each derived delete.
// Return 1 for a domain rejection; caller rolls back integrity savepoint.
i32 state_cascade(){
 const i32 rules=host_cascade_rules();if(rules<0||rules>64)return 1;
 i32 mutations=0;
 for(i32 pass=0;pass<64;++pass){
  bool changed=false;
  for(i32 r=0;r<rules;++r){
   i32 children=host_cascade_prepare(r);if(children<0||children>20000)return 1;
   for(i32 c=0;c<children;++c){
    i32 gaps=host_cascade_child(c);if(gaps<0)return 1;
    for(i32 g=0;g<gaps;++g){if(++mutations>256)return 1;if(host_cascade_delete(g)!=0)return 1;changed=true;}
   }
  }
  if(!changed)return 0;
 }return 1;
}
// Managed SQL maintains its own savepoint. Rejected schemas/patches must
// roll back their mutations while preserving the outer Raft receipt.
i32 state_sql(double base,double previous){
 if(base!=previous)return 2;
 if(host_sql_savepoint(0)!=0)return -1;
 i32 rc=host_sql_mutate();
 if(rc==0){
  i32 n=host_sql_boundaries();if(n<0||n>513)rc=1;
  else for(i32 i=0;i<n;++i)if(host_sql_validate(i)!=0){rc=1;break;}
 }
 if(rc!=0&&host_sql_savepoint(2)!=0)return -1;
 if(host_sql_savepoint(1)!=0)return -1;
 return rc==0?0:1;
}
}
