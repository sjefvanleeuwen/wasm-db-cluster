'use strict';
const {performance}=require('node:perf_hooks');
const {setTimeout:delay}=require('node:timers/promises');
const {validateSecurityCommand,TemporalPolicyEngine,securedAlgebra,secInterval}=require('./security');
const {algebraContext,optimizeTemporalPlan}=require('./algebra');
const {secureSqlRead}=require('./secure-sql');
const {temporalInstant}=require('./temporal');
class GatewayUnavailable extends Error{constructor(){super('Leader or quorum unavailable; retry the same request key');this.statusCode=503}}
class GatewayConflict extends Error{constructor(){super('Idempotency key conflict');this.statusCode=409}}
/* Runs in the native node process. No raw database, node or bootstrap methods
 * are exposed by the HTTPS adapter. Clients choose/retry a leader endpoint. */
class NativeSecurityGateway{
 constructor(node,identityProvider,{audit,clock=node.wall,maxWait=5000,quota=null,engineOptions={}}={}){
  if(!audit||typeof audit.append!=='function'||typeof audit.list!=='function')throw Error('Explicit audit provider required');
  if(!Number.isInteger(maxWait)||maxWait<100||maxWait>60000)throw Error('Invalid quorum timeout');
  this.node=node;this.identityProvider=identityProvider;this.audit=audit;this.clock=clock;this.maxWait=maxWait;this.quota=quota;this.engineOptions=engineOptions;
 }
 async authenticated(token,action,fn){
  let actor=null,attempted=false,release=null;
  try{
   actor=this.identityProvider.authenticate(token);
   if(typeof actor!=='string'||!/^[A-Za-z0-9][A-Za-z0-9_-]{0,47}$/.test(actor))throw Error('Authentication required');
   this.audit.append({actor,action,outcome:'attempted',at:this.clock()});attempted=true;
   if(this.quota)release=this.quota.acquire(actor);
   const result=await fn(actor);
   this.audit.append({actor,action,outcome:'allowed',at:this.clock()});return result;
  }catch(e){if(attempted||actor===null)this.audit.append({actor,action,outcome:'denied',at:this.clock()});throw e}finally{release?.()}
 }
 async commit(command){
  const c=validateSecurityCommand(command),n=this.node,start=n.status();
  if(!start.up||start.role!==2)throw new GatewayUnavailable();
  let id;
  try{id=n.submit(c)}catch(e){if(!n.status().up||n.status().role!==2)throw new GatewayUnavailable();throw e}
  const deadline=performance.now()+this.maxWait;
  while(performance.now()<deadline){
   const status=n.status();if(!status.up||status.role!==2||status.term!==start.term)throw new GatewayUnavailable();
   const r=n.receipt(id);
   if(r){
    if(r.outcome==='rejected: idempotency key conflict')throw new GatewayConflict();
    if(r.outcome!=='applied')throw Error('Authorization or transaction denied');
    if(c.ik!==undefined){
     const original=n.state.clientReceipt(c.actor,c.ik);
     if(!original||original.outcome!=='applied')throw Error('Missing client receipt');
     return {id:original.id,revision:original.revision,outcome:'applied',replayed:original.id!==id};
    }
    return {id,revision:r.revision,outcome:'applied',term:start.term};
   }
   await delay(15);
  }
  throw new GatewayUnavailable();
 }
 mutate(token,action,body,key){
  return this.authenticated(token,action,actor=>{
   if(typeof key!=='string'||!/^[A-Za-z0-9_-]{8,64}$/.test(key))throw Error('Idempotency-Key required (8–64 characters)');
   return this.commit({...body,actor,ik:key});
  });
 }
 setIdentity(token,subject,value,interval={},key){return this.mutate(token,'manage-identity',{op:'secIdentity',subject,value,...secInterval(interval)},key)}
 setPolicy(token,key,value,interval={},requestKey){return this.mutate(token,'manage-policy',{op:'secPolicy',key,value,...secInterval(interval)},requestKey)}
 setConstraint(token,key,value,requestKey){return this.mutate(token,'manage-constraint',{op:'secConstraint',key,value},requestKey)}
 write(token,changes,key){return this.mutate(token,'write',{op:'secWrite',changes},key)}
 async fence(actor,fn){
  const receipt=await this.commit({op:'secFence',actor}),n=this.node,status=n.status();
  if(!status.up||status.role!==2||status.term!==receipt.term)throw new GatewayUnavailable();
  // No await between capturing the current applied revision and the synchronous query.
  const state=n.state,store=state.temporal,latest=store.latest();
  const policy=new TemporalPolicyEngine(store,Math.max(temporalInstant(this.clock()),latest.recordedAt??0),latest.tx),identity=policy.identity(actor);
  if(!identity)throw Error('Authorization denied');
  return fn({state,store,policy,identity,revision:latest.tx});
 }
 query(token,plan,options={}){return this.authenticated(token,'query',actor=>this.fence(actor,({store,policy,identity,revision})=>{
  const c=algebraContext(store,options,revision);return securedAlgebra(store,policy,identity,c,false,this.engineOptions).execute(optimizeTemporalPlan(plan))
 }))}
 sql(token,request,options={}){return this.authenticated(token,'sql-read',actor=>this.fence(actor,({state,store,policy,identity,revision})=>{
  const c=algebraContext(store,options,revision);if(c.mode!=='snapshot')throw Error('SQL reads require a snapshot');return secureSqlRead(state,store,policy,identity,c,request)
 }))}
 export(token,plan,options={}){return this.authenticated(token,'export',actor=>this.fence(actor,({store,policy,identity,revision})=>{
  const c=algebraContext(store,options,revision);return JSON.stringify(securedAlgebra(store,policy,identity,c,true,this.engineOptions).execute(optimizeTemporalPlan(plan)))
 }))}
 policyHistory(token){return this.authenticated(token,'policy-history',actor=>this.fence(actor,({store,policy})=>{if(!policy.admin(actor))throw Error('Authorization denied');return {identities:store.history('SecurityIdentity'),policies:store.history('SecurityPolicy')}}))}
 auditTrail(token){return this.authenticated(token,'audit',actor=>this.fence(actor,({policy})=>{if(!policy.admin(actor))throw Error('Authorization denied');return this.audit.list()}))}
}
module.exports={NativeSecurityGateway,GatewayUnavailable,GatewayConflict};
