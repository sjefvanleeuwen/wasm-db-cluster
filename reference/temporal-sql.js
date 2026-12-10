/* Ordinary SQL over a bitemporal snapshot. SQLite executes SQL in an isolated
 * scratch database. Only deterministic row changes, not SQL functions or
 * scratch database files, cross Raft. Schema definitions are temporal too. */
const SQL_SCHEMA_RELATION='SqlSchema',SQL_EPOCH_MIN=-8640000000000000;
function sqlIdentifier(n){if(typeof n!=='string'||!/^[A-Za-z][A-Za-z0-9_]{0,47}$/.test(n))throw Error('Expected simple SQL identifier');return '"'+n+'"'}
function sqlStatement(input){
 if(typeof input!=='string'||!input.trim()||input.length>8192)throw Error('Expected one SQL statement (max 8192 chars)');
 const sql=input.trim();let tokens=[],quote=null,word='',ended=false;
 const flush=()=>{if(word){tokens.push(word.toUpperCase());word=''}};
 for(let i=0;i<sql.length;i++){const c=sql[i],n=sql[i+1];
  if(quote){if(c===quote){if(n===quote&&quote!==']'){i++;continue}quote=null}continue}
  if(ended){if(!/\s/.test(c))throw Error('Multiple SQL statements not supported');continue}
  if(c==='-'&&n==='-'||c==='/'&&n==='*')throw Error('SQL comments not supported in this interface');
  if(c===';' ){flush();ended=true;continue}
  if(c==="'"||c==='"'||c==='['||c.charCodeAt(0)===96){flush();quote=c==='['?']':c;continue}
  if(/[A-Za-z0-9_]/.test(c))word+=c;else flush();
 }
 flush();if(quote)throw Error('Unterminated SQL quote');if(!tokens.length)throw Error('Empty SQL');
 if(tokens.some(t=>['ATTACH','DETACH','PRAGMA','VACUUM','LOAD_EXTENSION','WRITEFILE','READFILE'].includes(t)))throw Error('Unsupported SQL operation');
 return {sql:ended?sql.slice(0,sql.lastIndexOf(';')).trim():sql,tokens,verb:tokens[0]};
}
function sqlCreateName(ddl){
 const s=sqlStatement(ddl),m=/^CREATE\s+TABLE\s+([A-Za-z][A-Za-z0-9_]{0,47})\s*\(/i.exec(s.sql);
 if(!m)throw Error('Use CREATE TABLE name (...) with a primary key');
 const name=m[1].toLowerCase();sqlIdentifier(name);
 if(['inventory','sqlschema','securityidentity','securitypolicy','temporalconstraint'].includes(name)||name.startsWith('sqlite_'))throw Error('Reserved table name');
 if(s.tokens.some(t=>['AUTOINCREMENT','REFERENCES','GENERATED','RANDOM','RANDOMBLOB','CURRENT_TIMESTAMP','CURRENT_DATE','CURRENT_TIME','DATETIME','DATE','TIME','JULIANDAY','STRFTIME','UNIXEPOCH'].includes(t)))throw Error('Unsupported DDL feature or nondeterministic constraint');
 return name;
}
function sqlEncode(v){
 if(v instanceof Uint8Array)return {$blob:bytesBase64(v)};
 if(v===null||typeof v==='string'||typeof v==='boolean')return v;
 if(typeof v==='number'&&Number.isFinite(v)&&(!Number.isInteger(v)||Number.isSafeInteger(v)))return v;
 throw Error('Unsupported SQLite value (unsafe integer or non-finite value)');
}
function sqlDecode(v){if(v&&typeof v==='object'&&typeof v.$blob==='string'&&Object.keys(v).length===1)return base64Bytes(v.$blob);return v}
function sqlTableInfo(db,name){
 const ident=sqlIdentifier(name),cols=db.all('PRAGMA table_xinfo('+ident+')');
 if(!cols.length||cols.some(c=>c.hidden!==0))throw Error('Regular stored columns required');
 for(const c of cols)sqlIdentifier(c.name);
 const pk=cols.filter(c=>c.pk>0).sort((a,b)=>a.pk-b.pk).map(c=>c.name);
 if(!pk.length)throw Error('Explicit primary key required for temporal tables');
 return {name,columns:cols.map(c=>c.name),pk};
}
function sqlRowMap(db,info){
 const rows=db.all('SELECT * FROM '+sqlIdentifier(info.name)),map=new Map();
 for(const row of rows){const value=Object.fromEntries(info.columns.map(k=>[k,sqlEncode(row[k])]));
  const keys=info.pk.map(k=>value[k]);if(keys.some(k=>k===null))throw Error('Temporal primary keys cannot be NULL');
  const key=temporalKey(JSON.stringify(keys));if(map.has(key))throw Error('Duplicate temporal primary key');map.set(key,temporalJSON(value));
 }return map;
}
function sqlContext(store,options={}){
 const validAt=temporalInstant(options.validAt??store.clock()),asOf=store.resolve(options);return {validAt,asOf};
}
function sqlSchemas(store,context){return store.query({table:SQL_SCHEMA_RELATION,...context}).map(r=>({name:r.key,ddl:r.value.ddl}));}
function sqlMaterialize(state,options={}){
 const context=sqlContext(state.temporal,options),db=openDatabase(state.provider,-1),infos=[];
 try{
  db.exec('CREATE TABLE inventory(sku TEXT PRIMARY KEY,label TEXT NOT NULL,quantity INTEGER NOT NULL)');
  for(const row of state.temporal.query({table:'inventory',...context}))db.run('INSERT INTO inventory VALUES(?,?,?)',row.value.sku,row.value.label,row.value.quantity);
  for(const schema of sqlSchemas(state.temporal,context)){
   if(sqlCreateName(schema.ddl)!==schema.name)throw Error('Invalid stored schema');
   db.exec(schema.ddl);const info=sqlTableInfo(db,schema.name);infos.push(info);
   const fields=info.columns.map(sqlIdentifier).join(','),marks=info.columns.map(()=>'?').join(',');
   for(const fact of state.temporal.query({table:schema.name,...context})){
    if(Object.keys(fact.value).length!==info.columns.length||info.columns.some(k=>!Object.prototype.hasOwnProperty.call(fact.value,k)))throw Error('Row does not match temporal schema');
    db.run('INSERT INTO '+sqlIdentifier(schema.name)+'('+fields+') VALUES('+marks+')',...info.columns.map(k=>sqlDecode(fact.value[k])));
   }
   const actual=sqlRowMap(db,info);
   const expected=state.temporal.query({table:schema.name,...context});
   if(actual.size!==expected.length||expected.some(r=>JSON.stringify(actual.get(r.key))!==JSON.stringify(temporalJSON(r.value))))throw Error('Temporal row identity or type mismatch');
  }
  return {db,infos,context};
 }catch(e){db.close();throw e}
}
function validateSqlCommand(c){
 if(!Number.isSafeInteger(c.base)||c.base<0)throw Error('Invalid SQL base revision');
 if(c.op==='sqlSchema'){if(!c.schema||sqlCreateName(c.schema.ddl)!==c.schema.name)throw Error('Invalid temporal schema')}
 else if(c.op==='sqlPatch')temporalChanges(c.changes);else throw Error('Invalid SQL command');
 return c;
}
function applySqlCommand(state,index,recordedAt,previous,c){
 const machine=typeof currentStateMachine==='function'?currentStateMachine():null,kernel=typeof currentQueryKernel==='function'?currentQueryKernel():null;
 if(machine&&kernel){
  const d=state.db,t=state.temporal;let points=[];
  return machine.managedSql(c.base,previous,{savepoint(action){d.exec(['SAVEPOINT temporal_sql','RELEASE temporal_sql','ROLLBACK TO temporal_sql'][action])},
   mutate(){
    if(c.op==='sqlSchema'){
     const name=c.schema.name;if(t.relations().some(r=>r.toLowerCase()===name)||t.history(SQL_SCHEMA_RELATION,name).length)throw Error('Relation already exists');
     t.replace(index,SQL_SCHEMA_RELATION,name,SQL_EPOCH_MIN,null,{ddl:c.schema.ddl});
    }else{
     const schemas=new Set(sqlSchemas(t,{validAt:recordedAt,asOf:index}).map(s=>s.name)),changes=temporalChanges(c.changes);
     if(changes.some(ch=>!schemas.has(ch.table)))throw Error('Unmanaged SQL table');t.apply(index,recordedAt,changes);
    }
   },
   boundaries(){const boundaries=d.all('SELECT valid_from AS t FROM temporal_versions WHERE tx_to IS NULL UNION SELECT valid_to AS t FROM temporal_versions WHERE tx_to IS NULL AND valid_to IS NOT NULL').map(r=>r.t);if(boundaries.length>512)throw Error('Too many validity boundaries for lab validation');points=[...new Set([recordedAt,...boundaries])];return points.length},
   validate(i){const scratch=sqlMaterialize(state,{validAt:points[i],asOf:index});scratch.db.close()}
  });
 }
 if(c.base!==previous)return 'rejected: stale SQL snapshot';
 const d=state.db,t=state.temporal;d.exec('SAVEPOINT temporal_sql');
 try{
  if(c.op==='sqlSchema'){
   const name=c.schema.name;if(t.relations().some(r=>r.toLowerCase()===name)||t.history(SQL_SCHEMA_RELATION,name).length)throw Error('Relation already exists');
   t.replace(index,SQL_SCHEMA_RELATION,name,SQL_EPOCH_MIN,null,{ddl:c.schema.ddl});
  }else{
   const schemas=new Set(sqlSchemas(t,{validAt:recordedAt,asOf:index}).map(s=>s.name));
   const changes=temporalChanges(c.changes);
   if(changes.some(ch=>!schemas.has(ch.table)))throw Error('Unmanaged SQL table');
   t.apply(index,recordedAt,changes);
  }
  // Constraints must hold across every current valid-time boundary, including
  // retroactive interval surgery. No foreign keys in this version.
  const boundaries=d.all('SELECT valid_from AS t FROM temporal_versions WHERE tx_to IS NULL UNION SELECT valid_to AS t FROM temporal_versions WHERE tx_to IS NULL AND valid_to IS NOT NULL').map(r=>r.t);
  if(boundaries.length>512)throw Error('Too many validity boundaries for lab validation');
  for(const at of new Set([recordedAt,...boundaries])){const scratch=sqlMaterialize(state,{validAt:at,asOf:index});scratch.db.close()}
  d.exec('RELEASE temporal_sql');return 'applied';
 }catch(e){d.exec('ROLLBACK TO temporal_sql');d.exec('RELEASE temporal_sql');return 'rejected: temporal SQL schema or constraint violation'}
}
class TemporalSQL {
 constructor(cluster,nodeId){this.cluster=cluster;this.nodeId=nodeId}
 state(){const s=this.cluster.databases[this.nodeId];if(!s)throw Error('Unknown replica');return s}
 query(sql,params=[],options={}){
  const stmt=sqlStatement(sql);if(!['SELECT','WITH'].includes(stmt.verb))throw Error('Read interface accepts SELECT or WITH only');
  const scratch=sqlMaterialize(this.state(),options);try{scratch.db.exec('PRAGMA query_only=ON');return scratch.db.all(stmt.sql,...params)}finally{scratch.db.close()}
 }
 execute(sql,params=[],options={}){
  const stmt=sqlStatement(sql),x=this.cluster,i=this.nodeId,state=this.state(),t=state.temporal;
  if(['SELECT','WITH'].includes(stmt.verb))return {rows:this.query(stmt.sql,params,options)};
  if(!x.get(i,0)||x.get(i,1)!==2)throw Error('SQL writes require the leader');
  if(x.get(i,4)!==x.get(i,5)||x.get(i,5)!==x.get(i,6))throw Error('Wait for pending writes before planning SQL');
  if(options.asOf!==undefined||options.knownAt!==undefined||options.knownHlc!==undefined||options.validAt!==undefined)throw Error('Write using validFrom/validTo, not a historical knowledge selector');
  const latest=t.latest(),base=latest.tx,at=temporalInstant(options.validFrom??Math.max(temporalInstant(t.clock()),latest.recordedAt??-Infinity)),to=options.validTo==null?null:temporalInstant(options.validTo);
  if(to!==null&&to<=at)throw Error('Invalid effective interval');
  const scratch=sqlMaterialize(state,{validAt:at,asOf:base});
  try{
   if(stmt.verb==='CREATE'){
    if(params.length||options.validFrom!==undefined||options.validTo!==undefined)throw Error('Schema creation has transaction time only');
    const name=sqlCreateName(stmt.sql);
    if(t.relations().some(r=>r.toLowerCase()===name)||t.history(SQL_SCHEMA_RELATION,name).length)throw Error('Relation already exists');
    scratch.db.exec(stmt.sql);sqlTableInfo(scratch.db,name);
    const id=x.submitCommand(i,{op:'sqlSchema',base,schema:{name,ddl:stmt.sql}});if(!id)throw Error('Raft rejected schema command');return {requestId:id};
   }
   if(!['INSERT','UPDATE','DELETE','REPLACE'].includes(stmt.verb))throw Error('Use CREATE TABLE, SELECT, INSERT, UPDATE, DELETE or REPLACE');
   const infos=[sqlTableInfo(scratch.db,'inventory'),...scratch.infos];
   const before=infos.map(info=>sqlRowMap(scratch.db,info));
   scratch.db.run(stmt.sql,...params);
   const changes=[];
   for(let j=0;j<infos.length;j++){
    const info=infos[j],a=before[j],b=sqlRowMap(scratch.db,info);
    for(const key of new Set([...a.keys(),...b.keys()])){
     if(JSON.stringify(a.get(key))===JSON.stringify(b.get(key)))continue;
     if(info.name==='inventory')throw Error('Use the inventory API for legacy inventory mutations');
     changes.push({op:b.has(key)?'set':'delete',table:info.name,key,from:at,...(to===null?{}:{to}),...(b.has(key)?{value:b.get(key)}:{})});
    }
   }
   if(!changes.length)return {requestId:0,changed:0};
   const id=x.submitCommand(i,{op:'sqlPatch',base,changes:temporalChanges(changes)});if(!id)throw Error('Raft rejected SQL command');return {requestId:id,changed:changes.length};
  }finally{scratch.db.close()}
 }
}
if(typeof module!=='undefined')module.exports={TemporalSQL,validateSqlCommand,applySqlCommand,sqlSchemas,SQL_SCHEMA_RELATION,sqlStatement,sqlIdentifier,sqlDecode};
