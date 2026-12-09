/* SQLite host bindings for the C++ mutation sequencer. No temporal decision
 * logic here: C++ controls version closure, fragment creation and replacement.
 * The existing replicated SQL transaction/savepoint encloses each call. */
class WasmStateMachine{
 constructor(module){
  this.context=null;this.txContext=null;this.calls=0;this.transactionCalls=0;
  const get=()=>{if(!this.context)throw Error('State machine host is not active');return this.context};
  const row=i=>{const c=get(),r=c.rows?.[i];if(!r)throw Error('Invalid state row');return r};
  const tx=()=>{if(!this.txContext)throw Error('Transaction host is not active');return this.txContext};
  const item=(c,i)=>i===0?c.command.sku:c.command.to;
  const snapshot=(c,i)=>c.db.all('SELECT sku,label,quantity FROM inventory WHERE sku=?',item(c,i))[0];
  this.x=new WebAssembly.Instance(module,{sqlite_host:{
   scan:()=>{const c=get();c.rows=c.db.all('SELECT version_id,valid_from,valid_to,value_json,tx_from FROM temporal_versions WHERE relation=? AND entity_key=? AND tx_to IS NULL AND (valid_to IS NULL OR valid_to>?) AND (? IS NULL OR valid_from<?) ORDER BY valid_from',c.table,c.key,c.from,c.to,c.to);return c.rows.length},
   row_from:i=>row(i).valid_from,row_to:i=>row(i).valid_to??Infinity,row_tx:i=>row(i).tx_from,
   close_version:(i,discard)=>{const c=get(),r=row(i);if(discard)c.db.run('DELETE FROM temporal_versions WHERE version_id=?',r.version_id);else c.db.run('UPDATE temporal_versions SET tx_to=? WHERE version_id=?',c.tx,r.version_id);return 0},
   insert_fragment:(i,from,to)=>{const c=get();c.store.insert(c.table,c.key,from,to===Infinity?null:to,c.tx,row(i).value_json);return 0},
   insert_replacement:()=>{const c=get();c.store.insert(c.table,c.key,c.from,c.to,c.tx,c.json);return 0},
   tx_begin:()=>{const c=tx();c.db.exec('BEGIN');c.open=true;return 0},
   tx_finish:commit=>{const c=tx();c.db.exec(commit?'COMMIT':'ROLLBACK');c.open=false;return 0},
   tx_prior:()=>{const c=tx(),r=c.db.all('SELECT outcome FROM applied WHERE request_id=?',c.id)[0];if(!r)return 0;c.outcome=r.outcome;return 1},
   tx_record:()=>{const c=tx();c.previous=c.state.temporal.latest().tx;c.at=c.state.temporal.record(c.index,c.id,c.command.ts,c.command.lc??0);return 0},
   tx_replay:()=>{const c=tx(),client=c.client;if(!client)return 0;
    const existing=c.db.all('SELECT canonical,outcome FROM client_requests WHERE actor=? AND client_key=?',client.actor,client.key)[0];if(!existing)return 0;
    c.outcome=!securityReplayAllowed(c.state.temporal,c.at,c.previous,c.command)?'rejected: authorization denied':existing.canonical!==client.canonical?'rejected: idempotency key conflict':existing.outcome;return 1},
   tx_savepoint:action=>{const c=tx();c.db.exec(['SAVEPOINT integrity_guard','RELEASE integrity_guard','ROLLBACK TO integrity_guard'][action]);
    if(action===0&&c.op>=3)c.before=Array.from({length:c.op===6?2:1},(_,i)=>snapshot(c,i));return 0},
   tx_execute:op=>{const c=tx(),cmd=c.command;
    if(op===0)c.outcome=applySecurityCommand(c.state,c.index,c.at,c.previous,cmd);
    else if(op===1)c.outcome=applySqlCommand(c.state,c.index,c.at,c.previous,cmd);
    else {const managed=new Set(sqlSchemas(c.state.temporal,{validAt:c.at,asOf:c.index}).map(s=>s.name));if(cmd.changes.some(ch=>managed.has(ch.table.toLowerCase())))c.outcome='rejected: use temporal SQL for managed relations';else c.state.temporal.apply(c.index,c.at,cmd.changes)}
    return c.outcome==='applied'?0:1},
   tx_integrity:()=>{const c=tx();try{applyTemporalCascades(c.state,c.index,c.previous,c.at,c.command);validateTemporalIntegrity(c.state.temporal,c.index);return 0}catch(e){if(e instanceof TemporalIntegrityError)return 1;throw e}},
   tx_reject_integrity:()=>{tx().outcome='rejected: temporal referential integrity';return 0},
   tx_receipt:recordClient=>{const c=tx(),client=c.client;if(recordClient&&client)c.db.run('INSERT INTO client_requests VALUES(?,?,?,?,?,?)',client.actor,client.key,client.canonical,c.id,c.index,c.outcome);c.db.run('INSERT INTO applied VALUES(?,?,?,?)',c.id,c.index,c.text,c.outcome);return 0},
   tx_inventory_get:i=>{const c=tx();return c.db.all('SELECT quantity FROM inventory WHERE sku=?',item(c,i))[0]?.quantity??-1},
   tx_inventory_write:(i,action,qty)=>{const c=tx(),sku=item(c,i);if(action===0)c.db.run('INSERT INTO inventory(sku,label,quantity) VALUES(?,?,?) ON CONFLICT(sku) DO UPDATE SET label=excluded.label, quantity=excluded.quantity',sku,c.command.label,qty);else if(action===1)c.db.run('DELETE FROM inventory WHERE sku=?',sku);else c.db.run('UPDATE inventory SET quantity=quantity+? WHERE sku=?',qty,sku);return 0},
   tx_inventory_history:n=>{const c=tx();for(let i=0;i<n;i++){const after=snapshot(c,i);if(JSON.stringify(c.before[i])!==JSON.stringify(after))c.state.temporal.replace(c.index,'inventory',item(c,i),c.at,null,after)}return 0},
   tx_inventory_reject:reason=>{tx().outcome=reason===0?'rejected: missing item or quantity out of range':'rejected: invalid transfer';return 1}
  }}).exports;
  if(this.x.state_abi()!==2)throw Error('Unsupported state machine ABI');
 }
 apply(state,index,id,text,command){
  if(this.txContext)throw Error('Reentrant replicated transaction');
  const op=command.op.startsWith('sec')?0:['sqlSchema','sqlPatch'].includes(command.op)?1:command.op==='temporal'?2:({put:3,delete:4,adjust:5,transfer:6})[command.op];
  const c={state,db:state.db,index,id,text,command,op,client:op===0?securityClientRequest(command):null,outcome:'applied',open:false};
  this.txContext=c;
  try{const rc=this.x.state_apply(op,command.qty??0);if(rc!==0)throw Error('C++ transaction rejected: '+rc);this.transactionCalls++;return c.outcome}
  catch(e){if(c.open){try{c.db.exec('ROLLBACK')}finally{c.open=false}}throw e}
  finally{this.txContext=null}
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
