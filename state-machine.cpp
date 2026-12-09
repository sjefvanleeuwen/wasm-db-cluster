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
i32 state_abi(){return 2;}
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
}
