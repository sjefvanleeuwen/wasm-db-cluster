const {chromium}=require('playwright');
const assert=require('node:assert/strict');
const base=process.env.RAFTDB_BASE_URL||'http://127.0.0.1:8080/';
(async()=>{const browser=await chromium.launch({headless:true});try{
 const page=await browser.newPage(),errors=[],requests=[];page.on('pageerror',e=>errors.push(e.message));page.on('request',r=>requests.push(r.url()));
 await page.route('**/*',r=>r.request().url().startsWith(base)?r.continue():r.abort());
 await page.goto(base);
 const waitText=(id,text,timeout=30000)=>page.waitForFunction(({id,text})=>document.querySelector(id)?.textContent.includes(text),{id,text},{timeout});
 await waitText('#engine','WASM ONLINE',60000);
 assert.equal(await page.locator('#nodes article').count(),3);
 assert.equal(await page.locator('#network line').count(),3);
 assert.ok(await page.locator('#network circle').count()>=3);
 assert.equal(await page.evaluate(()=>typeof globalThis.DatabaseCluster==='undefined'&&typeof globalThis.SQLJsProvider==='undefined'&&typeof globalThis.installQueryKernel==='undefined'&&typeof globalThis.installStateMachine==='undefined'),true);
 assert.equal(requests.some(url=>/\/(?:vendor\/sqljs\/|reference\.html|query-kernel\.wasm|state-machine\.wasm|raft-node\.wasm)/.test(url)),false);
 assert.equal(requests.some(url=>url.endsWith('/raftdb-unified.wasm')),true);
 await page.locator('#seed').click();
 await page.waitForFunction(()=>[...document.querySelectorAll('#nodes article')].length===3&&[...document.querySelectorAll('#nodes article')].every(x=>x.textContent.includes('SSD-01'))&&document.querySelector('#sync').textContent==='Equal',{},{timeout:20000});
 await page.locator('#query').selectOption('inventory');await page.locator('#read').click();await waitText('#readresults','SSD-01');
 await page.locator('#query').selectOption('totals');await page.locator('#read').click();await waitText('#readresults','86');
 await page.locator('#query').selectOption('audit');await page.locator('#read').click();await waitText('#readresults','applied');
 await page.locator('#query').selectOption('schema');await page.locator('#read').click();await waitText('#readresults','temporal_versions');

 // Hold the pointer through a simulation render. Replacing the button while
 // it is pressed causes the browser to drop the click.
 const clickAcrossTick=async button=>{
  await button.scrollIntoViewIfNeeded();
  const bounds=await button.boundingBox();
  assert.ok(bounds);
  await page.mouse.move(bounds.x+bounds.width/2,bounds.y+bounds.height/2);
  await page.mouse.down();
  try{
   const clock=await page.locator('#clock').textContent();
   await page.waitForFunction(previous=>document.querySelector('#clock').textContent!==previous,clock);
  }finally{await page.mouse.up();}
 };
 const crashLeader=page.locator('#nodes article.leader button[data-act="crash"]');
 const crashedSlot=await crashLeader.getAttribute('data-i');
 assert.notEqual(crashedSlot,null);
 await clickAcrossTick(crashLeader);
 const offline=page.locator('#nodes article.offline');
 const recover=offline.locator('button[data-act="recover"][data-i="'+crashedSlot+'"]');
 await recover.waitFor({timeout:5000});
 await waitText('#nodes article.offline','OFFLINE');
 await page.waitForFunction(oldSlot=>{
  const leaders=document.querySelectorAll('#nodes article.leader button[data-act="crash"]');
  return leaders.length===1&&leaders[0].dataset.i!==oldSlot;
 },crashedSlot);

 const failoverRow=['FAILOVER-01','Written during failover','29'];
 await page.locator('#sku').fill(failoverRow[0]);
 await page.locator('#label').fill(failoverRow[1]);
 await page.locator('#qty').fill(failoverRow[2]);
 await page.locator('#submit').click();
 const waitForFailoverRow=count=>page.waitForFunction(({count,expected})=>{
  const nodes=[...document.querySelectorAll('#nodes article:not(.offline)')];
  return nodes.length===count&&nodes.every(node=>[...node.querySelectorAll('tbody tr')].some(row=>
   [...row.cells].every((cell,i)=>cell.textContent===expected[i])&&row.cells.length===expected.length));
 },{count,expected:failoverRow});
 await waitForFailoverRow(2);
 assert.equal(await offline.getByText(failoverRow[0],{exact:true}).count(),0);
 await clickAcrossTick(recover);
 await page.locator('#nodes article:not(.offline) button[data-act="crash"][data-i="'+crashedSlot+'"]').waitFor();
 await waitForFailoverRow(3);
 await waitText('#sync','Equal');

 await page.locator('#add-node').click();await waitText('#status','joined through committed joint consensus',60000);
 assert.equal(await page.locator('#nodes article').count(),4);await waitText('#quorum-count','3 / 4');assert.equal(await page.locator('#network line').count(),6);
 await page.locator('#remove-target').selectOption('3');await page.locator('#remove-node').click();await waitText('#status','removed through committed joint consensus',60000);
 assert.equal(await page.locator('#nodes article').count(),3);await waitText('#quorum-count','2 / 3');
 await page.locator('#demo').click();await waitText('#status','PASS: all databases contain 17',40000);
 await page.locator('#temporal-demo').click();await waitText('#tt-output','PASS: historical knowledge preserved');
 await page.locator('#tt-history').click();await waitText('#tt-output','"txFrom"');
 await page.locator('#tt-timeline').click();await waitText('#tt-output','"recordedAt"');
 await page.locator('#compact').click();await waitText('#status','Compacted 3 replicas');
 await page.locator('#sql-demo').click();await waitText('#managed-output','PASS: temporal SQL time travel');
 await page.locator('#policy-demo').click();await waitText('#policy-output','PASS: tenant isolation, column masking and historical revocation');
 await page.locator('#policy-aggregate').click();await waitText('#policy-output','visibleCount');
 await page.locator('#tests').click();await waitText('#results','10/10 passed (unified engine checks)');
 await page.locator('#durable-name').fill('ci-unified-dashboard');await page.locator('#durable-open').click();await waitText('#durable-status','New durable cluster');
 await page.locator('#seed').click();
 await page.waitForFunction(()=>[...document.querySelectorAll('#nodes article')].every(node=>node.querySelectorAll('tbody tr').length===5)&&document.querySelector('#sync').textContent==='Equal');
 const durableNodes=()=>page.locator('#nodes article').evaluateAll(cards=>cards.map(card=>({
  slot:card.querySelector('button[data-act="crash"]').dataset.i,
  inventory:[...card.querySelectorAll('tbody tr')].map(row=>[...row.cells].map(cell=>cell.textContent))
 })));
 const {inventory}=(await durableNodes())[0];
 assert.equal(inventory.length,5);
 await page.locator('#add-node').click();await waitText('#status','joined through committed joint consensus',60000);
 const retiredSlot=await page.locator('#remove-target option').evaluateAll(options=>options.find(option=>Number(option.value)<3)?.value);
 assert.notEqual(retiredSlot,undefined);
 await page.locator('#remove-target').selectOption(retiredSlot);
 await page.locator('#remove-node').click();await waitText('#status','removed through committed joint consensus',60000);
 const expectedNodes=['0','1','2','3'].filter(slot=>slot!==retiredSlot).map(slot=>({slot,inventory}));
 await page.locator('#durable-restart').click();await waitText('#durable-status','All replicas restored from storage');
 await waitText('#sync','Equal');
 assert.deepEqual(await durableNodes(),expectedNodes);
 await page.reload();await waitText('#engine','WASM ONLINE',60000);await page.locator('#durable-name').fill('ci-unified-dashboard');await page.locator('#durable-open').click();await waitText('#durable-status','Resumed durable cluster');
 await waitText('#sync','Equal');
 assert.deepEqual(await durableNodes(),expectedNodes);
 assert.deepEqual(errors,[]);console.log('PASS: restored original dashboard network, replica cards, inventory, audit/schema explorer, crash/recover controls with failover writes, partition demo, time travel, managed SQL, security lab, unified checks and IndexedDB restart after retirement without legacy database JS');
}finally{await browser.close()}})().catch(e=>{console.error(e);process.exitCode=1});
