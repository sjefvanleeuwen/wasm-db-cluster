function runSpillTests(module,provider){
 const results=[],check=(v,m)=>{if(!v)throw Error(m)},same=(a,b,m)=>check(JSON.stringify(a)===JSON.stringify(b),m||JSON.stringify([a,b])),throws=(fn,m)=>{let ok=false;try{fn()}catch{ok=true}check(ok,m)};
 const scan=(table,alias)=>({op:'scan',table,...(alias?{alias}:{})});
 const sort=input=>({op:'sort',input,by:[{field:'v',direction:'desc'}]});
 const limit=(input,count)=>({op:'limit',input,count});
 const fact=(table,key,value,from=0,to)=>({op:'set',table,key,value,from,to});
 const test=(name,fn)=>{try{fn();results.push({name:'Spill: '+name,pass:true})}catch(e){results.push({name:'Spill: '+name,pass:false,error:e.message})}};
 const memoryFactory=(stats,inspect=()=>{})=>()=>{const data=new Map();stats.open++;return {
  append(bucket,r){inspect(r);if(!data.has(bucket))data.set(bucket,[]);data.get(bucket).push(JSON.parse(JSON.stringify(r)))},
  *read(bucket){yield* data.get(bucket)||[]},close(){stats.closed++;data.clear()}
 }};
 const context={mode:'interval',from:0,to:100,revision:1};
 const row=(values,from=0,to=100)=>({values,from,to});
 const make=(data,stats,options={},inspect)=>new TemporalAlgebra(t=>data[t]||[],context,t=>(data[t]||[]).values(),{spillFactory:memoryFactory(stats,inspect),spillOptions:{runRows:3,partitions:4,...options}});
 test('External sort matches in-memory sort with stable ties and NULL placement',()=>{
  const data={a:[row({v:2,id:1}),row({v:null,id:2}),row({v:5,id:3}),row({v:2,id:4}),row({v:7,id:5}),row({v:null,id:6}),row({v:1,id:7})]},stats={open:0,closed:0};
  const e=make(data,stats),p=sort(scan('a')),plain=new TemporalAlgebra(t=>data[t],context);
  same(e.execute(p),plain.execute(p));same(stats,{open:1,closed:1});
  const d=e.explain(limit(p,2));same(d.spill[0].peakBufferRows,3);same(d.spill[0].runs,3);same(d.spill[0].outputRows,2);same(stats.open,stats.closed);
 });
 test('External sort handles input above materialized result cap with LIMIT',()=>{
  const data={a:Array.from({length:11000},(_,i)=>row({v:i}))},stats={open:0,closed:0},e=make(data,stats,{runRows:128});
  const r=e.execute(limit(sort(scan('a')),3));same(r.rows.map(x=>x.values.v),[10999,10998,10997]);same(stats.open,stats.closed);
 });
 test('Partitioned temporal join matches reference and handles skew in bounded blocks',()=>{
  const data={a:[row({'a.id':1},0,50),row({'a.id':2},50,100),row({'a.id':null})],b:Array.from({length:8},(_,i)=>row({'b.id':1,'b.v':i},i*5,60))},stats={open:0,closed:0};
  const p={op:'join',left:scan('a','a'),right:scan('b','b'),on:[{left:'a.id',right:'b.id'}]},e=make(data,stats),plain=new TemporalAlgebra(t=>data[t],context);
  const normalize=r=>r.rows.map(x=>JSON.stringify([Object.entries(x.values).sort(),x.validFrom,x.validTo])).sort();
  same(normalize(e.execute(p)),normalize(plain.execute(p)));
  const d=e.explain(p);same(d.spill[0].peakBuildRows,3);check(d.spill[0].probePasses>=3,'skew not chunked');same(stats.open,stats.closed);
 });
 test('Spill workspace closes on limit, invalid field and quota error',()=>{
  const data={a:[row({v:1}),row({v:2}),row({v:3}),row({v:4})]},stats={open:0,closed:0},e=make(data,stats,{maxRows:3});
  throws(()=>e.execute(sort(scan('a'))),'input limit');same(stats.open,stats.closed);
  const f=make(data,stats);throws(()=>f.execute({op:'sort',input:scan('a'),by:[{field:'secret'}]}),'hidden field');same(stats.open,stats.closed);
  same(f.execute(limit(sort(scan('a')),1)).rows.map(r=>r.values.v),[4]);same(stats.open,stats.closed);
 });
 test('Nested spill operators close every workspace and preserve joined order',()=>{
  const data={a:[row({'a.id':1}),row({'a.id':2})],b:[row({'b.id':1,'b.v':5}),row({'b.id':2,'b.v':10})]},stats={open:0,closed:0},e=make(data,stats);
  const join={op:'join',left:scan('a','a'),right:scan('b','b'),on:[{left:'a.id',right:'b.id'}]};
  const p=limit({op:'sort',input:join,by:[{field:'b.v',direction:'desc'}]},1);
  same(e.execute(p).rows.map(r=>r.values['b.v']),[10]);same(stats,{open:2,closed:2});
 });
 test('Secured spill consumes only authorized columns and tenant records',()=>{
  const x=new DatabaseCluster(module,provider,42,()=>1000);
  try{
   x.step(3500);const ids=new StaticIdentityProvider();ids.register('admin-token','root');ids.register('alice-token','alice');const g=new SecurityGateway(x,ids);
   g.bootstrap('root','A');g.setIdentity('admin-token','alice',{tenant:'A',roles:['reader'],attrs:{}});g.setPolicy('admin-token','read',{effect:'allow',action:'read',role:'reader',table:'records',columns:['v']});
   x.submitTemporal(x.leaders()[0],[fact('records','A',{tenant:'A',v:3,secret:'PRIVATE'}),fact('records','B',{tenant:'B',v:999,secret:'PRIVATE'}),fact('records','C',{tenant:'A',v:4,secret:'PRIVATE'})]);x.step(3500);
   const {store,policy,identity,revision}=g.fence('alice'),c=algebraContext(store,{},revision),stats={open:0,closed:0};
   const e=securedAlgebra(store,policy,identity,c,false,{spillFactory:memoryFactory(stats,r=>{const text=JSON.stringify(r);check(!text.includes('PRIVATE')&&!text.includes('999')&&!text.includes('tenant'),'unauthorized spill') }),spillOptions:{runRows:2}});
   same(e.execute(limit(sort(scan('records')),1)).rows.map(r=>r.values),[{v:4}]);same(stats.open,stats.closed);
   throws(()=>e.execute({op:'sort',input:scan('records'),by:[{field:'secret'}]}),'hidden sort field');
  }finally{x.close()}
 });
 return results;
}
if(typeof module!=='undefined')module.exports=runSpillTests;
