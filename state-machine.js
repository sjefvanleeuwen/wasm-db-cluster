/* SQLite host bindings for the C++ mutation sequencer. No temporal decision
 * logic here: C++ controls version closure, fragment creation and replacement.
 * The existing replicated SQL transaction/savepoint encloses each call. */
class WasmStateMachine{
 constructor(module){
  this.context=null;this.calls=0;
  const get=()=>{if(!this.context)throw Error('State machine host is not active');return this.context};
  const row=i=>{const c=get(),r=c.rows?.[i];if(!r)throw Error('Invalid state row');return r};
  this.x=new WebAssembly.Instance(module,{sqlite_host:{
   scan:()=>{const c=get();c.rows=c.db.all('SELECT version_id,valid_from,valid_to,value_json,tx_from FROM temporal_versions WHERE relation=? AND entity_key=? AND tx_to IS NULL AND (valid_to IS NULL OR valid_to>?) AND (? IS NULL OR valid_from<?) ORDER BY valid_from',c.table,c.key,c.from,c.to,c.to);return c.rows.length},
   row_from:i=>row(i).valid_from,row_to:i=>row(i).valid_to??Infinity,row_tx:i=>row(i).tx_from,
   close_version:(i,discard)=>{const c=get(),r=row(i);if(discard)c.db.run('DELETE FROM temporal_versions WHERE version_id=?',r.version_id);else c.db.run('UPDATE temporal_versions SET tx_to=? WHERE version_id=?',c.tx,r.version_id);return 0},
   insert_fragment:(i,from,to)=>{const c=get();c.store.insert(c.table,c.key,from,to===Infinity?null:to,c.tx,row(i).value_json);return 0},
   insert_replacement:()=>{const c=get();c.store.insert(c.table,c.key,c.from,c.to,c.tx,c.json);return 0}
  }}).exports;
  if(this.x.state_abi()!==1)throw Error('Unsupported state machine ABI');
 }
 replace(store,tx,table,key,from,to,json){
  if(this.context)throw Error('Reentrant state machine call');
  this.context={store,db:store.db,tx,table,key,from,to,json,rows:null};
  try{const rc=this.x.state_replace(tx,from,to??Infinity,json===undefined?0:1);if(rc!==0)throw Error('C++ state mutation rejected: '+rc);this.calls++}finally{this.context=null}
 }
}
let activeStateMachine=null;
function installStateMachine(module){activeStateMachine=new WasmStateMachine(module);return activeStateMachine}
function currentStateMachine(){return activeStateMachine}
if(typeof module!=='undefined'){
 const fs=require('node:fs'),path=require('node:path');
 if(process.env.RAFTDB_REFERENCE_ONLY!=='1')installStateMachine(new WebAssembly.Module(fs.readFileSync(path.join(__dirname,'state-machine.wasm'))));
 module.exports={WasmStateMachine,installStateMachine,currentStateMachine};
}
