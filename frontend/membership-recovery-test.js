const {chromium}=require('playwright');
const assert=require('node:assert/strict');
const base=process.env.RAFTDB_BASE_URL||'http://127.0.0.1:8080/';
(async()=>{const browser=await chromium.launch({headless:true});try{
 const page=await browser.newPage(),errors=[];page.on('pageerror',e=>errors.push(e.message));
 await page.route('**/*',r=>r.request().url().startsWith(base)?r.continue():r.abort());
 await page.goto(base+'unified.html');
 await page.waitForFunction(()=>document.querySelector('#unified-status')?.textContent==='UNIFIED C++ WASM ONLINE',{},{timeout:60000});
 const result=await page.evaluate(async()=>{
  const c=globalThis.unifiedCluster,check=(v,m)=>{if(!v)throw Error(m);};
  const command={op:'temporal',ts:1000,changes:[{op:'set',table:'recoveryFacts',key:'A',from:0,value:{v:42}}]};
  const first=c.commit(command);check(first.outcome==='applied','initial commit');
  await c.prepareLearner(3);c.readyLeader(7,3);
  check(!c.statuses()[3].voting,'learner cannot vote');
  let denied=false;try{c.call(3,{op:'campaign'});}catch{denied=true;}check(denied,'learner cannot campaign');
  const leader=c.leader(),other=c.visible().find(n=>n.id<3&&n.id!==leader).id;
  c.pendingMembership={action:'add',id:3,old:7,target:15};
  c.isolate(3);c.isolate(other);
  const index=c.call(leader,{op:'membership-propose',mask:15}).index;c.step(160);
  const waiting=c.statuses()[leader];
  check(waiting.commit<index&&waiting.jointVoters===15,'old majority alone cannot commit joint');
  let secondDenied=false;try{c.call(leader,{op:'membership-propose',mask:23});}catch{secondDenied=true;}check(secondDenied,'second transition rejected');
  c.network(70,0);c.heal();
  const inFlight=c.until(()=>{
   let l;try{l=c.leader();}catch{return null;}
   const s=c.statuses()[l];
   return s.committedJoint===15&&s.voters===15&&!s.jointVoters&&s.configIndex>s.committedConfigIndex?s:null;
  },10000);
  check(inFlight.configIndex>inFlight.commit,'final entry not yet committed');
  // Save an interrupted joint/final transition, not just a stable cluster.
  await saveUnifiedCheckpoint('ci-joint-in-flight',c);
  const images=await loadUnifiedCheckpoint('ci-joint-in-flight');
  check(images.pendingMembership?.target===15,'pending host intent persisted');
  const old=inFlight.id;c.crash(old);c.step(2400);await c.restart(old);c.step(1200);
  await c.resumeMembership();
  check(c.membership().committedVoters===15&&!c.pendingMembership,'live transition resumed');
  const restored=await UnifiedCluster.open(images);
  try{
   check(restored.pendingMembership?.id===3,'restart recovered host intent');
   await restored.resumeMembership();check(restored.membership().committedVoters===15&&!restored.pendingMembership,'checkpoint transition resumed');
   const r=restored.call(restored.leader(),{op:'snapshot',revision:first.revision,at:50,plan:{op:'scan',table:'recoveryFacts'}});
   check(r.rows[0].values.v===42,'historical data survives interrupted transition');
   let l=restored.leader(),id=restored.visible().find(n=>n.id===3&&n.id!==l)?.id??restored.visible().find(n=>n.id!==l).id;
   await restored.removeNode(id);check(restored.retired.has(id),'removed identity retained');
   let rejected=false;try{await restored.restart(id);}catch{rejected=true;}check(rejected,'retired identity cannot bypass learner rejoin');
   await restored.addNode();check(restored.visible().length===4,'removed identity rejoins through membership protocol');
   return {voters:restored.membership().committedVoters,replicas:restored.visible().length};
  }finally{restored.close();}
 });
 assert.equal(result.voters.toString(2).replace(/0/g,'').length,4);assert.equal(result.replicas,4);assert.deepEqual(errors,[]);
 console.log('PASS: interrupted C++ joint/final transition, dual-quorum rejection, learner campaign rejection, live failover, in-flight checkpoint restore and retired identity guard',result);
}finally{await browser.close()}})().catch(e=>{console.error(e);process.exitCode=1});
