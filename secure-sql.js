/* Read-only SQL over a disposable, already-authorized SQLite dataset.
 * No sensitive columns or raw source database are present in this connection.
 * Explicit relation+column allowlist defines the scratch schema. */
function secureSqlRead(state,store,policy,identity,context,request){
 if(!request||!Array.isArray(request.tables)||!request.tables.length||request.tables.length>12)throw Error('Explicit SQL table list required');
 const stmt=sqlStatement(request.sql);
 if(!['SELECT','WITH'].includes(stmt.verb))throw Error('Read-only SQL required');
 if(stmt.tokens.some(t=>['INSERT','UPDATE','DELETE','REPLACE','CREATE','DROP','ALTER','REINDEX','ANALYZE'].includes(t)))throw Error('Read-only SQL required');
 const params=request.params??[];if(!Array.isArray(params)||params.length>64)throw Error('Invalid SQL parameters');
 const db=openDatabase(state.provider,-1);let count=0;const tables=new Set();
 try{
  for(const spec of request.tables){
   const table=spec.table;if(securityReserved(table)||!Array.isArray(spec.columns)||!spec.columns.length||spec.columns.length>64)throw Error('Invalid SQL scan');
   const name=sqlIdentifier(table);if(tables.has(table.toLowerCase()))throw Error('Duplicate table');tables.add(table.toLowerCase());
   const columns=spec.columns.map(sqlIdentifier);if(new Set(spec.columns.map(s=>s.toLowerCase())).size!==columns.length)throw Error('Duplicate column');
   db.exec('CREATE TABLE '+name+'('+columns.map(c=>c+' BLOB').join(',')+')');
   for(const fact of store.query({table,validAt:context.validAt,asOf:context.revision})){
    const row=policy.read(identity,table,fact.value,context.explicitTime);
    if(!row||!spec.columns.every(k=>Object.hasOwn(row,k)))continue;
    if(++count>10000)throw Error('SQL scan row limit exceeded');
    const values=spec.columns.map(k=>{const v=row[k];if(v!==null&&typeof v==='object'&&!(Object.keys(v).length===1&&typeof v.$blob==='string'))return JSON.stringify(v);return typeof v==='boolean'?Number(v):sqlDecode(v)});
    db.run('INSERT INTO '+name+' VALUES('+columns.map(()=>'?').join(',')+')',...values);
   }
  }
  db.exec('PRAGMA query_only=ON');const rows=db.all(stmt.sql,...params);
  if(rows.length>10000)throw Error('SQL result row limit exceeded');
  return {revision:context.revision,rows};
 }finally{db.close()}
}
if(typeof module!=='undefined')module.exports={secureSqlRead};
