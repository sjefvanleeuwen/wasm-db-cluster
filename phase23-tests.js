function runPhase23Tests(module,provider){
 const results=[],check=(v,m)=>{if(!v)throw Error(m)},same=(a,b,m)=>check(JSON.stringify(a)===JSON.stringify(b),m||JSON.stringify([a,b])),throws=(fn,m)=>{let ok=false;try{fn()}catch{ok=true}check(ok,m)};
 const admin='admin-token',alice='alice-token',scan=(table,alias)=>({op:'scan',table,...(alias?{alias}:{})});
 const test=(name,fn)=>{let x;try{
  x=new DatabaseCluster(module,provider,42,()=>1000,{storage:new MemoryRaftStorage()});x.step(3500);
  const ids=new StaticIdentityProvider();ids.register(admin,'root');ids.register(alice,'alice');const g=new SecurityGateway(x,ids);
  g.bootstrap('root','A');g.setIdentity(admin,'alice',{tenant:'A',roles:['reader'],attrs:{}});
  const put=changes=>{let id=x.submitTemporal(x.leaders()[0],changes);x.step(3500);return x.status(id).outcome};
  const query=(p,o={})=>{const s=x.databases[0].temporal,c=algebraContext(s,o);return new TemporalAlgebra((t,a)=>algebraScan(s,c,t,a),c).execute(optimizeTemporalPlan(p)).rows};
  fn({x,g,put,query});x.step(3500);check(x.equal()&&!x.viol&&!x.fatal,'replica mismatch');results.push({name:'Phase 2/3: '+name,pass:true})
 }catch(e){results.push({name:'Phase 2/3: '+name,pass:false,error:e.message})}finally{x?.close()}};
 const fact=(table,key,value,from=0,to)=>({op:'set',table,key,value,from,to});
 const policy=(action,table,columns='*')=>({effect:'allow',action,table,role:'reader',columns});
 test('Secured SQL joins and aggregates see only authorized rows',({g,put})=>{
  put([fact('orders','1',{tenant:'A',id:1,amount:10,secret:999}),fact('orders','2',{tenant:'B',id:2,amount:100,secret:111})]);
  g.setPolicy(admin,'read',policy('read','orders',['id','amount']));
  const r=g.sql(alice,{tables:[{table:'orders',columns:['id','amount']}],sql:'SELECT COUNT(*) AS n,SUM(amount) AS total FROM orders'});
  same(r.rows,[{n:1,total:10}]);throws(()=>g.sql(alice,{tables:[{table:'orders',columns:['id']}],sql:'SELECT secret FROM orders'}),'secret visible');
  throws(()=>g.sql(alice,{tables:[{table:'orders',columns:['id']}],sql:'DELETE FROM orders'}),'write accepted');
 });
 test('Secured export requires explicit export and current history rights',({g,put})=>{
  put([fact('orders','1',{tenant:'A',id:1,secret:999})]);g.setPolicy(admin,'read',policy('read','orders'));
  same(JSON.parse(g.export(alice,scan('orders'))).rows,[]);
  g.setPolicy(admin,'export',policy('export','orders',['id']));same(JSON.parse(g.export(alice,scan('orders'))).rows.map(r=>r.values),[{id:1}]);
  same(JSON.parse(g.export(alice,scan('orders'),{validAt:500})).rows,[]);
 });
 test('Managed SQL rows can be written through secured replicated gateway',({x,g})=>{
  const l=x.leaders()[0],s=x.sql(l);let id=s.execute('CREATE TABLE orders(id INTEGER PRIMARY KEY,tenant TEXT NOT NULL,qty INTEGER CHECK(qty>=0))').requestId;x.step(3500);check(x.status(id).outcome==='applied','schema');
  g.setPolicy(admin,'write',policy('write','orders'));g.setPolicy(admin,'read',policy('read','orders'));
  g.write(alice,[fact('orders','[1]',{id:1,tenant:'A',qty:2})]);
  same(g.query(alice,scan('orders')).rows.map(r=>r.values),[{id:1,qty:2,tenant:'A'}]);
  throws(()=>g.write(alice,[fact('orders','[1]',{id:1,tenant:'A',qty:-1})]),'constraint bypass');
  throws(()=>g.write(alice,[fact('orders','[2]',{id:2,tenant:'B',qty:1})]),'tenant bypass');
 });
 test('Temporal FK requires continuous coverage across adjacent parent versions',({g,put})=>{
  same(put([fact('parents','p',{tenant:'A',id:1},0,100)]),'applied');
  same(put([fact('parents','q',{tenant:'A',id:1},100,200)]),'applied');
  g.setConstraint(admin,'fk',{child:'children',parent:'parents',fields:['pid'],references:['id']});
  same(put([fact('children','c',{tenant:'A',pid:1},0,200)]),'applied');
  same(put([fact('children','d',{tenant:'A',pid:1},0,201)]),'rejected: temporal referential integrity');
 });
 test('Retroactive parent deletion cannot orphan historical valid intervals',({g,put,x})=>{
  put([fact('parents','p',{tenant:'A',id:1},0,300),fact('children','c',{tenant:'A',pid:1},50,250)]);
  g.setConstraint(admin,'fk',{child:'children',parent:'parents',fields:['pid'],references:['id']});
  same(put([{op:'delete',table:'parents',key:'p',from:100,to:150}]),'rejected: temporal referential integrity');
  check(x.databases[0].temporal.query({table:'parents',validAt:125}).length===1,'parent removed');
  same(put([{op:'delete',table:'children',key:'c',from:100,to:150},{op:'delete',table:'parents',key:'p',from:100,to:150}]),'applied');
 });
 test('Tenant scoped FK cannot link a different tenant and NULL is optional',({g,put})=>{
  put([fact('parents','p',{tenant:'B',id:1},0,100)]);
  g.setConstraint(admin,'fk',{child:'children',parent:'parents',fields:['pid'],references:['id']});
  same(put([fact('children','c',{tenant:'A',pid:1},0,100)]),'rejected: temporal referential integrity');
  same(put([fact('children','n',{tenant:'A',pid:null},0,100)]),'applied');
  throws(()=>g.setConstraint(alice,'other',{child:'children',parent:'parents',fields:['pid'],references:['id']}),'non-admin constraint');
 });
 test('Constraint installation is atomic and survives restart',({g,put,x})=>{
  put([fact('children','c',{tenant:'A',pid:1},0,100)]);
  throws(()=>g.setConstraint(admin,'fk',{child:'children',parent:'parents',fields:['pid'],references:['id']}),'invalid initial data accepted');
  put([fact('parents','p',{tenant:'A',id:1},0,100)]);
  g.setConstraint(admin,'fk',{child:'children',parent:'parents',fields:['pid'],references:['id']});x.step(3500);
  for(let i=0;i<3;i++)check(x.compact(i),'compact failed');x.restart(1);x.step(3500);
  same(put([{op:'delete',table:'parents',key:'p',from:0,to:100}]),'rejected: temporal referential integrity');
 });
 test('Left and anti temporal joins preserve uncovered spans',({put,query})=>{
  put([fact('a','1',{id:1},0,300),fact('b','1',{aid:1,v:7},100,200)]);
  const p={op:'leftJoin',left:scan('a','a'),right:scan('b','b'),on:[{left:'a.id',right:'b.aid'}],rightFields:['b.v']},o={mode:'interval',from:0,to:300};
  same(query(p,o).map(r=>[r.values['b.v'],r.validFrom,r.validTo]).sort((a,b)=>a[1]-b[1]),[[null,0,100],[7,100,200],[null,200,300]]);
  same(query({...p,op:'antiJoin'},o).map(r=>[r.validFrom,r.validTo]),[[0,100],[200,300]]);
 });
 test('NULL predicate negation remains unknown',({put,query})=>{
  put([fact('a','1',{v:null}),fact('a','2',{v:2})]);
  same(query({op:'filter',input:scan('a'),where:{op:'not',arg:{op:'eq',field:'v',value:1}}}).map(r=>r.values),[{v:2}]);
 });
 test('Cost-aware join and optimized coalesce preserve results',({put,query})=>{
  put([fact('a','1',{id:1}),fact('b','1',{id:1}),fact('b','2',{id:2})]);
  const p={op:'join',left:scan('a','a'),right:scan('b','b'),on:[{left:'a.id',right:'b.id'}]};
  same(query(p).map(r=>r.values),[{'a.id':1,'b.id':1}]);check(optimizeTemporalPlan({op:'coalesce',input:{op:'coalesce',input:p}}).input.op==='join','optimizer');
 });
 return results;
}
if(typeof module!=='undefined')module.exports=runPhase23Tests;
