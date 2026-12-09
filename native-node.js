'use strict';
// A single independent OS-process node, not the shared Cluster lab harness.
// Uses the same WASM ABI, provider contracts, snapshots and temporal state.
const {performance}=require('node:perf_hooks');
Object.assign(global,require('./runtime'),require('./durability'),require('./clock'),require('./providers'),require('./temporal'),require('./temporal-sql'),require('./security'),require('./algebra'),require('./integrity'),require('./secure-sql'));
Object.assign(global,require('./database'));
class NativeDatabaseNode{
 constructor({module,provider,transport,storage,nodeId,nodes=3,seed=42,resume=false,wall=Date.now}){
  if(!Number.isInteger(nodeId)||nodeId<0||nodeId>=nodes||![3,5,7].includes(nodes)||!storage||!transport||!provider)throw Error('Invalid native node configuration');
  this.id=nodeId;this.provider=provider;this.transport=transport;this.storage=storage;this.wall=wall;this.started=performance.now();this.failure=null;this.sequence=1;this.timer=null;
  const existing=storage.load(nodeId);if(!!existing!==!!resume)throw Error(resume?'No durable node record':'Existing record: explicit resume required');
  this.state=new SQLiteState(openDatabase(provider,nodeId),wall,provider);
  try{
   this.node=new RaftNode(module,nodeId,nodes,(Math.imul(seed||1,0x9e3779b9)+Math.imul(nodeId+1,0x85ebca6b))>>>0,transport,()=>Math.floor(performance.now()-this.started),(...a)=>this.event(...a),{
    storage,restore:resume,capture:()=>this.state.snapshot(),install:(app,index)=>{
     const fresh=new SQLiteState(openDatabase(provider,nodeId),wall,provider);
     try{fresh.restoreSnapshot(app,index)}catch(e){fresh.db.close();throw e}this.state.db.close();this.state=fresh;
    }});
   if(resume)this.node.replay();this.refreshSequence();
  }catch(e){this.node?.close();this.state.db.close();throw e}
 }
 event(kind,node,index,c,id){
  if(kind!==10||!id)return;
  try{const x=this.node.x,p=new Uint8Array(x.memory.buffer,x.payload_ptr(index),512),end=p.indexOf(0),text=new TextDecoder().decode(p.subarray(0,end<0?512:end));if(!text)throw Error('Non-database application entry');this.state.apply(index,id,text)}
  catch(e){this.fail(e);throw e}
 }
 refreshSequence(){
  const x=this.node.x,observe=id=>{if(id>0&&id%8===this.id)this.sequence=Math.max(this.sequence,Math.floor(id/8)+1)};
  for(const id of this.node.seen)observe(id);
  for(let k=x.get(16,0)+1;k<=x.get(4,0);k++)observe(x.get(13,k));
 }
 fail(error){this.failure=error?.message||String(error);if(this.node)this.node.faulted=true;clearInterval(this.timer);this.timer=null;this.transport.close?.()}
 start(){if(this.failure||this.timer)throw Error('Node already started or faulted');this.timer=setInterval(()=>{try{this.node.tick();if(this.node.faulted)throw Error('Durable node failed')}catch(e){this.fail(e)}},10)}
 status(){const x=this.node.x;return {id:this.id,up:!this.failure&&!!x.get(0,0),role:x.get(1,0),term:x.get(2,0),commit:x.get(5,0),applied:x.get(6,0),base:x.get(16,0),revision:this.state.temporal.latest().tx,failure:this.failure}}
 // Trusted operator surface only. Do not expose directly to external clients.
 // Ids are disjoint by node; caller-level idempotency is still separate.
 submit(command){
  if(this.failure||this.node.faulted||this.node.x.get(1,0)!==2)throw Error('Not an available leader');
  validate(command);let c=command.op.startsWith('sec')?validateSecurityCommand(command):command.op==='temporal'?{op:'temporal',changes:temporalChanges(command.changes)}:{...command};
  const latest=this.state.temporal.latest(),h=HybridLogicalClock.merge(latest.recordedAt===null?null:{physical:latest.recordedAt,logical:latest.logical},{physical:temporalInstant(this.wall()),logical:0});c.ts=h.physical;c.lc=h.logical;
  const bytes=new TextEncoder().encode(JSON.stringify(c));if(bytes.length>=512)throw Error('Command exceeds 511 bytes');
  this.refreshSequence();const id=this.sequence++*8+this.id;if(id>2147483647)throw Error('Request ID space exhausted');
  try{const x=this.node.x;new Uint8Array(x.memory.buffer,x.command_ptr(),bytes.length).set(bytes);if(!x.submit_command(id,bytes.length))throw Error('Raft rejected request');return id}catch(e){if(this.node.faulted)this.fail(e);throw e}
 }
 receipt(id){return this.state.db.all('SELECT outcome,log_index AS revision FROM applied WHERE request_id=?',id)[0]??null}
 compact(){return !!this.node.x.compact_log()}
 close(){clearInterval(this.timer);this.timer=null;this.node.close();this.state.db.close()}
}
module.exports={NativeDatabaseNode};
