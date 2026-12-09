function runQueryKernelTests(module,provider){
 const results=[],check=(v,m)=>{if(!v)throw Error(m)},same=(a,b)=>check(JSON.stringify(a)===JSON.stringify(b),JSON.stringify([a,b])),throws=(fn)=>{let ok=false;try{fn()}catch{ok=true}check(ok,'expected rejection')};
 const test=(name,fn)=>{try{fn();results.push({name:'C++ WASM: '+name,pass:true})}catch(e){results.push({name:'C++ WASM: '+name,pass:false,error:e.message})}};
 const row=(values,from=0,to=100)=>({values,from,to}),scan=(table)=>({op:'scan',table}),context={mode:'snapshot',from:0,to:1,revision:1};
 const differential=(data,plan,c=context)=>{
  const e=()=>new TemporalAlgebra(t=>data[t]||[],c);
  const a=e().execute(plan),b=withReferenceQueryKernel(()=>e().execute(plan));same(a,b);
 };
 test('WASM ABI loaded and materialized scalar comparisons run in C++',()=>{
  const k=currentQueryKernel();check(k?.x.qk_abi()===6,'WASM not active');const before=k.calls.filter;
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
  const k=currentQueryKernel(),before=k.calls.group,data={a:[row({v:10},0,50),row({v:-3},20,100),row({v:null},30,null),row({v:5},50,null)]};
  const p={op:'group',input:scan('a'),by:[],measures:['sum','avg','min','max'].map(fn=>({fn,field:'v',as:fn}))};
  differential(data,p,{mode:'interval',from:0,to:null,revision:1});check(k.calls.group>before,'interval aggregate kernel not called');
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
 test('Compound predicate C++ three-valued truth tables and eager field checks',()=>{
  const vals=[null,0,1,'1',true],data={a:vals.flatMap(a=>vals.map(b=>row({a,b})))},k=currentQueryKernel(),before=k.calls.compound;
  const x={op:'eq',field:'a',value:1},y={op:'eq',field:'b',value:1},z={op:'isNull',field:'b'};
  for(const p of [{op:'and',args:[x,y]},{op:'or',args:[x,y,z]},{op:'not',arg:{op:'and',args:[x,{op:'or',args:[y,z]}]}}])differential(data,{op:'filter',input:scan('a'),where:p});
  check(k.calls.compound>before,'compound not called');
  throws(()=>new TemporalAlgebra(()=>[row({a:0})],context).execute({op:'filter',input:scan('a'),where:{op:'and',args:[x,{op:'eq',field:'hidden',value:1}]}}));
 });
 test('C++ coalescing preserves group insertion order, touching boundaries and infinity',()=>{
  const k=currentQueryKernel(),before=k.calls.coalesce,data={a:[row({v:'B'},10,30),row({v:'A'},0,20),row({v:'B'},0,10),row({v:'B'},25,null),row({v:'A'},50,60)]};
  differential(data,{op:'coalesce',input:scan('a')},{mode:'interval',from:0,to:null,revision:1});check(k.calls.coalesce>before,'coalesce not called');
 });
 test('C++ outer, anti and semi joins preserve bag multiplicity and half-open gaps',()=>{
  const k=currentQueryKernel(),before=k.calls.coverage,data={a:[row({id:1,v:'x'},0,100),row({id:1,v:'x'},0,100),row({id:null,v:'n'},0,null),row({id:2,v:'z'},0,50)],b:[row({rid:1,r:4},10,40),row({rid:1,r:5},20,60),row({rid:1,r:6},70,100),row({rid:null,r:9},0,null)]};
  for(const op of ['leftJoin','antiJoin','semiJoin'])differential(data,{op,left:scan('a'),right:scan('b'),on:[{left:'id',right:'rid'}],...(op==='leftJoin'?{rightFields:['rid','r']}:{} )},{mode:'interval',from:0,to:null,revision:1});
  check(k.calls.coverage>=before+3,'coverage not called');
 });
 test('C++ interval set intersection and difference match reference with duplicate tuples',()=>{
  const data={a:[row({v:1},0,100),row({v:2},0,null),row({v:1},0,100)],b:[row({v:1},10,20),row({v:1},15,40),row({v:1},60,90),row({v:2},50,null)]};
  for(const op of ['union','difference','intersect'])differential(data,{op,left:scan('a'),right:scan('b')},{mode:'interval',from:0,to:null,revision:1});
 });
 test('C++ graph traversal preserves breadth-first paths, cycles, duplicate edges and validity',()=>{
  const k=currentQueryKernel(),before=k.calls.traverse,data={a:[row({src:'A',dst:'B'},0,60),row({src:'A',dst:'C'},20,null),row({src:'B',dst:'D'},10,80),row({src:'D',dst:'A'},0,100),row({src:'C',dst:'D'},40,90),row({src:'B',dst:'D'},40,70),row({src:'D',dst:'E'},55,null)]};
  differential(data,{op:'traverse',input:scan('a'),fromField:'src',toField:'dst',start:'A',maxDepth:5},{mode:'interval',from:0,to:null,revision:1});check(k.calls.traverse>before,'traversal not called');
 });
 test('Randomized coverage and set operations match reference',()=>{
  let seed=5;const rand=n=>{seed=(Math.imul(seed,1664525)+1013904223)>>>0;return seed%n};
  for(let trial=0;trial<20;trial++){
   const mk=(k,n)=>Array.from({length:n},()=>{const f=rand(40);return row({[k]:rand(5)===0?null:rand(4)},f,rand(6)===0?null:f+1+rand(40))});
   const data={a:mk('a',12),b:mk('b',14)},c={mode:'interval',from:0,to:null,revision:1};
   for(const op of ['leftJoin','antiJoin','semiJoin'])differential(data,{op,left:scan('a'),right:scan('b'),on:[{left:'a',right:'b'}],...(op==='leftJoin'?{rightFields:['b']}:{} )},c);
   const sets={a:data.a,b:data.b.map(r=>({...r,values:{a:r.values.b}}))};
   for(const op of ['intersect','difference'])differential(sets,{op,left:scan('a'),right:scan('b')},c);
  }
 });
 test('C++ streaming predicates preserve early LIMIT and do not prefetch',()=>{
  const k=currentQueryKernel(),before=k.calls.compound;let reads=0,closed=false;
  const e=new TemporalAlgebra(()=>[],context,function*(){try{for(let i=0;i<100;i++){reads++;yield row({v:i})}}finally{closed=true}});
  const p={op:'limit',count:1,input:{op:'filter',input:scan('a'),where:{op:'and',args:[{op:'ge',field:'v',value:3},{op:'lt',field:'v',value:5}]}}};
  same(e.execute(p).rows.map(r=>r.values),[{v:3}]);same(reads,4);check(closed&&k.calls.compound>before,'stream cursor did not terminate');
 });
 test('Resumable C++ streaming hash join preserves early termination and nested cursor isolation',()=>{
  const data={a:[row({a:1}),row({a:2})],b:[row({b:1,c:1}),row({b:1,c:2}),row({b:2,c:3})],c:[row({d:1}),row({d:2}),row({d:3})]};
  const join={op:'join',left:{op:'join',left:scan('a'),right:scan('b'),on:[{left:'a',right:'b'}]},right:scan('c'),on:[{left:'c',right:'d'}]},p={op:'limit',count:2,input:join},k=currentQueryKernel(),before=k.calls.stream;
  const e=()=>new TemporalAlgebra(t=>data[t],context,t=>data[t].values());
  same(e().execute(p),withReferenceQueryKernel(()=>e().execute(p)));check(k.calls.stream>=before+2,'nested cursor not migrated');
 });
 test('C++ adaptive pair estimates and connected DP match reference planning',()=>{
  const data={a:[row({'a.id':1}),row({'a.id':1})],b:[row({'b.aid':1,'b.cid':2}),row({'b.aid':1,'b.cid':3})],c:[row({'c.id':2})]},p={op:'joinGraph',inputs:[{op:'scan',table:'a',alias:'a'},{op:'scan',table:'b',alias:'b'},{op:'scan',table:'c',alias:'c'}],edges:[{left:'a.id',right:'b.aid'},{left:'b.cid',right:'c.id'}]},k=currentQueryKernel(),before=k.calls.estimate;
  const e=()=>new TemporalAlgebra(t=>data[t],context);same(e().explain(p),withReferenceQueryKernel(()=>e().explain(p)));check(k.calls.estimate>before,'estimate not migrated');
  const best=k.plan([100,1000,1],[{x:0,y:1},{x:1,y:2}],[0.1,0.001]);same(best.order,[2,1,0]);throws(()=>k.plan([1,1,1],[{x:0,y:1}],[1]));
 });
 test('C++ spill runs and partition probes match reference results',()=>{
  const data={a:[row({a:1}),row({a:2}),row({a:3})],b:[row({b:1,v:7}),row({b:1,v:8}),row({b:2,v:9})]};
  const factory=()=>{const m=new Map();return {append(k,v){if(!m.has(k))m.set(k,[]);m.get(k).push(JSON.parse(JSON.stringify(v)))},*read(k){yield* m.get(k)||[]},close(){m.clear()}}};
  const e=()=>new TemporalAlgebra(t=>data[t],context,t=>data[t].values(),{spillFactory:factory,spillOptions:{runRows:2,partitions:4}});
  const p={op:'sort',input:{op:'join',left:scan('a'),right:scan('b'),on:[{left:'a',right:'b'}]},by:[{field:'v',direction:'desc'}]},k=currentQueryKernel(),before={...k.calls};
  same(e().execute(p),withReferenceQueryKernel(()=>e().execute(p)));check(k.calls.sort>before.sort&&k.calls.stream>before.stream,'spill operators not migrated');
 });
 test('C++ interval sweep matches reference across randomized events and NULL measures',()=>{
  let seed=17;const rand=n=>{seed=(Math.imul(seed,1664525)+1013904223)>>>0;return seed%n},k=currentQueryKernel(),before=k.calls.group;
  for(let z=0;z<20;z++){const data={a:Array.from({length:25},(_,i)=>{const f=rand(30);return row({g:rand(3),v:rand(5)===0?null:rand(20)-10},f,rand(6)===0?null:f+1+rand(20))})};
   const p={op:'group',input:scan('a'),by:['g'],measures:[{fn:'count',as:'n'},{fn:'count',field:'v',as:'nn'},...['sum','avg','min','max'].map(fn=>({fn,field:'v',as:fn}))]};differential(data,p,{mode:'interval',from:0,to:null,revision:1});
  }check(k.calls.group>before,'interval sweep not called');
 });
 test('C++ interval group preserves floating-point order and half-open boundary semantics',()=>{
  const data={a:[row({v:1e16},0,10),row({v:1},0,10),row({v:-1e16},0,10),row({v:7},10,null)]};
  differential(data,{op:'group',input:scan('a'),by:[],measures:[{fn:'sum',field:'v',as:'s'}]},{mode:'interval',from:0,to:null,revision:1});
 });
 test('C++ spill snapshot accumulators isolate nested states and preserve empty/null counts',()=>{
  const k=currentQueryKernel(),before=k.calls.accumulator,m=[{fn:'count',as:'n'},{fn:'sum',field:'v',as:'s'}],get=(r,f)=>r.values[f];
  const a=k.accumulator(m,get),b=k.accumulator(m,get);a.add(row({v:2}));b.add(row({v:7}));a.add(row({v:null}));
  same(a.finish(),{n:2,s:2});same(b.finish(),{n:1,s:7});a.reset();same(a.finish(),{n:0,s:null});check(k.calls.accumulator===before+2,'accumulator missing');
 });
 test('C++ snapshot spill aggregation matches reference with multiple groups',()=>{
  const data={a:[row({g:'a',v:3}),row({g:'b',v:null}),row({g:'a',v:8}),row({g:'b',v:-2})]};
  const factory=()=>{const m=new Map();return {append(k,v){if(!m.has(k))m.set(k,[]);m.get(k).push(JSON.parse(JSON.stringify(v)))},*read(k){yield* m.get(k)||[]},close(){m.clear()}}};
  const e=()=>new TemporalAlgebra(t=>data[t],context,t=>data[t].values(),{spillFactory:factory,spillOptions:{runRows:2}});
  const p={op:'group',input:scan('a'),by:['g'],measures:[{fn:'count',as:'n'},...['sum','avg','min','max'].map(fn=>({fn,field:'v',as:fn}))]};
  same(e().execute(p),withReferenceQueryKernel(()=>e().execute(p)));
 });
 test('C++ rule matching and column decisions preserve RBAC/ABAC and deny precedence',()=>{
  const rules=[{effect:'allow',action:'read',role:'reader',table:'*',columns:'*'},{effect:'deny',action:'read',subject:'alice',table:'records',columns:['secret']},{effect:'allow',action:'history',role:'reader',table:'records',columns:['v'],where:{field:'department',attr:'dept'}},{effect:'deny',action:'read',role:'reader',table:'records',columns:'*',where:{field:'blocked',equals:true}}];
  const store={query:()=>rules.map(value=>({value}))},policy=new TemporalPolicyEngine(store,100,1),identity={subject:'alice',tenant:'A',roles:['reader'],attrs:{dept:'sales'}},k=currentQueryKernel(),before={...k.calls};
  for(const r of [{tenant:'A',v:3,secret:4,department:'sales'},{tenant:'B',v:3,secret:4},{tenant:'A',v:3,blocked:true},{tenant:'A',v:3,department:null},{tenant:'A',v:3}]){
   for(const historical of [false,true])same(policy.read(identity,'records',r,historical),withReferenceQueryKernel(()=>policy.read(identity,'records',r,historical)));
   same(policy.columns(identity,'records','read',r),withReferenceQueryKernel(()=>policy.columns(identity,'records','read',r)));
  }
  check(k.calls.policyMatch>before.policyMatch&&k.calls.policyColumns>before.policyColumns,'policy kernels not called');
 });
 test('C++ policy decisions combine deny bits across bounded rule batches',()=>{
  const k=currentQueryKernel(),allow={effect:'allow',columns:'*'},deny={effect:'deny',columns:['secret']},rules=Array.from({length:10001},()=>allow);rules.push(deny);
  same(k.policyColumns(rules,['name','secret']),['name']);
 });
 test('C++ temporal surgery preserves both fragments, open ends and exact boundaries',()=>{
  const k=currentQueryKernel(),before=k.calls.surgery;
  same(k.surgery([{valid_from:0,valid_to:100},{valid_from:25,valid_to:75},{valid_from:0,valid_to:null}],25,75),[3,0,3]);
  same(k.surgery([{valid_from:0,valid_to:null}],25,null),[1]);check(k.calls.surgery>before,'surgery not called');
 });
 test('Replicated C++ temporal surgery preserves history and reference parity',()=>{
  const build=()=>new DatabaseCluster(module,provider,42,()=>1000);
  const x=build(),y=build(),k=currentStateMachine(),before=k.calls;
  const run=c=>{c.step(3500);for(const ch of [{op:'set',table:'records',key:'A',from:0,value:{v:1}},{op:'set',table:'records',key:'A',from:100,to:200,value:{v:2}},{op:'delete',table:'records',key:'A',from:150,to:250}]){const id=c.submitTemporal(c.leaders()[0],[ch]);c.step(3500);same(c.status(id).outcome,'applied')}return c.databases[0].temporal.canonical()};
  try{same(run(x),withReferenceQueryKernel(()=>run(y)));check(x.equal()&&y.equal()&&k.calls>before,'replication or surgery parity failed')}finally{x.close();y.close()}
 });
 test('C++ integrity coverage and uniqueness preserve null, adjacency and open-end semantics',()=>{
  const k=currentQueryKernel(),before=k.calls.integrity,make=(v,validFrom,validTo)=>({value:{v},validFrom,validTo}),key=v=>v.v===null?null:JSON.stringify(v.v);
  const parents=[make(1,0,50),make(1,50,null),make(null,0,null)];
  same(k.integrity(parents,null,key,null,100).code,0);
  same(k.integrity([...parents,make(1,49,60)],null,key,null,100).code,1);
  same(k.integrity(parents,[make(1,0,null),make(null,0,null)],key,key,100).code,0);
  same(k.integrity(parents,[make(2,0,10)],key,key,100).code,1);
  same(k.integrityGaps(0,100,[[0,10],[20,30],[25,50],[70,100]],100).gaps,[[10,20],[50,70]]);
  check(k.calls.integrity>=before+5,'integrity kernels not called');
 });
 test('C++ constraint kernels match reference replicated acceptance and rollback',()=>{
  const x=new DatabaseCluster(module,provider,42,()=>1000),y=new DatabaseCluster(module,provider,42,()=>1000);
  const run=c=>{c.step(3500);const ids=new StaticIdentityProvider();ids.register('admin-token','root');const g=new SecurityGateway(c,ids);g.bootstrap('root','A');
   g.setConstraint('admin-token','uniq',{kind:'unique',table:'parents',fields:['id']});g.setConstraint('admin-token','fk',{child:'children',parent:'parents',fields:['pid'],references:['id'],onDelete:'cascade'});
   const put=changes=>{const id=c.submitTemporal(c.leaders()[0],changes);c.step(3500);return c.status(id).outcome};
   const outcomes=[put([{op:'set',table:'parents',key:'p',from:0,value:{tenant:'A',id:1}}]),put([{op:'set',table:'parents',key:'q',from:0,value:{tenant:'A',id:1}}]),put([{op:'set',table:'children',key:'c',from:0,value:{tenant:'A',pid:1}}]),put([{op:'set',table:'children',key:'d',from:0,value:{tenant:'A',pid:2}}]),put([{op:'delete',table:'parents',key:'p',from:100,to:200}])];return {outcomes,history:c.databases[0].temporal.canonical()};
  };
  try{const a=run(x),b=withReferenceQueryKernel(()=>run(y));same(a,b);same(a.outcomes,['applied','rejected: temporal referential integrity','applied','rejected: temporal referential integrity','applied']);check(x.equal()&&y.equal(),'replica mismatch')}finally{x.close();y.close()}
 });
 test('WASM state mutation sequence is active and preserves same-revision fragments',()=>{
  const x=new DatabaseCluster(module,provider,42,()=>1000),machine=currentStateMachine(),before=machine.calls;
  try{x.step(3500);const put=changes=>{const id=x.submitTemporal(x.leaders()[0],changes);x.step(3500);same(x.status(id).outcome,'applied')};
   put([{op:'set',table:'records',key:'a',from:0,value:{v:1}}]);put([{op:'set',table:'records',key:'a',from:100,to:200,value:{v:2}}]);
   const s=x.databases[0].temporal,revision=s.latest().tx;put([{op:'delete',table:'records',key:'a',from:125,to:175}]);
   same(s.query({table:'records',asOf:revision,validAt:150}).map(r=>r.value),[{v:2}]);same(s.query({table:'records',validAt:150}),[]);
   check(machine.calls>before&&x.equal(),'state sequencer not active or replicas diverged');
  }finally{x.close()}
 });
 test('C++ transaction sequencing preserves replicated inventory and reference receipts',()=>{
  const x=new DatabaseCluster(module,provider,42,()=>1000),y=new DatabaseCluster(module,provider,42,()=>1000),m=currentStateMachine(),before=m.transactionCalls;
  const run=c=>{c.step(3500);const outcomes=[];
   for(const cmd of [{op:'put',sku:'A',label:'Alpha',qty:10},{op:'put',sku:'B',label:'Beta',qty:5},{op:'transfer',sku:'A',to:'B',qty:4},{op:'adjust',sku:'A',qty:-20},{op:'adjust',sku:'A',qty:2},{op:'delete',sku:'B'}]){
    const id=c.submitCommand(c.leaders()[0],cmd);c.step(3500);outcomes.push(c.status(id).outcome);
   }return {outcomes,rows:c.databases[0].rows(),history:c.databases[0].temporal.canonical(),audit:c.databases[0].audit()};
  };
  try{same(run(x),withReferenceQueryKernel(()=>run(y)));check(x.equal()&&y.equal()&&m.transactionCalls>before,'transaction parity failed')}finally{x.close();y.close()}
 });
 test('C++ transaction sequencing retains idempotency receipts and conflict outcomes',()=>{
  const x=new DatabaseCluster(module,provider,42,()=>1000),m=currentStateMachine();
  try{x.step(3500);const ids=new StaticIdentityProvider();ids.register('admin-token','root');const g=new SecurityGateway(x,ids);g.bootstrap('root','A');
   g.setPolicy('admin-token','write',{effect:'allow',action:'write',role:'security-admin',table:'records'});x.step(3500);
   const cmd={op:'secWrite',actor:'root',ik:'request-123',changes:[{op:'set',table:'records',key:'a',from:0,value:{tenant:'A',v:1}}]};
   const submit=c=>{const id=x.submitCommand(x.leaders()[0],c);x.step(3500);return {id,outcome:x.status(id).outcome}};
   const a=submit(cmd),b=submit(cmd),c=submit({...cmd,changes:[{...cmd.changes[0],value:{tenant:'A',v:2}}]});
   same([a.outcome,b.outcome,c.outcome],['applied','applied','rejected: idempotency key conflict']);
   const s=x.databases[0];same(s.clientReceipt('root','request-123').id,a.id);same(s.temporal.query({table:'records'}).map(r=>r.value.v),[1]);check(m.transactionCalls>0&&x.equal(),'receipt parity failed');
  }finally{x.close()}
 });
 test('C++ command envelope decoder handles escaped keys, nested operations and JSON syntax',()=>{
  const m=currentStateMachine();
  same(m.decode('{"nested":{"op":"delete"},"\\u006fp":"tr\\u0061nsfer","x":[true,false,null,1e-2]}'),12);
  same(m.decode('{"op":"secWrite","changes":[{"op":"set","value":{"op":"delete"}}]}'),5);
  for(const s of ['{"op":"bogus"}','{"op":"put","x":01}','{"op":"put"} garbage','{"op":"put","x":[1,]}','{"op":5}'])throws(()=>m.decode(s));
  throws(()=>m.decode(JSON.stringify({op:'put',x:'x'.repeat(512)})));
 });
 test('C++ security dispatch preflights every child write before applying any mutation',()=>{
  const x=new DatabaseCluster(module,provider,42,()=>1000),m=currentStateMachine(),before=m.securityCalls;
  try{x.step(3500);const ids=new StaticIdentityProvider();ids.register('admin-token','root');ids.register('alice-token','alice');const g=new SecurityGateway(x,ids);
   g.bootstrap('root','A');g.setIdentity('admin-token','alice',{tenant:'A',roles:['writer'],attrs:{}});
   g.setPolicy('admin-token','write',{effect:'allow',action:'write',role:'writer',table:'records'});
   const put=c=>{const id=x.submitTemporal(x.leaders()[0],c);x.step(3500);same(x.status(id).outcome,'applied')};
   put([{op:'set',table:'records',key:'a',from:0,value:{tenant:'A',v:1}},{op:'set',table:'records',key:'b',from:0,value:{tenant:'B',v:2}}]);
   throws(()=>g.write('alice-token',[{op:'set',table:'records',key:'a',from:0,value:{tenant:'A',v:3}},{op:'set',table:'records',key:'b',from:0,value:{tenant:'A',v:4}}]));
   x.step(3500);same(x.databases[0].temporal.query({table:'records',key:'a'}).map(r=>r.value.v),[1]);
   g.write('alice-token',[{op:'set',table:'records',key:'a',from:0,value:{tenant:'A',v:3}}]);x.step(3500);
   same(x.databases[0].temporal.query({table:'records',key:'a'}).map(r=>r.value.v),[3]);check(x.equal()&&m.securityCalls>before,'security dispatch not active');
  }finally{x.close()}
 });
 test('C++ temporal batch dispatch uses validated changes and preserves both records',()=>{
  const x=new DatabaseCluster(module,provider,42,()=>1000),m=currentStateMachine(),before=m.batchCalls;
  try{x.step(3500);const id=x.submitTemporal(x.leaders()[0],[{op:'set',table:'records',key:'a',from:0,value:{v:1}},{op:'set',table:'records',key:'b',from:0,value:{v:2}}]);x.step(3500);
   same(x.status(id).outcome,'applied');same(x.databases[0].temporal.query({table:'records'}).map(r=>r.value.v),[1,2]);check(x.equal()&&m.batchCalls>before,'batch not active');
  }finally{x.close()}
 });
 test('C++ command body structural validation rejects malformed typed envelopes',()=>{
  const m=currentStateMachine(),valid={op:'transfer',sku:'A',to:'B',qty:4};
  same(m.validateBody(JSON.stringify(valid),valid),12);
  for(const c of [{...valid,to:'A'},{...valid,qty:-1},{...valid,sku:'bad sku'},{op:'temporal',changes:[]},{op:'temporal',changes:[{op:'set',table:'r',key:'a',value:1}]},{op:'secWrite',changes:[]},{op:'sqlPatch',base:'0',changes:[]}])throws(()=>m.validateBody(JSON.stringify(c),c));
 });
 test('C++ cascade convergence preserves recursive derived deletes and historical state',()=>{
  const x=new DatabaseCluster(module,provider,42,()=>1000),m=currentStateMachine(),before=m.cascadeCalls;
  try{x.step(3500);const ids=new StaticIdentityProvider();ids.register('admin-token','root');const g=new SecurityGateway(x,ids);g.bootstrap('root','A');
   g.setConstraint('admin-token','fk1',{child:'children',parent:'parents',fields:['pid'],references:['id'],onDelete:'cascade'});
   g.setConstraint('admin-token','fk2',{child:'leaves',parent:'children',fields:['pid'],references:['id'],onDelete:'cascade'});
   const put=c=>{const id=x.submitTemporal(x.leaders()[0],c);x.step(3500);same(x.status(id).outcome,'applied')};
   put([{op:'set',table:'parents',key:'p',from:0,value:{tenant:'A',id:1}},{op:'set',table:'children',key:'c',from:0,value:{tenant:'A',id:2,pid:1}},{op:'set',table:'leaves',key:'l',from:0,value:{tenant:'A',pid:2}}]);
   const s=x.databases[0].temporal,rev=s.latest().tx;put([{op:'delete',table:'parents',key:'p',from:100,to:200}]);
   same(s.query({table:'leaves',validAt:150}),[]);check(s.query({table:'leaves',validAt:150,asOf:rev}).length===1&&m.cascadeCalls>before&&x.equal(),'cascade parity');
  }finally{x.close()}
 });
 test('C++ managed SQL sequencing preserves stale rejection and schema rollback',()=>{
  const x=new DatabaseCluster(module,provider,42,()=>1000),m=currentStateMachine(),before=m.sqlCalls;
  try{x.step(3500);
   const submit=c=>{const id=x.submitCommand(x.leaders()[0],c);x.step(3500);return x.status(id).outcome};
   const s=x.databases[0],base=s.temporal.latest().tx;
   same(submit({op:'sqlSchema',base,schema:{name:'items',ddl:'CREATE TABLE items(id INTEGER PRIMARY KEY, qty INTEGER CHECK(qty >= 0))'}}),'applied');
   same(submit({op:'sqlSchema',base,schema:{name:'other',ddl:'CREATE TABLE other(id INTEGER PRIMARY KEY)'}}),'rejected: stale SQL snapshot');
   same(submit({op:'sqlPatch',base:s.temporal.latest().tx,changes:[{op:'set',table:'items',key:'[1]',from:0,value:{id:1,qty:-1}}]}),'rejected: temporal SQL schema or constraint violation');
   same(s.temporal.query({table:'items'}),[]);check(m.sqlCalls>before&&x.equal(),'SQL sequencing not active');
  }finally{x.close()}
 });
 return results;
}
if(typeof module!=='undefined')module.exports=runQueryKernelTests;
