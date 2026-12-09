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
 return {child,parent,fields,references,tenantScoped:c.tenantScoped!==false};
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
function validateTemporalIntegrity(store,revision){
 const rules=store.query({table:INTEGRITY_RELATION,validAt:INTEGRITY_MIN,asOf:revision});let work=0;
 if(rules.length>64)throw new TemporalIntegrityError('Constraint count limit exceeded');
 for(const fact of rules){
  const c=normalizeConstraint(fact.value);
  if(c.kind==='unique'){
   const rows=store.during({table:c.table,from:INTEGRITY_MIN,asOf:revision}),groups=new Map();
   if(rows.length>20000)throw new TemporalIntegrityError('Constraint scan limit exceeded');
   for(const r of rows){const key=integrityKey(r.value,c.fields,c.tenantScoped);if(key===null)continue;if(!groups.has(key))groups.set(key,[]);groups.get(key).push(r)}
   for(const group of groups.values()){
    group.sort((a,b)=>a.validFrom-b.validFrom||(a.validTo??Infinity)-(b.validTo??Infinity));let end=-Infinity;
    for(const r of group){if(++work>1000000)throw new TemporalIntegrityError('Constraint work limit exceeded');if(r.validFrom<end)throw new TemporalIntegrityError('Temporal uniqueness violation: '+fact.key);end=Math.max(end,r.validTo??Infinity)}
   }continue;
  }
  const parents=store.during({table:c.parent,from:INTEGRITY_MIN,asOf:revision}),children=store.during({table:c.child,from:INTEGRITY_MIN,asOf:revision}),index=new Map();
  if(parents.length+children.length>20000)throw new TemporalIntegrityError('Constraint scan limit exceeded');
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
if(typeof module!=='undefined')module.exports={INTEGRITY_RELATION,INTEGRITY_MIN,TemporalIntegrityError,normalizeConstraint,validateTemporalIntegrity,integrityReserved};
