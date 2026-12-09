const {chromium}=require('playwright');
const assert=require('node:assert/strict');
const base=process.env.RAFTDB_BASE_URL||'http://127.0.0.1:8080/';
(async()=>{const browser=await chromium.launch({headless:true});try{
 const page=await browser.newPage();const errors=[];page.on('pageerror',e=>errors.push(e.message));
 await page.route('**/*',route=>route.request().url().startsWith(base)?route.continue():route.abort());
 await page.goto(base);await page.waitForFunction(()=>document.querySelector('#engine')?.textContent==='WASM ONLINE',{},{timeout:30000});
 await page.locator('#seed').click();await page.waitForFunction(()=>[...document.querySelectorAll('#nodes article')].length===3&&[...document.querySelectorAll('#nodes article')].every(x=>x.textContent.includes('SSD-01'))&&document.querySelector('#sync').textContent==='Equal',{},{timeout:15000});
 await page.locator('#demo').click();await page.waitForFunction(()=>document.querySelector('#status').textContent.startsWith('PASS:'),{},{timeout:30000});
 assert.equal(await page.locator('#tests').isEnabled(),true);
 if(process.env.RAFTDB_FULL_BROWSER_TESTS==='1'){await page.locator('#tests').click();await page.waitForFunction(()=>document.querySelector('#results').textContent.includes('37/37 passed'),{},{timeout:30000});console.log('PASS: 37 in-browser core tests');}
 assert.deepEqual(errors,[]);console.log('PASS: dashboard startup, three replica views, SQL.js local assets, replication and partition recovery');
}finally{await browser.close()}})().catch(e=>{console.error(e);process.exitCode=1});
