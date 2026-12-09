/* Deterministic SQLite state machine. Only committed Raft entries invoke apply. */
const SCHEMA=`CREATE TABLE inventory(sku TEXT PRIMARY KEY, label TEXT NOT NULL, quantity INTEGER NOT NULL CHECK(quantity BETWEEN 0 AND 1000000000)); CREATE TABLE applied(request_id INTEGER PRIMARY KEY, log_index INTEGER NOT NULL, command TEXT NOT NULL, outcome TEXT NOT NULL);`;
function validate(c){if(c?.op==='temporal'){temporalChanges(c.changes);return c;}if(!c||!['put','adjust','delete','transfer'].includes(c.op)||typeof c.sku!=='string'||!/^[-A-Za-z0-9_]{1,24}$/.test(c.sku))throw Error('Invalid operation or SKU');if(c.op==='put'&&(typeof c.label!=='string'||!c.label.trim()||c.label.length>60||!Number.isInteger(c.qty)||c.qty<0||c.qty>1000000))throw Error('Invalid label or quantity');if(c.op==='adjust'&&(!Number.isInteger(c.qty)||Math.abs(c.qty)>1000000))throw Error('Invalid adjustment');if(c.op==='transfer'&&(typeof c.to!=='string'||!/^[-A-Za-z0-9_]{1,24}$/.test(c.to)||c.to===c.sku||!Number.isInteger(c.qty)||c.qty<=0||c.qty>1000000))throw Error('Invalid transfer');return c;}


class SQLiteState {
 constructor(db,clock){this.db=db;db.exec(SCHEMA);this.temporal=new TemporalStore(db,clock);this.version=db.all('SELECT sqlite_version() AS version')[0].version;}
 snapshot(){
  const tables=['inventory','applied','temporal_transactions','temporal_versions'];
  return {version:1,tables:Object.fromEntries(tables.map(t=>[t,this.db.all('SELECT * FROM '+t+' ORDER BY 1')]))};
 }
 restoreSnapshot(snapshot,index){
  if(snapshot?.version!==1||!snapshot.tables)throw Error('Invalid database snapshot');
  const columns={inventory:['sku','label','quantity'],applied:['request_id','log_index','command','outcome'],temporal_transactions:['tx','request_id','recorded_at','logical'],temporal_versions:['version_id','relation','entity_key','valid_from','valid_to','tx_from','tx_to','value_json']};
  const d=this.db;d.exec('BEGIN');try{for(const [table,cols] of Object.entries(columns)){
   const rows=snapshot.tables[table];if(!Array.isArray(rows))throw Error('Missing snapshot table '+table);
   for(const row of rows)d.run('INSERT INTO '+table+'('+cols.join(',')+') VALUES('+cols.map(()=>'?').join(',')+')',...cols.map(c=>row[c]??null));
  }if(this.temporal.latest().tx>index||d.all('SELECT COUNT(*) AS n FROM applied WHERE log_index>?',index)[0].n)throw Error('Snapshot ahead of Raft boundary');d.exec('COMMIT')}catch(e){d.exec('ROLLBACK');throw e}
 }
 rows(){return this.db.all('SELECT sku,label,quantity FROM inventory ORDER BY sku');}
 audit(){return this.db.all('SELECT request_id,log_index,command,outcome FROM applied ORDER BY log_index');}
 apply(index,id,text){const d=this.db,c=validate(JSON.parse(text));d.exec('BEGIN');try{const prior=d.all('SELECT outcome FROM applied WHERE request_id=?',id)[0];if(prior){d.exec('COMMIT');return prior.outcome;}const recordedAt=this.temporal.record(index,id,c.ts,c.lc??0);let outcome='applied';const affected=c.op==='temporal'?[]:c.op==='transfer'?[c.sku,c.to]:[c.sku];const snapshot=sku=>d.all('SELECT sku,label,quantity FROM inventory WHERE sku=?',sku)[0];const before=affected.map(snapshot);const row=sku=>d.all('SELECT quantity FROM inventory WHERE sku=?',sku)[0];if(c.op==='temporal')this.temporal.apply(index,recordedAt,c.changes);else if(c.op==='put')d.run('INSERT INTO inventory(sku,label,quantity) VALUES(?,?,?) ON CONFLICT(sku) DO UPDATE SET label=excluded.label, quantity=excluded.quantity',c.sku,c.label,c.qty);else if(c.op==='delete')d.run('DELETE FROM inventory WHERE sku=?',c.sku);else if(c.op==='adjust'){const a=row(c.sku);if(!a||a.quantity+c.qty<0||a.quantity+c.qty>1000000000)outcome='rejected: missing item or quantity out of range';else d.run('UPDATE inventory SET quantity=quantity+? WHERE sku=?',c.qty,c.sku);}else{const a=row(c.sku),b=row(c.to);if(!a||!b||a.quantity<c.qty||b.quantity+c.qty>1000000000)outcome='rejected: invalid transfer';else{d.run('UPDATE inventory SET quantity=quantity-? WHERE sku=?',c.qty,c.sku);d.run('UPDATE inventory SET quantity=quantity+? WHERE sku=?',c.qty,c.to);}}if(outcome==='applied')for(let j=0;j<affected.length;j++){const after=snapshot(affected[j]);if(JSON.stringify(before[j])!==JSON.stringify(after))this.temporal.replace(index,'inventory',affected[j],recordedAt,null,after);}d.run('INSERT INTO applied VALUES(?,?,?,?)',id,index,text,outcome);d.exec('COMMIT');return outcome;}catch(e){d.exec('ROLLBACK');throw e;}}
}
class DatabaseCluster extends Cluster {
 constructor(module,provider,seed=42,clock=()=>Date.now(),options={}){super(module,options.storage||null);this.provider=provider;this.temporalClock=clock;this.reset(options.nodes||3,seed,!!options.resume);}
 reset(n,seed,restore=false){if(this.databases)this.databases.forEach(s=>s.db.close());this.databases=Array.from({length:n},(_,i)=>new SQLiteState(openDatabase(this.provider,i),this.temporalClock));this.dbEvents=[];this.pending=new Map();this.fatal=null;super.reset(n,seed,restore);}
 event(k,a,b=0,c=0,d=0){super.event(k,a,b,c,d);if(k!==10||!d)return;const x=this.nodes[a].x,buf=new Uint8Array(x.memory.buffer,x.payload_ptr(b),512);let end=buf.indexOf(0);if(end<0)end=buf.length;const text=new TextDecoder().decode(buf.subarray(0,end));if(!text)return;try{const outcome=this.databases[a].apply(b,d,text);this.dbEvents.push({time:this.now,node:a,index:b,id:d,text,outcome});}catch(e){this.fatal=`Node ${a+1}: ${e.message}`;throw e;}}
 snapshotHooks(i){return {capture:()=>this.databases[i].snapshot(),install:(app,index)=>{const fresh=new SQLiteState(openDatabase(this.provider,i),this.temporalClock);try{fresh.restoreSnapshot(app,index)}catch(e){fresh.db.close();throw e}this.databases[i].db.close();this.databases[i]=fresh}}}
 beforeRestart(i){this.databases[i].db.close();this.databases[i]=new SQLiteState(openDatabase(this.provider,i),this.temporalClock)}
 leaders(){return this.nodes.filter(n=>n.x.get(0,0)&&n.x.get(1,0)===2).map(n=>n.id);}
 submitTemporal(i,changes,id=0){return this.submitCommand(i,{op:'temporal',changes},id);}
 submitCommand(i,c,id=0){validate(c);c=c.op==='temporal'?{op:'temporal',changes:temporalChanges(c.changes)}:{...c};const latest=this.databases[i]?.temporal.latest();const h=HybridLogicalClock.merge(latest&&latest.recordedAt!==null?{physical:latest.recordedAt,logical:latest.logical}:null,{physical:temporalInstant(this.temporalClock()),logical:0});c.ts=h.physical;c.lc=h.logical;const text=JSON.stringify(c),bytes=new TextEncoder().encode(text);if(bytes.length>=512)throw Error('Command exceeds 511 bytes');if(!this.nodes[i])return 0;if(id<=0)id=this.nextId++;else this.nextId=Math.max(this.nextId,id+1);const x=this.nodes[i].x;new Uint8Array(x.memory.buffer,x.command_ptr(),bytes.length).set(bytes);const result=x.submit_command(id,bytes.length);if(result)this.pending.set(id,{node:i,text});return result;}
 status(id){const receipts=this.databases.map((s,i)=>({i,record:s.db.all('SELECT outcome FROM applied WHERE request_id=?',id)[0]})).filter(x=>x.record);return {applied:receipts.length,outcome:receipts[0]?.record.outcome};}
 equal(){const state=this.databases.map(s=>JSON.stringify([s.rows(),s.audit(),s.temporal.canonical()]));return state.every(x=>x===state[0]);}
 close(){this.nodes.forEach(n=>n.close());this.databases.forEach(s=>s.db.close());}
}
if(typeof module!=='undefined')module.exports={DatabaseCluster,SQLiteState,validate};
