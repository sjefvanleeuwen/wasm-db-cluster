const {chromium}=require('../frontend/node_modules/playwright');
(async()=>{
 const browser=await chromium.launch({headless:true});
 try {
  const page=await browser.newPage();const errors=[];
  page.on('pageerror',e=>errors.push(String(e)));
  await page.goto('http://127.0.0.1:8765/browser_smoke.html');
  await page.waitForFunction(()=>document.body.dataset.result!==undefined,{},{timeout:30000});
  if(await page.locator('body').getAttribute('data-result')!=='0'||!(await page.locator('#output').textContent()).includes('workflow portable extension tests passed')||errors.length)
    throw Error(JSON.stringify({errors,output:await page.locator('body').textContent()}));
  console.log('PASS: C++ workflow extension kernel in Chromium WebAssembly');
 } finally {await browser.close();}
})().catch(e=>{console.error(e);process.exit(1);});
