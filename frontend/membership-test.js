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
  const scan={op:'scan',table:'membershipFacts'};
  const command=(v,ts=1000+v)=>({op:'temporal',ts,changes:[{op:'set',table:'membershipFacts',key:'A',from:0,value:{v}}]});
  const first=c.commit(command(1));check(first.outcome==='applied','initial commit');
  // Force a compacted leader snapshot before adding a never-provisioned learner.
  for(let i=2;i<=132;i++)c.commit(command(i));
  c.step(800);for(const n of c.visible())c.call(n.id,{op:'compact'});
  const added=await c.addNode();check(added===3,'new learner id');
  let s=c.statuses(),l=c.leader(),m=s[l];check(m.committedVoters===15&&!m.committedJoint,'3 -> 4 final membership');
  check(s[added].base>0,'learner installed snapshot');
  const historic=c.call(added,{op:'snapshot',revision:first.revision,at:50,plan:scan});check(historic.rows[0].values.v===1,'learner retained history');
  check(c.events.some(e=>e[1]===21)&&c.events.some(e=>e[1]===22),'joint and final entries observed');
  // Two of four voters are not a quorum. Isolate two followers and verify
  // an accepted command does not produce a committed receipt.
  const isolated=s.filter(n=>n.id!==l).slice(0,2).map(n=>n.id);for(const id of isolated)c.isolate(id);
  const bad=c.nextId();c.submit(l,command(999,5000),bad);c.step(1200);check(c.status(bad).applied===0,'4-voter minority committed');
  c.heal();c.step(2400);
  // Add a fifth node; membership and application data survive leadership loss.
  const fifth=await c.addNode();check(fifth===4&&c.membership().committedVoters===31,'4 -> 5 final membership');
  l=c.leader();c.crash(l);c.step(1800);check(c.leader()!==l,'dynamic election');await c.restart(l);c.step(1800);
  const next=c.commit(command(133,6000));check(next.outcome==='applied','write after dynamic failover');
  const removed=c.visible().find(n=>n.id===fifth&&n.id!==c.leader())?.id??c.visible().find(n=>n.id!==c.leader()&&n.id>=3).id;
  await c.removeNode(removed);const after=31&~(1<<removed);check(c.membership().committedVoters===after,'5 -> 4 membership');check(c.visible().length===4,'removed replica not visible');
  const readded=await c.addNode();check(readded===removed&&c.membership().committedVoters===31,'rejoin retained identity');
  // Compacted membership is carried in the application snapshot and journal.
  for(const n of c.visible())c.call(n.id,{op:'compact'});
  await saveUnifiedCheckpoint('ci-membership',c);const images=await loadUnifiedCheckpoint('ci-membership'),restored=await UnifiedCluster.open(images);
  try{check(restored.membership().committedVoters===31&&restored.visible().length===5,'checkpoint membership recovery');check(restored.call(restored.leader(),{op:'snapshot',revision:first.revision,at:50,plan:scan}).rows[0].values.v===1,'checkpoint history');}
  finally{restored.close();}
  return {voters:c.membership().committedVoters,replicas:c.visible().length};
 });
 assert.equal(result.voters,31);assert.equal(result.replicas,5);assert.deepEqual(errors,[]);
 console.log('PASS: C++ learner snapshot catch-up, joint membership, 4-voter minority rejection, dynamic election, removal, identity rejoin and persisted membership',result);
}finally{await browser.close()}})().catch(e=>{console.error(e);process.exitCode=1});
