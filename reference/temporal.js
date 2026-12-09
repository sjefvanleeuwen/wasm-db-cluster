if(typeof module!=='undefined')Object.assign(global,require('./state-machine'));
/* Bitemporal relation store. Valid time: UTC ms. System time: Raft log index.
 * All changes are called inside the committed application SQL transaction. */
const TEMPORAL_SCHEMA = `
CREATE TABLE temporal_transactions(tx INTEGER PRIMARY KEY,request_id INTEGER UNIQUE NOT NULL,recorded_at INTEGER NOT NULL,logical INTEGER NOT NULL CHECK(logical>=0));
CREATE INDEX temporal_recorded ON temporal_transactions(recorded_at,tx);
CREATE TABLE temporal_versions(version_id INTEGER PRIMARY KEY,relation TEXT NOT NULL,entity_key TEXT NOT NULL,valid_from INTEGER NOT NULL,valid_to INTEGER,tx_from INTEGER NOT NULL,tx_to INTEGER,value_json TEXT NOT NULL,CHECK(valid_to IS NULL OR valid_from<valid_to),CHECK(tx_to IS NULL OR tx_from<tx_to));
CREATE INDEX temporal_lookup ON temporal_versions(relation,entity_key,tx_from,tx_to,valid_from,valid_to);
CREATE INDEX temporal_current ON temporal_versions(relation,entity_key,valid_from) WHERE tx_to IS NULL;
CREATE INDEX temporal_current_span ON temporal_versions(relation,valid_from,valid_to,entity_key) WHERE tx_to IS NULL;
CREATE INDEX temporal_history_span ON temporal_versions(relation,tx_from,valid_from);
CREATE TABLE temporal_attributes(version_id INTEGER NOT NULL,relation TEXT NOT NULL,field TEXT NOT NULL,kind TEXT NOT NULL,atom,PRIMARY KEY(version_id,field));
CREATE INDEX temporal_attribute_lookup ON temporal_attributes(relation,field,kind,atom,version_id);
CREATE TRIGGER temporal_attributes_insert AFTER INSERT ON temporal_versions BEGIN
 INSERT INTO temporal_attributes SELECT NEW.version_id,NEW.relation,j.key,CASE WHEN j.type IN ('integer','real') THEN 'number' ELSE j.type END,j.atom FROM json_each(NEW.value_json) j WHERE j.type IN ('integer','real','text','true','false','null');
END;
CREATE TRIGGER temporal_attributes_delete AFTER DELETE ON temporal_versions BEGIN DELETE FROM temporal_attributes WHERE version_id=OLD.version_id; END;
`;
function temporalInstant(value){
 const n=typeof value==='string'&&/^\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d(?:\.\d{1,3})?(?:Z|[+-]\d\d:\d\d)$/.test(value)?Date.parse(value):value;
 if(!Number.isSafeInteger(n)||Math.abs(n)>8640000000000000)throw Error('Expected UTC milliseconds or ISO 8601 timestamp with timezone');return n;
}
function temporalRelation(name){if(typeof name!=='string'||!/^[A-Za-z][A-Za-z0-9_]{0,47}$/.test(name))throw Error('Invalid relation name');return name;}
function temporalKey(key){if(typeof key!=='string'||!key.length||key.length>100)throw Error('Invalid entity key');return key;}
function temporalJSON(v,depth=0){
 if(depth>16)throw Error('JSON nesting too deep');
 if(v===null||typeof v==='string'||typeof v==='boolean'||(typeof v==='number'&&Number.isFinite(v)))return v;
 if(Array.isArray(v))return v.map(x=>temporalJSON(x,depth+1));
 if(v&&typeof v==='object'&&(Object.getPrototypeOf(v)===Object.prototype||Object.getPrototypeOf(v)===null))return Object.fromEntries(Object.keys(v).sort().map(k=>[k,temporalJSON(v[k],depth+1)]));
 throw Error('Expected JSON-compatible value');
}
function temporalChanges(changes){
 if(!Array.isArray(changes)||changes.length<1||changes.length>8)throw Error('Expected 1–8 temporal changes');
 const seen=new Set();return changes.map(c=>{
  if(!c||!['set','delete'].includes(c.op))throw Error('Invalid temporal mutation');
  const table=temporalRelation(c.table),key=temporalKey(c.key);
  if(['inventory','sqlschema','securityidentity','securitypolicy','temporalconstraint'].includes(table.toLowerCase()))throw Error('Reserved temporal relation');
  const id=JSON.stringify([table,key]);if(seen.has(id))throw Error('At most one change per entity per transaction');seen.add(id);
  const from=c.from===undefined?undefined:temporalInstant(c.from),to=c.to==null?null:temporalInstant(c.to);
  if(to!==null&&(from===undefined||to<=from))throw Error('Finite end requires an earlier explicit start');
  const result={op:c.op,table,key};if(from!==undefined)result.from=from;if(to!==null)result.to=to;
  if(c.op==='set'){if(!c.value||typeof c.value!=='object'||Array.isArray(c.value))throw Error('Expected JSON object record');result.value=temporalJSON(c.value);}
  return result;
 });
}
function temporalAttribute(a){
 if(!a||typeof a.field!=='string'||!/^[A-Za-z][A-Za-z0-9_]{0,47}$/.test(a.field)||!Object.hasOwn(a,'equals'))throw Error('Invalid attribute selector');
 const v=a.equals;if(v!==null&&!['number','string','boolean'].includes(typeof v)||typeof v==='number'&&!Number.isFinite(v))throw Error('Expected scalar attribute');
 return {field:a.field,equals:v};
}
class TemporalStore {
 constructor(db,clock=()=>Date.now()){this.db=db;this.clock=clock;db.exec(TEMPORAL_SCHEMA);}
 latest(){return this.db.all('SELECT tx, recorded_at AS recordedAt,logical FROM temporal_transactions ORDER BY tx DESC LIMIT 1')[0]||{tx:0,recordedAt:null,logical:0};}
 // Replicated proposed time is clamped monotonically; physical commit time is not claimed.
 record(tx,id,proposed,logical=0){const last=this.latest();if(!Number.isSafeInteger(tx)||tx<=last.tx)throw Error('Non-monotonic transaction index');const t=HybridLogicalClock.merge(last.recordedAt===null?null:{physical:last.recordedAt,logical:last.logical},{physical:temporalInstant(proposed),logical});this.db.run('INSERT INTO temporal_transactions VALUES(?,?,?,?)',tx,id,t.physical,t.logical);return t.physical;}
 insert(table,key,from,to,tx,json){this.db.run('INSERT INTO temporal_versions(relation,entity_key,valid_from,valid_to,tx_from,tx_to,value_json) VALUES(?,?,?,?,?,NULL,?)',table,key,from,to,tx,json);}
 replace(tx,table,key,from,to,value){
  table=temporalRelation(table);key=temporalKey(key);from=temporalInstant(from);to=to==null?null:temporalInstant(to);
  if(to!==null&&to<=from)throw Error('Invalid valid-time interval');
  const machine=typeof currentStateMachine==='function'?currentStateMachine():null;
  if(machine&&(typeof currentQueryKernel!=='function'||currentQueryKernel())){machine.replace(this,tx,table,key,from,to,value===undefined?undefined:JSON.stringify(temporalJSON(value)));return;}
  const d=this.db,old=d.all('SELECT version_id,valid_from,valid_to,value_json,tx_from FROM temporal_versions WHERE relation=? AND entity_key=? AND tx_to IS NULL AND (valid_to IS NULL OR valid_to>?) AND (? IS NULL OR valid_from<?) ORDER BY valid_from',table,key,from,to,to);
  const kernel=typeof currentQueryKernel==='function'?currentQueryKernel():null,flags=kernel?kernel.surgery(old,from,to):old.map(r=>(r.valid_from<from?1:0)|(to!==null&&(r.valid_to===null||r.valid_to>to)?2:0));
  for(let i=0;i<old.length;i++){const r=old[i];if(r.tx_from===tx)d.run('DELETE FROM temporal_versions WHERE version_id=?',r.version_id);else d.run('UPDATE temporal_versions SET tx_to=? WHERE version_id=?',tx,r.version_id);if(flags[i]&1)this.insert(table,key,r.valid_from,from,tx,r.value_json);if(flags[i]&2)this.insert(table,key,to,r.valid_to,tx,r.value_json);}
  if(value!==undefined)this.insert(table,key,from,to,tx,JSON.stringify(temporalJSON(value)));
 }
 apply(tx,recordedAt,changes){const normalized=temporalChanges(changes),machine=typeof currentStateMachine==='function'?currentStateMachine():null;if(machine&&(typeof currentQueryKernel!=='function'||currentQueryKernel()))return machine.batch(this,tx,recordedAt,normalized);for(const c of normalized)this.replace(tx,c.table,c.key,c.from??recordedAt,c.to??null,c.op==='set'?c.value:undefined);}
 resolve(o={}){
  const latest=this.latest();if([o.asOf,o.knownAt,o.knownHlc].filter(v=>v!==undefined).length>1)throw Error('Choose one transaction-time selector');
  let tx=latest.tx;
  if(o.asOf!==undefined){tx=o.asOf;if(!Number.isSafeInteger(tx)||tx<0||tx>latest.tx)throw Error('Requested transaction unavailable on this replica');}
  if(o.knownAt!==undefined)tx=this.db.all('SELECT COALESCE(MAX(tx),0) AS tx FROM temporal_transactions WHERE recorded_at<=?',temporalInstant(o.knownAt))[0].tx;
  if(o.knownHlc!==undefined){const t=HybridLogicalClock.validate(o.knownHlc);tx=this.db.all('SELECT COALESCE(MAX(tx),0) AS tx FROM temporal_transactions WHERE recorded_at<? OR (recorded_at=? AND logical<=?)',t.physical,t.physical,t.logical)[0].tx;}
  return tx;
 }
 decode(r,history=false){return {table:r.relation,key:r.entity_key,value:JSON.parse(r.value_json),validFrom:r.valid_from,validTo:r.valid_to,txFrom:r.tx_from,txTo:history?r.tx_to:null};}
 scanStatement(o,interval=false){
  const table=temporalRelation(o.table),key=o.key===undefined?undefined:temporalKey(o.key),tx=this.resolve(o);
  const current=tx===this.latest().tx;
  let sql='SELECT * FROM temporal_versions WHERE relation=?'+(key===undefined?'':' AND entity_key=?')+(current?' AND tx_to IS NULL':' AND tx_from<=? AND (tx_to IS NULL OR tx_to>?)');
  const params=[table,...(key===undefined?[]:[key]),...(current?[]:[tx,tx])];
  if(o.attribute!==undefined){const a=temporalAttribute(o.attribute),v=a.equals,kind=v===null?'null':typeof v==='string'?'text':typeof v==='number'?'number':v?'true':'false';sql+=' AND version_id IN (SELECT version_id FROM temporal_attributes WHERE relation=? AND field=? AND kind=? AND atom IS ?)';params.push(table,a.field,kind,typeof v==='boolean'?Number(v):v)}
  if(interval){const from=temporalInstant(o.from),to=o.to==null?null:temporalInstant(o.to);if(to!==null&&to<=from)throw Error('Invalid query interval');
   sql+=' AND (valid_to IS NULL OR valid_to>?)';params.push(from);
   if(to!==null){sql+=' AND valid_from<?';params.push(to)}
  }else{const at=temporalInstant(o.validAt??this.clock());sql+=' AND valid_from<=? AND (valid_to IS NULL OR valid_to>?)';params.push(at,at)}
  return {sql:sql+' ORDER BY entity_key,valid_from',params};
 }
 *scanFacts(o,interval=false){
  const {sql,params}=this.scanStatement(o,interval);
  const rows=typeof this.db.iterate==='function'?this.db.iterate(sql,...params):this.db.all(sql,...params);
  for(const row of rows)yield this.decode(row);
 }
 query(o){return [...this.scanFacts(o)]}
 during(o){return [...this.scanFacts(o,true)]}
 explainScan(o,interval=false){const {sql,params}=this.scanStatement(o,interval);return this.db.all('EXPLAIN QUERY PLAN '+sql,...params);}
 history(table,key){table=temporalRelation(table);key=key===undefined?null:temporalKey(key);return this.db.all('SELECT * FROM temporal_versions WHERE relation=? AND (? IS NULL OR entity_key=?) ORDER BY tx_from,entity_key,valid_from,version_id',table,key,key).map(r=>this.decode(r,true));}
 timeline(){return this.db.all('SELECT tx,request_id AS requestId,recorded_at AS recordedAt,logical FROM temporal_transactions ORDER BY tx');}
 relations(){return this.db.all('SELECT DISTINCT relation AS name FROM temporal_versions ORDER BY relation').map(r=>r.name);}
 diff(before,after){if(before.table!==after.table)throw Error('Compare snapshots of the same relation');const a=new Map(this.query(before).map(r=>[r.key,r.value])),b=new Map(this.query(after).map(r=>[r.key,r.value]));return [...new Set([...a.keys(),...b.keys()])].sort().flatMap(key=>{const x=a.get(key),y=b.get(key);return JSON.stringify(x)===JSON.stringify(y)?[]:[{key,kind:!a.has(key)?'added':!b.has(key)?'removed':'changed',before:x??null,after:y??null}];});}
 canonical(){return [this.timeline(),this.db.all('SELECT relation,entity_key,valid_from,valid_to,tx_from,tx_to,value_json FROM temporal_versions ORDER BY relation,entity_key,tx_from,valid_from')];}
}
if(typeof module!=='undefined')module.exports={TemporalStore,temporalChanges,temporalInstant,temporalKey,temporalJSON,temporalAttribute};
