'use strict';
const assert=require('node:assert/strict'),fs=require('node:fs'),path=require('node:path'),os=require('node:os');
Object.assign(global,require('./temporal'),require('./algebra'));
const {EncryptedSpillWorkspace}=require('./encrypted-spill');
const dir=fs.mkdtempSync(path.join(os.tmpdir(),'raftdb-spill-tests-'));
try{
 let w=new EncryptedSpillWorkspace({directory:dir}),file=path.join(w.directory,'s0');
 w.append('s0',{values:{secret:'private-temporal-fact'},from:0,to:1});w.append('s0',{values:{v:2},from:1,to:null});
 assert(!fs.readFileSync(file).includes(Buffer.from('private-temporal-fact')));
 assert.equal([...w.read('s0')].length,2);
 const bytes=fs.readFileSync(file);bytes[bytes.length-1]^=1;fs.writeFileSync(file,bytes);assert.throws(()=>[...w.read('s0')]);
 const workspace=w.directory;w.close();assert(!fs.existsSync(workspace));
 w=new EncryptedSpillWorkspace({directory:dir,maxBytes:128});assert.throws(()=>w.append('s0',{v:'x'.repeat(200)}),/quota/);w.close();
 const context={mode:'interval',revision:1,from:0,to:100};
 const factory=()=>new EncryptedSpillWorkspace({directory:dir,maxBytes:8*1024*1024});
 const engine=new TemporalAlgebra(()=>{throw Error('Materialization not expected')},context,function*(t){
  if(t==='large')for(let i=0;i<12000;i++)yield {values:{id:i,v:i},from:0,to:100};
  else if(t==='left')for(let i=0;i<12000;i++)yield {values:{'l.id':i},from:0,to:100};
  else for(let i=0;i<12;i++)yield {values:{'r.id':i,'r.v':i},from:50,to:100};
 },{spillFactory:factory,spillOptions:{runRows:128,partitions:16}});
 const scan=table=>({op:'scan',table}),limit=(input,count)=>({op:'limit',input,count});
 const p=limit({op:'sort',input:scan('large'),by:[{field:'v',direction:'desc'}]},3);
 assert.deepEqual(engine.execute(p).rows.map(r=>r.values.v),[11999,11998,11997]);
 const j=limit({op:'join',left:scan('left'),right:scan('right'),on:[{left:'l.id',right:'r.id'}]},12);
 const r=engine.execute(j);assert.equal(r.rows.length,12);assert(r.rows.every(x=>x.validFrom===50&&x.values['l.id']===x.values['r.id']));
 assert.deepEqual(fs.readdirSync(dir),[]);
 console.log('PASS: encrypted disk spill, tamper/quota rejection, 12,000-row external sort/join, bounded buffers and cleanup');
}finally{fs.rmSync(dir,{recursive:true,force:true})}
