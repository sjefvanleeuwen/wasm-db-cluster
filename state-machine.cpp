// Portable C++ temporal mutation sequencer. Host operations are synchronous
// SQLite bindings; the surrounding replicated transaction belongs to the caller.
using i32=int;
#if defined(__wasm__)
#define IMPORT(name) __attribute__((import_module("sqlite_host"),import_name(#name)))
#else
#define IMPORT(name)
#endif
extern "C" {
IMPORT(scan) i32 host_scan();
IMPORT(row_from) double host_row_from(i32 row);
IMPORT(row_to) double host_row_to(i32 row);
IMPORT(row_tx) double host_row_tx(i32 row);
IMPORT(close_version) i32 host_close_version(i32 row,i32 discard);
IMPORT(insert_fragment) i32 host_insert_fragment(i32 row,double from,double to);
IMPORT(insert_replacement) i32 host_insert_replacement();
i32 state_abi(){return 1;}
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
}
