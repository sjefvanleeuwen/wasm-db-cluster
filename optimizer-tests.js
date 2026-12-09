function runOptimizerTests(module,provider){
 const results=[],check=(v,m)=>{if(!v)throw Error(m)},same=(a,b,m)=>check(JSON.stringify(a)===JSON.stringify(b),m||JSON.stringify([a,b])),throws=(fn,m)=>{let ok=false;try{fn()}catch{ok=true}check(ok,m)};
 const scan=(table,alias)=>({op:'scan',table,...(alias?{alias}:{})});
 const fact=(table,key,value,from=0,to)=>({op:'set',table,key,value,from,to});
 const test=(name,fn)=>{let x;try{
  x=new DatabaseCluster(module,provider,42,()=>1000);x.step(3500);
  const put=changes=>{let id=x.submitTemporal(x.leaders()[0],changes);x.step(3500);check(x.status(id).outcome==='applied','not committed');return x.databases[0].temporal.latest().tx};
  const engine=(o={})=>{const s=x.databases[0].temporal,c=algebraContext(s,o);return new TemporalAlgebra((t,a,k)=>algebraScan(s,c,t,a,undefined,k),c,(t,a,k)=>algebraScanRows(s,c,t,a,undefined,k))};
  fn({x,put,engine});x.step(3500);check(x.equal()&&!x.viol&&!x.fatal,'replica mismatch');results.push({name:'Optimizer: '+name,pass:true})
 }catch(e){results.push({name:'Optimizer: '+name,pass:false,error:e.message})}finally{x?.close()}};
 const edges=[{left:'a.id',right:'b.aid'},{left:'b.cid',right:'c.id'}],inputs=[scan('a','a'),scan('b','b'),scan('c','c')],graph={op:'joinGraph',inputs,edges};
 test('Adaptive planner chooses selective join first and preserves interval results',({put,engine})=>{
  put([fact('a','1',{id:1},0,300),fact('a','2',{id:1},0,300),fact('b','1',{aid:1,cid:7},50,250),fact('b','2',{aid:1,cid:8},50,250)]);
  put([fact('c','1',{id:7},100,200)]);
  const e=engine({mode:'interval',from:0,to:300}),r=e.execute(graph);
  check(r.rows.length===2&&r.rows.every(v=>v.validFrom===100&&v.validTo===200&&v.values['b.cid']===7),'wrong result');
  const d=e.explain(graph);same(d.joinPlans[0].order,['b','c','a']);same(d.joinPlans[0].steps.map(s=>s.estimatedPairs),[1,2]);
  const legacy={op:'join',left:{op:'join',left:inputs[0],right:inputs[1],on:[edges[0]]},right:inputs[2],on:[edges[1]]};
  const normalize=r=>r.rows.map(v=>JSON.stringify([Object.entries(v.values).sort(),v.validFrom,v.validTo])).sort();
  same(normalize(r),normalize(e.execute(legacy)));
 });
 test('Join graph applies every cycle edge and preserves bag multiplicity',({put,engine})=>{
  put([fact('a','1',{id:1,x:4}),fact('b','1',{aid:1,cid:7}),fact('c','1',{id:7,x:4}),fact('c','2',{id:7,x:9})]);
  const r=engine().execute({...graph,edges:[...edges,{left:'a.x',right:'c.x'}]});same(r.rows.length,1);same(r.rows[0].values['c.x'],4);
 });
 test('Join graph rejects disconnected aliases, duplicate aliases and missing fields',({put,engine})=>{
  put([fact('a','1',{id:1}),fact('b','1',{aid:1,cid:7}),fact('c','1',{id:7})]);
  const e=engine();throws(()=>e.execute({...graph,edges:[edges[0]]}),'disconnected');
  throws(()=>e.execute({...graph,inputs:[inputs[0],inputs[0],inputs[2]]}),'duplicate');
  throws(()=>e.execute({...graph,edges:[{left:'a.secret',right:'b.aid'},edges[1]]}),'missing field');
 });
 test('SELECT compiler chooses join graph for three explicitly aliased relations',({put,engine})=>{
  put([fact('a','1',{id:1}),fact('b','1',{aid:1,cid:7}),fact('c','1',{id:7})]);
  const p=compileTemporalSelect('SELECT a.id AS id FROM a AS a JOIN b AS b ON a.id=b.aid JOIN c AS c ON b.cid=c.id');
  same(p.input.op,'joinGraph');same(engine().execute(p).rows.map(r=>r.values),[{id:1}]);
 });
 test('GROUP BY aggregates, ORDER BY and LIMIT compile to temporal algebra',({put,engine})=>{
  put([fact('sales','1',{dept:'A',amount:3}),fact('sales','2',{dept:'B',amount:5}),fact('sales','3',{dept:'A',amount:8})]);
  const p=compileTemporalSelect('SELECT dept, SUM(amount) AS total, COUNT(*) AS n FROM sales GROUP BY dept ORDER BY total DESC LIMIT 1');
  same(engine().execute(p).rows.map(r=>r.values),[{dept:'A',total:11,n:2}]);
  same(engine().execute(compileTemporalSelect('SELECT COUNT(*) AS n FROM sales')).rows.map(r=>r.values),[{n:3}]);
 });
 test('Distinct and grouping preserve temporal set semantics',({put,engine})=>{
  put([fact('a','1',{name:'X'},0,100),fact('a','2',{name:'X'},100,200),fact('a','3',{name:'Y'},100,200)]);
  const e=engine({mode:'interval',from:0,to:200});
  const expected=[{values:{name:'X'},validFrom:0,validTo:200},{values:{name:'Y'},validFrom:100,validTo:200}];
  same(e.execute(compileTemporalSelect('SELECT DISTINCT name FROM a ORDER BY name')).rows,expected);
  same(e.execute(compileTemporalSelect('SELECT name FROM a GROUP BY name ORDER BY name')).rows,expected);
 });
 test('NULL ordering and stable tie ordering are explicit',({put,engine})=>{
  put([fact('a','1',{v:null,id:1}),fact('a','2',{v:2,id:2}),fact('a','3',{v:2,id:3}),fact('a','4',{v:1,id:4})]);
  same(engine().execute(compileTemporalSelect('SELECT id,v FROM a ORDER BY v DESC NULLS FIRST, id DESC')).rows.map(r=>r.values.id),[1,3,2,4]);
  throws(()=>engine().execute({op:'sort',input:scan('a'),by:[{field:'hidden'}]}),'unknown sort field');
 });
 test('Interval sweep respects touching boundaries, gaps and open ends',({put,engine})=>{
  put([fact('a','1',{v:2},0,100),fact('a','2',{v:5},100,200),fact('a','3',{v:7},250)]);
  const p={op:'group',input:scan('a'),by:[],measures:[{fn:'sum',field:'v',as:'s'},{fn:'count',as:'n'}]};
  same(engine({mode:'interval',from:0}).execute(p).rows,[{values:{s:2,n:1},validFrom:0,validTo:100},{values:{s:5,n:1},validFrom:100,validTo:200},{values:{s:7,n:1},validFrom:250,validTo:null}]);
 });
 test('Sparse interval grouping avoids quadratic full-relation work',()=>{
  const rows=Array.from({length:1200},(_,i)=>({values:{v:1},from:i*2,to:i*2+1}));
  const c={mode:'interval',from:0,to:2400,revision:1},e=new TemporalAlgebra(()=>rows,c);
  const r=e.execute({op:'group',input:scan('a'),by:[],measures:[{fn:'sum',field:'v',as:'total'}]});
  same(r.rows.length,1200);same(r.rows[1199],{values:{total:1},validFrom:2398,validTo:2399});
 });
 test('Compiled aggregates and join planning respect current authorization',({x,put})=>{
  const ids=new StaticIdentityProvider();ids.register('admin-token','root');ids.register('alice-token','alice');const g=new SecurityGateway(x,ids);
  g.bootstrap('root','A');g.setIdentity('admin-token','alice',{tenant:'A',roles:['reader'],attrs:{}});
  g.setPolicy('admin-token','read',{effect:'allow',action:'read',role:'reader',table:'*',columns:['id','aid','cid','amount']});
  put([fact('a','1',{tenant:'A',id:1}),fact('b','1',{tenant:'A',aid:1,cid:7,amount:10}),fact('b','2',{tenant:'B',aid:1,cid:7,amount:999})]);put([fact('c','1',{tenant:'A',id:7})]);
  const p=compileTemporalSelect('SELECT SUM(b.amount) AS total FROM a AS a JOIN b AS b ON a.id=b.aid JOIN c AS c ON b.cid=c.id');
  same(g.query('alice-token',p).rows.map(r=>r.values),[{total:10}]);
  throws(()=>g.query('alice-token',compileTemporalSelect('SELECT SUM(b.tenant) AS total FROM a AS a JOIN b AS b ON a.id=b.aid JOIN c AS c ON b.cid=c.id')),'hidden field aggregate');
  same(g.query('alice-token',p,{validAt:1}).rows.map(r=>r.values),[{total:null}]);
 });
 test('Compiler rejects ungrouped fields and unsupported clauses',()=>{
  for(const s of ['SELECT name,COUNT(*) AS n FROM a','SELECT SUM(*) AS s FROM a','SELECT COUNT(*) FROM a','SELECT * FROM a GROUP BY name','SELECT name FROM a GROUP BY id','SELECT * FROM a ORDER BY name NULLS UNKNOWN','SELECT * FROM a HAVING name = ?'])throws(()=>compileTemporalSelect(s),'accepted '+s);
 });
 return results;
}
if(typeof module!=='undefined')module.exports=runOptimizerTests;
