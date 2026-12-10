/* Trusted-host security gateway. Raw cluster/SQLite APIs are operator-only.
 * Identity mapping is replaceable; roles and policies are replicated temporal facts.
 * Read fences require a newly committed Raft entry; never authorize from a stale follower. */
const SECURITY_IDENTITIES='SecurityIdentity',SECURITY_POLICIES='SecurityPolicy';
function securityReserved(table){return [SECURITY_IDENTITIES.toLowerCase(),SECURITY_POLICIES.toLowerCase(),'sqlschema','temporalconstraint'].includes(String(table).toLowerCase())}
function secName(s){if(typeof s!=='string'||!/^[A-Za-z0-9][A-Za-z0-9_-]{0,47}$/.test(s))throw Error('Invalid security identifier');return s}
function secField(s){if(typeof s!=='string'||!/^[A-Za-z][A-Za-z0-9_]{0,47}$/.test(s)||['constructor','prototype','__proto__'].includes(s))throw Error('Invalid policy field');return s}
function secScalar(v){if(v===null||typeof v==='string'||typeof v==='boolean'||(typeof v==='number'&&Number.isFinite(v)))return v;throw Error('Expected scalar policy value')}
function secIdentity(v){
 if(!v||!Array.isArray(v.roles)||v.roles.length>16)throw Error('Invalid identity');
 const attrs=v.attrs??{};if(!attrs||typeof attrs!=='object'||Array.isArray(attrs)||Object.keys(attrs).length>16)throw Error('Invalid attributes');
 return {tenant:secName(v.tenant),roles:[...new Set(v.roles.map(secName))].sort(),attrs:Object.fromEntries(Object.keys(attrs).sort().map(k=>[secField(k),secScalar(attrs[k])]))};
}
function secPolicy(p){
 if(!p||!['allow','deny'].includes(p.effect)||!['read','history','write','export'].includes(p.action))throw Error('Invalid policy');
 if((p.role===undefined)===(p.subject===undefined))throw Error('Choose a role or subject');
 const table=p.table==='*'?'*':secField(p.table);if(securityReserved(table))throw Error('Reserved security relation');
 let columns=p.columns??'*';if(columns!=='*'){if(!Array.isArray(columns)||!columns.length||columns.length>32)throw Error('Invalid columns');columns=[...new Set(columns.map(secField))].sort()}
 let where;if(p.where!==undefined){const w=p.where;if(!w||typeof w!=='object'||(Object.hasOwn(w,'equals')===Object.hasOwn(w,'attr')))throw Error('Expected equality or attribute condition');where={field:secField(w.field),...(Object.hasOwn(w,'equals')?{equals:secScalar(w.equals)}:{attr:secField(w.attr)})}}
 return {effect:p.effect,action:p.action,table,...(p.role!==undefined?{role:secName(p.role)}:{subject:secName(p.subject)}),columns,...(where?{where}:{})};
}
function secInterval(c){const from=c.from===undefined?undefined:temporalInstant(c.from),to=c.to==null?null:temporalInstant(c.to);if(to!==null&&(from===undefined||to<=from))throw Error('Invalid grant interval');return {...(from!==undefined?{from}:{}),...(to!==null?{to}:{})}}
function securityCommandBody(c){
 if(c.op==='secBootstrap')return {op:c.op,subject:secName(c.subject),tenant:secName(c.tenant)};
 const actor=secName(c.actor);
 if(c.op==='secFence')return {op:c.op,actor};
 if(c.op==='secIdentity')return {op:c.op,actor,subject:secName(c.subject),...(c.value==null?{value:null}:{value:secIdentity(c.value)}),...secInterval(c)};
 if(c.op==='secPolicy')return {op:c.op,actor,key:secName(c.key),...(c.value==null?{value:null}:{value:secPolicy(c.value)}),...secInterval(c)};
 if(c.op==='secConstraint')return {op:c.op,actor,key:secName(c.key),value:c.value==null?null:normalizeConstraint(c.value)};
 if(c.op==='secWrite')return {op:c.op,actor,changes:temporalChanges(c.changes)};
 throw Error('Invalid security command');
}
function validateSecurityCommand(c){
 const body=securityCommandBody(c);
 if(c.ik!==undefined){
  if(!['secIdentity','secPolicy','secConstraint','secWrite'].includes(body.op)||typeof c.ik!=='string'||!/^[A-Za-z0-9_-]{8,64}$/.test(c.ik))throw Error('Invalid client request key');
  body.ik=c.ik;
 }return body;
}
function securityClientRequest(c){
 if(c.ik===undefined)return null;
 const body=validateSecurityCommand(c),key=body.ik;delete body.ik;
 return {actor:body.actor,key,canonical:JSON.stringify(temporalJSON(body))};
}
function securityReplayAllowed(store,at,revision,c){
 const policy=new TemporalPolicyEngine(store,at,revision);
 return c.op==='secWrite'?!!policy.identity(c.actor):policy.admin(c.actor);
}
function securedAlgebra(store,policy,identity,context,exporting=false,engineOptions={}){
 const filter=(table,row,attribute)=>{
  const read=policy.read(identity,table,row,context.explicitTime);
  if(!read)return null;if(attribute!==undefined&&(!Object.hasOwn(read,attribute.field)||read[attribute.field]!==attribute.equals))return null;if(!exporting)return read;
  const cols=new Set(policy.columns(identity,table,'export',row));
  const values=Object.fromEntries(Object.entries(read).filter(([k])=>cols.has(k)));
  return Object.keys(values).length&&(attribute===undefined||Object.hasOwn(values,attribute.field))?values:null;
 };
 const guard=table=>{if(securityReserved(table))throw Error('Authorization denied')};
 return new TemporalAlgebra(
  (table,alias,key,attribute)=>{guard(table);return algebraScan(store,context,table,alias,row=>filter(table,row,attribute),key,attribute)},
  context,
  (table,alias,key,attribute)=>{guard(table);return algebraScanRows(store,context,table,alias,row=>filter(table,row,attribute),key,attribute)},engineOptions
 );
}
class TemporalPolicyEngine {
 constructor(store,at,revision){this.store=store;this.at=temporalInstant(at);this.revision=revision;this.context={validAt:this.at,asOf:revision};}
 identity(subject){const r=this.store.query({table:SECURITY_IDENTITIES,key:secName(subject),...this.context})[0];return r?{subject,...secIdentity(r.value)}:null}
 admin(subject){return !!this.identity(subject)?.roles.includes('security-admin')}
 rules(identity,table,action,row){
  if(!identity||!row||row.tenant!==identity.tenant||securityReserved(table))return [];
  const rules=this.store.query({table:SECURITY_POLICIES,...this.context}).map(r=>r.value),kernel=typeof currentQueryKernel==='function'?currentQueryKernel():null;
  if(kernel)return kernel.policyMatch(rules,identity,table,action,row);
  return rules.filter(p=>
   p.action===action&&(p.table==='*'||p.table===table)&&
   (p.subject===identity.subject||identity.roles.includes(p.role))&&
   (!p.where||(Object.hasOwn(row,p.where.field)&&
    (Object.hasOwn(p.where,'equals')?row[p.where.field]===p.where.equals:Object.hasOwn(identity.attrs,p.where.attr)&&row[p.where.field]===identity.attrs[p.where.attr]))));
 }
 columns(identity,table,action,row){
  const rules=this.rules(identity,table,action,row);
  const kernel=typeof currentQueryKernel==='function'?currentQueryKernel():null;if(kernel)return kernel.policyColumns(rules,Object.keys(row));
  const allow=rules.filter(r=>r.effect==='allow'),deny=rules.filter(r=>r.effect==='deny');
  if(!allow.length||deny.some(r=>r.columns==='*'))return [];
  return Object.keys(row).filter(k=>allow.some(r=>r.columns==='*'||r.columns.includes(k))&&!deny.some(r=>r.columns!=='*'&&r.columns.includes(k))).sort();
 }
 read(identity,table,row,historical=false){
  let keys=this.columns(identity,table,'read',row);
  if(historical){const permitted=new Set(this.columns(identity,table,'history',row));keys=keys.filter(k=>permitted.has(k))}
  return keys.length?Object.fromEntries(keys.map(k=>[k,row[k]])):null;
 }
 canWrite(identity,table,row){const fields=Object.keys(row);const keys=this.columns(identity,table,'write',row);return fields.length>0&&fields.every(k=>keys.includes(k))}
}
function applySecurityCommand(state,index,at,previous,c){
 const t=state.temporal,cmd=validateSecurityCommand(c),op=cmd.op,policy=new TemporalPolicyEngine(t,at,previous);
 const machine=typeof currentStateMachine==='function'?currentStateMachine():null;if(machine&&(typeof currentQueryKernel!=='function'||currentQueryKernel()))return machine.security(state,index,at,previous,cmd);
 if(op==='secBootstrap'){
  if(t.history(SECURITY_IDENTITIES).length)return 'rejected: security already initialized';
  t.replace(index,SECURITY_IDENTITIES,cmd.subject,at,null,{tenant:cmd.tenant,roles:['security-admin'],attrs:{}});return 'applied';
 }
 const identity=policy.identity(cmd.actor);if(!identity)return 'rejected: authorization denied';
 if(op==='secFence')return 'applied';
 if(op==='secConstraint'){if(!policy.admin(cmd.actor))return 'rejected: authorization denied';t.replace(index,INTEGRITY_RELATION,cmd.key,INTEGRITY_MIN,null,cmd.value??undefined);return 'applied';}
 if(op==='secIdentity'||op==='secPolicy'){
  if(!policy.admin(cmd.actor))return 'rejected: authorization denied';
  t.replace(index,op==='secIdentity'?SECURITY_IDENTITIES:SECURITY_POLICIES,op==='secIdentity'?cmd.subject:cmd.key,cmd.from??at,cmd.to??null,cmd.value??undefined);
  return 'applied';
 }
 if(op==='secWrite'){
  const managed=new Set(sqlSchemas(t,{validAt:at,asOf:previous}).map(s=>s.name));
  if(cmd.changes.some(ch=>managed.has(ch.table.toLowerCase())&&!managed.has(ch.table)))return 'rejected: authorization denied';
  const hasManaged=cmd.changes.some(ch=>managed.has(ch.table));
  if(hasManaged&&cmd.changes.some(ch=>!managed.has(ch.table)))return 'rejected: mixed managed and generic writes';
  for(const ch of cmd.changes){
   if(securityReserved(ch.table))return 'rejected: authorization denied';
   const from=ch.from??at,to=ch.to??null;
   const before=t.during({table:ch.table,key:ch.key,from,to,asOf:previous});
   if(before.some(r=>!policy.canWrite(identity,ch.table,r.value)))return 'rejected: authorization denied';
   if(ch.op==='delete'&&!before.length)return 'rejected: authorization denied';
   if(ch.op==='set'&&!policy.canWrite(identity,ch.table,ch.value))return 'rejected: authorization denied';
  }
  if(hasManaged)return applySqlCommand(state,index,at,previous,{op:'sqlPatch',base:previous,changes:cmd.changes});
  t.apply(index,at,cmd.changes);return 'applied';
 }
 throw Error('Unknown security command');
}
// Demo adapter: trusted host registers opaque session capabilities. No password,
// OIDC verification or real network authentication in this local adapter.
class StaticIdentityProvider {
 constructor(){this.sessions=new Map()}
 register(token,subject){if(typeof token!=='string'||token.length<8||this.sessions.has(token))throw Error('Invalid session capability');this.sessions.set(token,secName(subject))}
 revoke(token){this.sessions.delete(token)}
 authenticate(token){const subject=this.sessions.get(token);if(!subject)throw Error('Authentication required');return subject}
}
class SecurityAudit {
 constructor(){this.entries=[]}
 append(event){this.entries.push(Object.freeze({...event}))}
 list(){return this.entries.map(e=>({...e}))}
}
class SecurityGateway {
 constructor(cluster,identityProvider,{audit=new SecurityAudit(),clock=cluster.temporalClock,maxWait=10000}={}){this.cluster=cluster;this.identityProvider=identityProvider;this.audit=audit;this.clock=clock;this.maxWait=maxWait;}
 leader(){const a=this.cluster.leaders();if(a.length!==1)throw Error('No unique quorum leader');return a[0]}
 // Synchronous virtual-lab host. Production host must replace this with an
 // asynchronous committed ReadIndex/barrier implementation and trusted clock.
 commit(command){
  const x=this.cluster,i=this.leader(),id=x.submitCommand(i,command);
  if(!id)throw Error('Raft rejected request');
  for(let elapsed=0;elapsed<this.maxWait;elapsed+=100){
   x.step(100);const receipt=x.databases[i].db.all('SELECT outcome FROM applied WHERE request_id=?',id)[0];
   if(receipt){if(this.leader()!==i)throw Error('Leadership changed; retry');if(receipt.outcome!=='applied')throw Error('Authorization denied');return {id,node:i,revision:x.databases[i].temporal.latest().tx}}
  }
  throw Error('Quorum unavailable; authorization failed closed');
 }
 authenticated(token,action,fn){
  let actor=null,attempted=false;
  try{
   actor=secName(this.identityProvider.authenticate(token));
   this.audit.append({actor,action,outcome:'attempted',at:this.clock()});attempted=true;
   const result=fn(actor);this.audit.append({actor,action,outcome:'allowed',at:this.clock()});return result;
  }catch(e){if(attempted||actor===null)this.audit.append({actor,action,outcome:'denied',at:this.clock()});throw e}
 }
 bootstrap(subject,tenant){return this.commit({op:'secBootstrap',subject,tenant})}
 setIdentity(token,subject,value,interval={}){return this.authenticated(token,'manage-identity',actor=>this.commit({op:'secIdentity',actor,subject,value,...secInterval(interval)}))}
 setPolicy(token,key,value,interval={}){return this.authenticated(token,'manage-policy',actor=>this.commit({op:'secPolicy',actor,key,value,...secInterval(interval)}))}
 setConstraint(token,key,value){return this.authenticated(token,'manage-constraint',actor=>this.commit({op:'secConstraint',actor,key,value}))}
 write(token,changes,ik){return this.authenticated(token,'write',actor=>this.commit({op:'secWrite',actor,changes,...(ik===undefined?{}:{ik})}))}
 fence(actor){
  const result=this.commit({op:'secFence',actor}),store=this.cluster.databases[result.node].temporal,latest=store.latest();
  const policy=new TemporalPolicyEngine(store,Math.max(temporalInstant(this.clock()),latest.recordedAt??0),latest.tx),identity=policy.identity(actor);
  if(!identity)throw Error('Authorization denied');
  return {store,policy,identity,revision:latest.tx,node:result.node};
 }
 query(token,plan,options={}){return this.authenticated(token,'query',actor=>{
  const {store,policy,identity,revision}=this.fence(actor);
  const context=algebraContext(store,options,revision);
  return securedAlgebra(store,policy,identity,context).execute(optimizeTemporalPlan(plan));
 })}
 sql(token,request,options={}){return this.authenticated(token,'sql-read',actor=>{
  const {store,policy,identity,revision,node}=this.fence(actor),context=algebraContext(store,options,revision);
  if(context.mode!=='snapshot')throw Error('Use algebra for interval SQL');
  return secureSqlRead(this.cluster.databases[node],store,policy,identity,context,request);
 })}
 export(token,plan,options={}){return this.authenticated(token,'export',actor=>{
  const {store,policy,identity,revision}=this.fence(actor),context=algebraContext(store,options,revision);
  return JSON.stringify(securedAlgebra(store,policy,identity,context,true).execute(optimizeTemporalPlan(plan)));
 })}
 policyHistory(token){return this.authenticated(token,'policy-history',actor=>{const {store,policy}=this.fence(actor);if(!policy.admin(actor))throw Error('Authorization denied');return {identities:store.history(SECURITY_IDENTITIES),policies:store.history(SECURITY_POLICIES)}})}
 auditTrail(token){return this.authenticated(token,'audit',actor=>{const {policy}=this.fence(actor);if(!policy.admin(actor))throw Error('Authorization denied');return this.audit.list()})}
}
if(typeof module!=='undefined')module.exports={securityReserved,validateSecurityCommand,securityClientRequest,securityReplayAllowed,securedAlgebra,secInterval,applySecurityCommand,TemporalPolicyEngine,StaticIdentityProvider,SecurityAudit,SecurityGateway,SECURITY_IDENTITIES,SECURITY_POLICIES};
