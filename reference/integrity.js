/* Temporal foreign keys: every non-null child reference must have continuous
 * parent coverage over its entire valid interval at the current revision. */
const INTEGRITY_RELATION='TemporalConstraint',INTEGRITY_MIN=-8640000000000000;
class TemporalIntegrityError extends Error {}
function integrityName(n){if(typeof n!=='string'||!/^[A-Za-z][A-Za-z0-9_]{0,47}$/.test(n)||['constructor','prototype','__proto__'].includes(n))throw Error('Invalid constraint identifier');return n}
function integrityReserved(n){return ['temporalconstraint','securityidentity','securitypolicy','sqlschema'].includes(String(n).toLowerCase())}
function normalizeConstraint(c){
 if(c?.kind==='unique'){
  if(!Array.isArray(c.fields)||!c.fields.length||c.fields.length>8)throw Error('Invalid temporal uniqueness rule');
  const table=integrityName(c.table),fields=c.fields.map(integrityName);if(integrityReserved(table)||new Set(fields).size!==fields.length)throw Error('Invalid temporal uniqueness fields');
  return {kind:'unique',table,fields,tenantScoped:c.tenantScoped!==false};
 }
 if(c?.kind!==undefined&&c.kind!=='foreignKey')throw Error('Unknown constraint kind');
 if(!c||!Array.isArray(c.fields)||!Array.isArray(c.references)||!c.fields.length||c.fields.length!==c.references.length||c.fields.length>8)throw Error('Invalid temporal foreign key');
 const child=integrityName(c.child),parent=integrityName(c.parent);if(integrityReserved(child)||integrityReserved(parent))throw Error('Reserved constraint relation');
 const fields=c.fields.map(integrityName),references=c.references.map(integrityName);
 if(new Set(fields).size!==fields.length||new Set(references).size!==references.length)throw Error('Duplicate constraint field');
 if(c.onDelete!==undefined&&!['restrict','cascade'].includes(c.onDelete))throw Error('Invalid temporal delete action');
 return {child,parent,fields,references,tenantScoped:c.tenantScoped!==false,...(c.onDelete==='cascade'?{onDelete:'cascade'}:{})};
}
function integrityTuple(row,fields){const values=fields.map(k=>Object.hasOwn(row,k)?row[k]:undefined);
 if(values.some(v=>v===undefined))throw new TemporalIntegrityError('Missing foreign key field');
 if(values.some(v=>v===null))return null;
 if(values.some(v=>!['number','string','boolean'].includes(typeof v)))throw new TemporalIntegrityError('Unsupported foreign key value');
 return values;
}
function integrityKey(row,fields,scoped){
 const tuple=integrityTuple(row,fields);if(tuple===null)return null;
 if(scoped&&(typeof row.tenant!=='string'||!row.tenant))throw new TemporalIntegrityError('Missing tenant on referenced record');
 return JSON.stringify(scoped?[row.tenant,...tuple]:tuple);
}
// Cascades remove only uncovered portions of previously valid child facts.
// Only explicit delete batches activate cascades; new orphan inserts still fail.
// Managed SQL tables and inventory are excluded from derived mutations.
function applyTemporalCascades(state,revision,previous,at,command){
 if(!['temporal','secWrite'].includes(command.op)||!command.changes?.length||command.changes.some(c=>c.op!=='delete'))return;
 const s=state.temporal,managed=new Set(sqlSchemas(s,{validAt:at,asOf:previous}).map(x=>x.name)),rules=s.query({table:INTEGRITY_RELATION,validAt:INTEGRITY_MIN,asOf:previous}).map(r=>normalizeConstraint(r.value)).filter(c=>c.onDelete==='cascade');
 if(!rules.length)return;
 const explicit=new Set(command.changes.map(c=>JSON.stringify([c.table,c.key])));
 const policy=command.op==='secWrite'?new TemporalPolicyEngine(s,at,previous):null,identity=policy?.identity(command.actor);
 let work=0,mutations=0;const kernel=typeof currentQueryKernel==='function'?currentQueryKernel():null;
 const spans=(rows,c,key)=>rows.filter(p=>integrityKey(p.value,c.references,c.tenantScoped)===key).map(p=>[p.validFrom,p.validTo??Infinity]).sort((a,b)=>a[0]-b[0]);
 const gaps=(from,to,parents)=>{
  if(kernel){const r=kernel.integrityGaps(from,to,parents,1000000-work);work+=r.work;if(r.code<0)throw new TemporalIntegrityError('Cascade work limit');return r.gaps}
  const end=to??Infinity,out=[];let cursor=from;
  for(const [a,b] of parents){if(++work>1000000)throw new TemporalIntegrityError('Cascade work limit');if(b<=cursor)continue;if(a>=end)break;if(a>cursor)out.push([cursor,Math.min(a,end)]);cursor=Math.max(cursor,b);if(cursor>=end)break}
  if(cursor<end)out.push([cursor,end]);return out;
 };
 const machine=typeof currentStateMachine==='function'?currentStateMachine():null;
 if(machine&&kernel){
  let rule,parents,prior,children,child,missing;
  return machine.cascade({rules:rules.length,prepare(i){
   rule=rules[i];parents=s.during({table:rule.parent,from:INTEGRITY_MIN,asOf:revision});prior=s.during({table:rule.parent,from:INTEGRITY_MIN,asOf:previous});children=s.during({table:rule.child,from:INTEGRITY_MIN,asOf:revision});
   if(parents.length+prior.length+children.length>20000)throw new TemporalIntegrityError('Cascade scan limit');return children.length;
  },child(i){
   child=children[i];const key=integrityKey(child.value,rule.fields,rule.tenantScoped);missing=[];if(key===null)return 0;
   work+=parents.length+prior.length;if(work>1000000)throw new TemporalIntegrityError('Cascade work limit');
   missing=gaps(child.validFrom,child.validTo,spans(parents,rule,key));if(!missing.length)return 0;
   if(gaps(child.validFrom,child.validTo,spans(prior,rule,key)).length||explicit.has(JSON.stringify([rule.child,child.key]))||managed.has(rule.child.toLowerCase())||rule.child.toLowerCase()==='inventory'||(policy&&!policy.canWrite(identity,rule.child,child.value)))throw new TemporalIntegrityError('Cascade not authorized or unsupported');
   return missing.length;
  },remove(i){const [from,to]=missing[i];s.replace(revision,rule.child,child.key,from,to===Infinity?null:to,undefined)}});
 }
 for(let pass=0;pass<64;pass++){
  let changed=false;
  for(const c of rules){
   const parents=s.during({table:c.parent,from:INTEGRITY_MIN,asOf:revision}),prior=s.during({table:c.parent,from:INTEGRITY_MIN,asOf:previous}),children=s.during({table:c.child,from:INTEGRITY_MIN,asOf:revision});
   if(parents.length+prior.length+children.length>20000)throw new TemporalIntegrityError('Cascade scan limit');
   for(const child of children){
    const key=integrityKey(child.value,c.fields,c.tenantScoped);if(key===null)continue;
    work+=parents.length+prior.length;if(work>1000000)throw new TemporalIntegrityError('Cascade work limit');
    const missing=gaps(child.validFrom,child.validTo,spans(parents,c,key));if(!missing.length)continue;
    if(gaps(child.validFrom,child.validTo,spans(prior,c,key)).length||explicit.has(JSON.stringify([c.child,child.key]))||managed.has(c.child.toLowerCase())||c.child.toLowerCase()==='inventory'||(policy&&!policy.canWrite(identity,c.child,child.value)))throw new TemporalIntegrityError('Cascade not authorized or unsupported');
    for(const [from,to] of missing){if(++mutations>256)throw new TemporalIntegrityError('Cascade mutation limit');s.replace(revision,c.child,child.key,from,to===Infinity?null:to,undefined);changed=true}
   }
  }
  if(!changed)return;
 }throw new TemporalIntegrityError('Cascade depth limit');
}
function validateTemporalIntegrity(store,revision){
 const rules=store.query({table:INTEGRITY_RELATION,validAt:INTEGRITY_MIN,asOf:revision});let work=0;const kernel=typeof currentQueryKernel==='function'?currentQueryKernel():null;
 if(rules.length>64)throw new TemporalIntegrityError('Constraint count limit exceeded');
 for(const fact of rules){
  const c=normalizeConstraint(fact.value);
  if(c.kind==='unique'){
   const rows=store.during({table:c.table,from:INTEGRITY_MIN,asOf:revision}),groups=new Map();
   if(rows.length>20000)throw new TemporalIntegrityError('Constraint scan limit exceeded');
   if(kernel){const r=kernel.integrity(rows,null,v=>integrityKey(v,c.fields,c.tenantScoped),null,1000000-work);work+=r.work;if(r.code<0)throw new TemporalIntegrityError('Constraint work limit exceeded');if(r.code===1)throw new TemporalIntegrityError('Temporal uniqueness violation: '+fact.key);continue;}
   for(const r of rows){const key=integrityKey(r.value,c.fields,c.tenantScoped);if(key===null)continue;if(!groups.has(key))groups.set(key,[]);groups.get(key).push(r)}
   for(const group of groups.values()){
    group.sort((a,b)=>a.validFrom-b.validFrom||(a.validTo??Infinity)-(b.validTo??Infinity));let end=-Infinity;
    for(const r of group){if(++work>1000000)throw new TemporalIntegrityError('Constraint work limit exceeded');if(r.validFrom<end)throw new TemporalIntegrityError('Temporal uniqueness violation: '+fact.key);end=Math.max(end,r.validTo??Infinity)}
   }continue;
  }
  const parents=store.during({table:c.parent,from:INTEGRITY_MIN,asOf:revision}),children=store.during({table:c.child,from:INTEGRITY_MIN,asOf:revision}),index=new Map();
  if(parents.length+children.length>20000)throw new TemporalIntegrityError('Constraint scan limit exceeded');
  if(kernel){const r=kernel.integrity(parents,children,v=>integrityKey(v,c.references,c.tenantScoped),v=>integrityKey(v,c.fields,c.tenantScoped),1000000-work);work+=r.work;if(r.code<0)throw new TemporalIntegrityError('Constraint work limit exceeded');if(r.code===1)throw new TemporalIntegrityError('Temporal foreign key coverage violation: '+fact.key);continue;}
  for(const p of parents){const key=integrityKey(p.value,c.references,c.tenantScoped);if(key===null)continue;if(!index.has(key))index.set(key,[]);index.get(key).push([p.validFrom,p.validTo??Infinity])}
  for(const spans of index.values())spans.sort((a,b)=>a[0]-b[0]||a[1]-b[1]);
  for(const child of children){
   const key=integrityKey(child.value,c.fields,c.tenantScoped);if(key===null)continue;
   let cursor=child.validFrom;const end=child.validTo??Infinity;
   for(const [a,b] of index.get(key)||[]){if(++work>1000000)throw new TemporalIntegrityError('Constraint work limit exceeded');if(a>cursor)break;if(b>cursor)cursor=b;if(cursor>=end)break}
   if(cursor<end)throw new TemporalIntegrityError('Temporal foreign key coverage violation: '+fact.key);
  }
 }
}
if(typeof module!=='undefined')module.exports={INTEGRITY_RELATION,INTEGRITY_MIN,TemporalIntegrityError,normalizeConstraint,validateTemporalIntegrity,applyTemporalCascades,integrityReserved};
