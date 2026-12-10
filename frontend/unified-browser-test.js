const {chromium}=require('playwright');
const assert=require('node:assert/strict');
const base=process.env.RAFTDB_BASE_URL||'http://127.0.0.1:8080/';
(async()=>{const browser=await chromium.launch({headless:true});try{
 const page=await browser.newPage(),errors=[],requests=[];page.on('pageerror',e=>errors.push(e.message));page.on('request',r=>requests.push(r.url()));
 await page.route('**/*',route=>route.request().url().startsWith(base)?route.continue():route.abort());
 await page.goto(base+'unified.html');
 await page.waitForFunction(()=>document.querySelector('#unified-status')?.textContent==='UNIFIED C++ WASM ONLINE',{},{timeout:60000});
 // The default page must not instantiate the legacy JS engine.
 assert.equal(await page.evaluate(()=>typeof globalThis.DatabaseCluster==='undefined'&&typeof globalThis.SQLJsProvider==='undefined'&&typeof globalThis.installQueryKernel==='undefined'&&typeof globalThis.installStateMachine==='undefined'),true);
 assert.equal(requests.some(url=>/\/(?:vendor\/sqljs\/|reference\.html|query-kernel\.wasm|state-machine\.wasm|raft-node\.wasm)/.test(url)),false);
 assert.equal(requests.some(url=>url.endsWith('/raftdb-unified.wasm')),true);
 console.log('PASS: default browser uses unified WASM without the legacy JS database engine or SQL.js');
 const result=await page.evaluate(async()=>{
  const c=globalThis.unifiedCluster;
  function check(v,msg){if(!v)throw Error(msg);}
  const set=(table,key,value,from=0,to=null)=>({op:'set',table,key,value,from,to});
  const apply=(op,ts,body)=>{const r=c.commit({op,ts,...body});check(r.outcome==='applied',JSON.stringify(r));return r.revision;};
  const scan=table=>({op:'scan',table});
  const query=(rev,at,plan,id=c.leader())=>c.call(id,{op:'snapshot',revision:rev,at,plan}).rows.map(r=>r.values);
  let a=apply('temporal',1000,{changes:[set('products','A',{id:1,price:100,tenant:'A',secret:99}),set('products','B',{id:2,price:80,tenant:'B',secret:88})]});
  let b=apply('temporal',1100,{changes:[set('products','A',{id:1,price:55,tenant:'A',secret:99},100,200)]});
  check(query(a,150,scan('products'))[0].price===100,'historical knowledge');
  check(query(b,150,scan('products'))[0].price===55,'valid time correction');
  const compiled=c.call(c.leader(),{op:'select-snapshot',revision:b,at:150,sql:'SELECT id, price FROM products WHERE price >= ? ORDER BY price DESC',params:[60]});
  check(compiled.rows.length===1&&compiled.rows[0].values.id===2,'C++ SELECT');
  apply('secBootstrap',1200,{subject:'root',tenant:'A'});
  apply('secIdentity',1201,{actor:'root',subject:'alice',value:{tenant:'A',roles:['reader']}});
  for(const action of ['read','history','write'])apply('secPolicy',1202,{actor:'root',key:action,value:{effect:'allow',action,role:'reader',table:'products',columns:'*'}});
  apply('secPolicy',1203,{actor:'root',key:'deny',value:{effect:'deny',action:'read',role:'reader',table:'products',columns:['secret']}});
  const q={op:'query',revision:b,at:150,select:'SELECT id, price FROM products',params:[]};
  const authorized=c.client('alice',q,1300);check(authorized.status===200&&authorized.body.rows.length===1&&authorized.body.rows[0].values.price===55,'secured SELECT');
  const grouped={op:'columnarGroup',input:scan('products'),by:[],measures:[{fn:'count',as:'n'},{fn:'sum',field:'price',as:'total'}]};
  check(query(a,150,grouped)[0].total===180,'columnar grouping at prior revision');
  const analytics={op:'query',revision:b,at:150,plan:grouped};
  const aggregate=c.client('alice',analytics,1300);
  check(aggregate.status===200&&aggregate.body.rows[0].values.n===1&&aggregate.body.rows[0].values.total===55,'secured columnar grouping');
  const interval=c.client('alice',{op:'query',revision:b,from:50,to:250,plan:grouped},1300);
  check(interval.status===200&&interval.body.rows.sort((a,b)=>a.validFrom-b.validFrom).map(r=>r.values.total).join(',')==='100,55,100','secured columnar intervals');
  const hidden={...grouped,measures:[{fn:'sum',field:'secret',as:'total'}]};
  check(c.client('alice',{...analytics,plan:hidden},1300).status===400,'denied columnar measure');
  const window={op:'window',input:scan('products'),partitionBy:[],orderBy:[{field:'price',direction:'desc'}],
    measures:[{fn:'row_number',as:'n'},{fn:'sum',field:'price',as:'running'}]};
  check(query(b,150,window)[0].running===135,'window ordering and running sum');
  const securedWindow=c.client('alice',{...analytics,plan:window},1300);
  check(securedWindow.status===200&&securedWindow.body.rows.length===1&&securedWindow.body.rows[0].values.running===55,'secured window');
  const framedWindow={...window,frame:{unit:'groups',start:-1,end:0}};
  check(query(b,150,framedWindow).map(row=>row.running).join(',')==='135,80','partition window frames in Chromium');
  const rangeWindow={...window,frame:{unit:'range',start:0,end:20.5}};
  check(query(a,150,rangeWindow).map(row=>row.running).join(',')==='180,80','RANGE includes a following price within the numeric bound');
  check(query(b,150,rangeWindow).map(row=>row.running).join(',')==='55,80','RANGE respects a historical revision that moves a price past the bound');
  const authorizedRange=c.client('alice',{...analytics,revision:a,plan:rangeWindow},1300);
  check(authorizedRange.status===200&&authorizedRange.body.rows.length===1&&authorizedRange.body.rows[0].values.running===100,'RANGE excludes another tenant inside the bound');
  const followingWindow={...window,frame:{unit:'rows',start:1,end:'unboundedFollowing'}};
  const authorizedFrame=c.client('alice',{...analytics,plan:followingWindow},1300);
  check(authorizedFrame.status===200&&authorizedFrame.body.rows.length===1&&authorizedFrame.body.rows[0].values.running===null,'window frame excludes other tenants');
  const hiddenFrame={...followingWindow,measures:[{fn:'sum',field:'secret',as:'hidden'}]};
  check(c.client('alice',{...analytics,plan:hiddenFrame},1300).status===400,'window frame denies hidden input fields');
  for(const action of ['read','history'])apply('secPolicy',1300,{actor:'root',key:'view-'+action,value:{effect:'allow',action,role:'reader',table:'MaterializedView',columns:'*'}});
  const viewRev=apply('temporal',1300,{changes:[set('MaterializedView','totals',{tenant:'A',plan:grouped})]});
  const namedView={op:'query',view:'totals',revision:viewRev,at:150};
  const viewFirst=c.client('alice',namedView,1300);
  const viewRepeat=c.client('alice',namedView,1300);
  check(viewFirst.status===200&&!viewFirst.body.cacheHit&&viewFirst.body.rows[0].values.total===55,'fenced view computation');
  check(viewRepeat.status===200&&viewRepeat.body.cacheHit&&viewRepeat.body.rows[0].values.total===55,'fenced view reuse');
  const namedInterval={op:'query',view:'totals',revision:viewRev,from:50,to:250};
  const viewInterval=c.client('alice',namedInterval,1300);
  check(viewInterval.status===200&&viewInterval.body.rows.sort((a,b)=>a.validFrom-b.validFrom).map(r=>r.values.total).join(',')==='100,55,100','fenced interval view');
  check(c.client('alice',namedInterval,1300).body.cacheHit,'fenced interval view reuse');
  check(c.client('alice',{...q,select:'SELECT secret FROM products'},1301).status===400,'denied column');
  const write={op:'secWrite',ik:'browser-0001',changes:[set('products','A',{id:1,price:40,tenant:'A',secret:99},125,175)]};
  check(c.client('alice',write,1302).status===200,'secured write');
  check(c.client('alice',write,1303).status===200,'idempotent replay');
  check(c.client('alice',{...write,changes:[set('products','A',{id:1,price:30,tenant:'A',secret:99},125,175)]},1304).status===409,'idempotent conflict');
  check(c.client('alice',{op:'secWrite',ik:'browser-0002',changes:[set('products','B',{id:2,price:30,tenant:'A',secret:88})]},1305).status===403,'tenant write denial');
  apply('secPolicy',1306,{actor:'root',key:'timed-deny',from:1310,to:1320,value:{effect:'deny',action:'read',role:'reader',table:'products',columns:['price']}});
  check(c.client('alice',namedView,1309).body.cacheHit,'view reuse before policy window');
  check(c.client('alice',namedView,1310).status===400,'cached view denied during policy window');
  check(c.client('alice',namedView,1320).body.rows[0].values.total===55,'view available after policy window');
  for(const [table,action] of [['WorkflowDefinition','write'],['WorkflowCase','write'],['WorkflowCase','read'],['WorkflowCase','history']])
   apply('secPolicy',1330,{actor:'root',key:table+'-'+action,value:{effect:'allow',action,role:'reader',table,columns:'*'}});
  const graph={id:'Approval',version:'v1',initial:'review',steps:{review:{approve:'done'},done:{}}};
  const pin={tenant:'A',instance:'order',definition:'Approval',version:'v1'};
  const lookup={op:'workflowState',tenant:'A',instance:'order'};
  check(c.client('alice',{op:'workflowPublish',tenant:'A',ik:'approval-publish',graph},1331).status===200,'workflow publication');
  const started=c.client('alice',{...pin,op:'workflowStart',at:100,ik:'approval-start'},1332);
  const signal={...pin,op:'workflowSignal',at:200,event:'approve',expected:1,ik:'approval-signal'};
  const signaled=c.client('alice',signal,1333);
  check(started.status===200&&signaled.status===200,'workflow start and signal');
  check(c.client('alice',{...lookup,revision:started.body.revision,at:250},1334).body.state.state==='review','earlier workflow knowledge');
  check(c.client('alice',lookup,1334).body.state.terminal,'committed workflow terminal state');
  check(c.client('alice',{...lookup,tenant:'B'},1335).status===403,'workflow tenant isolation');
  // SQL schema and constraints run in the same engine, not SQL.js.
  let rev=c.statuses()[c.leader()].revision;
  apply('sqlSchema',1400,{base:rev,schema:{name:'items',ddl:'CREATE TABLE items(id INTEGER PRIMARY KEY, qty INTEGER CHECK(qty>=0), code TEXT)'}});
  rev=c.statuses()[c.leader()].revision;
  const patch=c.call(c.leader(),{op:'sql-plan',revision:rev,at:0,ts:1401,sql:'INSERT INTO items(id,qty) VALUES(?,?)',params:[1,4]});
  const receipt=c.commit(patch);check(receipt.outcome==='applied','managed SQL patch');
  check(c.call(c.leader(),{op:'sql-query',revision:receipt.revision,at:150,sql:'SELECT qty FROM items',params:[]})[0].qty===4,'managed SQL query');
  const generatedPatch=c.call(c.leader(),{op:'sql-plan',revision:receipt.revision,at:0,ts:1402,
    sql:'INSERT INTO items VALUES(2, random() & 65535, hex(randomblob(8)))',params:[]});
  const generatedRow=generatedPatch.changes[0].value;
  check(/^[0-9A-F]{16}$/.test(generatedRow.code),'browser materializes random values before Raft submission');
  const generatedReceipt=c.commit(generatedPatch);
  check(generatedReceipt.outcome==='applied','commit browser materialized values');
  c.step(400);
  for(const node of c.statuses()){
   const [row]=c.call(node.id,{op:'sql-query',revision:generatedReceipt.revision,at:150,sql:'SELECT * FROM items WHERE id=2',params:[]});
   check(row?.code===generatedRow.code&&row.qty===generatedRow.qty,'browser replicas apply the same materialized values');
  }
  // Isolate a follower, commit and compact, then recover from a snapshot.
  const leader=c.leader(),lag=(leader+1)%3;c.crash(lag);
  for(let i=0;i<132;i++)apply('temporal',1500+i,{changes:[set('bulk',String(i),{v:i})]});
  const latest=c.statuses()[leader].revision;
  const compacted=c.call(leader,{op:'compact'}),termBeforeRestart=c.statuses()[leader].term;
  check(compacted.compacted&&compacted.base>0,'compaction');
  await c.restart(lag);
  const reopened=c.statuses()[lag];
  check(reopened.term<=termBeforeRestart,'restarting an older replica advanced the term before its election deadline');
  c.step(2400);
  const caughtUp=c.statuses()[lag];
  check(caughtUp.revision===latest&&caughtUp.base>=compacted.base,
    'snapshot catch-up '+JSON.stringify({latest,compacted,caughtUp,leader:c.statuses()[leader]}));
  check(query(a,150,scan('products'),lag)[0].price===100,'snapshot historical equality');
  const old=c.leader();c.crash(old);c.step(1800);check(c.leader()!==old,'leader failover');
  const recoveredView=c.client('alice',namedView,2000);
  check(recoveredView.status===200&&!recoveredView.body.cacheHit&&recoveredView.body.rows[0].values.total===55,'view recomputation after failover');
  const survivor=c.leader(),other=c.nodes.findIndex((n,i)=>n?.up&&i!==survivor);
  c.crash(other);check(c.client('alice',q,2000).status===503,'minority fenced read');
  const localProducts=()=>c.call(survivor,{op:'select-snapshot',revision:c.call(survivor,{op:'resolve'}),
    at:150,sql:'SELECT id, price FROM products ORDER BY id',params:[]}).rows.map(row=>row.values);
  const before=localProducts();
  check(before.some(row=>row.id===1&&row.price===40),'local SELECT can read an applied row without quorum');
  const pendingId=c.nextId();
  c.submit(survivor,{op:'temporal',ts:2001,changes:[set('products','pending',{id:99,price:12,tenant:'A'})]},pendingId);
  c.step(200);
  check(!c.receipt(survivor,pendingId)&&JSON.stringify(localProducts())===JSON.stringify(before),'local SELECT excludes a submitted write without quorum');
  await c.restart(other);await c.restart(old);c.step(2400);check(c.leaders().length===1,'recovery');
  await saveUnifiedCheckpoint('ci-unified',c);
  const images=await loadUnifiedCheckpoint('ci-unified'),restored=await UnifiedCluster.open(images);
  const restoredRows=restored.call(restored.leader(),{op:'snapshot',revision:a,at:150,plan:scan('products')}).rows;
  const restoredCase=restored.client('alice',lookup,3000);
  check(restoredCase.status===200&&restoredCase.body.state.actor==='alice'&&restoredCase.body.state.dataRevision===signaled.body.revision,'workflow checkpoint recovery');
  check(restored.client('alice',signal,3001).body.requestId===signaled.body.requestId,'workflow receipt after reopening');
  check(restoredRows.length===2&&restoredRows[0].values.price===100,'checkpoint restore');
  restored.close();
  return {revision:latest,base:c.statuses().map(n=>n.base),runtime:c.statuses().map(n=>n.runtime)};
 });
 assert.deepEqual(result.runtime,['unified-cpp-wasm','unified-cpp-wasm','unified-cpp-wasm']);
 assert.deepEqual(errors,[]);console.log('PASS: unified C++ browser replicas, temporal SELECT, secured fences, managed SQL, compaction, snapshot catch-up, failover, minority rejection and IndexedDB checkpoint',result);
 if(process.env.RAFTDB_PROFILE_ANALYTICS==='1'){
  const {execFileSync}=require('node:child_process');
  const workload=JSON.parse(execFileSync('python3',[require.resolve('../analytics_profile.py'),'--fixture'],{encoding:'utf8'}));
  const measured=await page.evaluate(workload=>{
   const c=globalThis.unifiedCluster,results=[];
   let ts=3000,revision;
   const commit=(op,fields)=>{
    const receipt=c.commit({op,ts:++ts,...fields});
    if(receipt.outcome!=='applied')throw Error('Profiling fixture write failed '+JSON.stringify(receipt));
    return receipt.revision;
   };
   for(const action of ['read','history'])commit('secPolicy',{actor:'root',key:'analytics-'+action,
     value:{effect:'allow',action,role:'reader',table:'analyticsSamples',columns:'*'}});
   for(let start=0;start<workload.changes.length;start+=workload.batchSize)
    revision=commit('temporal',{changes:workload.changes.slice(start,start+workload.batchSize)});
   const query=(coordinates,plan)=>{
    const reply=c.client('alice',{op:'query',revision,...coordinates,plan},ts);
    if(reply.status!==200)throw Error('Profiling query failed '+JSON.stringify(reply));
    return reply.body.rows;
   };
   const normalized=rows=>JSON.stringify(rows.sort((a,b)=>a.validFrom-b.validFrom||a.validTo-b.validTo||a.values.bucket-b.values.bucket));
   for(const [mode,coordinates] of Object.entries(workload.coordinates)){
    const rowResult=query(coordinates,workload.plans.row),expected=normalized(rowResult);
    if(!rowResult.length||(mode==='snapshot'&&rowResult.reduce((n,row)=>n+row.values.n,0)!==workload.changes.length))
     throw Error('Invalid '+mode+' profiling result');
    const timings={row:[],columnar:[]};
    for(let i=0;i<workload.warmups+workload.rounds;i++){
     const variants=i%2?['columnar','row']:['row','columnar'];
     for(const variant of variants){
      const start=performance.now(),rows=query(coordinates,workload.plans[variant]),elapsed=performance.now()-start;
      if(normalized(rows)!==expected)throw Error(mode+' '+variant+' disagrees with the row engine');
      if(i>=workload.warmups)timings[variant].push(elapsed);
     }
    }
    for(const [variant,values] of Object.entries(timings)){
     values.sort((a,b)=>a-b);
     const percentile=p=>Number(values[Math.ceil(p*values.length/100)-1].toFixed(3));
     results.push({mode,execution:variant,outputRows:rowResult.length,p50Ms:percentile(50),p95Ms:percentile(95),p99Ms:percentile(99)});
    }
   }
   return {runtime:'chromium-unified-wasm',inputRows:workload.changes.length,rounds:workload.rounds,warmups:workload.warmups,results};
  },workload);
  console.log('Analytics profile',JSON.stringify({browser:browser.version(),...measured},null,2));
 }
 // Exercise the exact same fixture as the native and Wasmer parity gates,
 // using committed Raft indexes rather than assuming contiguous revisions.
 process.env.RAFTDB_REFERENCE_ONLY='1';
 const {runFixture}=require('../cross-target-tests');
 await page.evaluate(async()=>{globalThis.unifiedCluster.close();globalThis.parityCluster=await UnifiedCluster.open();});
 const count=await runFixture(async(args,expected=0)=>{
  const reply=await page.evaluate(({args,expected})=>{
   const c=globalThis.parityCluster,op=args[0],leader=c.leader(),json=JSON.parse;
   if(op==='init')return {status:'ready'};
   if(op==='apply'){
    const r=c.commit(json(args[2]),Number(args[1]));
    if((r.outcome==='applied'?0:2)!==expected)throw Error('Unexpected outcome '+JSON.stringify(r));return r;
   }
   if(op==='compile-select')return c.call(leader,{op,sql:args[1],params:json(args[2])});
   if(op==='select')return c.call(leader,{op,revision:Number(args[1]),from:Number(args[2]),to:args[3]==='null'?null:Number(args[3]),sql:args[4],params:json(args[5])});
   if(op==='sql-query')return c.call(leader,{op,revision:Number(args[1]),at:Number(args[2]),sql:args[3],params:json(args[4])});
   const secured=op.startsWith('secure-'),snap=op.endsWith('snapshot');let i=1;
   const actor=secured?args[i++]:undefined,revision=Number(args[i++]),from=Number(args[i++]);
   const to=snap?undefined:args[i]==='null'?(i++,null):Number(args[i++]);
   return c.call(leader,{op,...(secured?{actor}:{}),revision,...(snap?{at:from}:{from,to}),plan:json(args[i])});
  },{args,expected});
  return reply;
 },'JavaScript reference and unified browser C++/SQLite WASM',{sequential:false});
 assert.equal(count,100);assert.deepEqual(errors,[]);
 await page.evaluate(()=>globalThis.parityCluster.close());
}finally{await browser.close()}})().catch(e=>{console.error(e);process.exitCode=1});
