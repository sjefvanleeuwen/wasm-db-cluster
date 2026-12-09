'use strict';
const fs=require('node:fs'),path=require('node:path'),os=require('node:os'),{performance}=require('node:perf_hooks'),assert=require('node:assert/strict');
Object.assign(global,require('./temporal'),require('./algebra'));
const {EncryptedSpillWorkspace}=require('./encrypted-spill');
const dir=fs.mkdtempSync(path.join(os.tmpdir(),'raftdb-bench-'));
try{
 const results=[],c={mode:'snapshot',validAt:0,from:0,to:1,revision:1},scan=table=>({op:'scan',table}),N=12000;
 const iterator=function*(t){if(t==='a')for(let i=0;i<N;i++)yield {values:{id:i,v:i%101},from:0,to:1};else for(let i=0;i<100;i++)yield {values:{rid:i},from:0,to:1}};
 const engine=()=>new TemporalAlgebra(t=>[...iterator(t)],c,iterator,{spillFactory:()=>new EncryptedSpillWorkspace({directory:dir}),spillOptions:{runRows:256,partitions:32}});
 const cases=[
  ['external-sort-top-10',{op:'limit',count:10,input:{op:'sort',input:scan('a'),by:[{field:'v',direction:'desc'},{field:'id'}]}},10],
  ['external-group',{op:'group',input:scan('a'),by:['v'],measures:[{fn:'count',as:'n'}]},101],
  ['external-join',{op:'join',left:scan('a'),right:scan('b'),on:[{left:'id',right:'rid'}]},100]
 ];
 for(const [name,plan,expected] of cases){
  const e=engine(),start=performance.now(),r=e.explain(plan),elapsedMs=performance.now()-start;
  assert.equal(r.outputRows,expected);results.push({name,inputRows:N,elapsedMs:Math.round(elapsedMs*100)/100,outputRows:r.outputRows,metrics:r.metrics,spill:r.spill});
 }
 assert.deepEqual(fs.readdirSync(dir),[]);
 console.log('PHASE3_BENCHMARK '+JSON.stringify({node:process.version,platform:process.platform,arch:process.arch,workload:'synthetic iterator, encrypted local filesystem, one run per case',results}));
}catch(e){console.error(e);process.exitCode=1}finally{fs.rmSync(dir,{recursive:true,force:true})}
