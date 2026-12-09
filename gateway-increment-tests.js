function runGatewayIncrementTests(module,provider){
 const results=[],check=(v,m)=>{if(!v)throw Error(m)},same=(a,b,m)=>check(JSON.stringify(a)===JSON.stringify(b),m||JSON.stringify([a,b])),throws=(fn,m)=>{let ok=false;try{fn()}catch{ok=true}check(ok,m)};
 const admin='admin-token',alice='alice-token',scan=(table,key)=>({op:'scan',table,...(key===undefined?{}:{key})});
 const fact=(table,key,value,from=0,to)=>({op:'set',table,key,value,from,to});
 const test=(name,fn)=>{let x;try{
  x=new DatabaseCluster(module,provider,42,()=>1000,{storage:new MemoryRaftStorage()});x.step(3500);
  const ids=new StaticIdentityProvider();ids.register(admin,'root');ids.register(alice,'alice');const g=new SecurityGateway(x,ids);
  g.bootstrap('root','A');g.setIdentity(admin,'alice',{tenant:'A',roles:['reader'],attrs:{}});
  g.setPolicy(admin,'write',{effect:'allow',action:'write',role:'reader',table:'records',columns:'*'});
  g.setPolicy(admin,'read',{effect:'allow',action:'read',role:'reader',table:'records',columns:['name']});
  const put=changes=>{let id=x.submitTemporal(x.leaders()[0],changes);x.step(3500);return x.status(id).outcome};
  fn({x,g,put});x.step(3500);check(x.equal()&&!x.viol&&!x.fatal,'replica mismatch');results.push({name:'Native gateway/algebra: '+name,pass:true})
 }catch(e){results.push({name:'Native gateway/algebra: '+name,pass:false,error:e.message})}finally{x?.close()}};
 test('Same client key retains original receipt without duplicate fact versions',({x,g})=>{
  const c=[fact('records','A',{tenant:'A',name:'Alpha'})],key='request-123';
  g.write(alice,c,key);x.step(3500);const r=x.databases[0].clientReceipt('alice',key);
  g.write(alice,c,key);x.step(3500);same(x.databases[0].clientReceipt('alice',key),r);
  same(x.databases[0].temporal.history('records','A').length,1);
  throws(()=>g.write(alice,[fact('records','A',{tenant:'A',name:'Changed'})],key),'conflict accepted');
  same(x.databases[0].clientReceipt('alice',key),r);
 });
 test('Client receipts survive compaction and restart',({x,g})=>{
  const c=[fact('records','A',{tenant:'A',name:'Alpha'})],key='request-456';
  g.write(alice,c,key);x.step(3500);const r=x.databases[0].clientReceipt('alice',key);
  for(let i=0;i<3;i++)check(x.compact(i),'compaction failed');x.restart(1);x.step(3500);
  same(x.databases[1].clientReceipt('alice',key),r);g.write(alice,c,key);x.step(3500);
  same(x.databases[1].temporal.history('records','A').length,1);
 });
 test('Revoked identity cannot replay old request receipt',({x,g})=>{
  const c=[fact('records','A',{tenant:'A',name:'Alpha'})],key='request-789';
  g.write(alice,c,key);g.setIdentity(admin,'alice',null);
  throws(()=>g.write(alice,c,key),'revoked identity replayed');x.step(3500);same(x.databases[0].temporal.history('records','A').length,1);
 });
 test('Indexed scan seeks entity key at historical revision',({x,put})=>{
  put([fact('records','A',{tenant:'A',name:'Alpha'}),fact('records','B',{tenant:'B',name:'Beta'})]);
  const s=x.databases[0].temporal;
  const r=s.explainScan({table:'records',key:'A',validAt:1000});
  check(r.some(row=>/entity_key=\?/i.test(row.detail)),'indexed key seek not selected');
  same(s.query({table:'records',key:'A'}).map(r=>r.key),['A']);
  same(s.during({table:'records',key:'B',from:0,to:10}).map(r=>r.key),['B']);
 });
 test('Streaming limit closes cursor early and preserves snapshot',({x,put})=>{
  put([fact('records','A',{tenant:'A',name:'Alpha'}),fact('records','B',{tenant:'A',name:'Beta'}),fact('records','C',{tenant:'A',name:'Gamma'})]);
  const s=x.databases[0].temporal,c=algebraContext(s,{});let yielded=0,closed=false;
  const engine=new TemporalAlgebra((t,a,k)=>algebraScan(s,c,t,a,undefined,k),c,function*(t,a,k){try{for(const r of algebraScanRows(s,c,t,a,undefined,k)){yielded++;yield r}}finally{closed=true}});
  const r=engine.execute({op:'limit',count:1,input:{op:'project',fields:['name'],input:scan('records')}});
  same(r.rows.map(r=>r.values),[{name:'Alpha'}]);same(yielded,1);check(closed,'cursor not closed');
  same(engine.execute(scan('records','B')).rows.map(r=>r.values.name),['Beta']);
  put([fact('records','D',{tenant:'A',name:'Delta'})]);
  same(engine.execute(scan('records')).rows.length,3,'revision not pinned');
 });
 test('Secured indexed and streaming paths cannot expose another tenant or hidden columns',({g,put})=>{
  put([fact('records','A',{tenant:'B',name:'Beta',secret:9}),fact('records','B',{tenant:'A',name:'Alpha',secret:7})]);
  same(g.query(alice,scan('records','A')).rows,[]);
  same(g.query(alice,{op:'limit',count:1,input:scan('records')}).rows.map(r=>r.values),[{name:'Alpha'}]);
  throws(()=>g.query(alice,{op:'limit',count:1,input:{op:'project',fields:['secret'],input:scan('records')}}),'hidden field leaked');
 });
 return results;
}
if(typeof module!=='undefined')module.exports=runGatewayIncrementTests;
