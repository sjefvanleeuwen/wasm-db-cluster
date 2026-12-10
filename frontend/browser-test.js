const {chromium}=require('playwright');
const assert=require('node:assert/strict');
const base=process.env.RAFTDB_BASE_URL||'http://127.0.0.1:8080/';
(async()=>{const browser=await chromium.launch({headless:true});try{
 const page=await browser.newPage();const errors=[];page.on('pageerror',e=>errors.push(e.message));
 await page.route('**/*',route=>route.request().url().startsWith(base)?route.continue():route.abort());
 await page.goto(base+'reference.html');await page.waitForFunction(()=>document.querySelector('#engine')?.textContent==='WASM ONLINE',{},{timeout:30000});
 await page.locator('#seed').click();await page.waitForFunction(()=>[...document.querySelectorAll('#nodes article')].length===3&&[...document.querySelectorAll('#nodes article')].every(x=>x.textContent.includes('SSD-01'))&&document.querySelector('#sync').textContent==='Equal',{},{timeout:15000});
 await page.locator('#demo').click();await page.waitForFunction(()=>document.querySelector('#status').textContent.startsWith('PASS:'),{},{timeout:30000});
 await page.locator('#temporal-demo').click();await page.waitForFunction(()=>document.querySelector('#tt-output').textContent.includes('PASS: historical knowledge preserved'),{},{timeout:30000});
 await page.locator('#compact').click();await page.waitForFunction(()=>document.querySelector('#status').textContent.includes('Compacted 3 replicas'),{},{timeout:10000});
 await page.locator('#sql-demo').click();await page.waitForFunction(()=>document.querySelector('#managed-output').textContent.includes('PASS: temporal SQL time travel'),{},{timeout:30000});
 await page.locator('#policy-demo').click();await page.waitForFunction(()=>document.querySelector('#policy-output').textContent.includes('PASS: tenant isolation, column masking and historical revocation'),{},{timeout:30000});
 assert.equal(await page.locator('#tests').isEnabled(),true);
 if(process.env.RAFTDB_FULL_BROWSER_TESTS==='1'){await page.locator('#tests').click();await page.waitForFunction(()=>document.querySelector('#results').textContent.includes('186/186 passed'),{},{timeout:30000});console.log('PASS: 186 in-browser core tests');}
 await page.locator('#durable-name').fill('ci-recovery');
 await page.locator('#durable-open').click();await page.waitForFunction(()=>document.querySelector('#durable-status').textContent==='New durable cluster');
 await page.locator('#seed').click();await page.waitForFunction(()=>[...document.querySelectorAll('#nodes article')].length===3&&[...document.querySelectorAll('#nodes article')].every(x=>x.textContent.includes('SSD-01'))&&document.querySelector('#sync').textContent==='Equal');
 await page.locator('#compact').click();await page.waitForFunction(()=>document.querySelector('#status').textContent.includes('Compacted 3 replicas'));
 await page.reload();await page.waitForFunction(()=>document.querySelector('#engine')?.textContent==='WASM ONLINE');await page.locator('#durable-name').fill('ci-recovery');await page.locator('#durable-open').click();
 await page.waitForFunction(()=>document.querySelector('#durable-status').textContent==='Resumed durable cluster'&&[...document.querySelectorAll('#nodes article')].every(x=>x.textContent.includes('SSD-01')));
 assert.deepEqual(errors,[]);console.log('PASS: dashboard startup, three replica views, SQL.js local assets, replication, partition recovery and bitemporal time travel');
}finally{await browser.close()}})().catch(e=>{console.error(e);process.exitCode=1});
