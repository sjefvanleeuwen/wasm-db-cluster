function runIncrementTests(module,provider){
 const results=[],check=(v,m)=>{if(!v)throw Error(m)},same=(a,b,m)=>check(JSON.stringify(a)===JSON.stringify(b),m||JSON.stringify([a,b])),throws=(fn,m)=>{let ok=false;try{fn()}catch{ok=true}check(ok,m)};
 const admin='admin-token',alice='alice-token',scan=(table,alias)=>({op:'scan',table,...(alias?{alias}:{})});
 const fact=(table,key,value,from=0,to)=>({op:'set',table,key,value,from,to});
 const test=(name,fn)=>{let x;try{
  x=new DatabaseCluster(module,provider,42,()=>1000,{storage:new MemoryRaftStorage()});x.step(3500);
  const ids=new StaticIdentityProvider();ids.register(admin,'root');ids.register(alice,'alice');const g=new SecurityGateway(x,ids);
  g.bootstrap('root','A');g.setIdentity(admin,'alice',{tenant:'A',roles:['reader'],attrs:{}});
  const put=changes=>{let id=x.submitTemporal(x.leaders()[0],changes);x.step(3500);return x.status(id).outcome};
  const engine=o=>{const s=x.databases[0].temporal,c=algebraContext(s,o);return new TemporalAlgebra((t,a)=>algebraScan(s,c,t,a),c)};
  fn({x,g,put,engine,ids});x.step(3500);check(x.equal()&&!x.viol&&!x.fatal,'replica mismatch');results.push({name:'Phase 2/3 hardening: '+name,pass:true})
 }catch(e){results.push({name:'Phase 2/3 hardening: '+name,pass:false,error:e.message})}finally{x?.close()}};
 const unique={kind:'unique',table:'customers',fields:['email']};
 test('Temporal uniqueness rejects overlap but permits adjacent versions and other tenants',({g,put})=>{
  g.setConstraint(admin,'unique_email',unique);
  same(put([fact('customers','1',{tenant:'A',email:'x'},0,100)]),'applied');
  same(put([fact('customers','2',{tenant:'A',email:'x'},100,200)]),'applied');
  same(put([fact('customers','3',{tenant:'A',email:'x'},99,101)]),'rejected: temporal referential integrity');
  same(put([fact('customers','4',{tenant:'B',email:'x'},99,101)]),'applied');
  same(put([fact('customers','5',{tenant:'A',email:null},0,100),fact('customers','6',{tenant:'A',email:null},0,100)]),'applied');
 });
 test('Composite temporal uniqueness detects retroactive conflict atomically',({g,put,x})=>{
  g.setConstraint(admin,'unique_pair',{kind:'unique',table:'customers',fields:['email','region']});
  same(put([fact('customers','1',{tenant:'A',email:'x',region:'EU'},0,300),fact('customers','2',{tenant:'A',email:'x',region:'US'},0,300)]),'applied');
  same(put([fact('customers','2',{tenant:'A',email:'x',region:'EU'},100,200)]),'rejected: temporal referential integrity');
  same(x.databases[0].temporal.query({table:'customers',key:'2',validAt:150}).map(r=>r.value.region),['US']);
 });
 test('Installing uniqueness over existing duplicates fails atomically',({g,put,x})=>{
  put([fact('customers','1',{tenant:'A',email:'x'},0,100),fact('customers','2',{tenant:'A',email:'x'},50,150)]);
  throws(()=>g.setConstraint(admin,'unique_email',unique),'duplicate accepted');
  check(x.databases[0].temporal.history(INTEGRITY_RELATION,'unique_email').length===0,'failed rule retained');
 });
 test('Audit sink failure prevents secured mutation before submission',({x,g,ids})=>{
  g.setPolicy(admin,'write',{effect:'allow',action:'write',role:'reader',table:'customers',columns:'*'});
  const audit={append(){throw Error('audit unavailable')},list(){return []}},secured=new SecurityGateway(x,ids,{audit});
  const before=x.databases[0].temporal.latest().tx;
  throws(()=>secured.write(alice,[fact('customers','1',{tenant:'A',email:'x'})]),'write succeeded');
  same(x.databases[0].temporal.latest().tx,before);same(x.databases[0].temporal.history('customers'),[]);
 });
 test('Secured write cannot create a case-variant of managed SQL table',({x,g})=>{
  const id=x.sql(x.leaders()[0]).execute('CREATE TABLE customers(id INTEGER PRIMARY KEY,tenant TEXT)').requestId;x.step(3500);same(x.status(id).outcome,'applied');
  g.setPolicy(admin,'write',{effect:'allow',action:'write',role:'reader',table:'*',columns:'*'});
  throws(()=>g.write(alice,[fact('Customers','1',{tenant:'A',id:1})]),'case variant accepted');
 });
 test('Temporal set intersection coalesces overlapping spans',({put,engine})=>{
  put([fact('a','1',{v:1},0,100),fact('b','1',{v:1},25,75),fact('b','2',{v:1},75,125)]);
  const r=engine({mode:'interval',from:0,to:150}).execute({op:'intersect',left:scan('a'),right:scan('b')});
  same(r.rows,[{values:{v:1},validFrom:25,validTo:100}]);
 });
 test('Temporal semi join returns only covered left spans without right multiplicity',({put,engine})=>{
  put([fact('a','1',{id:1},0,300),fact('b','1',{aid:1},100,200),fact('b','2',{aid:1},150,250)]);
  const r=engine({mode:'interval',from:0,to:300}).execute({op:'semiJoin',left:scan('a'),right:scan('b'),on:[{left:'id',right:'aid'}]});
  same(r.rows,[{values:{id:1},validFrom:100,validTo:250}]);
 });
 test('Plan explain records actual scan reuse within one revision',({put,engine})=>{
  put([fact('a','1',{v:1},0,2000)]);const e=engine({}),p={op:'union',left:scan('a'),right:scan('a')};
  const r=e.explain(p);same(r.outputRows,1);same(r.metrics,{scans:1,scanRows:1,cacheHits:1});
  const again=e.explain(p);same(again.metrics,r.metrics);
 });
 return results;
}
if(typeof module!=='undefined')module.exports=runIncrementTests;
