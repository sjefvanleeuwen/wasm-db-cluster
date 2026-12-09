/* SQLite host bindings for the C++ mutation sequencer. No temporal decision
 * logic here: C++ controls version closure, fragment creation and replacement.
 * The existing replicated SQL transaction/savepoint encloses each call. */
class WasmStateMachine{
 constructor(module){
  this.context=null;this.txContext=null;this.secContext=null;this.batchContext=null;this.cascadeContext=null;this.sqlContext=null;this.calls=0;this.transactionCalls=0;this.securityCalls=0;this.batchCalls=0;this.cascadeCalls=0;this.sqlCalls=0;
  const get=()=>{if(!this.context)throw Error('State machine host is not active');return this.context};
  const row=i=>{const c=get(),r=c.rows?.[i];if(!r)throw Error('Invalid state row');return r};
  const tx=()=>{if(!this.txContext)throw Error('Transaction host is not active');return this.txContext};
  const sec=()=>{if(!this.secContext)throw Error('Security host is not active');return this.secContext};
  const batch=()=>{if(!this.batchContext)throw Error('Batch host is not active');return this.batchContext};
  const cascade=()=>{if(!this.cascadeContext)throw Error('Cascade host is not active');return this.cascadeContext};
  const sql=()=>{if(!this.sqlContext)throw Error('SQL host is not active');return this.sqlContext};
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
   tx_inventory_reject:reason=>{tx().outcome=reason===0?'rejected: missing item or quantity out of range':'rejected: invalid transfer';return 1},
   sec_bootstrapped:()=>sec().store.history(SECURITY_IDENTITIES).length?1:0,
   sec_identity:()=>{const c=sec();c.identity=c.policy.identity(c.cmd.actor);return c.identity?1:0},
   sec_admin:()=>sec().policy.admin(sec().cmd.actor)?1:0,
   sec_metadata:op=>{const c=sec(),cmd=c.cmd,t=c.store;
    if(op===0)t.replace(c.index,SECURITY_IDENTITIES,cmd.subject,c.at,null,{tenant:cmd.tenant,roles:['security-admin'],attrs:{}});
    else if(op===2)t.replace(c.index,INTEGRITY_RELATION,cmd.key,INTEGRITY_MIN,null,cmd.value??undefined);
    else t.replace(c.index,op===3?SECURITY_IDENTITIES:SECURITY_POLICIES,op===3?cmd.subject:cmd.key,cmd.from??c.at,cmd.to??null,cmd.value??undefined);
    return 0},
   sec_count:()=>sec().cmd.changes.length,
   sec_managed:i=>{const c=sec(),table=c.cmd.changes[i].table;if(!c.managed)c.managed=new Set(sqlSchemas(c.store,{validAt:c.at,asOf:c.previous}).map(s=>s.name));return c.managed.has(table)?1:c.managed.has(table.toLowerCase())?2:0},
   sec_before:i=>{const c=sec(),ch=c.cmd.changes[i];if(securityReserved(ch.table))return -2;c.beforeTable=ch.table;c.before=c.store.during({table:ch.table,key:ch.key,from:ch.from??c.at,to:ch.to??null,asOf:c.previous});return c.before.length},
   sec_before_allowed:i=>{const c=sec();return c.policy.canWrite(c.identity,c.beforeTable,c.before[i].value)?1:0},
   sec_kind:i=>sec().cmd.changes[i].op==='delete'?0:1,
   sec_after_allowed:i=>{const c=sec(),ch=c.cmd.changes[i];return c.policy.canWrite(c.identity,ch.table,ch.value)?1:0},
   sec_apply:managed=>{const c=sec();if(managed)c.outcome=applySqlCommand(c.state,c.index,c.at,c.previous,{op:'sqlPatch',base:c.previous,changes:c.cmd.changes});else c.store.apply(c.index,c.at,c.cmd.changes);return c.outcome==='applied'?0:1},
   sec_reject:reason=>{sec().outcome=['rejected: authorization denied','rejected: security already initialized','rejected: mixed managed and generic writes'][reason];return 1},
   batch_count:()=>batch().changes.length,
   batch_apply:i=>{const c=batch(),ch=c.changes[i];c.store.replace(c.index,ch.table,ch.key,ch.from??c.at,ch.to??null,ch.op==='set'?ch.value:undefined);return 0},
   cascade_rules:()=>cascade().rules,
   cascade_prepare:i=>cascade().prepare(i),
   cascade_child:i=>cascade().child(i),
   cascade_delete:i=>{cascade().remove(i);return 0},
   sql_savepoint:action=>{sql().savepoint(action);return 0},
   sql_mutate:()=>{const c=sql();try{c.mutate();return 0}catch(e){c.error=e;return 1}},
   sql_boundaries:()=>{const c=sql();try{return c.boundaries()}catch(e){c.error=e;return -1}},
   sql_validate:i=>{const c=sql();try{c.validate(i);return 0}catch(e){c.error=e;return 1}}
  }}).exports;
  if(this.x.state_abi()!==4)throw Error('Unsupported state machine ABI');
 }
 decode(text){
  const bytes=new TextEncoder().encode(text);if(bytes.length>this.x.state_command_capacity())throw Error('Command exceeds 511 bytes');
  new Uint8Array(this.x.memory.buffer,this.x.state_command_buffer(),bytes.length).set(bytes);
  const code=this.x.state_decode(bytes.length);if(code<0)throw Error('Invalid C++ command envelope');return code;
 }
 validateBody(text,command){
  const code=this.decode(text),length=new TextEncoder().encode(text).length;
  if(this.x.state_validate_body(length,code,command.qty??0)!==0)throw Error('Invalid C++ command body');
  return code;
 }
 cascade(operations){
  if(this.cascadeContext)throw Error('Reentrant cascade');
  this.cascadeContext=operations;
  try{const rc=this.x.state_cascade();this.cascadeCalls++;if(rc!==0)throw new TemporalIntegrityError('Cascade mutation or depth limit')}finally{this.cascadeContext=null}
 }
 managedSql(base,previous,operations){
  if(this.sqlContext)throw Error('Reentrant managed SQL command');
  this.sqlContext=operations;
  try{const rc=this.x.state_sql(base,previous);this.sqlCalls++;if(rc<0||rc>2)throw Error('C++ managed SQL sequencing failed');return rc===0?'applied':rc===2?'rejected: stale SQL snapshot':'rejected: temporal SQL schema or constraint violation'}finally{this.sqlContext=null}
 }
 security(state,index,at,previous,cmd){
  if(this.secContext)throw Error('Reentrant security command');
  const code=['secBootstrap','secFence','secConstraint','secIdentity','secPolicy','secWrite'].indexOf(cmd.op);
  const c={state,index,at,previous,cmd,store:state.temporal,policy:new TemporalPolicyEngine(state.temporal,at,previous),outcome:'applied'};
  this.secContext=c;
  try{const rc=this.x.state_security(code);if(rc<0||rc>1)throw Error('C++ security dispatch failed');this.securityCalls++;return c.outcome}finally{this.secContext=null}
 }
 batch(store,index,at,changes){
  if(this.batchContext)throw Error('Reentrant temporal batch');
  this.batchContext={store,index,at,changes};
  try{if(this.x.state_batch()!==0)throw Error('C++ temporal batch failed');this.batchCalls++}finally{this.batchContext=null}
 }
 apply(state,index,id,text,command){
  if(this.txContext)throw Error('Reentrant replicated transaction');
  const code=this.validateBody(text,command),names=['secBootstrap','secFence','secConstraint','secIdentity','secPolicy','secWrite','sqlSchema','sqlPatch','temporal','put','delete','adjust','transfer'];
  if(names[code]!==command.op)throw Error('Command decoder mismatch');
  const op=code<=5?0:code<=7?1:code-6;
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
 if(process.env.RAFTDB_REFERENCE_ONLY!=='1')installStateMachine(new WebAssembly.Module(fs.readFileSync(path.join(__dirname,'..','state-machine.wasm'))));
 module.exports={WasmStateMachine,installStateMachine,currentStateMachine};
}
