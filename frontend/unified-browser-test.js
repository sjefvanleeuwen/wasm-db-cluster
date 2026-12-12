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
  for(const table of ['types','subclasses'])for(const action of ['read','history']){
   apply('secPolicy',1321,{actor:'root',key:table+'-'+action,value:{effect:'allow',action,role:'reader',table,columns:'*'}});
  }
  const ontologyRev=apply('temporal',1350,{changes:[
   set('types','car',{tenant:'A',entity:'car',type:'EV'}),
   set('subclasses','vehicle',{tenant:'A',child:'EV',parent:'Vehicle'},100,200),
   set('subclasses','asset',{tenant:'A',child:'Vehicle',parent:'Asset'},140,180),
  ]});
  const ontology={op:'ontologyClosure',kind:'type',input:scan('types'),hierarchy:scan('subclasses')};
  check(query(ontologyRev,150,ontology).map(r=>r.type).sort().join(',')==='Asset,EV,Vehicle','transitive ontology closure');
  check(query(ontologyRev,180,ontology).map(r=>r.type).sort().join(',')==='EV,Vehicle','ontology half-open validity');
  const secondTenantRev=apply('temporal',1351,{changes:[
   set('types','truck',{tenant:'B',entity:'truck',type:'EV'}),
   set('subclasses','private',{tenant:'B',child:'Vehicle',parent:'PrivateAsset'}),
  ]});
  const scopedOntology=c.client('alice',{op:'query',revision:secondTenantRev,at:150,plan:ontology},1352);
  check(scopedOntology.status===200,'authorized historical ontology query');
  const visibleFacts=scopedOntology.body.rows.map(r=>r.values.entity+':'+r.values.type).sort();
  check(visibleFacts.join(',')==='car:Asset,car:EV,car:Vehicle','both ontology inputs respect tenant permissions');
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
 await page.evaluate(async()=>{
  const c=await UnifiedCluster.open();
  const typed=(type,value)=>({'$raftdb.scalar/v1':{type,value}});
  const check=(test,message)=>{if(!test)throw Error(message);};
  const schedule={
   date:typed('date','2024-10-27'),time:typed('time','02:30:00.123456789'),zone:typed('zone','Europe/Amsterdam')
  };
  const rules={zone:'Europe/Amsterdam',version:'2024a',
   fromUtc:'2024-01-01T00:00:00Z',toUtc:'2025-01-01T00:00:00Z',initialOffsetSeconds:3600,
   transitions:[{at:'2024-03-31T01:00:00Z',offsetSeconds:7200},{at:'2024-10-27T01:00:00Z',offsetSeconds:3600}]};
  const scan={op:'scan',table:'bookings'};
  const amount=(cluster,rev,at)=>cluster.call(cluster.leader(),{op:'select-snapshot',
   revision:rev,at,sql:'SELECT amount FROM bookings',params:[]}).rows[0].values.amount['$raftdb.scalar/v1'].value;
  const put=(decimal,from,to,ts)=>c.commit({op:'temporal',valueFormat:'raftdb-scalar/v1',ts,
   changes:[{op:'set',table:'bookings',key:'A',from,to,value:{...schedule,amount:typed('decimal',decimal)}}]});
  try{
   const first=put('0.10',0,null,1000),corrected=put('0.20',100,200,1100);
   check(first.outcome==='applied'&&corrected.outcome==='applied','typed writes replicated');
   check(amount(c,first.revision,150)==='0.10'&&amount(c,corrected.revision,150)==='0.20'&&
     amount(c,corrected.revision,200)==='0.10','exact decimal scale survives temporal correction');
   const calendarWrites=[
    c.commit({op:'temporal',valueFormat:'raftdb-scalar/v1',ts:1200,changes:[
     {op:'set',table:'calendarTimes',key:'early',from:0,to:null,value:{name:'early',
      calendar:typed('date','2024-02-28'),start:typed('time','01:02:03.09')}}
    ]}),
    c.commit({op:'temporal',valueFormat:'raftdb-scalar/v1',ts:1201,changes:[
     {op:'set',table:'calendarTimes',key:'middle',from:0,to:null,value:{name:'middle',
      calendar:typed('date','2024-02-29'),start:typed('time','01:02:03.1')}}
    ]}),
    c.commit({op:'temporal',valueFormat:'raftdb-scalar/v1',ts:1202,changes:[
     {op:'set',table:'calendarTimes',key:'late',from:0,to:null,value:{name:'late',
      calendar:typed('date','2024-03-01'),start:typed('time','01:02:03.11')}}
    ]})
   ];
   const calendarWrite=calendarWrites[2];
   check(calendarWrites.every(write=>write.outcome==='applied'),'typed calendar values replicated');
   const calendarScan={op:'scan',table:'calendarTimes'};
   const calendarNames=field=>c.call(c.leader(),{op:'snapshot',revision:calendarWrite.revision,at:150,
    plan:{op:'sort',input:calendarScan,by:[{field}]}}).rows.map(row=>row.values.name);
   check(JSON.stringify(calendarNames('calendar'))==='["early","middle","late"]',
     'typed calendar dates order and retain their day across the spring zone boundary');
   check(JSON.stringify(calendarNames('start'))==='["early","middle","late"]',
     'typed local times order by their fractional precision');
   const calendarMatch=equals=>c.call(c.leader(),{op:'snapshot',revision:calendarWrite.revision,at:150,
    plan:{...calendarScan,attribute:equals}}).rows.map(row=>row.values.name);
   check(JSON.stringify(calendarMatch({field:'calendar',equals:typed('date','2024-02-29')}))==='["middle"]'&&
     JSON.stringify(calendarMatch({field:'start',equals:typed('time','01:02:03.100')}))==='["middle"]'&&
     calendarMatch({field:'calendar',equals:typed('time','01:02:03')}).length===0,
     'typed date equality, fractional local-time equality, and date/time type isolation');
   const resolve=fold=>c.call(c.leader(),{op:'snapshot',revision:corrected.revision,at:150,
    plan:{op:'project',input:scan,fields:[{as:'occurrence',compute:{op:'resolveZone',rules,fold,
     date:{field:'date'},time:{field:'time'},zone:{field:'zone'}}}]}}).rows[0].values.occurrence;
   const early=resolve('earlier'),late=resolve('later');
   check(early.instant['$raftdb.scalar/v1'].value==='2024-10-27T00:30:00.123456789Z'&&
     late.instant['$raftdb.scalar/v1'].value==='2024-10-27T01:30:00.123456789Z'&&
     early.zoneRulesVersion==='2024a'&&late.zoneRulesVersion==='2024a','pinned fold retains nanosecond precision');
   c.step(800);
   const restored=await UnifiedCluster.open(c.checkpoint());
   try{check(amount(restored,first.revision,150)==='0.10'&&amount(restored,corrected.revision,150)==='0.20',
             'typed history survives persistent browser checkpoint');}
   finally{restored.close();}
  }finally{c.close();}
 });
 console.log('PASS: Chromium exact typed decimal history, checkpoint and nanosecond time-zone fold');
 await page.evaluate(async()=>{
  const c=await UnifiedCluster.open();
  const scope={tenant:'A',catalog:'purchasing',version:'v1'};
  const model={
   classes:[{id:'order',name:'Order'},{id:'supplier',name:'Supplier'}],
   properties:[],
   relationships:[{id:'supplied-by',name:'Supplied by',source:'order',target:'supplier',maxTargets:1}],
   rules:[]
  };
  let time=1000,request=0;
  const client=(cluster,body,status=200)=>{
   const reply=cluster.client('root',body,++time);
   if(reply.status!==status)throw Error('Named assertion operation failed '+JSON.stringify({body,reply}));
   return reply.body;
  };
  const write=(op,fields,status)=>client(c,{op,ik:'named-assertion-'+(++request),...fields},status);
  const assertion={...scope,assertion:'supplier-choice',subject:'order-1',predicate:'supplied-by'};
  const query=(cluster,entity,revision,at,direction='outgoing')=>client(cluster,{
   op:'ontologyAssertions',...scope,entity,predicate:assertion.predicate,direction,revision,at
  }).rows.map(row=>row.values);
  const transfer=(cluster,revision,format='jsonld-expanded-v1')=>client(cluster,{
   op:'ontologyAssertions',...scope,entity:'order-1',predicate:assertion.predicate,direction:'outgoing',revision,at:15,format
  });
  const vocabulary='urn:raftdb:vocab:',xsd='http://www.w3.org/2001/XMLSchema#';
  const rdfRows=result=>{
   const [graph]=result.document;
   if(result.profile!=='raftdb-assertion-rows-v1'||graph['@id']!==`urn:raftdb:assertions:${scope.tenant}:${scope.catalog}:${scope.version}`)
    throw Error('Wrong RDF assertion export profile or graph');
   const nodes=new Map(graph['@graph'].map(node=>[node['@id'],node]));
   return (nodes.get('_:export')[vocabulary+'slice']||[]).map(ref=>nodes.get(ref['@id']));
  };
  try{
   const boot=c.commit({op:'secBootstrap',subject:'root',tenant:'A',ts:time});
   if(boot.outcome!=='applied')throw Error('Named assertion bootstrap failed');
   for(const action of ['read','history','write'])write('secPolicy',{key:'assertions-'+action,
    value:{effect:'allow',action,role:'security-admin',table:'*',columns:'*'}});
   const bytes=new TextEncoder().encode(JSON.stringify(model));
   const draft={tenant:'A',draft:'catalog-v1'};
   write('ontologyDraft',{...draft,...scope,source:'urn:catalog:test',parts:Math.ceil(bytes.length/96)});
   for(let index=0;index*96<bytes.length;index++){
    const hex=Array.from(bytes.slice(index*96,(index+1)*96),b=>b.toString(16).padStart(2,'0')).join('');
    write('ontologyPart',{...draft,index,hex});
   }
   for(const op of ['ontologyValidate','ontologyReview','ontologyPublish'])write(op,draft);
   const schema={tenant:'A',draft:'schema-v1'};
   write('ontologySchemaDraft',{...schema,...scope,parts:0});
   const preview=client(c,{op:'ontologySchemaPreview',...schema});
   write('ontologySchemaApply',{...schema,base:preview.base});
   const set=(table,key,value={tenant:'A'},from=0,to=undefined)=>{const change={op:'set',table,key,from,value};if(to!==undefined)change.to=to;return change;};
   write('secWrite',{changes:[set(preview.classes.order.relation,'order-1'),
    set(preview.classes.supplier.relation,'supplier-a'),set(preview.classes.supplier.relation,'supplier-b')]});
   const first=write('ontologyAssert',{...assertion,object:'supplier-a',source:'urn:order:original',from:0});
   const second=write('ontologyAssert',{...assertion,object:'supplier-b',source:'urn:order:corrected',from:10,to:20});
   write('ontologyAssert',{...assertion,assertion:'conflict',object:'supplier-a',source:'urn:order:rejected',from:12,to:14},409);
   const before=query(c,'order-1',first.revision,15)[0];
   const after=query(c,'supplier-b',second.revision,15,'incoming')[0];
   if(before.object!=='supplier-a'||before.source!=='urn:order:original'||before.recordingRevision!==first.revision||
      after.object!=='supplier-b'||after.source!=='urn:order:corrected'||after.recordingRevision!==second.revision||
      after.recordedBy!=='root'||query(c,'order-1',second.revision,20)[0].object!=='supplier-a')
    throw Error('Named assertion revision or provenance mismatch');
   if(rdfRows(transfer(c,second.revision)).length!==0)throw Error('Assertion export ignored separate export access');
   write('secPolicy',{key:'assertions-export',value:{effect:'allow',action:'export',role:'security-admin',table:'*',columns:'*'}});
   const oldRdf=rdfRows(transfer(c,first.revision))[0];
   const correctedRdf=transfer(c,second.revision);
   const currentRdf=rdfRows(correctedRdf)[0];
   const literal=(row,field)=>row[vocabulary+field]?.[0]['@value'];
   if(literal(oldRdf,'object')!=='supplier-a'||literal(oldRdf,'source')!=='urn:order:original'||
      literal(currentRdf,'object')!=='supplier-b'||literal(currentRdf,'recordingRevision')!==String(second.revision)||
      literal(currentRdf,'source')!=='urn:order:corrected'||literal(currentRdf,'recordedBy')!=='root'||
      currentRdf[vocabulary+'validFromMillis'][0]['@type']!==xsd+'integer'||literal(currentRdf,'validToMillis')!=='16')
    throw Error('RDF assertion provenance or clipped validity differs from the native temporal rows');
   const nquads=transfer(c,second.revision,'nquads-v1').document;
   if(!nquads.includes(`<${vocabulary}source> "urn:order:corrected" <urn:raftdb:assertions:${scope.tenant}:${scope.catalog}:${scope.version}> .`))
    throw Error('Browser N-Quads export lost the RDF graph or source');
   const deny={effect:'deny',action:'export',role:'security-admin'};
   write('secPolicy',{key:'assertions-export-source',value:{...deny,table:'OntologyAssertions',columns:['source','recordedBy']}});
   const maskedRdf=rdfRows(transfer(c,second.revision))[0];
   if(literal(maskedRdf,'source')!==undefined||literal(maskedRdf,'recordedBy')!==undefined||literal(maskedRdf,'object')!=='supplier-b')
    throw Error('RDF export leaked protected provenance');
   write('secPolicy',{key:'assertions-export-endpoint',value:{...deny,table:'OntologyEndpointKeys',columns:['entityKey'],
    where:{field:'entityKey',equals:'supplier-b'}}});
   if(rdfRows(transfer(c,second.revision)).length!==0||query(c,'order-1',second.revision,15)[0].object!=='supplier-b')
    throw Error('RDF export did not distinguish export-denied endpoints from ordinary reads');
   for(const key of ['assertions-export-source','assertions-export-endpoint'])write('secPolicy',{key,value:null});
   const stageRdf=(draft,document,format='jsonld-expanded-v1')=>{
    const raw=new TextEncoder().encode(typeof document==='string'?document:JSON.stringify(document));
    const staged={tenant:scope.tenant,draft};
    write('ontologyAssertionImportDraft',{...scope,...staged,format,parts:Math.ceil(raw.length/96),
     base:c.statuses()[c.leader()].revision});
    for(let index=0;index*96<raw.length;index++){
     const hex=Array.from(raw.slice(index*96,(index+1)*96),byte=>byte.toString(16).padStart(2,'0')).join('');
     write('ontologyAssertionImportPart',{...staged,index,hex});
    }
    return {op:'ontologyAssertionImportApply',...staged,ik:'apply-'+draft};
   };
   const unsupported=structuredClone(correctedRdf.document);
   unsupported[0]['@context']='urn:unsupported:context';
   const malformed=structuredClone(correctedRdf.document);
   malformed[0]['@graph'].find(node=>node['@id']!=='_:export')[vocabulary+'recordingRevision'][0]['@type']=xsd+'decimal';
   for(const [name,document] of [['rdf-unsupported',unsupported],['rdf-malformed',malformed]]){
    if(client(c,stageRdf(name,document),409).outcome!=='rejected: invalid RDF assertion dataset')
     throw Error('Browser accepted invalid RDF assertion profile');
   }
   const apply=stageRdf('rdf-round-trip',correctedRdf.document);
   write('secPolicy',{key:'assertions-no-import',value:{effect:'deny',action:'write',role:'security-admin',
    table:'OntologyAssertionImport',columns:'*'}});
   client(c,{...apply,ik:'rejected-rdf-import'},403);
   write('secPolicy',{key:'assertions-no-import',value:null});
   const survivor=c.leader(),followers=c.nodes.map((_,id)=>id).filter(id=>id!==survivor);
   for(const follower of followers)c.crash(follower);
   const commitBefore=c.statuses()[survivor].revision;
   client(c,apply,503);
   if(c.statuses()[survivor].revision!==commitBefore)throw Error('Minority committed the import');
   for(const follower of followers)await c.restart(follower);
   c.step(1800);
   const importedJsonLd=client(c,apply),retry=client(c,apply);
   const importedQuads=client(c,stageRdf('rdf-round-quads',nquads,'nquads-v1'));
   const [meaning]=query(c,'order-1',importedQuads.importRevision,15);
   if(JSON.stringify(importedJsonLd)!==JSON.stringify(retry)||importedJsonLd.importRevision<=commitBefore||
      importedJsonLd.sourceRevision!==second.revision||importedJsonLd.slices!==1||
      importedQuads.importRevision<=importedJsonLd.importRevision||meaning.assertion!==after.assertion||
      meaning.subject!==after.subject||meaning.object!==after.object||meaning.source!==after.source||
      meaning.recordingRevision!==importedQuads.importRevision||meaning.importedProvenance.recordedBy!=='root'||
      meaning.importedProvenance.graph!==importedJsonLd.sourceGraph||meaning.importedProvenance.recordingRevision!==second.revision||
      query(c,'order-1',importedQuads.importRevision,16)[0].recordingRevision!==second.revision)
    throw Error('Browser RDF round trip lost meaning, interval, provenance or retry outcome');
   const alias=write('ontologyAssert',{...assertion,assertion:'supplier-alias',object:'supplier-b',
    source:'urn:order:alias',from:15,to:16});
   const swap=transfer(c,alias.revision);
   for(const node of rdfRows(swap))node[vocabulary+'object'][0]['@value']='supplier-a';
   const moved=client(c,stageRdf('rdf-move-aliases',swap.document));
   const movedRows=query(c,'order-1',moved.importRevision,15);
   if(moved.slices!==2||movedRows.length!==2||movedRows.some(row=>row.object!=='supplier-a'||row.recordingRevision!==moved.importRevision))
    throw Error('A valid final assertion graph failed staged cardinality');
   c.step(800);
   const restored=await UnifiedCluster.open(c.checkpoint());
   try{
    const replay=query(restored,'order-1',second.revision,15);
    if(replay.length!==1||JSON.stringify(replay[0])!==JSON.stringify(after))throw Error('Named assertion checkpoint mismatch');
    if(JSON.stringify(transfer(restored,second.revision))!==JSON.stringify(correctedRdf))throw Error('RDF assertion export changed after checkpoint');
    if(JSON.stringify(query(restored,'order-1',importedQuads.importRevision,15)[0])!==JSON.stringify(meaning))
     throw Error('Imported assertion provenance changed after checkpoint');
   }finally{restored.close();}

   const type='<http://www.w3.org/1999/02/22-rdf-syntax-ns#type>';
   const rdfs='http://www.w3.org/2000/01/rdf-schema#',owl='http://www.w3.org/2002/07/owl#';
   const sh='http://www.w3.org/ns/shacl#',xs='http://www.w3.org/2001/XMLSchema#';
   const iri=local=>'<urn:browser-market:'+local+'>', graph=iri('model'), shapes=iri('shapes');
   const rdf=[
    [iri('order'),type,'<'+owl+'Class>',graph],
    [iri('supplier'),type,'<'+owl+'Class>',graph],
    [iri('link'),type,'<'+owl+'ObjectProperty>',graph],
    [iri('link'),'<'+rdfs+'domain>',iri('order'),graph],
    [iri('link'),'<'+rdfs+'range>',iri('supplier'),graph],
    [iri('rule'),type,'<'+sh+'NodeShape>',shapes],
    [iri('rule'),'<'+sh+'targetClass>',iri('order'),shapes],
    [iri('rule'),'<'+sh+'property>','_:one',shapes],
    ['_:one','<'+sh+'path>',iri('link'),shapes],
    ['_:one','<'+sh+'minCount>','"1"^^<'+xs+'integer>',shapes],
    ['_:one','<'+sh+'maxCount>','"1"^^<'+xs+'integer>',shapes]
   ].map(line=>line.join(' ')+' .').join('\n');
   const market={tenant:'A',catalog:'interchange',version:'v1'};
   const imported={tenant:'A',draft:'interchange-native'};
   const input=new TextEncoder().encode(rdf);
   write('ontologyDraft',{...market,...imported,format:'nquads-v1',source:'urn:interchange:browser',parts:Math.ceil(input.length/96)});
   for(let index=0;index*96<input.length;index++){
    const hex=Array.from(input.slice(index*96,(index+1)*96),b=>b.toString(16).padStart(2,'0')).join('');
    write('ontologyPart',{...imported,index,hex});
   }
   for(const op of ['ontologyValidate','ontologyReview','ontologyPublish'])write(op,imported);
   const ld=client(c,{op:'ontologyExport',...market,format:'jsonld-expanded-v1'});
   if(ld.document.length!==2)throw Error('Browser RDF named graph loss');
   const importedSchema={tenant:'A',draft:'interchange-schema'};
   write('ontologySchemaDraft',{...market,...importedSchema,parts:0});
   const plan=client(c,{op:'ontologySchemaPreview',...importedSchema});
   const adopted=write('ontologySchemaApply',{...importedSchema,base:plan.base});
   const empty=write('secWrite',{changes:[set(plan.classes.order.relation,'po'),set(plan.classes.supplier.relation,'vendor')]});
   const filled=write('ontologyAssert',{...market,assertion:'po-vendor',predicate:'link',subject:'po',object:'vendor',
    from:10,source:'urn:source:browser'});
   const validate=revision=>client(c,{op:'ontologyValidateSnapshot',...market,at:15,revision,facts:'asserted'});
   if(validate(empty.revision).results[0]?.component!==sh+'MinCountConstraintComponent'||
      !validate(filled.revision).conforms)throw Error('Browser SHACL effective-time count mismatch');
   const graphWrite={...market,schemaRevision:adopted.schemaRevision,dataRevision:filled.revision,
    from:10,source:'urn:source:browser:atomic'};
   const committed=write('ontologyGraphWrite',{...graphWrite,edits:[
    ['create','order','atomic-order',{}],['create','supplier','atomic-supplier',{}],
    ['connect','link','atomic-link','atomic-order','atomic-supplier']
   ]});
   const report=validate(committed.revision);
   if(report.checked!==2||!report.conforms)throw Error('Browser staged graph write failed');
   const rejected=write('ontologyGraphWrite',{...graphWrite,dataRevision:committed.revision,edits:[
    ['create','order','rolled-back',{}],['connect','link','rollback-edge','rolled-back','missing']
   ]},409);
   const afterRollback=validate(rejected.revision);
   if(afterRollback.checked!==2||!afterRollback.conforms)throw Error('Browser graph savepoint left a partial row');

   // The bounded datatype-property profile executes in the unified C++/WASM
   // engine too: exact decimal and >2^53 integer bounds, temporal snapshots,
   // and atomic correction rollback.
   const numericModel=iri('numeric-model'),numericShapes=iri('numeric-shapes');
   const numericRdf=[
    [iri('numeric-order'),type,'<'+owl+'Class>',numericModel],
    [iri('numeric-total'),type,'<'+owl+'DatatypeProperty>',numericModel],
    [iri('numeric-total'),'<'+rdfs+'domain>',iri('numeric-order'),numericModel],
    [iri('numeric-total'),'<'+rdfs+'range>','<'+xs+'decimal>',numericModel],
    [iri('numeric-sequence'),type,'<'+owl+'DatatypeProperty>',numericModel],
    [iri('numeric-sequence'),'<'+rdfs+'domain>',iri('numeric-order'),numericModel],
    [iri('numeric-sequence'),'<'+rdfs+'range>','<'+xs+'integer>',numericModel],
    [iri('numeric-note'),type,'<'+owl+'DatatypeProperty>',numericModel],
    [iri('numeric-note'),'<'+rdfs+'domain>',iri('numeric-order'),numericModel],
    [iri('numeric-note'),'<'+rdfs+'range>','<'+xs+'string>',numericModel],
    [iri('numeric-shape'),type,'<'+sh+'NodeShape>',numericShapes],
    [iri('numeric-shape'),'<'+sh+'targetClass>',iri('numeric-order'),numericShapes],
    [iri('numeric-shape'),'<'+sh+'property>','_:numeric-total-bounds',numericShapes],
    [iri('numeric-shape'),'<'+sh+'property>','_:numeric-sequence-bounds',numericShapes],
    [iri('numeric-shape'),'<'+sh+'property>','_:numeric-note-length',numericShapes],
    ['_:numeric-total-bounds','<'+sh+'path>',iri('numeric-total'),numericShapes],
    ['_:numeric-total-bounds','<'+sh+'minInclusive>','"0.10"^^<'+xs+'decimal>',numericShapes],
    ['_:numeric-total-bounds','<'+sh+'maxInclusive>','"10.00"^^<'+xs+'decimal>',numericShapes],
    ['_:numeric-sequence-bounds','<'+sh+'path>',iri('numeric-sequence'),numericShapes],
    ['_:numeric-sequence-bounds','<'+sh+'minInclusive>','"9007199254740993"^^<'+xs+'integer>',numericShapes],
    ['_:numeric-sequence-bounds','<'+sh+'maxInclusive>','"9007199254740995"^^<'+xs+'integer>',numericShapes],
    ['_:numeric-note-length','<'+sh+'path>',iri('numeric-note'),numericShapes],
    ['_:numeric-note-length','<'+sh+'minLength>','"2"^^<'+xs+'integer>',numericShapes],
    ['_:numeric-note-length','<'+sh+'maxLength>','"4"^^<'+xs+'integer>',numericShapes]
   ].map(line=>line.join(' ')+' .').join('\n');
   const numericScope={tenant:'A',catalog:'numeric-bounds',version:'v1'};
   const numericDraft={tenant:'A',draft:'numeric-interchange'};
   const numericInput=new TextEncoder().encode(numericRdf);
   write('ontologyDraft',{...numericScope,...numericDraft,format:'nquads-v1',source:'urn:numeric:browser',parts:Math.ceil(numericInput.length/96)});
   for(let index=0;index*96<numericInput.length;index++){
    const hex=Array.from(numericInput.slice(index*96,(index+1)*96),b=>b.toString(16).padStart(2,'0')).join('');
    write('ontologyPart',{...numericDraft,index,hex});
   }
   for(const op of ['ontologyValidate','ontologyReview','ontologyPublish'])write(op,numericDraft);
   const numericSchemaDraft={tenant:'A',draft:'numeric-schema'};
   write('ontologySchemaDraft',{...numericScope,...numericSchemaDraft,parts:0});
   const numericPlan=client(c,{op:'ontologySchemaPreview',...numericSchemaDraft});
   const numericAdoption=write('ontologySchemaApply',{...numericSchemaDraft,base:numericPlan.base});
   const numericTable=numericPlan.classes['numeric-order'].relation;
   const numericProperties=Object.fromEntries(numericPlan.classes['numeric-order'].properties.map(p=>[p.id,p.field]));
   const scalar=(kind,value)=>({'$raftdb.scalar/v1':{type:kind,value}});
   const setNumeric=(key,from,total,sequence,to=null)=>({op:'set',table:numericTable,key,from,to,
    value:{tenant:'A',[numericProperties['numeric-total']]:scalar('decimal',total),
      [numericProperties['numeric-sequence']]:scalar('bigint',sequence)}});
   const numericBase=write('secWrite',{changes:[setNumeric('numeric-order-1',0,'0.10','9007199254740993')]});
   const numericReport=(revision,at)=>client(c,{op:'ontologyValidateSnapshot',...numericScope,revision,at,facts:'asserted'});
   if(!numericReport(numericBase.revision,5).conforms)throw Error('Chromium exact inclusive numeric boundaries failed');
   const numericGraph={...numericScope,schemaRevision:numericAdoption.schemaRevision,dataRevision:numericBase.revision,
    from:10,to:20};
   const numericRejected=write('ontologyGraphWrite',{...numericGraph,edits:[
    ['correct','numeric-order','numeric-order-1',{'numeric-total':scalar('decimal','0.0999'),
      'numeric-sequence':scalar('bigint','9007199254740992')}]
   ]},409);
   if(numericRejected.outcome!=='rejected: ontology graph constraint'||!numericReport(numericRejected.revision,15).conforms)
    throw Error('Chromium atomic numeric-bound correction rollback failed');
   const numericBad=write('secWrite',{changes:[setNumeric('numeric-order-1',10,'0.0999','9007199254740992',20)]});
   const numericFailure=numericReport(numericBad.revision,10);
   if(numericFailure.conforms||numericFailure.results.length!==2||
      numericFailure.results.some(issue=>issue.component!==sh+'MinInclusiveConstraintComponent')||
      !numericReport(numericBad.revision,20).conforms||!numericReport(numericBase.revision,10).conforms)
    throw Error('Chromium numeric SHACL valid-time or recording-revision result mismatch');
   const numericHigh=write('secWrite',{changes:[setNumeric('numeric-order-1',20,'10.0001','9007199254740996',30)]});
   const numericHighReport=numericReport(numericHigh.revision,20);
   if(numericHighReport.conforms||numericHighReport.results.length!==2||
      numericHighReport.results.some(issue=>issue.component!==sh+'MaxInclusiveConstraintComponent')||
      !numericReport(numericHigh.revision,30).conforms||!numericReport(numericBase.revision,20).conforms)
    throw Error('Chromium numeric SHACL upper bounds or half-open interval mismatch');
   const numericCorrected=write('ontologyGraphWrite',{...numericGraph,dataRevision:numericHigh.revision,edits:[
    ['correct','numeric-order','numeric-order-1',{'numeric-total':scalar('decimal','10.00'),
      'numeric-sequence':scalar('bigint','9007199254740995')}]
   ]});
   if(!numericReport(numericCorrected.revision,10).conforms||numericReport(numericBad.revision,10).conforms)
    throw Error('Chromium exact numeric correction or historical revision preservation failed');
   const noteField=numericProperties['numeric-note'];
   const setNote=(value)=>({op:'set',table:numericTable,key:'numeric-order-1',from:40,to:50,
    value:{tenant:'A',[numericProperties['numeric-total']]:scalar('decimal','1.00'),
      [numericProperties['numeric-sequence']]:scalar('bigint','9007199254740994'),[noteField]:value}});
   const shortNote=write('secWrite',{changes:[setNote('é')]});
   const shortReport=numericReport(shortNote.revision,45);
   if(shortReport.conforms||shortReport.results.length!==1||
      shortReport.results[0].component!==sh+'MinLengthConstraintComponent'||shortReport.results[0].length!==1)
    throw Error('Chromium SHACL minLength must count Unicode code points');
   const longNote=write('secWrite',{changes:[setNote('éabc🙂')]});
   const longReport=numericReport(longNote.revision,45);
   if(longReport.conforms||longReport.results.length!==1||
      longReport.results[0].component!==sh+'MaxLengthConstraintComponent'||longReport.results[0].length!==5||
      !numericReport(shortNote.revision,45).results.some(issue=>issue.component===sh+'MinLengthConstraintComponent'))
    throw Error('Chromium SHACL maxLength or recording-revision result mismatch');
   const lengthGraph={...numericScope,schemaRevision:numericAdoption.schemaRevision,dataRevision:longNote.revision,
    from:40,to:50};
   const badLengthCorrection=write('ontologyGraphWrite',{...lengthGraph,edits:[
    ['correct','numeric-order','numeric-order-1',{'numeric-note':'é'}]
   ]},409);
   if(badLengthCorrection.outcome!=='rejected: ontology graph constraint'||numericReport(badLengthCorrection.revision,45).conforms)
    throw Error('Chromium atomic SHACL length correction rollback failed');
   const lengthCorrected=write('ontologyGraphWrite',{...lengthGraph,edits:[
    ['correct','numeric-order','numeric-order-1',{'numeric-note':'abc🙂'}]
   ]});
   if(!numericReport(lengthCorrected.revision,45).conforms||numericReport(longNote.revision,45).conforms)
    throw Error('Chromium SHACL length correction or historical revision preservation failed');
   // Typed property hasValue uses the same exact string/decimal/integer
   // semantics in Chromium's unified WASM engine as the native validator.
   const hasValueModel=iri('has-value-model'),hasValueShapes=iri('has-value-shapes');
   const hasValueRdf=[
    [iri('has-value-order'),type,'<'+owl+'Class>',hasValueModel],
    [iri('has-value-label'),type,'<'+owl+'DatatypeProperty>',hasValueModel],
    [iri('has-value-label'),'<'+rdfs+'domain>',iri('has-value-order'),hasValueModel],
    [iri('has-value-label'),'<'+rdfs+'range>','<'+xs+'string>',hasValueModel],
    [iri('has-value-score'),type,'<'+owl+'DatatypeProperty>',hasValueModel],
    [iri('has-value-score'),'<'+rdfs+'domain>',iri('has-value-order'),hasValueModel],
    [iri('has-value-score'),'<'+rdfs+'range>','<'+xs+'decimal>',hasValueModel],
    [iri('has-value-sequence'),type,'<'+owl+'DatatypeProperty>',hasValueModel],
    [iri('has-value-sequence'),'<'+rdfs+'domain>',iri('has-value-order'),hasValueModel],
    [iri('has-value-sequence'),'<'+rdfs+'range>','<'+xs+'integer>',hasValueModel],
    [iri('has-value-shape'),type,'<'+sh+'NodeShape>',hasValueShapes],
    [iri('has-value-shape'),'<'+sh+'targetClass>',iri('has-value-order'),hasValueShapes],
    [iri('has-value-shape'),'<'+sh+'property>','_:has-value-label',hasValueShapes],
    [iri('has-value-shape'),'<'+sh+'property>','_:has-value-score',hasValueShapes],
    [iri('has-value-shape'),'<'+sh+'property>','_:has-value-sequence',hasValueShapes],
    ['_:has-value-label','<'+sh+'path>',iri('has-value-label'),hasValueShapes],
    ['_:has-value-label','<'+sh+'datatype>','<'+xs+'string>',hasValueShapes],
    ['_:has-value-label','<'+sh+'hasValue>','"priority"^^<'+xs+'string>',hasValueShapes],
    ['_:has-value-score','<'+sh+'path>',iri('has-value-score'),hasValueShapes],
    ['_:has-value-score','<'+sh+'datatype>','<'+xs+'decimal>',hasValueShapes],
    ['_:has-value-score','<'+sh+'hasValue>','"3.500"^^<'+xs+'decimal>',hasValueShapes],
    ['_:has-value-sequence','<'+sh+'path>',iri('has-value-sequence'),hasValueShapes],
    ['_:has-value-sequence','<'+sh+'datatype>','<'+xs+'integer>',hasValueShapes],
    ['_:has-value-sequence','<'+sh+'hasValue>','"9007199254740993"^^<'+xs+'integer>',hasValueShapes]
   ].map(line=>line.join(' ')+' .').join('\n');
   const hasValueScope={tenant:'A',catalog:'typed-property-has-value',version:'v1'};
   const hasValueDraft={tenant:'A',draft:'typed-property-interchange'};
   const stageTypedShape=(draftName,catalog,document)=>{
    const bytes=new TextEncoder().encode(document),draftFields={tenant:'A',draft:draftName};
    write('ontologyDraft',{tenant:'A',catalog,version:'v1',...draftFields,
     format:'nquads-v1',source:'urn:datatype:browser',parts:Math.ceil(bytes.length/96)});
    for(let index=0;index*96<bytes.length;index++){
     const hex=Array.from(bytes.slice(index*96,(index+1)*96),b=>b.toString(16).padStart(2,'0')).join('');
     write('ontologyPart',{...draftFields,index,hex});
    }
    return client(c,{op:'ontologyInterchangePreview',...draftFields});
   };
   // A bounded sh:targetNode targets one exact engine entity key. It is not a class or object selector.
   const targetNodeModel=iri('target-node-model'),targetNodeShapes=iri('target-node-shapes');
   const targetNodeKey=iri('target-node-entity').slice(1,-1);
   const targetNodeShape=iri('target-node-shape');
   const targetNodePath=iri('target-node-approval');
   const targetNodeReviewPath=iri('target-node-review-of');
   const targetNodeRdf=[
    [iri('target-node-order-class'),type,'<'+owl+'Class>',targetNodeModel],
    [iri('target-node-express-order-class'),type,'<'+owl+'Class>',targetNodeModel],
    [iri('target-node-express-order-class'),'<'+rdfs+'subClassOf>',iri('target-node-order-class'),targetNodeModel],
    [iri('target-node-review-class'),type,'<'+owl+'Class>',targetNodeModel],
    [iri('target-node-approver-class'),type,'<'+owl+'Class>',targetNodeModel],
    [targetNodePath,type,'<'+owl+'ObjectProperty>',targetNodeModel],
    [targetNodePath,'<'+rdfs+'domain>',iri('target-node-order-class'),targetNodeModel],
    [targetNodePath,'<'+rdfs+'range>',iri('target-node-approver-class'),targetNodeModel],
    [targetNodeReviewPath,type,'<'+owl+'ObjectProperty>',targetNodeModel],
    [targetNodeReviewPath,'<'+rdfs+'domain>',iri('target-node-review-class'),targetNodeModel],
    [targetNodeReviewPath,'<'+rdfs+'range>',iri('target-node-order-class'),targetNodeModel],
    [targetNodeShape,type,'<'+sh+'NodeShape>',targetNodeShapes],
    [targetNodeShape,'<'+sh+'targetNode>',iri('target-node-entity'),targetNodeShapes],
    [targetNodeShape,'<'+sh+'property>','_:target-node-property',targetNodeShapes],
    ['_:target-node-property','<'+sh+'path>',targetNodePath,targetNodeShapes],
    ['_:target-node-property','<'+sh+'minCount>','"1"^^<'+xs+'integer>',targetNodeShapes]
   ].map(line=>line.join(' ')+' .').join('\n');
   const targetNodeSelector=[targetNodeShape,'<'+sh+'targetNode>',iri('target-node-entity'),targetNodeShapes]
    .join(' ')+' .';
   const targetNodePreview=stageTypedShape('target-node-profile','target-node-catalog',targetNodeRdf);
   if(!targetNodePreview.supported||targetNodePreview.shapes.length!==1||
      targetNodePreview.shapes[0].targetNode!==targetNodeKey||targetNodePreview.shapes[0].class!=='target-node-order-class'||
      'targetPredicate' in targetNodePreview.shapes[0])
    throw Error('Chromium bounded sh:targetNode did not preserve the exact entity focus');
   const malformedTargetCases=[
    ['target-node-blank',targetNodeRdf.replace(targetNodeSelector,
     [targetNodeShape,'<'+sh+'targetNode>','_:target-node',targetNodeShapes].join(' ')+' .')],
    ['target-node-literal',targetNodeRdf.replace(targetNodeSelector,
     [targetNodeShape,'<'+sh+'targetNode>','"target-node"^^<'+xs+'string>',targetNodeShapes].join(' ')+' .')],
    ['target-node-cross-graph',targetNodeRdf.replace(targetNodeSelector,
     [targetNodeShape,'<'+sh+'targetNode>',iri('target-node-entity'),iri('target-node-foreign')].join(' ')+' .')],
    ['target-node-property-type-cross-graph',targetNodeRdf.replaceAll('_:target-node-property',iri('target-node-property'))+'\n'+
     [iri('target-node-property'),type,'<'+sh+'PropertyShape>',iri('target-node-foreign')].join(' ')+' .'],
    ['target-node-property-path-cross-graph',targetNodeRdf.replaceAll('_:target-node-property',iri('target-node-property'))+'\n'+
     [iri('target-node-property'),'<'+sh+'path>',targetNodePath,iri('target-node-foreign')].join(' ')+' .'],
    ['target-node-mixed',targetNodeRdf+'\n'+[targetNodeShape,'<'+sh+'targetClass>',iri('target-node-order-class'),targetNodeShapes].join(' ')+' .'],
    ['target-node-multiple',targetNodeRdf+'\n'+[targetNodeShape,'<'+sh+'targetNode>',iri('target-node-other'),targetNodeShapes].join(' ')+' .'],
    ['target-node-overlong',targetNodeRdf.replace(targetNodeSelector,
     [targetNodeShape,'<'+sh+'targetNode>','<urn:browser-market:'+'x'.repeat(100)+'>',targetNodeShapes].join(' ')+' .')]
   ];
   for(const [name,document] of malformedTargetCases){
    const invalid=stageTypedShape(name,'catalog-'+name,document);
    if(invalid.supported)throw Error('Chromium accepted unsupported sh:targetNode form '+name);
   }
   const targetNodeScope={tenant:'A',catalog:'target-node-catalog',version:'v1'};
   const targetNodeDraft={tenant:'A',draft:'target-node-profile'};
   for(const op of ['ontologyValidate','ontologyReview','ontologyPublish'])write(op,targetNodeDraft);
   const targetNodeExport=client(c,{op:'ontologyExport',...targetNodeScope,format:'nquads-v1'}).document;
   const targetNodeRoundtrip=stageTypedShape('target-node-roundtrip','target-node-roundtrip-catalog',targetNodeExport);
   if(!targetNodeRoundtrip.supported||targetNodeRoundtrip.shapes.length!==1||
      targetNodeRoundtrip.shapes[0].targetNode!==targetNodeKey)
    throw Error('Chromium targetNode RDF export/import changed the exact focus');
   for(const op of ['ontologyValidate','ontologyReview','ontologyPublish'])
    write(op,{tenant:'A',draft:'target-node-roundtrip'});
   const targetNodeSchemaDraft={tenant:'A',draft:'target-node-schema'};
   write('ontologySchemaDraft',{...targetNodeScope,...targetNodeSchemaDraft,parts:0});
   const targetNodePlan=client(c,{op:'ontologySchemaPreview',...targetNodeSchemaDraft});
   const targetNodeAdoption=write('ontologySchemaApply',{...targetNodeSchemaDraft,base:targetNodePlan.base});
   const targetNodeSeed=write('secWrite',{changes:[
    set(targetNodePlan.classes['target-node-order-class'].relation,'ordinary-order'),
    set(targetNodePlan.classes['target-node-review-class'].relation,'review-source'),
    set(targetNodePlan.classes['target-node-review-class'].relation,targetNodeKey),
    set(targetNodePlan.classes['target-node-approver-class'].relation,'approved-party')
   ]});
   const targetNodeRangeSeed=write('secWrite',{changes:[
    set(targetNodePlan.classes['target-node-approver-class'].relation,targetNodeKey)
   ]});
   const targetNodeReport=(revision,at,facts='asserted')=>client(c,{op:'ontologyValidateSnapshot',...targetNodeScope,revision,at,facts});
   if(targetNodeReport(targetNodeAdoption.schemaRevision,10).checked!==0)
    throw Error('Chromium targetNode selected an absent entity');
   if(targetNodeReport(targetNodeRangeSeed.revision,10).checked!==0)
    throw Error('Chromium targetNode selected a key present only in other classes');
   const targetNodeMembership=write('secWrite',{changes:[
    set(targetNodePlan.classes['target-node-express-order-class'].relation,targetNodeKey,{tenant:'A'},10,20)
   ]});
   const targetNodeMembershipStates=[
    targetNodeReport(targetNodeMembership.revision,9),
    targetNodeReport(targetNodeMembership.revision,20),
    targetNodeReport(targetNodeRangeSeed.revision,10)
   ];
   if(targetNodeMembershipStates.some(result=>result.checked!==0))
    throw Error('Chromium targetNode subclass membership must follow valid-time and recording snapshots: '+
     JSON.stringify(targetNodeMembershipStates.map(({checked,conforms,results})=>({checked,conforms,results}))));
   const targetNodeInitial=targetNodeReport(targetNodeMembership.revision,10);
   const targetNodeEntailed=targetNodeReport(targetNodeMembership.revision,10,'entailed');
   if(targetNodeInitial.conforms||targetNodeInitial.checked!==1||
      targetNodeInitial.results[0].focus!==targetNodeKey||targetNodeInitial.results[0].component!==sh+'MinCountConstraintComponent'||
      targetNodeEntailed.checked!==1||targetNodeEntailed.conforms)
    throw Error('Chromium targetNode must focus only an exact subclass member in asserted/entailed snapshots');
   const unrelatedIncoming=write('ontologyAssert',{...targetNodeScope,assertion:'target-node-object-target-decoy',
    predicate:'target-node-review-of',subject:'review-source',object:'ordinary-order',source:'urn:target-node:browser',
    from:10,to:20});
   const afterIncoming=targetNodeReport(unrelatedIncoming.revision,10);
   if(afterIncoming.checked!==1||afterIncoming.results[0].focus!==targetNodeKey)
    throw Error('Chromium targetNode was evaluated as targetObjectsOf');
   const targetNodeGraph={...targetNodeScope,schemaRevision:targetNodeAdoption.schemaRevision,
    dataRevision:unrelatedIncoming.revision,from:10,to:20,source:'urn:target-node:browser'};
   const subclassObjectWrite=write('ontologyGraphWrite',{...targetNodeGraph,edits:[
    ['connect','target-node-review-of','target-node-subclass-object','review-source',targetNodeKey]
   ]});
   const subclassObjectState=targetNodeReport(subclassObjectWrite.revision,15);
   if(subclassObjectWrite.outcome!=='applied'||subclassObjectState.checked!==1||
      subclassObjectState.results[0].focus!==targetNodeKey)
    throw Error('Chromium ontology relationship range must accept a temporal subclass entity');
   targetNodeGraph.dataRevision=subclassObjectWrite.revision;
   const unrelatedWrite=write('ontologyGraphWrite',{...targetNodeGraph,edits:[
    ['connect','target-node-approval','ordinary-approval','ordinary-order','approved-party']
   ]});
   const targetApproval=write('ontologyGraphWrite',{...targetNodeGraph,dataRevision:unrelatedWrite.revision,edits:[
    ['connect','target-node-approval','target-node-approval-edge',targetNodeKey,'approved-party']
   ]});
   if(!targetNodeReport(targetApproval.revision,10).conforms||
      targetNodeReport(targetApproval.revision,20).checked!==0||
      targetNodeReport(unrelatedWrite.revision,15).results[0].focus!==targetNodeKey)
    throw Error('Chromium targetNode snapshot scope or half-open interval mismatch');
   const targetNodeRollback=write('ontologyGraphWrite',{...targetNodeGraph,dataRevision:targetApproval.revision,
    from:12,to:14,edits:[['disconnect','target-node-approval','target-node-approval-edge',targetNodeKey,'approved-party']]},409);
   if(targetNodeRollback.outcome!=='rejected: ontology graph constraint'||
      !targetNodeReport(targetNodeRollback.revision,13).conforms)
    throw Error('Chromium targetNode atomic write rollback failed');
   const targetAssertionExport=client(c,{op:'ontologyAssertions',...targetNodeScope,predicate:'target-node-approval',
    entity:targetNodeKey,direction:'outgoing',at:15,revision:targetApproval.revision,includeRetracted:true,format:'nquads-v1'}).document;
   const assertedTargetTerm='<urn:raftdb:vocab:asserted> "true"^^<'+xs+'boolean>';
   if(!targetAssertionExport.includes(assertedTargetTerm))
    throw Error('Chromium targetNode assertion export did not include its asserted slice');
   const targetRetraction=targetAssertionExport.replace(assertedTargetTerm,
    '<urn:raftdb:vocab:asserted> "false"^^<'+xs+'boolean>');
   const targetImportBytes=new TextEncoder().encode(targetRetraction);
   const targetImportDraft={tenant:'A',draft:'target-node-retraction-import'};
   write('ontologyAssertionImportDraft',{...targetNodeScope,...targetImportDraft,format:'nquads-v1',
    base:targetApproval.revision,parts:Math.ceil(targetImportBytes.length/96)});
   for(let index=0;index*96<targetImportBytes.length;index++){
    const hex=Array.from(targetImportBytes.slice(index*96,(index+1)*96),b=>b.toString(16).padStart(2,'0')).join('');
    write('ontologyAssertionImportPart',{...targetImportDraft,index,hex});
   }
   const rejectedTargetImport=write('ontologyAssertionImportApply',targetImportDraft,409);
   if(rejectedTargetImport.outcome!=='rejected: ontology graph constraint'||
      !targetNodeReport(rejectedTargetImport.revision,15).conforms)
    throw Error('Chromium targetNode trusted assertion-import rollback failed');
   const targetIncomingMembership=write('secWrite',{changes:[
    set(targetNodePlan.classes['target-node-express-order-class'].relation,targetNodeKey,{tenant:'A'},25,30)
   ]});
   const targetIncoming=write('ontologyGraphWrite',{...targetNodeGraph,dataRevision:targetIncomingMembership.revision,
    from:25,to:30,edits:[['connect','target-node-approval','target-node-incoming','ordinary-order',targetNodeKey]]});
   const incomingState=targetNodeReport(targetIncoming.revision,26);
   if(incomingState.conforms||incomingState.checked!==1||incomingState.results[0].focus!==targetNodeKey)
    throw Error('Chromium incoming edge must not change targetNode focus validation');
   const incomingTargetExport=client(c,{op:'ontologyAssertions',...targetNodeScope,predicate:'target-node-approval',
    entity:'ordinary-order',direction:'outgoing',at:26,revision:targetIncoming.revision,format:'nquads-v1'}).document;
   const incomingTargetBytes=new TextEncoder().encode(incomingTargetExport);
   const targetIncomingDraft={tenant:'A',draft:'target-node-import-incoming'};
   write('ontologyAssertionImportDraft',{...targetNodeScope,...targetIncomingDraft,format:'nquads-v1',
    base:targetIncoming.revision,parts:Math.ceil(incomingTargetBytes.length/96)});
   for(let index=0;index*96<incomingTargetBytes.length;index++){
    const hex=Array.from(incomingTargetBytes.slice(index*96,(index+1)*96),b=>b.toString(16).padStart(2,'0')).join('');
    write('ontologyAssertionImportPart',{...targetIncomingDraft,index,hex});
   }
   const acceptedIncomingImport=write('ontologyAssertionImportApply',targetIncomingDraft);
   const importedIncomingState=targetNodeReport(acceptedIncomingImport.revision,26);
   if(acceptedIncomingImport.outcome!=='applied'||importedIncomingState.conforms||
      importedIncomingState.checked!==1||importedIncomingState.results[0].focus!==targetNodeKey)
    throw Error('Chromium targetNode trusted import incorrectly evaluated an incoming edge object');
   console.log('PASS: Chromium bounded SHACL targetNode exact focus, unsupported forms, RDF round trip, object-target distinction, snapshots and atomic write/import enforcement');
   const decimalDatatypeStatement='_:has-value-score <'+sh+'datatype> <'+xs+'decimal> '+hasValueShapes+' .';
   const mismatchedDatatypeRdf=hasValueRdf.replace(decimalDatatypeStatement,
    '_:has-value-score <'+sh+'datatype> <'+xs+'integer> '+hasValueShapes+' .');
   const mismatchedDatatype=stageTypedShape('datatype-range-mismatch','typed-datatype-mismatch',mismatchedDatatypeRdf);
   if(mismatchedDatatype.supported||!mismatchedDatatype.diagnostic.includes('sh:datatype'))
    throw Error('Chromium SHACL datatype range mismatch was not rejected explicitly');
   const unsupportedDatatypeRdf=hasValueRdf.replace(
    '_:has-value-label <'+sh+'datatype> <'+xs+'string> '+hasValueShapes+' .',
    '_:has-value-label <'+sh+'datatype> <'+xs+'boolean> '+hasValueShapes+' .');
   const unsupportedDatatype=stageTypedShape('datatype-unsupported','typed-datatype-unsupported',unsupportedDatatypeRdf);
   if(unsupportedDatatype.supported||!unsupportedDatatype.diagnostic.includes('sh:datatype'))
    throw Error('Chromium unsupported SHACL datatype was not rejected explicitly');
   const hasValueInput=new TextEncoder().encode(hasValueRdf);
   write('ontologyDraft',{...hasValueScope,...hasValueDraft,format:'nquads-v1',
    source:'urn:has-value:browser',parts:Math.ceil(hasValueInput.length/96)});
   for(let index=0;index*96<hasValueInput.length;index++){
    const hex=Array.from(hasValueInput.slice(index*96,(index+1)*96),b=>b.toString(16).padStart(2,'0')).join('');
    write('ontologyPart',{...hasValueDraft,index,hex});
   }
   for(const op of ['ontologyValidate','ontologyReview','ontologyPublish'])write(op,hasValueDraft);
   const hasValueExport=client(c,{op:'ontologyExport',...hasValueScope,format:'nquads-v1'}).document;
   const roundtripScope={tenant:'A',catalog:'typed-property-has-value-roundtrip',version:'v1'};
   const roundtripDraft={tenant:'A',draft:'typed-property-roundtrip'};
   const roundtripInput=new TextEncoder().encode(hasValueExport);
   write('ontologyDraft',{...roundtripScope,...roundtripDraft,format:'nquads-v1',
    source:'urn:has-value:browser:roundtrip',parts:Math.ceil(roundtripInput.length/96)});
   for(let index=0;index*96<roundtripInput.length;index++){
    const hex=Array.from(roundtripInput.slice(index*96,(index+1)*96),b=>b.toString(16).padStart(2,'0')).join('');
    write('ontologyPart',{...roundtripDraft,index,hex});
   }
   const roundtripPreview=client(c,{op:'ontologyInterchangePreview',...roundtripDraft});
   const roundtripShapes=Object.fromEntries(roundtripPreview.shapes.map(shape=>[shape.property,shape]));
   if(!roundtripPreview.supported||Object.keys(roundtripShapes).length!==3||
      roundtripShapes['has-value-label']?.hasValue!=='priority'||
      roundtripShapes['has-value-score']?.hasValue?.['$raftdb.scalar/v1']?.value!=='3.500'||
      roundtripShapes['has-value-sequence']?.hasValue?.['$raftdb.scalar/v1']?.value!=='9007199254740993'||
      roundtripShapes['has-value-label']?.datatype!==xs+'string'||
      roundtripShapes['has-value-score']?.datatype!==xs+'decimal'||
      roundtripShapes['has-value-sequence']?.datatype!==xs+'integer')
    throw Error('Chromium typed SHACL hasValue RDF import/export round-trip changed its semantics');
   for(const op of ['ontologyValidate','ontologyReview','ontologyPublish'])write(op,roundtripDraft);
   const hasValueSchemaDraft={tenant:'A',draft:'typed-property-has-value-schema'};
   write('ontologySchemaDraft',{...hasValueScope,...hasValueSchemaDraft,parts:0});
   const hasValuePlan=client(c,{op:'ontologySchemaPreview',...hasValueSchemaDraft});
   const hasValueAdoption=write('ontologySchemaApply',{...hasValueSchemaDraft,base:hasValuePlan.base});
   const hasValueClass=hasValuePlan.classes['has-value-order'];
   const hasValueTable=hasValueClass.relation;
   const hasValueFields=Object.fromEntries(hasValueClass.properties.map(p=>[p.id,p.field]));
   const hasValueScalar=(kind,value)=>({'$raftdb.scalar/v1':{type:kind,value}});
   const setHasValue=(key,from,to,label,score,sequence)=>({op:'set',table:hasValueTable,key,from,to,
    value:{tenant:'A',[hasValueFields['has-value-label']]:label,
     [hasValueFields['has-value-score']]:hasValueScalar('decimal',score),
     [hasValueFields['has-value-sequence']]:hasValueScalar('bigint',sequence)}});
   const wrongHasValue=write('secWrite',{changes:[
    setHasValue('typed-has-value-wrong',0,10,'ordinary','3.6','9007199254740994'),
    {op:'set',table:hasValueTable,key:'typed-has-value-missing',from:0,to:10,value:{tenant:'A'}}
   ]});
   const hasValueReport=(revision,at=5)=>client(c,{op:'ontologyValidateSnapshot',...hasValueScope,
    revision,at,facts:'asserted'});
   const wrongHasValueReport=hasValueReport(wrongHasValue.revision);
   const typedIssues=wrongHasValueReport.results.filter(issue=>issue.component===sh+'HasValueConstraintComponent');
   const issueByProperty=Object.fromEntries(typedIssues.filter(issue=>issue.value!==undefined)
    .map(issue=>[issue.property,issue]));
   if(wrongHasValueReport.conforms||wrongHasValueReport.checked!==6||typedIssues.length!==6||
      Object.keys(issueByProperty).length!==3||
      issueByProperty['has-value-label']?.value!=='ordinary'||
      issueByProperty['has-value-label']?.expected!=='priority'||
      issueByProperty['has-value-score']?.expected?.['$raftdb.scalar/v1']?.value!=='3.500'||
      issueByProperty['has-value-sequence']?.expected?.['$raftdb.scalar/v1']?.value!=='9007199254740993'||
      typedIssues.filter(issue=>issue.value===undefined).length!==3)
    throw Error('Chromium typed SHACL hasValue mismatch, exact decimal/integer or missing-value diagnostics failed');
   const lexicalHasValue=write('secWrite',{changes:[
    setHasValue('typed-has-value-lexical',0,10,'priority','3.5','9007199254740993')
   ]});
   const lexicalHasValueReport=hasValueReport(lexicalHasValue.revision);
   const lexicalHasValueIssues=lexicalHasValueReport.results.filter(issue=>
    issue.component===sh+'HasValueConstraintComponent'&&
    issue.value?.['$raftdb.scalar/v1']?.type==='decimal'&&
    issue.value?.['$raftdb.scalar/v1']?.value==='3.5'&&
    issue.expected?.['$raftdb.scalar/v1']?.value==='3.500');
   if(lexicalHasValueReport.conforms||lexicalHasValueIssues.length!==1)
    throw Error('Chromium typed SHACL hasValue must distinguish equal decimal values with different RDF lexical terms');
   const hasValueGraph={...hasValueScope,schemaRevision:hasValueAdoption.schemaRevision,
    dataRevision:lexicalHasValue.revision,from:10,to:20};
   const validHasValue=write('ontologyGraphWrite',{...hasValueGraph,edits:[
    ['create','has-value-order','typed-has-value-valid',{
     'has-value-label':'priority','has-value-score':hasValueScalar('decimal','3.500'),
     'has-value-sequence':hasValueScalar('bigint','9007199254740993')}]
   ]});
   if(!hasValueReport(validHasValue.revision,15).conforms)
    throw Error('Chromium typed SHACL hasValue should compare decimal values exactly');
   const invalidHasValue=write('ontologyGraphWrite',{...hasValueGraph,dataRevision:validHasValue.revision,
    from:20,to:30,edits:[['create','has-value-order','typed-has-value-rejected',{
     'has-value-label':'priority','has-value-score':hasValueScalar('decimal','3.5'),
     'has-value-sequence':hasValueScalar('bigint','9007199254740993')}]]},409);
   if(invalidHasValue.outcome!=='rejected: ontology graph constraint'||
      !hasValueReport(invalidHasValue.revision,25).conforms)
    throw Error('Chromium typed SHACL hasValue atomic write rollback failed');

   const inModel=iri('in-model'),inShapes=iri('in-shapes'),inRdf='http://www.w3.org/1999/02/22-rdf-syntax-ns#';
   const inTerms=[
    [iri('in-order'),type,'<'+owl+'Class>',inModel],
    [iri('in-supplier'),type,'<'+owl+'Class>',inModel],
    [iri('in-link'),type,'<'+owl+'ObjectProperty>',inModel],
    [iri('in-link'),'<'+rdfs+'domain>',iri('in-order'),inModel],
    [iri('in-link'),'<'+rdfs+'range>',iri('in-supplier'),inModel],
    [iri('in-rule'),type,'<'+sh+'NodeShape>',inShapes],
    [iri('in-rule'),'<'+sh+'targetClass>',iri('in-order'),inShapes],
    [iri('in-rule'),'<'+sh+'property>','_:in-property',inShapes],
    ['_:in-property','<'+sh+'path>',iri('in-link'),inShapes],
    ['_:in-property','<'+sh+'in>','_:in-list-a',inShapes],
    ['_:in-list-a','<'+inRdf+'first>',iri('in-supplier-a'),inShapes],
    ['_:in-list-a','<'+inRdf+'rest>','_:in-list-b',inShapes],
    ['_:in-list-b','<'+inRdf+'first>',iri('in-supplier-b'),inShapes],
    ['_:in-list-b','<'+inRdf+'rest>','<'+inRdf+'nil>',inShapes]
   ].map(line=>line.join(' ')+' .').join('\n');
   const inScope={tenant:'A',catalog:'browser-in',version:'v1'},inDraft={tenant:'A',draft:'browser-in'};
   const inBytes=new TextEncoder().encode(inTerms);
   write('ontologyDraft',{...inScope,...inDraft,format:'nquads-v1',source:'urn:in:browser',parts:Math.ceil(inBytes.length/96)});
   for(let index=0;index*96<inBytes.length;index++){
    const hex=Array.from(inBytes.slice(index*96,(index+1)*96),b=>b.toString(16).padStart(2,'0')).join('');
    write('ontologyPart',{...inDraft,index,hex});
   }
   for(const op of ['ontologyValidate','ontologyReview','ontologyPublish'])write(op,inDraft);
   const inSchemaDraft={tenant:'A',draft:'browser-in-schema'};
   write('ontologySchemaDraft',{...inScope,...inSchemaDraft,parts:0});
   const inPlan=client(c,{op:'ontologySchemaPreview',...inSchemaDraft});
   const inAdoption=write('ontologySchemaApply',{...inSchemaDraft,base:inPlan.base});
   const inBaseline=write('ontologyGraphWrite',{...inScope,schemaRevision:inAdoption.schemaRevision,
    dataRevision:inAdoption.schemaRevision,from:0,to:30,edits:[
     ['create','in-order','in-order-1',{}],
     ['create','in-supplier','urn:browser-market:in-supplier-a',{}],
     ['create','in-supplier','urn:browser-market:in-supplier-b',{}],
     ['create','in-supplier','urn:browser-market:in-supplier-c',{}]
    ]});
   const inLink=write('ontologyAssert',{...inScope,assertion:'in-allowed',predicate:'in-link',subject:'in-order-1',
    object:'urn:browser-market:in-supplier-a',source:'urn:in:browser',from:0,to:20});
   const inBadValue=write('ontologyAssert',{...inScope,assertion:'in-disallowed',predicate:'in-link',subject:'in-order-1',
    object:'urn:browser-market:in-supplier-c',source:'urn:in:browser',from:5,to:20});
   const inReport=(revision,at=5)=>client(c,{op:'ontologyValidateSnapshot',...inScope,revision,at,facts:'asserted'});
   const allowedInReport=inReport(inLink.revision),disallowedInReport=inReport(inBadValue.revision),endInReport=inReport(inBadValue.revision,20);
   if(!allowedInReport.conforms||disallowedInReport.conforms||!endInReport.conforms)
    throw Error('Chromium SHACL sh:in snapshot or half-open temporal mismatch '+JSON.stringify({
     allowed:{revision:inLink.revision,conforms:allowedInReport.conforms,results:allowedInReport.results},
     disallowed:{revision:inBadValue.revision,conforms:disallowedInReport.conforms,results:disallowedInReport.results},
     end:{at:20,conforms:endInReport.conforms,results:endInReport.results}
    }));
   const inGraph={...inScope,schemaRevision:inAdoption.schemaRevision,dataRevision:inBadValue.revision,
    from:10,to:15,source:'urn:in:browser:atomic'};
   const badIn=write('ontologyGraphWrite',{...inGraph,edits:[
    ['connect','in-link','in-rollback','in-order-1','urn:browser-market:in-supplier-c']
   ]},409);
   if(badIn.outcome!=='rejected: ontology graph constraint'||inReport(badIn.revision,12).conforms)
    throw Error('Chromium atomic SHACL sh:in rollback failed');
   const goodIn=write('ontologyGraphWrite',{...inGraph,edits:[
    ['disconnect','in-link','in-disallowed','in-order-1','urn:browser-market:in-supplier-c'],
    ['connect','in-link','in-allowed-b','in-order-1','urn:browser-market:in-supplier-b']
   ]});
   if(!inReport(goodIn.revision,12).conforms||inReport(goodIn.revision,5).conforms||
      inReport(goodIn.revision,15).conforms||
      !inReport(inLink.revision).conforms||inReport(inBadValue.revision,12).conforms)
    throw Error('Chromium atomic SHACL sh:in correction or revision preservation failed');
   console.log('PASS: Chromium exact numeric bounds and Unicode SHACL string lengths, bitemporal reads and atomic rollback');
   console.log('PASS: Chromium exact numeric bounds, Unicode lengths, and SHACL sh:in bitemporal validation and atomic rollback');
   const typedInModel=iri('typed-in-model'),typedInShapeGraph=iri('typed-in-shapes');
   const typedInRdf=[
    [iri('typed-in-order'),type,'<'+owl+'Class>',typedInModel],
    [iri('typed-in-total'),type,'<'+owl+'DatatypeProperty>',typedInModel],
    [iri('typed-in-total'),'<'+rdfs+'domain>',iri('typed-in-order'),typedInModel],
    [iri('typed-in-total'),'<'+rdfs+'range>','<'+xs+'decimal>',typedInModel],
    [iri('typed-in-shape'),type,'<'+sh+'NodeShape>',typedInShapeGraph],
    [iri('typed-in-shape'),'<'+sh+'targetClass>',iri('typed-in-order'),typedInShapeGraph],
    [iri('typed-in-shape'),'<'+sh+'property>','_:typed-in-total',typedInShapeGraph],
    ['_:typed-in-total','<'+sh+'path>',iri('typed-in-total'),typedInShapeGraph],
    ['_:typed-in-total','<'+sh+'in>','_:typed-in-list-a',typedInShapeGraph],
    ['_:typed-in-list-a','<'+inRdf+'first>','"0.10"^^<'+xs+'decimal>',typedInShapeGraph],
    ['_:typed-in-list-a','<'+inRdf+'rest>','_:typed-in-list-b',typedInShapeGraph],
    ['_:typed-in-list-b','<'+inRdf+'first>','"0.20"^^<'+xs+'decimal>',typedInShapeGraph],
    ['_:typed-in-list-b','<'+inRdf+'rest>','<'+inRdf+'nil>',typedInShapeGraph]
   ].map(line=>line.join(' ')+' .').join('\n');
   const typedInScope={tenant:'A',catalog:'browser-datatype-in',version:'v1'};
   const typedInFirst='_:typed-in-list-a <'+inRdf+'first> "0.10"^^<'+xs+'decimal> '+typedInShapeGraph+' .';
   const typedInWrongRange=stageTypedShape('datatype-in-range','browser-datatype-in-range',
    typedInRdf.replace(typedInFirst,'_:typed-in-list-a <'+inRdf+'first> "0.10"^^<'+xs+'integer> '+typedInShapeGraph+' .'));
   if(typedInWrongRange.supported||!typedInWrongRange.diagnostic.includes('datatype must match'))
    throw Error('Chromium datatype-property sh:in must reject a mismatched RDF literal datatype');
   const typedInPreview=stageTypedShape('datatype-in','browser-datatype-in',typedInRdf);
   const typedInPreviewShape=typedInPreview.shapes.find(shape=>shape.property==='typed-in-total');
   if(!typedInPreview.supported||
      typedInPreviewShape?.allowedValues?.[0]?.['$raftdb.scalar/v1']?.value!=='0.10')
    throw Error('Chromium datatype-property sh:in lost exact decimal lexical form');
   for(const op of ['ontologyValidate','ontologyReview','ontologyPublish'])write(op,{tenant:'A',draft:'datatype-in'});
   const typedInExport=client(c,{op:'ontologyExport',...typedInScope,format:'nquads-v1'}).document;
   const typedInRoundtrip=stageTypedShape('datatype-in-roundtrip','browser-datatype-in-roundtrip',typedInExport);
   if(!typedInRoundtrip.supported||
      typedInRoundtrip.shapes.find(shape=>shape.property==='typed-in-total')?.allowedValues?.[0]?.['$raftdb.scalar/v1']?.value!=='0.10')
    throw Error('Chromium datatype-property sh:in RDF round-trip changed its exact decimal term');
   const typedInSchemaDraft={tenant:'A',draft:'datatype-in-schema'};
   write('ontologySchemaDraft',{...typedInScope,...typedInSchemaDraft,parts:0});
   const typedInPlan=client(c,{op:'ontologySchemaPreview',...typedInSchemaDraft});
   const typedInAdoption=write('ontologySchemaApply',{...typedInSchemaDraft,base:typedInPlan.base});
   const typedInClass=typedInPlan.classes['typed-in-order'],typedInTable=typedInClass.relation;
   const typedInField=typedInClass.properties.find(property=>property.id==='typed-in-total').field;
   const typedInScalar=value=>({'$raftdb.scalar/v1':{type:'decimal',value}});
   const typedInRow=(key,total,from=0,to=10)=>({op:'set',table:typedInTable,key,from,to,
    value:{tenant:'A',[typedInField]:typedInScalar(total)}});
   const typedInRecorded=write('secWrite',{changes:[
    typedInRow('typed-in-valid','0.10'),typedInRow('typed-in-lexical-mismatch','0.100')
   ]});
   const typedInReport=(revision,at)=>client(c,{op:'ontologyValidateSnapshot',...typedInScope,revision,at,facts:'asserted'});
   const typedInInvalid=typedInReport(typedInRecorded.revision,5);
   if(typedInInvalid.conforms||typedInInvalid.results.length!==1||
      typedInInvalid.results[0].component!==sh+'InConstraintComponent'||
      typedInInvalid.results[0].value?.['$raftdb.scalar/v1']?.value!=='0.100'||
      typedInInvalid.results[0].in?.[0]?.['$raftdb.scalar/v1']?.value!=='0.10'||
      !typedInReport(typedInRecorded.revision,10).conforms)
    throw Error('Chromium SHACL sh:in must compare exact decimal RDF terms at the pinned snapshot');
   const typedInGraph={...typedInScope,schemaRevision:typedInAdoption.schemaRevision,
    dataRevision:typedInRecorded.revision,from:10,to:20};
   const typedInGood=write('ontologyGraphWrite',{...typedInGraph,edits:[
    ['create','typed-in-order','typed-in-graph-valid',{'typed-in-total':typedInScalar('0.10')}]
   ]});
   if(!typedInReport(typedInGood.revision,15).conforms)
    throw Error('Chromium datatype-property sh:in should accept the matching decimal term');
   const typedInRejected=write('ontologyGraphWrite',{...typedInGraph,dataRevision:typedInGood.revision,from:20,to:30,
    edits:[
     ['create','typed-in-order','typed-in-batch-valid',{'typed-in-total':typedInScalar('0.20')}],
     ['create','typed-in-order','typed-in-batch-lexical-mismatch',{'typed-in-total':typedInScalar('0.200')}]
    ]},409);
   if(typedInRejected.outcome!=='rejected: ontology graph constraint'||
      client(c,{op:'query',at:25,plan:{op:'scan',table:typedInTable,key:'typed-in-batch-valid'}}).rows.length||
      client(c,{op:'query',at:25,plan:{op:'scan',table:typedInTable,key:'typed-in-batch-lexical-mismatch'}}).rows.length||
      !typedInReport(typedInGood.revision,25).conforms)
    throw Error('Chromium datatype-property sh:in atomic batch rollback failed');
   const typedEqualsModel=iri('typed-equals-model'),typedEqualsShapes=iri('typed-equals-shapes');
   const typedEqualsTerms=[
    [iri('typed-equals-invoice'),type,'<'+owl+'Class>',typedEqualsModel],
    [iri('typed-equals-subtotal'),type,'<'+owl+'DatatypeProperty>',typedEqualsModel],
    [iri('typed-equals-subtotal'),'<'+rdfs+'domain>',iri('typed-equals-invoice'),typedEqualsModel],
    [iri('typed-equals-subtotal'),'<'+rdfs+'range>','<'+xs+'decimal>',typedEqualsModel],
    [iri('typed-equals-total'),type,'<'+owl+'DatatypeProperty>',typedEqualsModel],
    [iri('typed-equals-total'),'<'+rdfs+'domain>',iri('typed-equals-invoice'),typedEqualsModel],
    [iri('typed-equals-total'),'<'+rdfs+'range>','<'+xs+'decimal>',typedEqualsModel],
    [iri('typed-equals-memo'),type,'<'+owl+'DatatypeProperty>',typedEqualsModel],
    [iri('typed-equals-memo'),'<'+rdfs+'domain>',iri('typed-equals-invoice'),typedEqualsModel],
    [iri('typed-equals-memo'),'<'+rdfs+'range>','<'+xs+'string>',typedEqualsModel],
    [iri('typed-equals-memo-copy'),type,'<'+owl+'DatatypeProperty>',typedEqualsModel],
    [iri('typed-equals-memo-copy'),'<'+rdfs+'domain>',iri('typed-equals-invoice'),typedEqualsModel],
    [iri('typed-equals-memo-copy'),'<'+rdfs+'range>','<'+xs+'string>',typedEqualsModel],
    [iri('typed-equals-shape'),type,'<'+sh+'NodeShape>',typedEqualsShapes],
    [iri('typed-equals-shape'),'<'+sh+'targetClass>',iri('typed-equals-invoice'),typedEqualsShapes],
    [iri('typed-equals-shape'),'<'+sh+'property>','_:typed-equals-property',typedEqualsShapes],
    [iri('typed-equals-shape'),'<'+sh+'property>','_:typed-equals-memo-property',typedEqualsShapes],
    ['_:typed-equals-property','<'+sh+'path>',iri('typed-equals-subtotal'),typedEqualsShapes],
    ['_:typed-equals-property','<'+sh+'datatype>','<'+xs+'decimal>',typedEqualsShapes],
    ['_:typed-equals-property','<'+sh+'equals>',iri('typed-equals-total'),typedEqualsShapes],
    ['_:typed-equals-memo-property','<'+sh+'path>',iri('typed-equals-memo'),typedEqualsShapes],
    ['_:typed-equals-memo-property','<'+sh+'datatype>','<'+xs+'string>',typedEqualsShapes],
    ['_:typed-equals-memo-property','<'+sh+'equals>',iri('typed-equals-memo-copy'),typedEqualsShapes]
   ].map(line=>line.join(' ')+' .').join('\n');
   const typedEqualsScope={tenant:'A',catalog:'browser-typed-equals',version:'v1'};
   const typedEqualsPreview=stageTypedShape('typed-equals','browser-typed-equals',typedEqualsTerms);
   if(!typedEqualsPreview.supported||
      typedEqualsPreview.shapes.find(shape=>shape.property==='typed-equals-subtotal')?.equalsProperty!=='typed-equals-total'||
      typedEqualsPreview.shapes.find(shape=>shape.property==='typed-equals-memo')?.equalsProperty!=='typed-equals-memo-copy')
    throw Error('Chromium typed-property sh:equals must compile same-range decimal and string properties');
   const typedEqualsSubtotalEqualsQuad=['_:typed-equals-property','<'+sh+'equals>',
    iri('typed-equals-total'),typedEqualsShapes].join(' ')+' .';
   const typedEqualsCrossFocusQuads=[
    [iri('typed-equals-other'),type,'<'+owl+'Class>',typedEqualsModel],
    [iri('typed-equals-cross-total'),type,'<'+owl+'DatatypeProperty>',typedEqualsModel],
    [iri('typed-equals-cross-total'),'<'+rdfs+'domain>',iri('typed-equals-other'),typedEqualsModel],
    [iri('typed-equals-cross-total'),'<'+rdfs+'range>','<'+xs+'decimal>',typedEqualsModel],
    ['_:typed-equals-property','<'+sh+'equals>',iri('typed-equals-cross-total'),typedEqualsShapes]
   ];
   const typedEqualsCrossFocusTerms=typedEqualsTerms.split('\n')
    .filter(line=>line!==typedEqualsSubtotalEqualsQuad)
    .concat(typedEqualsCrossFocusQuads.map(line=>line.join(' ')+' .'))
    .join('\n');
   const typedEqualsCrossFocus=stageTypedShape('typed-equals-cross-focus','browser-typed-equals-cross-focus',
    typedEqualsCrossFocusTerms);
   if(typedEqualsCrossFocus.supported||!typedEqualsCrossFocus.diagnostic?.includes('share the focus class'))
    throw Error('Chromium typed-property sh:equals must reject a same-range property on another focus class');
   const typedEqualsDraft={tenant:'A',draft:'typed-equals'};
   for(const op of ['ontologyValidate','ontologyReview','ontologyPublish'])write(op,typedEqualsDraft);
   const typedEqualsRoundtrip=stageTypedShape('typed-equals-roundtrip','browser-typed-equals-roundtrip',
    client(c,{op:'ontologyExport',...typedEqualsScope,format:'nquads-v1'}).document);
   if(!typedEqualsRoundtrip.supported||
      typedEqualsRoundtrip.shapes.find(shape=>shape.property==='typed-equals-subtotal')?.equalsProperty!=='typed-equals-total')
    throw Error('Chromium typed-property sh:equals RDF round-trip changed the referenced term');
   const typedEqualsSchemaDraft={tenant:'A',draft:'typed-equals-schema'};
   write('ontologySchemaDraft',{...typedEqualsScope,...typedEqualsSchemaDraft,parts:0});
   const typedEqualsPlan=client(c,{op:'ontologySchemaPreview',...typedEqualsSchemaDraft});
   const typedEqualsAdoption=write('ontologySchemaApply',{...typedEqualsSchemaDraft,base:typedEqualsPlan.base});
   const typedEqualsClass=typedEqualsPlan.classes['typed-equals-invoice'];
   const typedEqualsTable=typedEqualsClass.relation;
   const typedEqualsFields=Object.fromEntries(typedEqualsClass.properties.map(property=>[property.id,property.field]));
   const typedEqualsScalar=value=>({'$raftdb.scalar/v1':{type:'decimal',value}});
   const typedEqualsSeed=write('secWrite',{changes:[{op:'set',table:typedEqualsTable,key:'typed-equals-mismatch',
    from:0,to:10,value:{tenant:'A',[typedEqualsFields['typed-equals-subtotal']]:typedEqualsScalar('3.5'),
     [typedEqualsFields['typed-equals-total']]:typedEqualsScalar('3.50'),
     [typedEqualsFields['typed-equals-memo']]:'review',
     [typedEqualsFields['typed-equals-memo-copy']]:'review '}}]});
   const typedEqualsReport=(revision,at=5)=>client(c,{op:'ontologyValidateSnapshot',...typedEqualsScope,
    revision,at,facts:'asserted'});
   const typedEqualsMismatch=typedEqualsReport(typedEqualsSeed.revision);
   const typedEqualsIssues=typedEqualsMismatch.results.filter(issue=>issue.component===sh+'EqualsConstraintComponent');
   const typedEqualsDecimalIssues=typedEqualsIssues.filter(issue=>issue.property==='typed-equals-subtotal');
   const typedEqualsStringIssues=typedEqualsIssues.filter(issue=>issue.property==='typed-equals-memo');
   if(typedEqualsMismatch.conforms||typedEqualsDecimalIssues.length!==2||typedEqualsStringIssues.length!==2||
      new Set(typedEqualsDecimalIssues.map(issue=>issue.value?.['$raftdb.scalar/v1']?.value)).size!==2||
      new Set(typedEqualsStringIssues.map(issue=>issue.value)).size!==2)
    throw Error('Chromium typed-property sh:equals must compare string and decimal RDF terms exactly');
   const typedEqualsGraph={...typedEqualsScope,schemaRevision:typedEqualsAdoption.schemaRevision,
    dataRevision:typedEqualsSeed.revision,from:10,to:20};
   const typedEqualsGood=write('ontologyGraphWrite',{...typedEqualsGraph,edits:[
    ['create','typed-equals-invoice','typed-equals-valid',{
     'typed-equals-subtotal':typedEqualsScalar('1.00'),'typed-equals-total':typedEqualsScalar('1.00'),
     'typed-equals-memo':'approved','typed-equals-memo-copy':'approved'}]
   ]});
   if(!typedEqualsReport(typedEqualsGood.revision,15).conforms)
    throw Error('Chromium typed-property sh:equals should accept an identical decimal RDF term');
   const typedEqualsRejected=write('ontologyGraphWrite',{...typedEqualsGraph,dataRevision:typedEqualsGood.revision,
    from:20,to:30,edits:[['create','typed-equals-invoice','typed-equals-rejected',{
     'typed-equals-subtotal':typedEqualsScalar('3.5'),'typed-equals-total':typedEqualsScalar('3.50')}]]},409);
   if(typedEqualsRejected.outcome!=='rejected: ontology graph constraint'||
      client(c,{op:'query',at:25,plan:{op:'scan',table:typedEqualsTable,key:'typed-equals-rejected'}}).rows.length)
    throw Error('Chromium typed-property decimal sh:equals atomic rejection failed');
   const typedEqualsStringRejected=write('ontologyGraphWrite',{...typedEqualsGraph,dataRevision:typedEqualsGood.revision,
    from:30,to:40,edits:[['create','typed-equals-invoice','typed-equals-string-rejected',{
     'typed-equals-memo':'approved','typed-equals-memo-copy':'approved '}]]},409);
   if(typedEqualsStringRejected.outcome!=='rejected: ontology graph constraint'||
      client(c,{op:'query',at:35,plan:{op:'scan',table:typedEqualsTable,key:'typed-equals-string-rejected'}}).rows.length||
      !typedEqualsReport(typedEqualsStringRejected.revision,35).conforms)
    throw Error('Chromium typed-property string sh:equals atomic rollback or temporal snapshot failed');
   const typedLessModel=iri('typed-less-model'),typedLessShapes=iri('typed-less-shapes');
   const typedLessTerms=[
    [iri('typed-less-invoice'),type,'<'+owl+'Class>',typedLessModel],
    [iri('typed-less-subtotal'),type,'<'+owl+'DatatypeProperty>',typedLessModel],
    [iri('typed-less-subtotal'),'<'+rdfs+'domain>',iri('typed-less-invoice'),typedLessModel],
    [iri('typed-less-subtotal'),'<'+rdfs+'range>','<'+xs+'decimal>',typedLessModel],
    [iri('typed-less-total'),type,'<'+owl+'DatatypeProperty>',typedLessModel],
    [iri('typed-less-total'),'<'+rdfs+'domain>',iri('typed-less-invoice'),typedLessModel],
    [iri('typed-less-total'),'<'+rdfs+'range>','<'+xs+'decimal>',typedLessModel],
    [iri('typed-less-shape'),type,'<'+sh+'NodeShape>',typedLessShapes],
    [iri('typed-less-shape'),'<'+sh+'targetClass>',iri('typed-less-invoice'),typedLessShapes],
    [iri('typed-less-shape'),'<'+sh+'property>','_:typed-less-property',typedLessShapes],
    ['_:typed-less-property','<'+sh+'path>',iri('typed-less-subtotal'),typedLessShapes],
    ['_:typed-less-property','<'+sh+'datatype>','<'+xs+'decimal>',typedLessShapes],
    ['_:typed-less-property','<'+sh+'lessThan>',iri('typed-less-total'),typedLessShapes]
   ].map(line=>line.join(' ')+' .').join('\n');
   const typedLessScope={tenant:'A',catalog:'browser-typed-less',version:'v1'};
   const typedLessPreview=stageTypedShape('typed-less','browser-typed-less',typedLessTerms);
   if(!typedLessPreview.supported||
      typedLessPreview.shapes.find(shape=>shape.property==='typed-less-subtotal')?.lessThanProperty!=='typed-less-total')
    throw Error('Chromium typed-property sh:lessThan must compile to a same-range adopted property');
   const typedLessDraft={tenant:'A',draft:'typed-less'};
   for(const op of ['ontologyValidate','ontologyReview','ontologyPublish'])write(op,typedLessDraft);
   const typedLessSchemaDraft={tenant:'A',draft:'typed-less-schema'};
   write('ontologySchemaDraft',{...typedLessScope,...typedLessSchemaDraft,parts:0});
   const typedLessPlan=client(c,{op:'ontologySchemaPreview',...typedLessSchemaDraft});
   const typedLessAdoption=write('ontologySchemaApply',{...typedLessSchemaDraft,base:typedLessPlan.base});
   const typedLessClass=typedLessPlan.classes['typed-less-invoice'];
   const typedLessTable=typedLessClass.relation;
   const typedLessFields=Object.fromEntries(typedLessClass.properties.map(property=>[property.id,property.field]));
   const typedLessScalar=value=>({'$raftdb.scalar/v1':{type:'decimal',value}});
   const typedLessSeed=write('secWrite',{changes:[{op:'set',table:typedLessTable,key:'typed-less-equal',
    from:0,to:10,value:{tenant:'A',[typedLessFields['typed-less-subtotal']]:typedLessScalar('1.20'),
     [typedLessFields['typed-less-total']]:typedLessScalar('1.200')}}]});
   const typedLessReport=(revision,at=5)=>client(c,{op:'ontologyValidateSnapshot',...typedLessScope,
    revision,at,facts:'asserted'});
   const typedLessInvalid=typedLessReport(typedLessSeed.revision);
   if(typedLessInvalid.conforms||
      !typedLessInvalid.results.some(issue=>issue.component===sh+'LessThanConstraintComponent'))
    throw Error('Chromium numeric sh:lessThan must reject equal decimal values despite different scale');
   const typedLessGraph={...typedLessScope,schemaRevision:typedLessAdoption.schemaRevision,
    dataRevision:typedLessSeed.revision,from:10,to:20};
   const typedLessGood=write('ontologyGraphWrite',{...typedLessGraph,edits:[
    ['create','typed-less-invoice','typed-less-valid',{
     'typed-less-subtotal':typedLessScalar('1.00'),'typed-less-total':typedLessScalar('2.00')}]
   ]});
   if(!typedLessReport(typedLessGood.revision,15).conforms)
    throw Error('Chromium numeric sh:lessThan should accept a strictly smaller decimal value');
   const typedLessRejected=write('ontologyGraphWrite',{...typedLessGraph,dataRevision:typedLessGood.revision,
    from:20,to:30,edits:[['create','typed-less-invoice','typed-less-rejected',{
     'typed-less-subtotal':typedLessScalar('2.0'),'typed-less-total':typedLessScalar('2.00')}]]},409);
   if(typedLessRejected.outcome!=='rejected: ontology graph constraint'||
      client(c,{op:'query',at:25,plan:{op:'scan',table:typedLessTable,key:'typed-less-rejected'}}).rows.length)
    throw Error('Chromium numeric sh:lessThan atomic rejection failed');
   const typedLeModel=iri('typed-le-model'),typedLeShapes=iri('typed-le-shapes');
   const typedLeTerms=[
    [iri('typed-le-invoice'),type,'<'+owl+'Class>',typedLeModel],
    [iri('typed-le-start'),type,'<'+owl+'DatatypeProperty>',typedLeModel],
    [iri('typed-le-start'),'<'+rdfs+'domain>',iri('typed-le-invoice'),typedLeModel],
    [iri('typed-le-start'),'<'+rdfs+'range>','<'+xs+'integer>',typedLeModel],
    [iri('typed-le-end'),type,'<'+owl+'DatatypeProperty>',typedLeModel],
    [iri('typed-le-end'),'<'+rdfs+'domain>',iri('typed-le-invoice'),typedLeModel],
    [iri('typed-le-end'),'<'+rdfs+'range>','<'+xs+'integer>',typedLeModel],
    [iri('typed-le-shape'),type,'<'+sh+'NodeShape>',typedLeShapes],
    [iri('typed-le-shape'),'<'+sh+'targetClass>',iri('typed-le-invoice'),typedLeShapes],
    [iri('typed-le-shape'),'<'+sh+'property>','_:typed-le-property',typedLeShapes],
    ['_:typed-le-property','<'+sh+'path>',iri('typed-le-start'),typedLeShapes],
    ['_:typed-le-property','<'+sh+'lessThanOrEquals>',iri('typed-le-end'),typedLeShapes]
   ].map(line=>line.join(' ')+' .').join('\n');
   const typedLeScope={tenant:'A',catalog:'browser-typed-less-equal',version:'v1'};
   const typedLePreview=stageTypedShape('typed-le','browser-typed-less-equal',typedLeTerms);
   if(!typedLePreview.supported||
      typedLePreview.shapes.find(shape=>shape.property==='typed-le-start')?.lessThanOrEqualsProperty!=='typed-le-end')
    throw Error('Chromium SHACL numeric sh:lessThanOrEquals compile response: '+JSON.stringify(typedLePreview));
   const typedLeDraft={tenant:'A',draft:'typed-le'};
   for(const op of ['ontologyValidate','ontologyReview','ontologyPublish'])write(op,typedLeDraft);
   const typedLeSchemaDraft={tenant:'A',draft:'typed-le-schema'};
   write('ontologySchemaDraft',{...typedLeScope,...typedLeSchemaDraft,parts:0});
   const typedLePlan=client(c,{op:'ontologySchemaPreview',...typedLeSchemaDraft});
   const typedLeAdoption=write('ontologySchemaApply',{...typedLeSchemaDraft,base:typedLePlan.base});
   const typedLeClass=typedLePlan.classes['typed-le-invoice'];
   const typedLeTable=typedLeClass.relation;
   const typedLeFields=Object.fromEntries(typedLeClass.properties.map(property=>[property.id,property.field]));
   const typedLeScalar=value=>({'$raftdb.scalar/v1':{type:'bigint',value}});
   const typedLeSeed=write('secWrite',{changes:[{op:'set',table:typedLeTable,key:'typed-le-snapshot-equal',
    from:0,to:10,value:{tenant:'A',[typedLeFields['typed-le-start']]:typedLeScalar('9007199254740993'),
     [typedLeFields['typed-le-end']]:typedLeScalar('9007199254740993')}}]});
   const typedLeReport=(revision,at=5)=>client(c,{op:'ontologyValidateSnapshot',...typedLeScope,
    revision,at,facts:'asserted'});
   if(!typedLeReport(typedLeSeed.revision).conforms)
    throw Error('Chromium sh:lessThanOrEquals must accept equal wide-integer snapshot values');
   const typedLeGraph={...typedLeScope,schemaRevision:typedLeAdoption.schemaRevision,
    dataRevision:typedLeSeed.revision,from:10,to:20};
   const typedLeGood=write('ontologyGraphWrite',{...typedLeGraph,edits:[
    ['create','typed-le-invoice','typed-le-equal-write',{
     'typed-le-start':typedLeScalar('9007199254740993'),'typed-le-end':typedLeScalar('9007199254740993')}]
   ]});
   if(!typedLeReport(typedLeGood.revision,15).conforms)
    throw Error('Chromium sh:lessThanOrEquals graph write must accept equality');
   const typedLeRejected=write('ontologyGraphWrite',{...typedLeGraph,dataRevision:typedLeGood.revision,
    from:20,to:30,edits:[['create','typed-le-invoice','typed-le-greater-write',{
     'typed-le-start':typedLeScalar('9007199254740994'),'typed-le-end':typedLeScalar('9007199254740993')}]]},409);
   if(typedLeRejected.outcome!=='rejected: ontology graph constraint'||
      client(c,{op:'query',at:25,plan:{op:'scan',table:typedLeTable,key:'typed-le-greater-write'}}).rows.length)
    throw Error('Chromium sh:lessThanOrEquals must atomically reject a greater wide integer');
   const patternModel=iri('typed-pattern-model'),patternShapes=iri('typed-pattern-shapes');
   const patternTerms=[
    [iri('typed-pattern-order'),type,'<'+owl+'Class>',patternModel],
    [iri('typed-pattern-code'),type,'<'+owl+'DatatypeProperty>',patternModel],
    [iri('typed-pattern-code'),'<'+rdfs+'domain>',iri('typed-pattern-order'),patternModel],
    [iri('typed-pattern-code'),'<'+rdfs+'range>','<'+xs+'string>',patternModel],
    [iri('typed-pattern-symbol'),type,'<'+owl+'DatatypeProperty>',patternModel],
    [iri('typed-pattern-symbol'),'<'+rdfs+'domain>',iri('typed-pattern-order'),patternModel],
    [iri('typed-pattern-symbol'),'<'+rdfs+'range>','<'+xs+'string>',patternModel],
    [iri('typed-pattern-shape'),type,'<'+sh+'NodeShape>',patternShapes],
    [iri('typed-pattern-shape'),'<'+sh+'targetClass>',iri('typed-pattern-order'),patternShapes],
    [iri('typed-pattern-shape'),'<'+sh+'property>','_:typed-pattern-code-shape',patternShapes],
    [iri('typed-pattern-shape'),'<'+sh+'property>','_:typed-pattern-symbol-shape',patternShapes],
    ['_:typed-pattern-code-shape',type,'<'+sh+'PropertyShape>',patternShapes],
    ['_:typed-pattern-code-shape','<'+sh+'path>',iri('typed-pattern-code'),patternShapes],
    ['_:typed-pattern-code-shape','<'+sh+'pattern>','"[A-Z]+-?[0-9]*"^^<'+xs+'string>',patternShapes],
    ['_:typed-pattern-symbol-shape',type,'<'+sh+'PropertyShape>',patternShapes],
    ['_:typed-pattern-symbol-shape','<'+sh+'path>',iri('typed-pattern-symbol'),patternShapes],
    ['_:typed-pattern-symbol-shape','<'+sh+'pattern>','"^.$"^^<'+xs+'string>',patternShapes]
   ].map(line=>line.join(' ')+' .').join('\n');
   const patternScope={tenant:'A',catalog:'browser-string-pattern',version:'v1'};
   const nestedPattern=stageTypedShape('pattern-nested-class','browser-pattern-nested',
    patternTerms.replace('[A-Z]+-?[0-9]*',()=> '^[a-z-[aeiou]]+$'));
   if(nestedPattern.supported)throw Error('Chromium SHACL nested character classes must be rejected');
   for(const [label,pattern] of [
    ['alternation','^AB|CD$'],['counted-repeat','^[A-Z]{2}$'],
    ['class-escape','^['+String.fromCharCode(92).repeat(2)+'d]+$'],
    ['non-ascii','^[é]+$'],['over-limit','A'.repeat(129)]
   ]){
    const unsupported=stageTypedShape('pattern-'+label,'browser-pattern-'+label,
     patternTerms.replace('[A-Z]+-?[0-9]*',()=>pattern));
    if(unsupported.supported)throw Error('Chromium SHACL pattern profile accepted '+label);
   }
   const pattern128=stageTypedShape('pattern-128-boundary','browser-pattern-128',
    patternTerms.replace('[A-Z]+-?[0-9]*',()=> 'A'.repeat(128)));
   if(!pattern128.supported)throw Error('Chromium SHACL pattern profile rejected a 128-byte pattern');
   const patternPreview=stageTypedShape('typed-pattern','browser-string-pattern',patternTerms);
   if(!patternPreview.supported||
      patternPreview.shapes.find(shape=>shape.property==='typed-pattern-code')?.pattern!=='[A-Z]+-?[0-9]*'||
      patternPreview.shapes.find(shape=>shape.property==='typed-pattern-symbol')?.pattern!=='^.$')
    throw Error('Chromium bounded SHACL string pattern compile response: '+JSON.stringify(patternPreview));
   const patternDraft={tenant:'A',draft:'typed-pattern'};
   for(const op of ['ontologyValidate','ontologyReview','ontologyPublish'])write(op,patternDraft);
   const patternSchemaDraft={tenant:'A',draft:'typed-pattern-schema'};
   write('ontologySchemaDraft',{...patternScope,...patternSchemaDraft,parts:0});
   const patternPlan=client(c,{op:'ontologySchemaPreview',...patternSchemaDraft});
   const patternAdoption=write('ontologySchemaApply',{...patternSchemaDraft,base:patternPlan.base});
   const patternClass=patternPlan.classes['typed-pattern-order'];
   const patternTable=patternClass.relation;
   const patternReport=(revision,at=5)=>client(c,{op:'ontologyValidateSnapshot',...patternScope,revision,at,facts:'asserted'});
   const patternSeed=write('ontologyGraphWrite',{...patternScope,schemaRevision:patternAdoption.schemaRevision,
    dataRevision:patternAdoption.schemaRevision,from:0,to:20,edits:[
     ['create','typed-pattern-order','pattern-valid',{'typed-pattern-code':'prefixAB-12suffix','typed-pattern-symbol':'🙂'}]
    ]});
   if(!patternReport(patternSeed.revision).conforms)
    throw Error('Chromium SHACL pattern should accept a matching snapshot value');
   const patternDotGraph={...patternScope,schemaRevision:patternAdoption.schemaRevision,
    dataRevision:patternSeed.revision,from:10,to:20};
   for(const lineBreak of ['\n','\r']){
    const dotRejected=write('ontologyGraphWrite',{...patternDotGraph,edits:[
     ['correct','typed-pattern-order','pattern-valid',{'typed-pattern-code':'prefixAB-12suffix','typed-pattern-symbol':lineBreak}]
    ]},409);
    if(dotRejected.outcome!=='rejected: ontology graph constraint'||
       !patternReport(dotRejected.revision,15).conforms)
     throw Error('Chromium SHACL dot must reject LF and CR atomically');
   }
   const patternRejected=write('ontologyGraphWrite',{...patternScope,schemaRevision:patternAdoption.schemaRevision,
    dataRevision:patternSeed.revision,from:20,to:30,edits:[
     ['create','typed-pattern-order','pattern-invalid',{'typed-pattern-code':'prefixab-12suffix','typed-pattern-symbol':'🙂'}]
    ]},409);
   if(patternRejected.outcome!=='rejected: ontology graph constraint'||
      !patternReport(patternRejected.revision,25).conforms||
      client(c,{op:'query',at:25,plan:{op:'scan',table:patternTable,key:'pattern-invalid'}}).rows.length)
    throw Error('Chromium SHACL pattern atomic graph-write rejection failed');
   const patternCorrected=write('ontologyGraphWrite',{...patternScope,schemaRevision:patternAdoption.schemaRevision,
    dataRevision:patternSeed.revision,from:20,to:30,edits:[
     ['create','typed-pattern-order','pattern-corrected',{'typed-pattern-code':'prefixCD34suffix','typed-pattern-symbol':'🙂'}]
    ]});
   if(!patternReport(patternCorrected.revision,25).conforms||
      patternReport(patternCorrected.revision,5).conforms!==patternReport(patternSeed.revision,5).conforms)
    throw Error('Chromium SHACL pattern temporal snapshot behavior failed');
   console.log('PASS: Chromium bounded SHACL string pattern unanchored search, snapshots and atomic graph writes');
   const quantifierTerms=patternTerms.replace('[A-Z]+-?[0-9]*',()=> '^[A-Z]+-?[0-9]*$');
   const quantifierPreview=stageTypedShape('pattern-quantifiers','browser-pattern-quantifiers',quantifierTerms);
   if(!quantifierPreview.supported||
      quantifierPreview.shapes.find(shape=>shape.property==='typed-pattern-code')?.pattern!=='^[A-Z]+-?[0-9]*$')
    throw Error('Chromium anchored SHACL quantifier profile compile failed: '+JSON.stringify(quantifierPreview));
   const quantifierScope={tenant:'A',catalog:'browser-pattern-quantifiers',version:'v1'};
   const quantifierDraft={tenant:'A',draft:'pattern-quantifiers'};
   for(const op of ['ontologyValidate','ontologyReview','ontologyPublish'])write(op,quantifierDraft);
   const quantifierSchemaDraft={tenant:'A',draft:'browser-pattern-quantifier-schema'};
   write('ontologySchemaDraft',{...quantifierScope,...quantifierSchemaDraft,parts:0});
   const quantifierPlan=client(c,{op:'ontologySchemaPreview',...quantifierSchemaDraft});
   const quantifierSchema=write('ontologySchemaApply',{...quantifierSchemaDraft,base:quantifierPlan.base});
   let quantifierRevision=quantifierSchema.schemaRevision;
   const quantifierReport=(revision,at=5)=>client(c,{op:'ontologyValidateSnapshot',...quantifierScope,revision,at,facts:'asserted'});
   const quantifierWrite=(key,value,expected=200)=>{
    const receipt=write('ontologyGraphWrite',{...quantifierScope,schemaRevision:quantifierSchema.schemaRevision,
     dataRevision:quantifierRevision,from:0,to:20,edits:[
      ['create','typed-pattern-order',key,{'typed-pattern-code':value,'typed-pattern-symbol':'🙂'}]
     ]},expected);
    if(expected===200){
     quantifierRevision=receipt.revision;
     if(!quantifierReport(quantifierRevision).conforms)throw Error('Chromium SHACL quantifier rejected '+value);
    }else if(receipt.outcome!=='rejected: ontology graph constraint'||
             !quantifierReport(receipt.revision).conforms)
     throw Error('Chromium SHACL quantifier failed to reject '+value);
   };
   for(const [key,value] of [['zero-digits','AB'],['one-hyphen','A-7'],
    ['many-repetitions','ABC123'],['optional-hyphen','ABC-123']])quantifierWrite(key,value);
   for(const [key,value] of [['missing-plus','7'],['invalid-suffix','ABCx123'],
    ['repeated-optional','ABC--123']])quantifierWrite(key,value,409);
   console.log('PASS: Chromium SHACL pattern quantifier semantics including zero digits, optional hyphen and rejection');
   const rdfNs='http://www.w3.org/1999/02/22-rdf-syntax-ns#';
   const orModel=iri('or-model'),orShapes=iri('or-shapes');
   const orTerms=[
    [iri('or-order'),type,'<'+owl+'Class>',orModel],
    [iri('or-party'),type,'<'+owl+'Class>',orModel],
    [iri('or-person'),type,'<'+owl+'Class>',orModel],
    [iri('or-person'),'<'+rdfs+'subClassOf>',iri('or-party'),orModel],
    [iri('or-organization'),type,'<'+owl+'Class>',orModel],
    [iri('or-organization'),'<'+rdfs+'subClassOf>',iri('or-party'),orModel],
    [iri('or-hybrid'),type,'<'+owl+'Class>',orModel],
    [iri('or-hybrid'),'<'+rdfs+'subClassOf>',iri('or-person'),orModel],
    [iri('or-hybrid'),'<'+rdfs+'subClassOf>',iri('or-organization'),orModel],
    [iri('or-customer'),type,'<'+owl+'ObjectProperty>',orModel],
    [iri('or-customer'),'<'+rdfs+'domain>',iri('or-order'),orModel],
    [iri('or-customer'),'<'+rdfs+'range>',iri('or-party'),orModel],
    [iri('or-customer-of'),type,'<'+owl+'ObjectProperty>',orModel],
    [iri('or-customer-of'),'<'+rdfs+'domain>',iri('or-party'),orModel],
    [iri('or-customer-of'),'<'+rdfs+'range>',iri('or-order'),orModel],
    [iri('or-customer-of'),'<'+owl+'inverseOf>',iri('or-customer'),orModel],
    [iri('or-rule'),type,'<'+sh+'NodeShape>',orShapes],
    [iri('or-rule'),'<'+sh+'targetClass>',iri('or-order'),orShapes],
    [iri('or-rule'),'<'+sh+'property>','_:or-customer-shape',orShapes],
    ['_:or-customer-shape',type,'<'+sh+'PropertyShape>',orShapes],
    ['_:or-customer-shape','<'+sh+'path>',iri('or-customer'),orShapes],
    ['_:or-customer-shape','<'+sh+'or>','_:or-list-1',orShapes],
    ['_:or-customer-shape','<'+sh+'xone>','_:or-list-1',orShapes],
    ['_:or-list-1','<'+rdfNs+'first>','_:or-person-shape',orShapes],
    ['_:or-list-1','<'+rdfNs+'rest>','_:or-list-2',orShapes],
    ['_:or-list-2','<'+rdfNs+'first>','_:or-organization-shape',orShapes],
    ['_:or-list-2','<'+rdfNs+'rest>','<'+rdfNs+'nil>',orShapes],
    ['_:or-person-shape',type,'<'+sh+'NodeShape>',orShapes],
    ['_:or-person-shape','<'+sh+'class>',iri('or-person'),orShapes],
    ['_:or-organization-shape',type,'<'+sh+'NodeShape>',orShapes],
    ['_:or-organization-shape','<'+sh+'class>',iri('or-organization'),orShapes]
   ].map(line=>line.join(' ')+' .').join('\n');
   const orPreview=stageTypedShape('browser-or-profile','browser-shacl-or',orTerms);
   if(!orPreview.supported||orPreview.shapes.length!==1||
      JSON.stringify(orPreview.shapes[0].orClasses)!==JSON.stringify(['or-person','or-organization'])||
      JSON.stringify(orPreview.shapes[0].xoneClasses)!==JSON.stringify(['or-person','or-organization']))
    throw Error('Chromium composed SHACL sh:or/sh:xone compile response: '+JSON.stringify(orPreview));
   const orOnlyTerms=orTerms.split('\n').filter(line=>!line.includes('<'+sh+'xone>')).join('\n');
   const orOnlyPreview=stageTypedShape('browser-or-only-profile','browser-shacl-or-only',orOnlyTerms);
   if(!orOnlyPreview.supported||orOnlyPreview.shapes.length!==1||
      JSON.stringify(orOnlyPreview.shapes[0].orClasses)!==JSON.stringify(['or-person','or-organization'])||
      'xoneClasses' in orOnlyPreview.shapes[0])
    throw Error('Chromium standalone SHACL sh:or compile response: '+JSON.stringify(orOnlyPreview));
   const xoneOnlyTerms=orTerms.split('\n').filter(line=>!line.includes('<'+sh+'or>')).join('\n');
   const xoneOnlyPreview=stageTypedShape('browser-xone-only-profile','browser-shacl-xone-only',xoneOnlyTerms);
   if(!xoneOnlyPreview.supported||xoneOnlyPreview.shapes.length!==1||
      JSON.stringify(xoneOnlyPreview.shapes[0].xoneClasses)!==JSON.stringify(['or-person','or-organization']))
    throw Error('Chromium standalone SHACL sh:xone compilation failed: '+JSON.stringify(xoneOnlyPreview));
   const xoneOnlyScope={tenant:'A',catalog:'browser-shacl-xone-only',version:'v1'};
   const xoneOnlyDraft={tenant:'A',draft:'browser-xone-only-profile'};
   for(const op of ['ontologyValidate','ontologyReview','ontologyPublish'])write(op,xoneOnlyDraft);
   const xoneOnlySchemaDraft={tenant:'A',draft:'browser-xone-only-schema'};
   write('ontologySchemaDraft',{...xoneOnlyScope,...xoneOnlySchemaDraft,parts:0});
   const xoneOnlySchemaPlan=client(c,{op:'ontologySchemaPreview',...xoneOnlySchemaDraft});
   const xoneOnlySchema=write('ontologySchemaApply',{...xoneOnlySchemaDraft,base:xoneOnlySchemaPlan.base});
   let xoneOnlyRevision=xoneOnlySchema.revision;
   const xoneOnlyGraph={...xoneOnlyScope,schemaRevision:xoneOnlySchema.schemaRevision,
    dataRevision:xoneOnlyRevision,from:0,to:30,source:'urn:xone-only:browser'};
   for(const [classId,key] of [
    ['or-order','xone-zero-snapshot-order'],['or-party','xone-zero-snapshot-party'],
    ['or-order','xone-zero-write-order'],['or-party','xone-zero-write-party']
   ]){
    const receipt=write('ontologyGraphWrite',{...xoneOnlyGraph,dataRevision:xoneOnlyRevision,
     edits:[['create',classId,key,{}]]});
    xoneOnlyRevision=receipt.revision;
   }
   const xoneOnlyBad=write('ontologyAssert',{...xoneOnlyScope,assertion:'xone-zero-legacy',
    predicate:'or-customer',subject:'xone-zero-snapshot-order',object:'xone-zero-snapshot-party',
    source:'urn:xone-only:browser',from:0,to:30});
   xoneOnlyRevision=xoneOnlyBad.revision;
   const xoneOnlyReport=(revision,at=5)=>client(c,{op:'ontologyValidateSnapshot',...xoneOnlyScope,
    revision,at,facts:'asserted'});
   const xoneOnlyZero=xoneOnlyReport(xoneOnlyRevision);
   const xoneZeroIssue=xoneOnlyZero.results.find(result=>result.focus==='xone-zero-snapshot-order');
   if(xoneOnlyZero.conforms||!xoneZeroIssue||xoneZeroIssue.component!==sh+'XoneConstraintComponent'||
      xoneZeroIssue.value!=='xone-zero-snapshot-party'||xoneZeroIssue.matchedAlternatives!==0)
    throw Error('Chromium standalone SHACL sh:xone snapshot must reject a zero-match value: '+JSON.stringify(xoneOnlyZero));
   const xoneOnlyRejected=write('ontologyGraphWrite',{...xoneOnlyGraph,dataRevision:xoneOnlyRevision,from:10,to:20,
    edits:[['connect','or-customer','xone-zero-write-edge','xone-zero-write-order','xone-zero-write-party']]},409);
   const xoneAfterReject=xoneOnlyReport(xoneOnlyRejected.revision,15);
   if(xoneOnlyRejected.outcome!=='rejected: ontology graph constraint'||
      xoneAfterReject.results.some(result=>result.focus==='xone-zero-write-order'))
    throw Error('Chromium standalone SHACL sh:xone atomic zero-match rollback failed: '+JSON.stringify(xoneOnlyRejected));
   console.log('PASS: Chromium standalone SHACL sh:xone zero-match snapshot and atomic rollback');
   const andTerms=orTerms.split('\n').filter(line=>!line.includes('<'+sh+'or>')&&!line.includes('<'+sh+'xone>')).join('\n')+
    '\n_:or-customer-shape <'+sh+'and> _:or-list-1 '+orShapes+' .';
   const andPreview=stageTypedShape('browser-and-profile','browser-shacl-and',andTerms);
   if(!andPreview.supported||andPreview.shapes.length!==1||
      JSON.stringify(andPreview.shapes[0].andClasses)!==JSON.stringify(['or-person','or-organization']))
    throw Error('Chromium bounded SHACL sh:and compile response: '+JSON.stringify(andPreview));
   const andScope={tenant:'A',catalog:'browser-shacl-and',version:'v1'};
   const andDraft={tenant:'A',draft:'browser-and-profile'};
   for(const op of ['ontologyValidate','ontologyReview','ontologyPublish'])write(op,andDraft);
   const andSchemaDraft={tenant:'A',draft:'browser-and-schema'};
   write('ontologySchemaDraft',{...andScope,...andSchemaDraft,parts:0});
   const andSchemaPlan=client(c,{op:'ontologySchemaPreview',...andSchemaDraft});
   const andSchema=write('ontologySchemaApply',{...andSchemaDraft,base:andSchemaPlan.base});
   let andRevision=andSchema.revision;
   const andGraph={...andScope,schemaRevision:andSchema.schemaRevision,dataRevision:andRevision,
    from:0,to:30,source:'urn:and:browser'};
   for(const [classId,key] of [
    ['or-order','and-zero-order'],['or-order','and-write-order'],
    ['or-party','and-zero'],['or-party','and-multi'],['or-hybrid','and-multi']
   ]){
    const receipt=write('ontologyGraphWrite',{...andGraph,dataRevision:andRevision,
     edits:[['create',classId,key,{}]]});
    andRevision=receipt.revision;
   }
   const andZero=write('ontologyAssert',{...andScope,assertion:'and-zero-legacy',
    predicate:'or-customer',subject:'and-zero-order',object:'and-zero',
    source:'urn:and:browser',from:0,to:30});
   andRevision=andZero.revision;
   const andMulti=write('ontologyAssert',{...andScope,assertion:'and-multi-legacy',
    predicate:'or-customer',subject:'and-write-order',object:'and-multi',
    source:'urn:and:browser',from:0,to:30});
   andRevision=andMulti.revision;
   const andReport=(revision,at=5)=>client(c,{op:'ontologyValidateSnapshot',...andScope,
    revision,at,facts:'asserted'});
   const andInitial=andReport(andRevision);
   const andIssue=andInitial.results.find(result=>result.focus==='and-zero-order'&&
    result.component===sh+'AndConstraintComponent');
   if(andInitial.conforms||!andIssue||andIssue.value!=='and-zero'||
      andIssue.matchedClasses!==0||
      andInitial.results.some(result=>result.focus==='and-write-order'&&
       result.component===sh+'AndConstraintComponent'))
    throw Error('Chromium SHACL sh:and must reject zero matches and accept subclass closure with two matches: '+JSON.stringify(andInitial));
   const andRejectedEdge=write('ontologyGraphWrite',{...andGraph,dataRevision:andRevision,from:10,to:20,
    edits:[['connect','or-customer','and-invalid-edge','and-write-order','and-zero']]},409);
   if(andRejectedEdge.outcome!=='rejected: ontology graph constraint'||
      andReport(andRejectedEdge.revision,15).results.some(result=>result.focus==='and-write-order'))
    throw Error('Chromium SHACL sh:and edge write did not roll back atomically: '+JSON.stringify(andRejectedEdge));
   const andPartialClass=write('ontologyGraphWrite',{...andGraph,dataRevision:andRevision,from:10,to:20,
    edits:[['create','or-person','and-zero',{}]]},409);
   if(andPartialClass.outcome!=='rejected: ontology graph constraint')
    throw Error('Chromium SHACL sh:and accepted a partial class edit: '+JSON.stringify(andPartialClass));
   const andCompleteClass=write('ontologyGraphWrite',{...andGraph,dataRevision:andRevision,from:10,to:20,
    edits:[['create','or-person','and-zero',{}],['create','or-organization','and-zero',{}]]});
   const andMid=andReport(andCompleteClass.revision,15),andEnd=andReport(andCompleteClass.revision,20);
   const andEndIssue=andEnd.results.find(result=>result.focus==='and-zero-order'&&
    result.component===sh+'AndConstraintComponent');
   if(!andMid.conforms||andMid.results.some(result=>result.focus==='and-zero-order'&&
      result.component===sh+'AndConstraintComponent')||
      !andEndIssue||andEndIssue.matchedClasses!==0)
    throw Error('Chromium SHACL sh:and half-open atomic class edit boundaries failed: '+JSON.stringify({andMid,andEnd}));
   console.log('PASS: Chromium bounded SHACL relationship sh:and zero/two matches, snapshot validation, and atomic edge/class writes');

   const notTerms=orTerms.split('\n').filter(line=>
    !line.includes('<'+sh+'or>')&&!line.includes('<'+sh+'xone>')&&
    !line.includes('_:or-list-')&&!line.includes('_:or-person-shape')&&
    !line.includes('_:or-organization-shape')).join('\n')+'\n'+
    [
     ['_:or-customer-shape','<'+sh+'not>','_:not-organization-shape',orShapes],
     ['_:not-organization-shape','<'+rdfNs+'type>','<'+sh+'NodeShape>',orShapes],
     ['_:not-organization-shape','<'+sh+'class>',iri('or-organization'),orShapes]
    ].map(line=>line.join(' ')+' .').join('\n');
   const notPreview=stageTypedShape('browser-not-profile','browser-shacl-not',notTerms);
   if(!notPreview.supported||notPreview.shapes.length!==1||
      notPreview.shapes[0].notClass!=='or-organization')
    throw Error('Chromium bounded SHACL sh:not compile response: '+JSON.stringify(notPreview));
   const notScope={tenant:'A',catalog:'browser-shacl-not',version:'v1'};
   const notDraft={tenant:'A',draft:'browser-not-profile'};
   for(const op of ['ontologyValidate','ontologyReview','ontologyPublish'])write(op,notDraft);
   const notSchemaDraft={tenant:'A',draft:'browser-not-schema'};
   write('ontologySchemaDraft',{...notScope,...notSchemaDraft,parts:0});
   const notPlan=client(c,{op:'ontologySchemaPreview',...notSchemaDraft});
   const notSchema=write('ontologySchemaApply',{...notSchemaDraft,base:notPlan.base});
   let notRevision=notSchema.revision;
   const notGraph={...notScope,schemaRevision:notSchema.schemaRevision,dataRevision:notRevision,
    from:0,to:30,source:'urn:not:browser'};
   for(const [classId,key] of [
    ['or-order','not-order'],['or-order','not-org-order'],['or-order','not-hybrid-order'],
    ['or-order','not-write-order'],['or-order','not-edge-order'],['or-order','not-empty-order'],['or-order','not-zero-order'],
    ['or-party','not-person'],['or-party','not-organization'],['or-party','not-hybrid'],['or-party','not-plain']
   ]){
    const receipt=write('ontologyGraphWrite',{...notGraph,dataRevision:notRevision,
     edits:[['create',classId,key,{}]]});
    notRevision=receipt.revision;
   }
   for(const [classId,key] of [
    ['or-person','not-person'],['or-organization','not-organization'],['or-hybrid','not-hybrid']
   ]){
    const receipt=write('ontologyGraphWrite',{...notGraph,dataRevision:notRevision,
     edits:[['create',classId,key,{}]]});
    notRevision=receipt.revision;
   }
   for(const [assertion,subject,object,from,to] of [
    ['not-person-legacy','not-order','not-person',0,30],
    ['not-org-legacy','not-org-order','not-organization',0,30],
    ['not-hybrid-legacy','not-hybrid-order','not-hybrid',0,30],
    ['not-temporal-legacy','not-write-order','not-organization',10,20]
   ]){
    const receipt=write('ontologyAssert',{...notScope,assertion,predicate:'or-customer',
     subject,object,source:'urn:not:browser',from,to});
    notRevision=receipt.revision;
   }
   for(const [assertion,subject,object] of [
    ['not-valid-person-write','not-empty-order','not-person'],
    ['not-valid-plain-write','not-empty-order','not-plain']
   ]){
    const receipt=write('ontologyGraphWrite',{...notGraph,dataRevision:notRevision,
     edits:[['connect','or-customer',assertion,subject,object]]});
    notRevision=receipt.revision;
   }
   const permittedNotClass=write('ontologyGraphWrite',{...notGraph,dataRevision:notRevision,
    edits:[['create','or-person','not-plain',{}]]});
   notRevision=permittedNotClass.revision;
   const notReport=(revision,at=5)=>client(c,{op:'ontologyValidateSnapshot',...notScope,revision,at,facts:'asserted'});
   const notInitial=notReport(notRevision);
   const notIssues=notInitial.results.filter(result=>result.component===sh+'NotConstraintComponent');
   if(notInitial.conforms||JSON.stringify(notIssues.map(result=>result.focus).sort())!==
      JSON.stringify(['not-hybrid-order','not-org-order'])||
      JSON.stringify(notIssues.map(result=>result.value).sort())!==
      JSON.stringify(['not-hybrid','not-organization'])||
      notInitial.results.some(result=>['not-empty-order','not-zero-order'].includes(result.focus)))
    throw Error('Chromium SHACL sh:not subclass/empty snapshot failed: '+JSON.stringify(notInitial));
   const notDuring=notReport(notRevision,15);
   if(!notDuring.results.some(result=>result.focus==='not-write-order'&&
      result.component===sh+'NotConstraintComponent'&&result.value==='not-organization'))
    throw Error('Chromium SHACL sh:not temporal violation missing: '+JSON.stringify(notDuring));
   const notAtEnd=notReport(notRevision,20);
   if(notAtEnd.results.some(result=>result.focus==='not-write-order'&&
      result.component===sh+'NotConstraintComponent'))
    throw Error('Chromium SHACL sh:not half-open end boundary failed: '+JSON.stringify(notAtEnd));
   const badNotEdge=write('ontologyGraphWrite',{...notGraph,dataRevision:notRevision,from:10,to:20,
    edits:[['connect','or-customer','not-bad-edge','not-edge-order','not-organization']]},409);
   if(badNotEdge.outcome!=='rejected: ontology graph constraint'||
      notReport(badNotEdge.revision,15).results.some(result=>result.focus==='not-edge-order'&&
       result.component===sh+'NotConstraintComponent'))
    throw Error('Chromium SHACL sh:not atomic edge rejection failed: '+JSON.stringify(badNotEdge));
   const badNotClass=write('ontologyGraphWrite',{...notGraph,dataRevision:notRevision,from:10,to:20,
    edits:[['create','or-organization','not-person',{}]]},409);
   if(badNotClass.outcome!=='rejected: ontology graph constraint'||
      notReport(badNotClass.revision,15).results.some(result=>result.focus==='not-order'&&
       result.component===sh+'NotConstraintComponent'))
    throw Error('Chromium SHACL sh:not atomic linked-class edit rejection failed: '+JSON.stringify(badNotClass));
   console.log('PASS: Chromium bounded SHACL relationship sh:not subclass closure, empty values, snapshots and atomic edge/class writes');

   const composedScope={tenant:'A',catalog:'browser-shacl-or',version:'v1'};
   const composedDraft={tenant:'A',draft:'browser-or-profile'};
   for(const op of ['ontologyValidate','ontologyReview','ontologyPublish'])write(op,composedDraft);
   const composedSchemaDraft={tenant:'A',draft:'browser-or-schema'};
   write('ontologySchemaDraft',{...composedScope,...composedSchemaDraft,parts:0});
   const composedSchemaPlan=client(c,{op:'ontologySchemaPreview',...composedSchemaDraft});
   const composedSchema=write('ontologySchemaApply',{...composedSchemaDraft,base:composedSchemaPlan.base});
   let composedRevision=composedSchema.revision;
   const composedGraph={tenant:'A',catalog:'browser-shacl-or',version:'v1',schemaRevision:composedSchema.schemaRevision,
    dataRevision:composedRevision,from:0,to:30,source:'urn:or:browser'};
   const addComposedEntity=(classId,key)=>{
    const receipt=write('ontologyGraphWrite',{...composedGraph,dataRevision:composedRevision,
     edits:[['create',classId,key,{}]]});
    composedRevision=receipt.revision;
   };
   for(const key of ['bad-order','person-order','org-order','write-order','inferred-order','hybrid-order'])
    addComposedEntity('or-order',key);
   for(const key of ['party-bad','party-person','party-org','party-hybrid'])
    addComposedEntity('or-party',key);
   addComposedEntity('or-person','party-person');
   addComposedEntity('or-organization','party-org');
   addComposedEntity('or-hybrid','party-hybrid');
   const composedBadOrEdge=write('ontologyAssert',{...composedScope,assertion:'bad-or-edge',predicate:'or-customer',
    subject:'bad-order',object:'party-bad',source:'urn:or:browser',from:0,to:30});
   composedRevision=composedBadOrEdge.revision;
   const composedInferredOrEdge=write('ontologyAssert',{...composedScope,assertion:'inferred-or-edge',predicate:'or-customer-of',
    subject:'party-bad',object:'inferred-order',source:'urn:or:browser',from:0,to:30});
   composedRevision=composedInferredOrEdge.revision;
   const composedHybridOrEdge=write('ontologyAssert',{...composedScope,assertion:'hybrid-or-edge',predicate:'or-customer',
    subject:'hybrid-order',object:'party-hybrid',source:'urn:or:browser',from:0,to:30});
   composedRevision=composedHybridOrEdge.revision;
   const composedReport=(revision,at=5,facts='asserted')=>client(c,{op:'ontologyValidateSnapshot',...composedScope,revision,at,facts});
   const composedAssertedReport=composedReport(composedRevision,5,'asserted');
   const composedEntailedReport=composedReport(composedRevision,5,'entailed');
   if(composedAssertedReport.results.some(result=>result.focus==='inferred-order')||
      !composedEntailedReport.results.some(result=>result.focus==='inferred-order'&&
       result.component===sh+'OrConstraintComponent'))
    throw Error('Chromium SHACL sh:or must use the selected asserted or entailed relationship facts');
   const composedBadSnapshot=composedReport(composedRevision);
   if(composedBadSnapshot.conforms||!composedBadSnapshot.results.some(result=>
      result.focus==='bad-order'&&result.value==='party-bad'&&result.component===sh+'OrConstraintComponent'))
    throw Error('Chromium SHACL sh:or snapshot must reject a value in neither class');

   const composedPersonWrite=write('ontologyGraphWrite',{...composedGraph,dataRevision:composedRevision,
    edits:[['connect','or-customer','person-or-write','person-order','party-person']]});
   composedRevision=composedPersonWrite.revision;
   const composedOrganizationWrite=write('ontologyGraphWrite',{...composedGraph,dataRevision:composedRevision,
    edits:[['connect','or-customer','organization-or-write','org-order','party-org']]});
   composedRevision=composedOrganizationWrite.revision;
   const composedHybridResults=composedReport(composedRevision,5).results.filter(result=>result.focus==='hybrid-order');
   if(!composedReport(composedRevision,5).results.some(result=>result.focus==='bad-order')||
      composedReport(composedRevision,5).results.some(result=>result.focus==='person-order'||result.focus==='org-order')||
      composedHybridResults.some(result=>result.component===sh+'OrConstraintComponent')||
      !composedHybridResults.some(result=>result.component===sh+'XoneConstraintComponent'))
    throw Error('Chromium SHACL sh:or and sh:xone must distinguish one match from two matches');
   const composedRejectedXoneWrite=write('ontologyGraphWrite',{...composedGraph,dataRevision:composedRevision,from:10,to:20,
    edits:[['connect','or-customer','hybrid-or-write','write-order','party-hybrid']]},409);
   if(composedRejectedXoneWrite.outcome!=='rejected: ontology graph constraint'||
      composedReport(composedRejectedXoneWrite.revision,15).results.some(result=>result.focus==='write-order'&&result.value==='party-hybrid'))
    throw Error('Chromium SHACL sh:xone must reject overlapping alternatives atomically');
   const composedRejectedXoneClass=write('ontologyGraphWrite',{...composedGraph,dataRevision:composedRevision,from:10,to:20,
    edits:[['create','or-person','party-org',{}]]},409);
   if(composedRejectedXoneClass.outcome!=='rejected: ontology graph constraint'||
      composedReport(composedRejectedXoneClass.revision,15).results.some(result=>
       result.focus==='org-order'&&result.component===sh+'XoneConstraintComponent'))
    throw Error('Chromium SHACL sh:xone must reject class changes that create overlap atomically');
   const composedRejectedOrWrite=write('ontologyGraphWrite',{...composedGraph,dataRevision:composedRevision,from:10,to:20,
    edits:[['connect','or-customer','invalid-or-write','person-order','party-bad']]},409);
   if(composedRejectedOrWrite.outcome!=='rejected: ontology graph constraint'||
      composedReport(composedRejectedOrWrite.revision,15).results.some(result=>result.focus==='person-order'))
    throw Error('Chromium SHACL sh:or graph write must reject atomically');
   const composedClassifiedOr=write('ontologyGraphWrite',{...composedGraph,dataRevision:composedRevision,from:10,to:20,
    edits:[['create','or-person','party-bad',{}]]});
   if(composedReport(composedClassifiedOr.revision,15).results.some(result=>result.focus==='bad-order')||
      !composedReport(composedClassifiedOr.revision,20).results.some(result=>result.focus==='bad-order'))
    throw Error('Chromium SHACL sh:or must recheck staged class membership at half-open boundaries');
   console.log('PASS: Chromium bounded SHACL sh:or/sh:xone class alternatives, temporal snapshots and atomic edge/class writes');
   const orScope={tenant:'A',catalog:'browser-shacl-or-only',version:'v1'};
   const orDraft={tenant:'A',draft:'browser-or-only-profile'};
   for(const op of ['ontologyValidate','ontologyReview','ontologyPublish'])write(op,orDraft);
   const orSchemaDraft={tenant:'A',draft:'browser-or-only-schema'};
   write('ontologySchemaDraft',{...orScope,...orSchemaDraft,parts:0});
   const orSchemaPlan=client(c,{op:'ontologySchemaPreview',...orSchemaDraft});
   const orSchema=write('ontologySchemaApply',{...orSchemaDraft,base:orSchemaPlan.base});
   let orRevision=orSchema.revision;
   const orGraph={tenant:'A',catalog:'browser-shacl-or-only',version:'v1',schemaRevision:orSchema.schemaRevision,
    dataRevision:orRevision,from:0,to:30,source:'urn:or:browser'};
   const addOrEntity=(classId,key)=>{
    const receipt=write('ontologyGraphWrite',{...orGraph,dataRevision:orRevision,
     edits:[['create',classId,key,{}]]});
    orRevision=receipt.revision;
   };
   for(const key of ['bad-order','person-order','org-order','write-order','inferred-order','hybrid-order'])
    addOrEntity('or-order',key);
   for(const key of ['party-bad','party-person','party-org','party-hybrid'])
    addOrEntity('or-party',key);
   addOrEntity('or-person','party-person');
   addOrEntity('or-organization','party-org');
   addOrEntity('or-hybrid','party-hybrid');
   const badOrEdge=write('ontologyAssert',{...orScope,assertion:'bad-or-edge',predicate:'or-customer',
    subject:'bad-order',object:'party-bad',source:'urn:or:browser',from:0,to:30});
   orRevision=badOrEdge.revision;
   const inferredOrEdge=write('ontologyAssert',{...orScope,assertion:'inferred-or-edge',predicate:'or-customer-of',
    subject:'party-bad',object:'inferred-order',source:'urn:or:browser',from:0,to:30});
   orRevision=inferredOrEdge.revision;
   const hybridOrEdge=write('ontologyAssert',{...orScope,assertion:'hybrid-or-edge',predicate:'or-customer',
    subject:'hybrid-order',object:'party-hybrid',source:'urn:or:browser',from:0,to:30});
   orRevision=hybridOrEdge.revision;
   const orReport=(revision,at=5,facts='asserted')=>client(c,{op:'ontologyValidateSnapshot',...orScope,revision,at,facts});
   const assertedOrReport=orReport(orRevision,5,'asserted');
   const entailedOrReport=orReport(orRevision,5,'entailed');
   if(assertedOrReport.results.some(result=>result.focus==='inferred-order')||
      !entailedOrReport.results.some(result=>result.focus==='inferred-order'&&
       result.component===sh+'OrConstraintComponent'))
    throw Error('Chromium SHACL sh:or must use the selected asserted or entailed relationship facts');
   const badOrSnapshot=orReport(orRevision);
   if(badOrSnapshot.conforms||!badOrSnapshot.results.some(result=>
      result.focus==='bad-order'&&result.value==='party-bad'&&result.component===sh+'OrConstraintComponent'))
    throw Error('Chromium SHACL sh:or snapshot must reject a value in neither class');

   const personOrWrite=write('ontologyGraphWrite',{...orGraph,dataRevision:orRevision,
    edits:[['connect','or-customer','person-or-write','person-order','party-person']]});
   orRevision=personOrWrite.revision;
   const organizationOrWrite=write('ontologyGraphWrite',{...orGraph,dataRevision:orRevision,
    edits:[['connect','or-customer','organization-or-write','org-order','party-org']]});
   orRevision=organizationOrWrite.revision;
   const hybridOrResults=orReport(orRevision,5).results.filter(result=>result.focus==='hybrid-order');
   if(!orReport(orRevision,5).results.some(result=>result.focus==='bad-order')||
      orReport(orRevision,5).results.some(result=>result.focus==='person-order'||result.focus==='org-order')||
      hybridOrResults.some(result=>result.component===sh+'OrConstraintComponent'))
    throw Error('Chromium standalone SHACL sh:or must accept one or overlapping matches');
   const overlappingOrWrite=write('ontologyGraphWrite',{...orGraph,dataRevision:orRevision,from:10,to:20,
    edits:[['connect','or-customer','hybrid-or-write','write-order','party-hybrid']]});
   orRevision=overlappingOrWrite.revision;
   if(orReport(orRevision,15).results.some(result=>result.focus==='write-order'&&
      result.component===sh+'OrConstraintComponent'))
    throw Error('Chromium standalone SHACL sh:or must accept a staged overlapping match');
   const overlappingOrClass=write('ontologyGraphWrite',{...orGraph,dataRevision:orRevision,from:10,to:20,
    edits:[['create','or-person','party-org',{}]]});
   orRevision=overlappingOrClass.revision;
   if(orReport(orRevision,15).results.some(result=>
      result.focus==='org-order'&&result.component===sh+'OrConstraintComponent'))
    throw Error('Chromium standalone SHACL sh:or must accept a linked class change that overlaps alternatives');
   const rejectedOrWrite=write('ontologyGraphWrite',{...orGraph,dataRevision:orRevision,from:10,to:20,
    edits:[['connect','or-customer','invalid-or-write','person-order','party-bad']]},409);
   if(rejectedOrWrite.outcome!=='rejected: ontology graph constraint'||
      orReport(rejectedOrWrite.revision,15).results.some(result=>result.focus==='person-order'))
    throw Error('Chromium SHACL sh:or graph write must reject atomically');
   const classAndEdgeRollback=write('ontologyGraphWrite',{...orGraph,dataRevision:orRevision,
    edits:[['create','or-order','class-rollback-order',{}],
     ['connect','or-customer','class-rollback-edge','class-rollback-order','party-bad']]},409);
   const classRollbackRows=client(c,{op:'query',at:15,plan:{op:'scan',
    table:orSchemaPlan.classes['or-order'].relation,key:'class-rollback-order'}});
   if(classAndEdgeRollback.outcome!=='rejected: ontology graph constraint'||classRollbackRows.rows.length)
    throw Error('Chromium standalone SHACL sh:or class-and-edge rollback failed: '+JSON.stringify({classAndEdgeRollback,classRollbackRows}));
   const orExport=client(c,{op:'ontologyExport',...orScope,format:'nquads-v1'}).document;
   const orRoundtrip=stageTypedShape('browser-or-only-roundtrip','browser-shacl-or-only-roundtrip',orExport);
   if(!orRoundtrip.supported||JSON.stringify(orRoundtrip.shapes)!==JSON.stringify(orOnlyPreview.shapes))
    throw Error('Chromium standalone SHACL sh:or RDF round trip changed its alternatives: '+JSON.stringify(orRoundtrip));
   const classifiedOr=write('ontologyGraphWrite',{...orGraph,dataRevision:orRevision,from:10,to:20,
    edits:[['create','or-person','party-bad',{}]]});
   if(orReport(classifiedOr.revision,15).results.some(result=>result.focus==='bad-order')||
      !orReport(classifiedOr.revision,20).results.some(result=>result.focus==='bad-order'))
    throw Error('Chromium SHACL sh:or must recheck staged class membership at half-open boundaries');
   console.log('PASS: Chromium standalone SHACL sh:or zero/one/overlapping matches, temporal snapshots, rollback and RDF round trip');
   const equalsModel=iri('equals-model'),equalsShapes=iri('equals-shapes');
   const equalsTerms=[
    [iri('equals-order'),type,'<'+owl+'Class>',equalsModel],
    [iri('equals-supplier'),type,'<'+owl+'Class>',equalsModel],
    [iri('equals-left'),type,'<'+owl+'ObjectProperty>',equalsModel],
    [iri('equals-left'),'<'+rdfs+'domain>',iri('equals-order'),equalsModel],
    [iri('equals-left'),'<'+rdfs+'range>',iri('equals-supplier'),equalsModel],
    [iri('equals-right'),type,'<'+owl+'ObjectProperty>',equalsModel],
    [iri('equals-right'),'<'+rdfs+'domain>',iri('equals-order'),equalsModel],
    [iri('equals-right'),'<'+rdfs+'range>',iri('equals-supplier'),equalsModel],
    [iri('equals-rule'),type,'<'+sh+'NodeShape>',equalsShapes],
    [iri('equals-rule'),'<'+sh+'targetClass>',iri('equals-order'),equalsShapes],
    [iri('equals-rule'),'<'+sh+'property>','_:equals-property',equalsShapes],
    ['_:equals-property','<'+sh+'path>',iri('equals-left'),equalsShapes],
    ['_:equals-property','<'+sh+'equals>',iri('equals-right'),equalsShapes]
   ].map(line=>line.join(' ')+' .').join('\n');
   const equalsScope={tenant:'A',catalog:'browser-equals',version:'v1'};
   const equalsDraft={tenant:'A',draft:'browser-equals'};
   const equalsBytes=new TextEncoder().encode(equalsTerms);
   write('ontologyDraft',{...equalsScope,...equalsDraft,format:'nquads-v1',source:'urn:equals:browser',
    parts:Math.ceil(equalsBytes.length/96)});
   for(let index=0;index*96<equalsBytes.length;index++){
    const hex=Array.from(equalsBytes.slice(index*96,(index+1)*96),b=>b.toString(16).padStart(2,'0')).join('');
    write('ontologyPart',{...equalsDraft,index,hex});
   }
   for(const op of ['ontologyValidate','ontologyReview','ontologyPublish'])write(op,equalsDraft);
   const equalsSchemaDraft={tenant:'A',draft:'browser-equals-schema'};
   write('ontologySchemaDraft',{...equalsScope,...equalsSchemaDraft,parts:0});
   const equalsPlan=client(c,{op:'ontologySchemaPreview',...equalsSchemaDraft});
   const equalsAdoption=write('ontologySchemaApply',{...equalsSchemaDraft,base:equalsPlan.base});
   const equalsBaseline=write('ontologyGraphWrite',{...equalsScope,schemaRevision:equalsAdoption.schemaRevision,
    dataRevision:equalsAdoption.schemaRevision,from:0,to:20,edits:[
     ['create','equals-order','o',{}],
     ['create','equals-supplier','a',{}],
     ['create','equals-supplier','b',{}]
    ]});
   const equalsReport=(revision,at=5)=>client(c,{op:'ontologyValidateSnapshot',...equalsScope,revision,at,facts:'asserted'});
   if(!equalsReport(equalsBaseline.revision).conforms)throw Error('Chromium SHACL equals empty sets should match');
   const equalsLeft=write('ontologyAssert',{...equalsScope,assertion:'equals-left-a',predicate:'equals-left',
    subject:'o',object:'a',source:'urn:equals:browser',from:0,to:20});
   const onlyLeft=equalsReport(equalsLeft.revision);
   if(onlyLeft.conforms||onlyLeft.results.length!==1||
      onlyLeft.results[0].component!==sh+'EqualsConstraintComponent'||
      onlyLeft.results[0].value!=='a')
    throw Error('Chromium SHACL equals empty-versus-nonempty mismatch failed '+JSON.stringify(onlyLeft));
   const equalsRight=write('ontologyAssert',{...equalsScope,assertion:'equals-right-b',predicate:'equals-right',
    subject:'o',object:'b',source:'urn:equals:browser',from:0,to:20});
   const asymmetric=equalsReport(equalsRight.revision);
   if(asymmetric.conforms||asymmetric.results.length!==2||
      new Set(asymmetric.results.map(issue=>issue.value).sort()).size!==2)
    throw Error('Chromium SHACL equals must report values from both asymmetric sets '+JSON.stringify(asymmetric));
   write('ontologyAssert',{...equalsScope,assertion:'equals-right-a',predicate:'equals-right',
    subject:'o',object:'a',source:'urn:equals:browser',from:0,to:20});
   const matched=write('ontologyRetract',{...equalsScope,assertion:'equals-right-b',predicate:'equals-right',
    subject:'o',object:'b',source:'urn:equals:browser',from:0,to:20});
   if(!equalsReport(matched.revision).conforms)throw Error('Chromium SHACL equals matched set failed');
   const equalsTemporal=write('ontologyAssert',{...equalsScope,assertion:'equals-right-temporal',predicate:'equals-right',
    subject:'o',object:'b',source:'urn:equals:browser',from:5,to:10});
   const equalsInside=equalsReport(equalsTemporal.revision,5),equalsOutside=equalsReport(equalsTemporal.revision,10);
   if(equalsInside.conforms||equalsInside.results.length!==1||equalsInside.results[0].value!=='b'||
      !equalsOutside.conforms||!equalsReport(equalsTemporal.revision,4).conforms)
    throw Error('Chromium SHACL equals half-open temporal validation failed '+JSON.stringify({inside:equalsInside,outside:equalsOutside}));
   const equalsGraph={...equalsScope,schemaRevision:equalsAdoption.schemaRevision,dataRevision:equalsTemporal.revision,
    from:10,to:15,source:'urn:equals:browser:atomic'};
   const equalsRejected=write('ontologyGraphWrite',{...equalsGraph,edits:[
    ['connect','equals-right','equals-right-b-at-10','o','b']
   ]},409);
   if(equalsRejected.outcome!=='rejected: ontology graph constraint'||!equalsReport(equalsRejected.revision,12).conforms)
    throw Error('Chromium atomic SHACL equals rollback failed');
   const equalsFixed=write('ontologyGraphWrite',{...equalsGraph,edits:[
    ['disconnect','equals-left','equals-left-a','o','a'],
    ['connect','equals-left','equals-left-b-at-10','o','b'],
    ['disconnect','equals-right','equals-right-a','o','a'],
    ['connect','equals-right','equals-right-b-at-10','o','b']
   ]});
   if(!equalsReport(equalsFixed.revision,12).conforms||equalsReport(equalsFixed.revision,9).conforms||
      !equalsReport(equalsFixed.revision,15).conforms||!equalsReport(matched.revision,12).conforms)
    throw Error('Chromium SHACL equals temporal correction or history preservation failed');
   console.log('PASS: Chromium SHACL equals symmetric value-set reporting, bitemporal snapshots and atomic graph writes');

   const closedModel=iri('closed-model'),closedShapes=iri('closed-shapes');
   const closedRdf=[
    [iri('closed-parent-order'),type,'<'+owl+'Class>',closedModel],
    [iri('closed-order'),type,'<'+owl+'Class>',closedModel],
    [iri('closed-order'),'<'+rdfs+'subClassOf>',iri('closed-parent-order'),closedModel],
    [iri('closed-independent-owner'),type,'<'+owl+'Class>',closedModel],
    [iri('closed-mixed-order'),type,'<'+owl+'Class>',closedModel],
    [iri('closed-mixed-order'),'<'+rdfs+'subClassOf>',iri('closed-order'),closedModel],
    [iri('closed-mixed-order'),'<'+rdfs+'subClassOf>',iri('closed-independent-owner'),closedModel],
    [iri('closed-supplier'),type,'<'+owl+'Class>',closedModel],
    [iri('closed-approved'),type,'<'+owl+'DatatypeProperty>',closedModel],
    [iri('closed-approved'),'<'+rdfs+'domain>',iri('closed-order'),closedModel],
    [iri('closed-approved'),'<'+rdfs+'range>','<'+xs+'string>',closedModel],
    [iri('closed-private'),type,'<'+owl+'DatatypeProperty>',closedModel],
    [iri('closed-private'),'<'+rdfs+'domain>',iri('closed-parent-order'),closedModel],
    [iri('closed-private'),'<'+rdfs+'range>','<'+xs+'string>',closedModel],
    [iri('closed-independent-note'),type,'<'+owl+'DatatypeProperty>',closedModel],
    [iri('closed-independent-note'),'<'+rdfs+'domain>',iri('closed-independent-owner'),closedModel],
    [iri('closed-independent-note'),'<'+rdfs+'range>','<'+xs+'string>',closedModel],
    [iri('closed-active'),type,'<'+owl+'DatatypeProperty>',closedModel],
    [iri('closed-active'),'<'+rdfs+'domain>',iri('closed-order'),closedModel],
    [iri('closed-active'),'<'+rdfs+'range>','<'+xs+'boolean>',closedModel],
    [iri('closed-approved-link'),type,'<'+owl+'ObjectProperty>',closedModel],
    [iri('closed-approved-link'),'<'+rdfs+'domain>',iri('closed-parent-order'),closedModel],
    [iri('closed-approved-link'),'<'+rdfs+'range>',iri('closed-supplier'),closedModel],
    [iri('closed-private-link'),type,'<'+owl+'ObjectProperty>',closedModel],
    [iri('closed-private-link'),'<'+rdfs+'domain>',iri('closed-parent-order'),closedModel],
    [iri('closed-private-link'),'<'+rdfs+'range>',iri('closed-supplier'),closedModel],
    [iri('closed-parent-open-shape'),type,'<'+sh+'NodeShape>',closedShapes],
    [iri('closed-parent-open-shape'),'<'+sh+'targetClass>',iri('closed-parent-order'),closedShapes],
    [iri('closed-parent-open-shape'),'<'+sh+'property>','_:closed-private-link-shape',closedShapes],
    ['_:closed-private-link-shape','<'+sh+'path>',iri('closed-private-link'),closedShapes],
    ['_:closed-private-link-shape','<'+sh+'class>',iri('closed-supplier'),closedShapes],
    [iri('closed-shape'),type,'<'+sh+'NodeShape>',closedShapes],
    [iri('closed-shape'),'<'+sh+'targetClass>',iri('closed-order'),closedShapes],
    [iri('closed-shape'),'<'+sh+'closed>','"true"^^<'+xs+'boolean>',closedShapes],
    [iri('closed-shape'),'<'+sh+'property>','_:closed-approved-shape',closedShapes],
    ['_:closed-approved-shape','<'+sh+'path>',iri('closed-approved'),closedShapes],
    ['_:closed-approved-shape','<'+sh+'nodeKind>','<'+sh+'Literal>',closedShapes],
    [iri('closed-shape'),'<'+sh+'property>','_:closed-active-shape',closedShapes],
    ['_:closed-active-shape','<'+sh+'path>',iri('closed-active'),closedShapes],
    ['_:closed-active-shape','<'+sh+'nodeKind>','<'+sh+'Literal>',closedShapes],
    [iri('closed-shape'),'<'+sh+'property>','_:closed-approved-link-shape',closedShapes],
    ['_:closed-approved-link-shape','<'+sh+'path>',iri('closed-approved-link'),closedShapes],
    ['_:closed-approved-link-shape','<'+sh+'nodeKind>','<'+sh+'IRI>',closedShapes],
    ['_:closed-active-shape','<'+rdfs+'label>','"Active flag"^^<'+xs+'string>',closedShapes]
   ].map(line=>line.join(' ')+' .').join('\n');
   const closedScope={tenant:'A',catalog:'browser-shacl-closed',version:'v1'};
   const closedPreview=stageTypedShape('browser-closed','browser-shacl-closed',closedRdf);
   if(!closedPreview.supported||!Array.isArray(closedPreview.shapes))
    throw Error('Chromium closed-profile fixture must be supported: '+JSON.stringify(closedPreview));
   const [closedShape]=closedPreview.shapes.filter(shape=>shape.closedProperties);
   if(closedShape.closedProperties.join(',')!=='closed-active,closed-approved,closed-approved-link')
    throw Error('Chromium SHACL closed profile did not pin the adopted allow-list: '+JSON.stringify(closedPreview));
   const closedNodeKinds=Object.fromEntries(closedPreview.shapes.filter(shape=>!shape.closedOnly)
    .map(shape=>[shape.property||shape.predicate,shape.nodeKind]));
   if(closedNodeKinds['closed-approved']!==sh+'Literal'||closedNodeKinds['closed-active']!==sh+'Literal'||
      closedNodeKinds['closed-approved-link']!==sh+'IRI')
    throw Error('Chromium SHACL sh:nodeKind did not preserve the storage-aligned literal/IRI profile: '+
     JSON.stringify(closedNodeKinds));
   const closedWrongLiteralKind=stageTypedShape('browser-closed-wrong-literal-kind','browser-shacl-closed-wrong-literal-kind',
    closedRdf.replace(['_:closed-approved-shape','<'+sh+'nodeKind>','<'+sh+'Literal>',closedShapes].join(' ')+' .',
     ['_:closed-approved-shape','<'+sh+'nodeKind>','<'+sh+'IRI>',closedShapes].join(' ')+' .'));
   if(closedWrongLiteralKind.supported||!closedWrongLiteralKind.diagnostic.includes('sh:Literal for datatype properties'))
    throw Error('Chromium SHACL sh:nodeKind must reject IRI on a datatype property: '+JSON.stringify(closedWrongLiteralKind));
   const closedWrongIriKind=stageTypedShape('browser-closed-wrong-iri-kind','browser-shacl-closed-wrong-iri-kind',
    closedRdf.replace(['_:closed-approved-link-shape','<'+sh+'nodeKind>','<'+sh+'IRI>',closedShapes].join(' ')+' .',
     ['_:closed-approved-link-shape','<'+sh+'nodeKind>','<'+sh+'Literal>',closedShapes].join(' ')+' .'));
   if(closedWrongIriKind.supported||!closedWrongIriKind.diagnostic.includes('sh:IRI for relationship properties'))
    throw Error('Chromium SHACL sh:nodeKind must reject Literal on a relationship property: '+JSON.stringify(closedWrongIriKind));
   const closedUnsupportedNodeKind=stageTypedShape('browser-closed-unsupported-node-kind','browser-shacl-closed-unsupported-node-kind',
    closedRdf.replace(['_:closed-approved-shape','<'+sh+'nodeKind>','<'+sh+'Literal>',closedShapes].join(' ')+' .',
     ['_:closed-approved-shape','<'+sh+'nodeKind>','<'+sh+'BlankNodeOrIRI>',closedShapes].join(' ')+' .'));
   if(closedUnsupportedNodeKind.supported||!closedUnsupportedNodeKind.diagnostic.includes('sh:IRI for relationship properties'))
    throw Error('Chromium SHACL sh:nodeKind must reject mixed RDF node kinds: '+JSON.stringify(closedUnsupportedNodeKind));
   const closedBooleanBound=stageTypedShape('browser-closed-node-kind-boolean-bound','browser-shacl-closed-node-kind-boolean-bound',
    closedRdf+'\n'+['_:closed-active-shape','<'+sh+'minInclusive>','"0.0"^^<'+xs+'decimal>',closedShapes].join(' ')+' .');
   if(closedBooleanBound.supported||!closedBooleanBound.diagnostic.includes('inclusive numeric bounds support only adopted'))
    throw Error('Chromium SHACL nodeKind Literal must not discard numeric bounds on a boolean property: '+
     JSON.stringify(closedBooleanBound));
   const closedNodeShapeKind=stageTypedShape('browser-closed-node-shape-kind','browser-shacl-closed-node-shape-kind',
    closedRdf+'\n'+[iri('closed-shape'),'<'+sh+'nodeKind>','<'+sh+'IRI>',closedShapes].join(' ')+' .');
   if(closedNodeShapeKind.supported||!closedNodeShapeKind.diagnostic.includes('only on a PropertyShape'))
    throw Error('Chromium SHACL sh:nodeKind must reject NodeShape use: '+JSON.stringify(closedNodeShapeKind));
   const inheritedPrivateShape='\n'+[
    [iri('closed-inherited-note-shape'),type,'<'+sh+'NodeShape>',closedShapes],
    [iri('closed-inherited-note-shape'),'<'+sh+'targetClass>',iri('closed-order'),closedShapes],
    [iri('closed-inherited-note-shape'),'<'+sh+'closed>','"true"^^<'+xs+'boolean>',closedShapes],
    [iri('closed-inherited-note-shape'),'<'+sh+'property>','_:closed-inherited-note-property',closedShapes],
    ['_:closed-inherited-note-property','<'+sh+'path>',iri('closed-private'),closedShapes],
    ['_:closed-inherited-note-property','<'+sh+'nodeKind>','<'+sh+'Literal>',closedShapes]
   ].map(line=>line.join(' ')+' .').join('\n');
   const inheritedPrivatePreview=stageTypedShape('browser-closed-inherited-node-kind','browser-shacl-closed-inherited-node-kind',
    closedRdf+inheritedPrivateShape);
   if(!inheritedPrivatePreview.supported||!inheritedPrivatePreview.shapes.some(shape=>
      shape.property==='closed-private'&&shape.nodeKind===sh+'Literal'))
    throw Error('Chromium SHACL closed nodeKind must accept an inherited datatype property: '+
     JSON.stringify(inheritedPrivatePreview));
   const unrelatedPrivateShape=closedRdf+'\n'+[
    [iri('unrelated-note-shape'),type,'<'+sh+'NodeShape>',closedShapes],
    [iri('unrelated-note-shape'),'<'+sh+'targetClass>',iri('closed-independent-owner'),closedShapes],
    [iri('unrelated-note-shape'),'<'+sh+'property>','_:unrelated-note-property',closedShapes],
    ['_:unrelated-note-property','<'+sh+'path>',iri('closed-private'),closedShapes],
    ['_:unrelated-note-property','<'+sh+'nodeKind>','<'+sh+'Literal>',closedShapes]
   ].map(line=>line.join(' ')+' .').join('\n');
   const unrelatedPrivatePreview=stageTypedShape('browser-unrelated-node-kind','browser-shacl-unrelated-node-kind',
    unrelatedPrivateShape);
   if(unrelatedPrivatePreview.supported||!unrelatedPrivatePreview.diagnostic.includes('matching sh:targetClass'))
    throw Error('Chromium SHACL nodeKind must retain exact class matching outside closed profiles: '+
     JSON.stringify(unrelatedPrivatePreview));
   const disabledClosedRdf=closedRdf
    .replace([iri('closed-active'),'<'+rdfs+'range>','<'+xs+'boolean>',closedModel].join(' ')+' .',
             [iri('closed-active'),'<'+rdfs+'range>','<'+xs+'string>',closedModel].join(' ')+' .')
    .replace('"true"^^<'+xs+'boolean>','"false"^^<'+xs+'boolean>')
    .replace([iri('closed-shape'),'<'+sh+'property>','_:closed-active-shape',closedShapes].join(' ')+' .','')
    .replace([iri('closed-shape'),'<'+sh+'property>','_:closed-approved-link-shape',closedShapes].join(' ')+' .','')
    .replace(['_:closed-active-shape','<'+sh+'path>',iri('closed-active'),closedShapes].join(' ')+' .','')
    .replace(['_:closed-active-shape','<'+sh+'nodeKind>','<'+sh+'Literal>',closedShapes].join(' ')+' .','')
    .replace(['_:closed-active-shape','<'+rdfs+'label>','"Active flag"^^<'+xs+'string>',closedShapes].join(' ')+' .','')
    .replace(['_:closed-approved-link-shape','<'+sh+'path>',iri('closed-approved-link'),closedShapes].join(' ')+' .','')
    .replace(['_:closed-approved-link-shape','<'+sh+'nodeKind>','<'+sh+'IRI>',closedShapes].join(' ')+' .','')+'\n'+
    ['_:closed-approved-shape','<'+sh+'datatype>','<'+xs+'string>',closedShapes].join(' ')+' .\n'+
    [iri('closed-shape'),'<'+sh+'ignoredProperties>','_:closed-ignored-properties',closedShapes].join(' ')+' .';
   const disabledClosedPreview=stageTypedShape('browser-closed-disabled','browser-shacl-closed-disabled',disabledClosedRdf);
   if(!disabledClosedPreview.supported||disabledClosedPreview.shapes.some(shape=>shape.closedProperties))
    throw Error('Chromium SHACL sh:closed false must behave as a non-closed shape: '+JSON.stringify(disabledClosedPreview));
   const closedIgnored=closedRdf.replace(
    [iri('closed-shape'),'<'+sh+'property>','_:closed-approved-shape',closedShapes].join(' ')+' .',
    [iri('closed-shape'),'<'+sh+'ignoredProperties>','_:closed-ignored-list',closedShapes].join(' ')+' .\n'+
    [iri('closed-shape'),'<'+sh+'property>','_:closed-approved-shape',closedShapes].join(' ')+' .');
   const ignoredClosed=stageTypedShape('browser-closed-ignored','browser-shacl-closed-ignored',closedIgnored);
   if(ignoredClosed.supported||!ignoredClosed.diagnostic.includes('ignoredProperties'))
    throw Error('Chromium SHACL closed profile must reject ignoredProperties');
   const alternateClosed=closedRdf.replace(
    [iri('closed-shape'),'<'+sh+'targetClass>',iri('closed-order'),closedShapes].join(' ')+' .',
    [iri('closed-shape'),'<'+sh+'targetSubjectsOf>',iri('closed-approved'),closedShapes].join(' ')+' .');
   const alternatePreview=stageTypedShape('browser-closed-alternate','browser-shacl-closed-alternate',alternateClosed);
   if(alternatePreview.supported||!alternatePreview.diagnostic.includes('targetClass'))
    throw Error('Chromium SHACL closed profile must reject alternate targets');
   const duplicateTarget=stageTypedShape('browser-closed-duplicate-target','browser-shacl-closed-duplicate-target',
    closedRdf+'\n'+[iri('closed-shape'),'<'+sh+'targetClass>',iri('closed-order'),closedModel].join(' ')+' .');
   if(duplicateTarget.supported||!duplicateTarget.diagnostic.includes('targetClass declarations must share one graph'))
    throw Error('Chromium SHACL closed profile must reject duplicate cross-graph targetClass');
   const duplicatePath=stageTypedShape('browser-closed-duplicate-path','browser-shacl-closed-duplicate-path',
    closedRdf+'\n'+['_:closed-active-shape','<'+sh+'path>',iri('closed-active'),closedModel].join(' ')+' .');
   if(duplicatePath.supported||!duplicatePath.diagnostic.includes('path declarations must share one graph'))
    throw Error('Chromium SHACL closed profile must reject duplicate cross-graph sh:path');
   write('ontologyValidate',{tenant:'A',draft:'browser-closed'});
   write('ontologyReview',{tenant:'A',draft:'browser-closed'});
   const complexPathClosed=closedRdf.replace(
    ['_:closed-approved-shape','<'+sh+'path>',iri('closed-approved'),closedShapes].join(' ')+' .',
    ['_:closed-approved-shape','<'+sh+'path>','_:closed-complex-path',closedShapes].join(' ')+' .');
   const complexPathPreview=stageTypedShape('browser-closed-complex-path','browser-shacl-closed-complex-path',complexPathClosed);
   if(complexPathPreview.supported||!complexPathPreview.diagnostic.includes('named property IRI'))
    throw Error('Chromium SHACL closed profile must reject non-named paths');
   const nodeTypeTriple=[iri('closed-shape'),type,'<'+sh+'NodeShape>',closedShapes].join(' ')+' .';
   const nodeTypeCrossGraph=stageTypedShape('browser-closed-node-type-cross-graph','browser-shacl-closed-node-type-cross-graph',
    closedRdf.replace(nodeTypeTriple,'')+ '\n' +[iri('closed-shape'),type,'<'+sh+'NodeShape>',closedModel].join(' ')+' .');
   if(nodeTypeCrossGraph.supported||!nodeTypeCrossGraph.diagnostic.includes('NodeShape declaration'))
    throw Error('Chromium SHACL closed profile must reject cross-graph NodeShape declarations');
   const propTypeTriple=['_:closed-approved-shape',type,'<'+sh+'PropertyShape>',closedShapes].join(' ')+' .';
   const propertyTypeCrossGraph=stageTypedShape('browser-closed-property-type-cross-graph','browser-shacl-closed-property-type-cross-graph',
    closedRdf+ '\n' +propTypeTriple.replace('closed-shapes','closed-model'));
   if(propertyTypeCrossGraph.supported||!propertyTypeCrossGraph.diagnostic.includes('PropertyShape declaration'))
    throw Error('Chromium SHACL closed profile must reject cross-graph PropertyShape declarations');
   const closedPublication=write('ontologyPublish',{tenant:'A',draft:'browser-closed'});
   const closedSchemaDraft={tenant:'A',draft:'browser-closed-schema'};
   write('ontologySchemaDraft',{...closedScope,...closedSchemaDraft,parts:0});
   const closedPlan=client(c,{op:'ontologySchemaPreview',...closedSchemaDraft});
   const closedAdoption=write('ontologySchemaApply',{...closedSchemaDraft,base:closedPlan.base});
   const closedClass=closedPlan.classes['closed-order'];
   const closedParent=closedPlan.classes['closed-parent-order'];
   const closedFields=Object.fromEntries(closedClass.properties.map(property=>[property.id,property.field]));
   const closedParentFields=Object.fromEntries(closedParent.properties.map(property=>[property.id,property.field]));
   // Keep each secured write within the replicated command's 512-byte envelope.
   write('secWrite',{changes:[
    {op:'set',table:closedParent.relation,key:'closed-good',from:0,to:30,value:{tenant:'A'}},
    {op:'set',table:closedParent.relation,key:'closed-parent-only',from:0,to:30,value:{tenant:'A'}}
   ]});
   write('secWrite',{changes:[
    {op:'set',table:closedParent.relation,key:'closed-legacy',from:10,to:20,
     value:{tenant:'A',[closedParentFields['closed-private']]:'legacy'}}
   ]});
   write('secWrite',{changes:[
    {op:'set',table:closedClass.relation,key:'closed-legacy',from:10,to:20,
     value:{tenant:'A',[closedFields['closed-approved']]:'ok'}},
    {op:'set',table:closedClass.relation,key:'closed-good',from:0,to:30,
     value:{tenant:'A',[closedFields['closed-approved']]:'ok'}}
   ]});
   const closedLegacy=write('secWrite',{changes:[
    {op:'set',table:closedPlan.classes['closed-supplier'].relation,key:'closed-supplier',from:0,
     value:{tenant:'A'}}
   ]});
   const closedReport=(revision,at)=>client(c,{op:'ontologyValidateSnapshot',...closedScope,revision,at,facts:'asserted'});
   if(!closedReport(closedLegacy.revision,9).conforms)
    throw Error('Chromium SHACL closed profile changed before the excluded interval');
   const closedDuring=closedReport(closedLegacy.revision,15);
   if(closedDuring.conforms||closedDuring.results.length!==1||
      closedDuring.results[0].component!==sh+'ClosedConstraintComponent'||
      closedDuring.results[0].focus!=='closed-legacy'||closedDuring.results[0].property!=='closed-private')
    throw Error('Chromium SHACL closed profile did not report the omitted adopted property: '+JSON.stringify(closedDuring));
   if(!closedReport(closedLegacy.revision,20).conforms)
    throw Error('Chromium SHACL closed profile did not respect the half-open end boundary');
   const closedAllowedEdge=write('ontologyAssert',{...closedScope,predicate:'closed-approved-link',subject:'closed-good',
    assertion:'closed-approved-edge',object:'closed-supplier',source:'urn:closed:browser',from:0,to:30});
   write('secPolicy',{key:'closed-assertion-export',value:{
    effect:'allow',action:'export',role:'security-admin',table:'*',columns:'*'
   }});
   const closedAssertionExport=client(c,{op:'ontologyAssertions',...closedScope,predicate:'closed-approved-link',
    entity:'closed-good',direction:'outgoing',at:15,revision:closedAllowedEdge.revision,format:'nquads-v1'}).document;
   if((closedAssertionExport.match(/AssertionSlice/g)||[]).length!==1)
    throw Error('Chromium assertion export must deduplicate identical rows: '+closedAssertionExport);
   const importClosedAssertions=(document,draftName,base,status=200)=>{
    const bytes=new TextEncoder().encode(document),parts=Math.ceil(bytes.length/96),draft={tenant:'A',draft:draftName};
    write('ontologyAssertionImportDraft',{...closedScope,...draft,format:'nquads-v1',base,parts});
    for(let index=0;index<parts;index++){
     const hex=Array.from(bytes.slice(index*96,(index+1)*96),b=>b.toString(16).padStart(2,'0')).join('');
     write('ontologyAssertionImportPart',{...closedScope,...draft,index,hex});
    }
    return write('ontologyAssertionImportApply',{...closedScope,...draft},status);
   };
   const closedAllowedImport=importClosedAssertions(
    closedAssertionExport,'browser-closed-import-allowed',closedAllowedEdge.revision);
   if(closedAllowedImport.outcome!=='applied')
    throw Error('Chromium closed-profile trusted import rejected an adopted relationship: '+JSON.stringify(closedAllowedImport));
   const closedDeniedDocument=closedAssertionExport
    .split('"closed-approved-link"').join('"closed-private-link"')
    .split('"closed-approved-edge"').join('"closed-private-edge"');
   const closedDeniedImport=importClosedAssertions(closedDeniedDocument,
    'browser-closed-import-denied',closedAllowedImport.revision,409);
   const closedDeniedEdges=client(c,{op:'ontologyAssertions',...closedScope,predicate:'closed-private-link',
    entity:'closed-good',direction:'outgoing',at:15,revision:closedDeniedImport.revision}).rows;
   if(closedDeniedImport.outcome!=='rejected: ontology graph constraint'||
      JSON.stringify(closedReport(closedDeniedImport.revision,15).results)!==
       JSON.stringify(closedReport(closedAllowedImport.revision,15).results)||
      closedDeniedEdges.length)
    throw Error('Chromium closed-profile trusted import did not reject atomically: '+JSON.stringify({
     outcome:closedDeniedImport.outcome,report:closedReport(closedDeniedImport.revision,15).results,
     baseline:closedReport(closedAllowedImport.revision,15).results,deniedEdges:closedDeniedEdges,
     document:closedDeniedDocument
    }));
   const closedInvalidFocusDocument=closedAssertionExport
    .split('"closed-good"').join('"closed-legacy"')
    .split('"closed-approved-edge"').join('"closed-invalid-focus-edge"');
   const closedAllowedOnInvalidFocus=importClosedAssertions(closedInvalidFocusDocument,
    'browser-closed-import-on-invalid-focus',closedAllowedImport.revision,409);
   const closedAllowedInvalidFocusEdges=client(c,{op:'ontologyAssertions',...closedScope,
    predicate:'closed-approved-link',entity:'closed-legacy',direction:'outgoing',at:15,
    revision:closedAllowedOnInvalidFocus.revision}).rows;
   if(closedAllowedOnInvalidFocus.outcome!=='rejected: ontology graph constraint'||
      JSON.stringify(closedReport(closedAllowedOnInvalidFocus.revision,15).results)!==
       JSON.stringify(closedReport(closedLegacy.revision,15).results)||
      closedAllowedInvalidFocusEdges.length)
    throw Error('Chromium closed-profile allowed import bypassed/partially committed an existing focus violation: '+
     JSON.stringify({outcome:closedAllowedOnInvalidFocus.outcome,edges:closedAllowedInvalidFocusEdges}));
   const closedPrivateEdge=write('ontologyAssert',{...closedScope,predicate:'closed-private-link',subject:'closed-legacy',
    assertion:'closed-private-edge',object:'closed-supplier',source:'urn:closed:browser',from:12,to:16});
   const closedEdgeReport=closedReport(closedPrivateEdge.revision,15);
   if(closedEdgeReport.conforms||closedEdgeReport.results.length!==2||
      !closedEdgeReport.results.some(issue=>issue.property==='closed-private-link'&&issue.value==='closed-supplier')||
      closedReport(closedPrivateEdge.revision,17).results.length!==1)
    throw Error('Chromium SHACL closed relationship allow-list or temporal boundary failed');
   const closedGraph={...closedScope,schemaRevision:closedAdoption.schemaRevision,
    dataRevision:closedPrivateEdge.revision,from:10,to:20,source:'urn:closed:browser'};
   const closedWrongKindWrite=write('ontologyGraphWrite',{...closedGraph,from:20,to:25,edits:[
    ['connect','closed-approved-link','closed-wrong-kind-edge','closed-good','not-a-closed-supplier']
   ]},409);
   const closedWrongKindRows=client(c,{op:'ontologyAssertions',...closedScope,predicate:'closed-approved-link',
    entity:'closed-good',direction:'outgoing',at:22,revision:closedWrongKindWrite.revision}).rows;
   if(closedWrongKindWrite.outcome!=='rejected: temporal referential integrity'||
      closedWrongKindRows.some(row=>row.values.assertion==='closed-wrong-kind-edge'))
    throw Error('Chromium SHACL sh:nodeKind relationship writes must retain named endpoint typing: '+
     JSON.stringify({outcome:closedWrongKindWrite.outcome,rows:closedWrongKindRows}));
   const closedRejected=write('ontologyGraphWrite',{...closedGraph,to:20,edits:[
    ['correct','closed-order','closed-legacy',{'closed-approved':'should rollback'}]
   ]},409);
   const closedUnchanged=client(c,{op:'query',revision:closedRejected.revision,at:15,
    plan:{op:'scan',table:closedClass.relation,key:'closed-legacy'}});
   if(closedRejected.outcome!=='rejected: ontology graph constraint'||
      closedUnchanged.rows[0].values[closedFields['closed-approved']]!=='ok'||
      client(c,{op:'query',revision:closedRejected.revision,at:15,
       plan:{op:'scan',table:closedParent.relation,key:'closed-legacy'}}).rows[0].values[closedParentFields['closed-private']]!=='legacy')
    throw Error('Chromium SHACL closed staged graph-write rollback failed');
   const closedEdgeRejected=write('ontologyGraphWrite',{...closedGraph,from:20,to:25,edits:[
    ['connect','closed-private-link','closed-private-graph-edge','closed-good','closed-supplier']
   ]},409);
   if(closedEdgeRejected.outcome!=='rejected: ontology graph constraint'||!closedReport(closedEdgeRejected.revision,22).conforms)
    throw Error('Chromium SHACL closed relationship graph-write rollback failed');
   const closedFixed=write('ontologyGraphWrite',{...closedGraph,dataRevision:closedPrivateEdge.revision,from:20,to:25,edits:[
    ['correct','closed-order','closed-good',{'closed-approved':'updated'}]
   ]});
   if(!closedReport(closedFixed.revision,22).conforms||closedReport(closedPrivateEdge.revision,15).conforms)
    throw Error('Chromium SHACL closed correction or revision preservation failed');
   const closedIndependentClass=closedPlan.classes['closed-independent-owner'];
   const closedIndependentField=closedIndependentClass.properties.find(property=>property.id==='closed-independent-note').field;
   const closedMi=write('ontologyGraphWrite',{...closedGraph,dataRevision:closedFixed.revision,from:30,to:40,
    edits:[['create','closed-mixed-order','closed-mi',{}],['create','closed-independent-owner','closed-mi',{}]]});
   const closedMiRejected=write('ontologyGraphWrite',{...closedGraph,dataRevision:closedMi.revision,from:32,to:35,
    edits:[['correct','closed-independent-owner','closed-mi',{'closed-independent-note':'omitted by closed target'}]]
   },409);
   const closedMiUnchanged=client(c,{op:'query',revision:closedMiRejected.revision,at:33,
    plan:{op:'scan',table:closedIndependentClass.relation,key:'closed-mi'}});
   if(closedMiRejected.outcome!=='rejected: ontology graph constraint'||
      !closedMiUnchanged.rows.length||Object.hasOwn(closedMiUnchanged.rows[0].values,closedIndependentField))
    throw Error('Chromium SHACL closed multiple-inheritance owner edit must roll back atomically');
   const closedMiSeed=write('secWrite',{changes:[{op:'set',table:closedIndependentClass.relation,key:'closed-mi',
    from:30,to:40,value:{tenant:'A',[closedIndependentField]:'legacy'}}]});
   const closedMiSnapshot=closedReport(closedMiSeed.revision,33);
   if(!closedMiSnapshot.results.some(issue=>issue.focus==='closed-mi'&&
      issue.property==='closed-independent-note'&&issue.value==='legacy'))
    throw Error('Chromium SHACL closed snapshot omitted an inherited property-owner value: '+JSON.stringify(closedMiSnapshot));
   const closedExport=client(c,{op:'ontologyExport',...closedScope,format:'nquads-v1',revision:closedPublication.publicationRevision});
   if(!closedExport.document.includes('<'+sh+'closed>'))throw Error('Chromium SHACL closed RDF export omitted the declaration');
   const closedRoundtrip=stageTypedShape('browser-closed-roundtrip','browser-shacl-closed-roundtrip',closedExport.document);
   if(!closedRoundtrip.supported||!closedRoundtrip.shapes.some(shape=>shape.closedProperties?.join(',')==='closed-active,closed-approved,closed-approved-link'))
    throw Error('Chromium SHACL closed RDF round trip lost the allow-list');
   console.log('PASS: Chromium bounded SHACL sh:closed allow-list, unsupported forms, snapshots, rollback and RDF round trip');

  }finally{c.close();}
 });
 console.log('PASS: Chromium named assertions, bitemporal provenance, cardinality and checkpoint');
 console.log('PASS: Chromium typed RDF assertion history, export policy and checkpoint replay');
 console.log('PASS: Chromium trusted RDF assertion round trip, profile and policy denial, idempotency and quorum retry');
 console.log('PASS: Chromium N-Quads import, named JSON-LD export and pinned SHACL counts');
 console.log('PASS: Chromium atomic graph changes and staged constraint rollback');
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




