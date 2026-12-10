const {chromium}=require('../frontend/node_modules/playwright');
(async()=>{
 const browser=await chromium.launch({headless:true});
 try {
  const page=await browser.newPage();
  const errors=[];
  page.on('pageerror',error=>errors.push(String(error)));
  await page.goto('http://127.0.0.1:8766/browser_executor_smoke.html');
  await page.waitForFunction(()=>document.body.dataset.result!==undefined,{},{timeout:120000});
  const result=await page.locator('body').getAttribute('data-result');
  const output=await page.locator('#output').textContent();
  if(result!=='0'||errors.length) throw Error(JSON.stringify({result,errors,output}));
  console.log('PASS: BPMN execution tests, including StandardLoopCharacteristics, in Chromium WebAssembly');
 } finally { await browser.close(); }
})().catch(error=>{console.error(error);process.exit(1);});
