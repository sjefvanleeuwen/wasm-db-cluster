const {chromium}=require('playwright');
const assert=require('node:assert/strict');
(async()=>{const browser=await chromium.launch({headless:true});try{
 const page=await browser.newPage();const errors=[];page.on('pageerror',e=>errors.push(e.message));
 await page.route('**/*',route=>route.request().url().startsWith('http://127.0.0.1:8080/')?route.continue():route.abort());
 await page.goto('http://127.0.0.1:8080/');await page.waitForFunction(()=>document.querySelector('#engine')?.textContent==='WASM ONLINE',{},{timeout:30000});
 await page.locator('#seed').click();await page.waitForFunction(()=>[...document.querySelectorAll('#nodes article')].length===3&&[...document.querySelectorAll('#nodes article')].every(x=>x.textContent.includes('SSD-01'))&&document.querySelector('#sync').textContent==='Equal',{},{timeout:15000});
 await page.locator('#demo').click();await page.waitForFunction(()=>document.querySelector('#status').textContent.startsWith('PASS:'),{},{timeout:30000});
 await page.locator('#tests').click();await page.waitForFunction(()=>document.querySelector('#results').textContent.includes('37/37 passed'),{},{timeout:30000});
 assert.deepEqual(errors,[]);console.log('PASS: offline-vendored SQL.js WASM, replication, partition recovery, and 37 in-browser tests');
}finally{await browser.close()}})().catch(e=>{console.error(e);process.exitCode=1});
