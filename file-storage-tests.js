const fs=require('node:fs'),os=require('node:os'),path=require('node:path'),{spawnSync}=require('node:child_process'),assert=require('node:assert/strict');
Object.assign(global,require('./runtime'),require('./durability'),require('./clock'),require('./providers'),require('./temporal'),require('./temporal-sql'),require('./security'),require('./algebra'),require('./integrity'),require('./secure-sql'));Object.assign(global,require('./database'));
const {FileRaftStorage}=require('./file-storage'),{NativeSQLiteProvider}=require('./native-provider');
const mod=new WebAssembly.Module(fs.readFileSync(__dirname+'/raft-node.wasm'));
if(process.argv[2]==='write'||process.argv[2]==='read'){
 const mode=process.argv[2],storage=new FileRaftStorage(process.argv[3]),x=new DatabaseCluster(mod,new NativeSQLiteProvider(),42,()=>1000,{storage,resume:mode==='read'});
 try{x.step(3500);if(mode==='write'){const l=x.leaders()[0];x.submitCommand(l,{op:'put',sku:'A',label:'A',qty:11},99);x.step(3500);for(let i=0;i<3;i++)assert(x.compact(i));x.submitCommand(l,{op:'adjust',sku:'A',qty:2});x.step(3500);assert(x.equal())}else{assert(x.equal());assert.equal(x.databases[0].rows()[0].quantity,13);assert.equal(x.databases[0].temporal.timeline().length,2);assert(x.nextId>100);const l=x.leaders()[0];x.submitCommand(l,{op:'adjust',sku:'A',qty:2});x.step(3500);assert.equal(x.databases[2].rows()[0].quantity,15)}}finally{x.close()}
}else{
 const dir=fs.mkdtempSync(path.join(os.tmpdir(),'raftdb-durable-'));
 try{for(const mode of ['write','read']){const r=spawnSync(process.execPath,[__filename,mode,dir],{encoding:'utf8'});if(r.status!==0)throw Error(r.stderr||r.stdout||'Child process failed');}console.log('PASS: native file storage survives separate OS processes, snapshots, replay and new writes')}finally{fs.rmSync(dir,{recursive:true,force:true})}
}
