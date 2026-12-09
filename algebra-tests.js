function runAlgebraTests(module,provider){
 const results=[],check=(v,m)=>{if(!v)throw Error(m)},same=(a,b,m)=>check(JSON.stringify(a)===JSON.stringify(b),m||JSON.stringify([a,b])),throws=(fn,m)=>{let ok=false;try{fn()}catch{ok=true}check(ok,m)};
 const fact=(table,key,value,from,to)=>({op:'set',table,key,value,from,to});
 const scan=(table,alias)=>({op:'scan',table,...(alias?{alias}:{})});
 const test=(name,fn)=>{let x;try{x=new DatabaseCluster(module,provider,42,()=>150);x.step(3500);
  const put=changes=>{let id=x.submitTemporal(x.leaders()[0],changes);x.step(3500);check(x.status(id).applied===3,'not committed');return x.databases[0].temporal.latest().tx};
  const query=(plan,options={})=>{const s=x.databases[0].temporal,c=algebraContext(s,options);return new TemporalAlgebra((t,a)=>algebraScan(s,c,t,a),c).execute(plan).rows};
  fn({put,query,x});check(x.equal()&&!x.viol&&!x.fatal,'replica/safety mismatch');results.push({name:'Algebra: '+name,pass:true})
 }catch(e){results.push({name:'Algebra: '+name,pass:false,error:e.message})}finally{x?.close()}};
 const interval={mode:'interval',from:0,to:300};
 const spans=r=>r.map(x=>[x.values,x.validFrom,x.validTo]);
 test('Snapshot selection and projection',({put,query})=>{put([fact('a','1',{id:1,v:7},0,200),fact('a','2',{id:2,v:3},0,200)]);same(query({op:'project',input:{op:'filter',input:scan('a'),where:{op:'gt',field:'v',value:5}},fields:['id']}).map(r=>r.values),[{id:1}])});
 test('Interval equijoin intersects validity and clips to query',({put,query})=>{put([fact('a','1',{id:1,name:'A'},0,200),fact('b','1',{aid:1,price:8},100,250)]);const plan={op:'join',left:scan('a','a'),right:scan('b','b'),on:[{left:'a.id',right:'b.aid'}]};same(spans(query(plan,{mode:'interval',from:120,to:220})),[[{'a.id':1,'a.name':'A','b.aid':1,'b.price':8},120,200]])});
 test('Non-overlapping and NULL join keys do not join',({put,query})=>{put([fact('a','1',{id:1},0,100),fact('b','1',{id:1},100,200),fact('a','n',{id:null},0,200),fact('b','n',{id:null},0,200)]);same(query({op:'join',left:scan('a','a'),right:scan('b','b'),on:[{left:'a.id',right:'b.id'}]},interval),[])});
 test('Union coalesces adjacent identical tuples',({put,query})=>{put([fact('a','1',{v:1},0,100),fact('b','1',{v:1},100,200)]);same(spans(query({op:'union',left:scan('a'),right:scan('b')},interval)),[[{v:1},0,200]])});
 test('Difference subtracts covered intervals',({put,query})=>{put([fact('a','1',{v:1},0,300),fact('b','1',{v:1},100,200)]);same(spans(query({op:'difference',left:scan('a'),right:scan('b')},interval)),[[{v:1},0,100],[{v:1},200,300]])});
 test('Interval aggregation changes at temporal boundaries',({put,query})=>{put([fact('a','1',{dept:'x',v:10},0,200),fact('a','2',{dept:'x',v:5},100,300)]);const p={op:'group',input:scan('a'),by:['dept'],measures:[{fn:'sum',field:'v',as:'total'},{fn:'count',as:'n'}]};same(spans(query(p,interval)),[[{dept:'x',total:10,n:1},0,100],[{dept:'x',total:15,n:2},100,200],[{dept:'x',total:5,n:1},200,300]])});
 test('Snapshot aggregates and empty count',({put,query})=>{put([fact('a','1',{v:10},0,200),fact('a','2',{v:20},0,200)]);const p={op:'group',input:scan('a'),by:[],measures:[{fn:'avg',field:'v',as:'avg'},{fn:'min',field:'v',as:'min'},{fn:'max',field:'v',as:'max'},{fn:'count',as:'n'}]};same(query(p).map(r=>r.values),[{avg:15,min:10,max:20,n:2}]);same(query({...p,input:scan('empty')}).map(r=>r.values),[{avg:null,min:null,max:null,n:0}])});
 test('One knowledge revision propagates through all scans',({put,query})=>{const a=put([fact('a','1',{v:1},0,300)]);put([fact('a','1',{v:2},0,300)]);same(query(scan('a'),{asOf:a}).map(r=>r.values),[{v:1}]);same(query(scan('a')).map(r=>r.values),[{v:2}])});
 test('Graph traversal intersects validity and excludes cycles',({put,query})=>{put([fact('edges','1',{src:'A',dst:'B'},0,200),fact('edges','2',{src:'B',dst:'C'},100,300),fact('edges','3',{src:'C',dst:'A'},0,300)]);const p={op:'traverse',input:scan('edges'),fromField:'src',toField:'dst',start:'A',maxDepth:5};same(spans(query(p,interval)),[[{start:'A',end:'B',depth:1,path:['A','B']},0,200],[{start:'A',end:'C',depth:2,path:['A','B','C']},100,200]])});
 test('Unbounded intervals and coalescing preserve infinity',({put,query})=>{put([fact('a','1',{v:1},0,100),fact('b','1',{v:1},100)]);same(spans(query({op:'union',left:scan('a'),right:scan('b')},{mode:'interval',from:0})),[[{v:1},0,null]])});
 test('Invalid plans and inaccessible fields are rejected',({put,query})=>{put([fact('a','1',{v:1},0,200)]);throws(()=>query({op:'rawSQL',sql:'SELECT * FROM a'}),'raw SQL accepted');throws(()=>query({op:'project',input:scan('a'),fields:['secret']}),'unknown field');throws(()=>query(scan('a'),{mode:'interval',from:100,to:100}),'empty interval')});
 return results;
}
if(typeof module!=='undefined')module.exports=runAlgebraTests;
