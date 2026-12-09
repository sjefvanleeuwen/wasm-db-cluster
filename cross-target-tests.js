// Compare identical committed commands and plan fixtures against the JS
// reference, browser-compatible WASM modules, and standalone C++/WASI CLI.
// Node is a test driver only; not a dependency of the standalone engine.
const assert=require('node:assert/strict'),fs=require('node:fs'),os=require('node:os'),path=require('node:path'),{spawnSync}=require('node:child_process');
Object.assign(global,require('./runtime'),require('./providers'),require('./temporal'),require('./durability'),require('./clock'),require('./temporal-sql'),require('./security'),require('./algebra'),require('./integrity'),require('./secure-sql'),require('./query-compiler'));
Object.assign(global,require('./database'));
const canonical=v=>Array.isArray(v)?v.map(canonical):v&&typeof v==='object'?Object.fromEntries(Object.keys(v).sort().map(k=>[k,canonical(v[k])])):v;
const rowKey=r=>JSON.stringify(canonical(r));
const ordered=r=>r.map(canonical);
const bag=r=>ordered(r).sort((a,b)=>{let x=rowKey(a),y=rowKey(b);return x<y?-1:x>y?1:0});
async function runFixture(cli,label,{sequential=true}={}){
 const provider=new SQLJsProvider(await require('sql.js')()),db=provider.create(0),state=new SQLiteState(db,()=>150,provider);
 let rev=0,seq=0,checks=0;const clock=new Map();

 function compare(a,b,label){assert.deepEqual(canonical(a),canonical(b),label);checks++;}
 const set=(table,key,value,from=0,to=null)=>({op:'set',table,key,value,from,to});
 const del=(table,key,from=0,to=null)=>({op:'delete',table,key,from,to});
 async function apply(command,expected='applied'){
  const id=++seq,ts=1000+id,raw=JSON.stringify({...command,ts});assert.ok(Buffer.byteLength(raw,'utf8')<=511,'Fixture exceeds replicated command envelope');
  const native=await cli(['apply',id,raw],expected==='applied'?0:2);
  assert.ok(Number.isSafeInteger(native.revision)&&native.revision>rev,'Non-monotonic committed revision');if(sequential)assert.equal(native.revision,id,'Standalone revision');
  rev=native.revision;clock.set(rev,ts);
  const reference=state.apply(rev,id,raw);compare(reference,expected,'reference receipt');compare(native,{revision:rev,outcome:reference},'engine receipt');return rev;
 }
 const scan=(table,alias)=>({op:'scan',table,...(alias?{alias}:{})});
 async function query(p,{revision=rev,from=0,to=100,at,actor,order=false}={}){
  const c=algebraContext(state.temporal,at===undefined?{mode:'interval',from,to,asOf:revision}:{validAt:at,asOf:revision});
  let engine;
  if(actor){const now=state.temporal.latest(),policy=new TemporalPolicyEngine(state.temporal,now.recordedAt,now.tx);engine=securedAlgebra(state.temporal,policy,policy.identity(actor),c);}
  else engine=new TemporalAlgebra((t,a,k,attr)=>algebraScan(state.temporal,c,t,a,undefined,k,attr),c,(t,a,k,attr)=>algebraScanRows(state.temporal,c,t,a,undefined,k,attr));
  const result=engine.execute(p),cmd=(actor?'secure-':'')+(at===undefined?'query':'snapshot');
  const actual=await cli([cmd,...(actor?[actor]:[]),revision,...(at===undefined?[from,to===null?'null':to]:[at]),JSON.stringify(p)]);
  compare({mode:actual.mode,revision:actual.revision,rows:(order?ordered:bag)(actual.rows)},{mode:result.mode,revision:result.revision,rows:(order?ordered:bag)(result.rows)},'query '+JSON.stringify(p));
 }
 try{
  await cli(['init']);
  await apply({op:'temporal',changes:[set('p','a',{id:1,v:10,n:null,txt:'β'}),set('p','b',{id:2,v:20,n:1,txt:'😀'})]});
  await apply({op:'temporal',changes:[set('q','a',{pid:1,x:4},10,90),set('q','b',{pid:2,x:8},25,75)]});
  const initial=await apply({op:'temporal',changes:[set('edge','a',{a:1,b:2}),set('edge','b',{a:2,b:3})]});
  await apply({op:'temporal',changes:[set('p','a',{id:1,v:15,n:null,txt:'β'},25,75)]});
  await query(scan('p'),{revision:initial,at:50});await query(scan('p'),{to:null});
  const f={op:'filter',input:scan('p'),where:{op:'or',args:[{op:'isNull',field:'n'},{op:'ge',field:'v',value:20}]}};
  await query(f);await query({op:'project',input:f,fields:['id',{field:'v',as:'amount'}]});
  await query({op:'sort',input:scan('p'),by:[{field:'txt',direction:'desc'},{field:'v',direction:'asc'}]},{at:50,order:true});
  await query({op:'limit',count:1,input:scan('p')},{order:true});
  await query({...scan('p'),attribute:{field:'id',equals:1}});
  const j={left:scan('p','p'),right:scan('q','q'),on:[{left:'p.id',right:'q.pid'}]};
  for(const op of ['join','leftJoin','antiJoin','semiJoin'])await query({op,...j,rightFields:['q.pid','q.x']});
  for(const op of ['union','intersect','difference'])await query({op,left:scan('p'),right:scan('p')});
  const g={op:'group',input:scan('p'),by:[],measures:[{fn:'count',as:'n'},{fn:'sum',field:'v',as:'sum'},{fn:'avg',field:'v',as:'avg'},{fn:'min',field:'n',as:'min'}]};
  await query(g);await query(g,{at:50});await query({op:'traverse',input:scan('edge'),fromField:'a',toField:'b',start:1});
  await query({op:'joinGraph',inputs:[scan('p','p'),scan('q','q')],edges:j.on});
  for(const [sql,params] of [
   ['SELECT id, v AS amount FROM p WHERE v >= ? AND n IS NOT NULL ORDER BY amount DESC NULLS LAST LIMIT 2',[10]],
   ['SELECT p.id AS id, SUM(q.x) AS total FROM p AS p INNER JOIN q AS q ON p.id=q.pid GROUP BY p.id ORDER BY id',[]],
   ['SELECT DISTINCT id FROM p;',[]],
   ['SELECT COUNT(*) AS n FROM p',[]],
   ['SELECT p.id FROM p AS p JOIN q AS q ON p.id=q.pid JOIN edge AS e ON q.pid=e.a WHERE p.id = ?',[1]]
  ]){
   const expected=compileTemporalSelect(sql,params),actual=await cli(['compile-select',sql,JSON.stringify(params)]);compare(actual,expected,'SELECT compiler AST');
   const context=algebraContext(state.temporal,{mode:'interval',from:0,to:100,asOf:rev});
   const engine=new TemporalAlgebra((t,a,k,attr)=>algebraScan(state.temporal,context,t,a,undefined,k,attr),context);
   const result=engine.execute(expected),native=await cli(['select',rev,0,100,sql,JSON.stringify(params)]);
   compare(bag(native.rows),bag(result.rows),'compiled SELECT result');
  }
  await apply({op:'secBootstrap',subject:'root',tenant:'A'});
  await apply({op:'secIdentity',actor:'root',subject:'alice',value:{tenant:'A',roles:['reader'],attrs:{team:'x'}}});
  for(const action of ['read','history','write'])await apply({op:'secPolicy',actor:'root',key:action,value:{effect:'allow',action,role:'reader',table:'records',columns:'*'}});
  await apply({op:'secPolicy',actor:'root',key:'deny',value:{effect:'deny',action:'read',role:'reader',table:'records',columns:['secret']}});
  const a={tenant:'A',v:1,secret:99},b={tenant:'B',v:2,secret:88};
  const data=await apply({op:'temporal',changes:[set('records','a',a),set('records','b',b)]});
  await query(scan('records'),{actor:'alice',at:50});
  await apply({op:'secWrite',actor:'alice',changes:[set('records','b',a)]},'rejected: authorization denied');
  const write={op:'secWrite',actor:'alice',ik:'request-123',changes:[set('records','a',{...a,v:3})]};
  await apply(write);await apply(write);await apply({...write,changes:[set('records','a',{...a,v:4})]},'rejected: idempotency key conflict');
  await query(scan('records'),{actor:'alice',at:50});await query(scan('records'),{actor:'alice',at:50,revision:data});
  await apply({op:'secPolicy',actor:'root',key:'history',value:null});await query(scan('records'),{actor:'alice',at:50,revision:data});
  await apply({op:'secConstraint',actor:'root',key:'unique',value:{kind:'unique',table:'parents',fields:['id']}});
  await apply({op:'secConstraint',actor:'root',key:'fk',value:{parent:'parents',child:'children',fields:['pid'],references:['id'],onDelete:'cascade'}});
  const old=await apply({op:'temporal',changes:[set('parents','p',{tenant:'A',id:1}),set('children','c',{tenant:'A',pid:1})]});
  await apply({op:'temporal',changes:[set('parents','q',{tenant:'A',id:1})]},'rejected: temporal referential integrity');
  await apply({op:'temporal',changes:[del('parents','p',25,75)]});
  await query(scan('children'));await query(scan('children'),{revision:old});
  const stocked=await apply({op:'put',sku:'A',label:'Alpha',qty:10});
  await apply({op:'put',sku:'B',label:'Beta',qty:5});
  const moved=await apply({op:'transfer',sku:'A',to:'B',qty:4});
  await apply({op:'adjust',sku:'A',qty:-20},'rejected: missing item or quantity out of range');
  await apply({op:'transfer',sku:'A',to:'B',qty:99},'rejected: invalid transfer');
  await apply({op:'adjust',sku:'A',qty:2});await apply({op:'delete',sku:'B'});
  await query(scan('inventory'),{at:clock.get(stocked),revision:stocked});
  await query(scan('inventory'),{at:clock.get(moved),revision:moved});
  await query(scan('inventory'),{at:clock.get(rev)});
  let base=rev;await apply({op:'sqlSchema',base,schema:{name:'items',ddl:'CREATE TABLE items(id INTEGER PRIMARY KEY, qty INTEGER CHECK(qty>=0))'}});
  base=rev;await apply({op:'sqlPatch',base,changes:[set('items','[1]',{id:1,qty:4})]});
  base=rev;await apply({op:'sqlPatch',base,changes:[set('items','[1]',{id:1,qty:-1})]},'rejected: temporal SQL schema or constraint violation');
  const sql=new TemporalSQL({databases:[state]},0);compare(await cli(['sql-query',rev,50,'SELECT id,qty FROM items','[]']),sql.query('SELECT id,qty FROM items',[],{validAt:50,asOf:rev}),'managed SQL');
  console.log('PASS: '+checks+' cross-target command/query assertions against '+label);return checks;
 }finally{db.close();}
}
async function main(){
 const exe=path.resolve(process.argv[2]||'core-dist/raftdb-local');
 const dir=fs.mkdtempSync(path.join(os.tmpdir(),'raftdb-parity-')),file=path.join(dir,'parity.sqlite');
 function cli(args,code=0){const r=spawnSync(exe,[file,...args.map(String)],{encoding:'utf8',timeout:20000,maxBuffer:4*1024*1024});assert.equal(r.status,code,JSON.stringify({args,status:r.status,stdout:r.stdout,stderr:r.stderr,error:r.error?.message}));return JSON.parse(r.stdout);}
 try{await runFixture(cli,(process.env.RAFTDB_REFERENCE_ONLY==='1'?'JavaScript reference':'browser-compatible WASM core')+' and '+exe);}
 finally{fs.rmSync(dir,{recursive:true,force:true});}
}
module.exports={runFixture};
if(require.main===module)main().catch(e=>{console.error(e);process.exitCode=1;});
