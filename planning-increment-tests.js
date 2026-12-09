function runPlanningIncrementTests(module,provider){
 const results=[],check=(v,m)=>{if(!v)throw Error(m)},same=(a,b,m)=>check(JSON.stringify(a)===JSON.stringify(b),m||JSON.stringify([a,b])),throws=(fn,m)=>{let ok=false;try{fn()}catch{ok=true}check(ok,m)};
 const scan=(table,alias)=>({op:'scan',table,...(alias?{alias}:{})});
 const fact=(table,key,value,from=0,to)=>({op:'set',table,key,value,from,to});
 const test=(name,fn)=>{let x;try{
  x=new DatabaseCluster(module,provider,42,()=>1000);x.step(3500);
  const put=changes=>{let id=x.submitTemporal(x.leaders()[0],changes);x.step(3500);check(x.status(id).outcome==='applied','not committed');return x.databases[0].temporal.latest().tx};
  const engine=(o={},iterator)=>{const s=x.databases[0].temporal,c=algebraContext(s,o);return new TemporalAlgebra((t,a,k)=>algebraScan(s,c,t,a,undefined,k),c,iterator||((t,a,k)=>algebraScanRows(s,c,t,a,undefined,k)))};
  fn({x,put,engine});x.step(3500);check(x.equal()&&!x.viol&&!x.fatal,'replica mismatch');results.push({name:'Planning: '+name,pass:true})
 }catch(e){results.push({name:'Planning: '+name,pass:false,error:e.message})}finally{x?.close()}};
 test('Current and historical scans use different predicates without leaking later corrections',({x,put})=>{
  const first=put([fact('a','1',{v:1},0)]);put([fact('a','1',{v:2},0)]);const s=x.databases[0].temporal;
  check(s.scanStatement({table:'a'}).sql.includes('tx_to IS NULL')&&!s.scanStatement({table:'a'}).sql.includes('tx_from<=?'),'current scan');
  check(s.scanStatement({table:'a',asOf:first}).sql.includes('tx_from<=?'),'historical scan');
  same(s.query({table:'a',asOf:first}).map(r=>r.value),[{v:1}]);same(s.query({table:'a'}).map(r=>r.value),[{v:2}]);
 });
 test('Streaming join limits the probe and closes the cursor',({x,put,engine})=>{
  put([fact('a','1',{id:1}),fact('a','2',{id:1}),fact('a','3',{id:1}),fact('b','1',{aid:1,v:7})]);
  const s=x.databases[0].temporal,c=algebraContext(s,{mode:'interval',from:0,to:10});let yielded=0,closed=false;
  const e=engine({mode:'interval',from:0,to:10},function*(t,a,k){try{for(const r of algebraScanRows(s,c,t,a,undefined,k)){yielded++;yield r}}finally{closed=true}});
  const r=e.execute({op:'limit',count:1,input:{op:'join',left:scan('a','a'),right:scan('b','b'),on:[{left:'a.id',right:'b.aid'}]}});
  same(r.rows,[{values:{'a.id':1,'b.aid':1,'b.v':7},validFrom:0,validTo:10}]);same(yielded,1);check(closed,'cursor not closed');
  same(e.execute({op:'limit',count:0,input:scan('a')}).rows,[]);same(yielded,1,'zero limit read data');
 });
 test('SQL SELECT compiler emits temporal join and parameterized filters',({put,engine})=>{
  put([fact('a','1',{id:1,name:'Alpha'},0,200),fact('b','1',{aid:1,amount:7},100,300),fact('b','2',{aid:1,amount:2},0,300)]);
  const p=compileTemporalSelect('SELECT a.name AS name, b.amount FROM a AS a JOIN b AS b ON a.id = b.aid WHERE b.amount >= ? LIMIT 2',[5]);
  same(engine({mode:'interval',from:0,to:300}).execute(p).rows,[{values:{name:'Alpha','b.amount':7},validFrom:100,validTo:200}]);
 });
 test('Compiler rejects arbitrary SQL, unbound input and unsupported clauses',()=>{
  for(const q of ['DELETE FROM a','SELECT * FROM a; DELETE FROM a','SELECT * FROM a WHERE x = 1','SELECT * FROM a UNION SELECT * FROM b','SELECT * FROM a --comment','SELECT * FROM a WHERE x = ?','SELECT * FROM a HAVING x = ?'])throws(()=>compileTemporalSelect(q),'accepted '+q);
  throws(()=>compileTemporalSelect('SELECT * FROM a',[1]),'extra parameter');
 });
 test('Compiled query uses the same security boundary and historical permissions',({x,put})=>{
  const ids=new StaticIdentityProvider();ids.register('admin-token','root');ids.register('alice-token','alice');const g=new SecurityGateway(x,ids);
  g.bootstrap('root','A');g.setIdentity('admin-token','alice',{tenant:'A',roles:['reader'],attrs:{}});
  g.setPolicy('admin-token','read',{effect:'allow',action:'read',role:'reader',table:'records',columns:['name']});
  put([fact('records','A',{tenant:'A',name:'Alpha',secret:9}),fact('records','B',{tenant:'B',name:'Beta',secret:7})]);
  same(g.query('alice-token',compileTemporalSelect('SELECT name FROM records LIMIT 1')).rows.map(r=>r.values),[{name:'Alpha'}]);
  throws(()=>g.query('alice-token',compileTemporalSelect('SELECT secret FROM records')),'secret exposed');
  same(g.query('alice-token',compileTemporalSelect('SELECT name FROM records'),{validAt:1}).rows,[]);
 });
 return results;
}
if(typeof module!=='undefined')module.exports=runPlanningIncrementTests;
