/* DatabaseProvider: {name, create(nodeId): DatabaseConnection}
 * DatabaseConnection: exec(sql), run(sql,...params), all(sql,...params),
 * export(): Uint8Array, close(). Synchronous after asynchronous engine bootstrap.
 * Each create() returns a fresh independent logical database. No Raft dependency. */
class SQLJsProvider {
 constructor(SQL){if(typeof SQL?.Database!=='function')throw Error('SQL.js not initialized');this.SQL=SQL;this.name='SQL.js WASM';}
 create(nodeId){const d=new this.SQL.Database();return {
  exec(sql){d.run(sql);},run(sql,...params){d.run(sql,params);},
  all(sql,...params){const stmt=d.prepare(sql);try{if(params.length)stmt.bind(params);const rows=[];while(stmt.step())rows.push(stmt.getAsObject());return rows;}finally{stmt.free();}},
  *iterate(sql,...params){const stmt=d.prepare(sql);try{if(params.length)stmt.bind(params);while(stmt.step())yield stmt.getAsObject();}finally{stmt.free();}},
  export(){return d.export().slice();},close(){d.close();}
 };}
}
class OfficialSQLiteProvider {
 constructor(sqlite3){if(!sqlite3?.oo1?.DB)throw Error('Official SQLite not initialized');this.sqlite3=sqlite3;this.name='Official SQLite WASM';}
 create(nodeId){const sqlite3=this.sqlite3,d=new sqlite3.oo1.DB(':memory:','c');return {
  exec(sql){d.exec(sql);},run(sql,...params){d.exec({sql,bind:params});},
  all(sql,...params){return d.exec({sql,bind:params,rowMode:'object',returnValue:'resultRows'});},
  export(){return sqlite3.capi.sqlite3_js_db_export(d.pointer).slice();},close(){d.close();}
 };}
}
function openDatabase(provider,nodeId){if(typeof provider?.create!=='function')throw Error('Expected DatabaseProvider.create(nodeId)');const db=provider.create(nodeId);for(const method of ['exec','run','all','export','close'])if(typeof db?.[method]!=='function'){db?.close?.();throw Error('Database provider missing '+method);}return db;}
if(typeof module!=='undefined')module.exports={SQLJsProvider,OfficialSQLiteProvider,openDatabase};
