function runQueryKernelTests(module,provider){
 const results=[],check=(v,m)=>{if(!v)throw Error(m)},same=(a,b)=>check(JSON.stringify(a)===JSON.stringify(b),JSON.stringify([a,b])),throws=(fn)=>{let ok=false;try{fn()}catch{ok=true}check(ok,'expected rejection')};
 const test=(name,fn)=>{try{fn();results.push({name:'C++ WASM: '+name,pass:true})}catch(e){results.push({name:'C++ WASM: '+name,pass:false,error:e.message})}};
 const row=(values,from=0,to=100)=>({values,from,to}),scan=(table)=>({op:'scan',table}),context={mode:'snapshot',from:0,to:1,revision:1};
 const differential=(data,plan,c=context)=>{
  const e=()=>new TemporalAlgebra(t=>data[t]||[],c);
  const a=e().execute(plan),b=withReferenceQueryKernel(()=>e().execute(plan));same(a,b);
 };
 test('WASM ABI loaded and materialized scalar comparisons run in C++',()=>{
  const k=currentQueryKernel();check(k?.x.qk_abi()===1,'WASM not active');const before=k.calls.filter;
  const data={a:[row({v:1}),row({v:'1'}),row({v:null}),row({v:2}),row({v:true}),row({v:'β'}),row({v:'😀'})]};
  for(const op of ['eq','ne','lt','le','gt','ge','isNull'])for(const value of [1,'β',null,true])differential(data,{op:'filter',input:scan('a'),where:{op,field:'v',value}});
  check(k.calls.filter>before,'filter never called WASM');
 });
 test('WASM field-to-field filter preserves typed comparison and missing-field errors',()=>{
  differential({a:[row({x:1,y:2}),row({x:'a',y:'b'}),row({x:1,y:'1'}),row({x:null,y:null})]},{op:'filter',input:scan('a'),where:{op:'lt',field:'x',other:'y'}});
  throws(()=>new TemporalAlgebra(()=>[row({x:1})],context).execute({op:'filter',input:scan('a'),where:{op:'eq',field:'hidden',value:1}}));
 });
 test('C++ stable sort matches reference NULL, mixed types, multiple fields',()=>{
  const data={a:[row({v:null,id:1}),row({v:'β',id:2}),row({v:3,id:3}),row({v:3,id:4}),row({v:false,id:5}),row({v:'😀',id:6})]},k=currentQueryKernel(),before=k.calls.sort;
  differential(data,{op:'sort',input:scan('a'),by:[{field:'v',direction:'desc',nulls:'first'},{field:'id',direction:'asc'}]});check(k.calls.sort>before,'sort not called');
 });
 test('C++ aggregate matches reference numeric order and temporal groups',()=>{
  const k=currentQueryKernel(),before=k.calls.aggregate,data={a:[row({v:10},0,50),row({v:-3},20,100),row({v:null},30,null),row({v:5},50,null)]};
  const p={op:'group',input:scan('a'),by:[],measures:['sum','avg','min','max'].map(fn=>({fn,field:'v',as:fn}))};
  differential(data,p,{mode:'interval',from:0,to:null,revision:1});check(k.calls.aggregate>before,'aggregate not called');
 });
 test('C++ hash join differential across randomized intervals and duplicate keys',()=>{
  let seed=42;const rand=n=>{seed=(Math.imul(seed,1664525)+1013904223)>>>0;return seed%n},k=currentQueryKernel(),before=k.calls.join;
  for(let z=0;z<20;z++){const mk=(field,n)=>Array.from({length:n},(_,i)=>{const from=rand(50);return row({[field]:rand(5)===0?null:rand(7),[field+'v']:i},from,rand(6)===0?null:from+1+rand(40))});
   differential({a:mk('a',12),b:mk('b',18)},{op:'join',left:scan('a'),right:scan('b'),on:[{left:'a',right:'b'}]},{mode:'interval',from:0,to:100,revision:1});
  }check(k.calls.join>before,'join not called');
 });
 test('WASM join output cap rejects rather than truncating',()=>{
  const e=new TemporalAlgebra(t=>Array.from({length:110},()=>row(t==='a'?{a:1}:{b:1})),context);
  throws(()=>e.execute({op:'join',left:scan('a'),right:scan('b'),on:[{left:'a',right:'b'}]}));
 });
 test('Secured gateway uses WASM after authorization',()=>{
  const x=new DatabaseCluster(module,provider,42,()=>1000);
  try{x.step(3500);const ids=new StaticIdentityProvider();ids.register('admin-token','root');ids.register('alice-token','alice');const g=new SecurityGateway(x,ids);
   g.bootstrap('root','A');g.setIdentity('admin-token','alice',{tenant:'A',roles:['reader'],attrs:{}});g.setPolicy('admin-token','read',{effect:'allow',action:'read',role:'reader',table:'records',columns:['v']});
   x.submitTemporal(x.leaders()[0],[{op:'set',table:'records',key:'A',value:{tenant:'A',v:3,secret:99}},{op:'set',table:'records',key:'B',value:{tenant:'B',v:999}}]);x.step(3500);
   const k=currentQueryKernel(),before=k.calls.aggregate;const p={op:'group',input:scan('records'),by:[],measures:[{fn:'sum',field:'v',as:'s'}]};same(g.query('alice-token',p).rows.map(r=>r.values),[{s:3}]);check(k.calls.aggregate>before,'gateway did not use kernel');
   throws(()=>g.query('alice-token',{op:'filter',input:scan('records'),where:{op:'eq',field:'secret',value:99}}));
  }finally{x.close()}
 });
 return results;
}
if(typeof module!=='undefined')module.exports=runQueryKernelTests;
