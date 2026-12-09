'use strict';
const assert=require('node:assert/strict'),fs=require('node:fs'),fsp=require('node:fs/promises'),os=require('node:os'),path=require('node:path'),crypto=require('node:crypto');
const {PrincipalQuota}=require('./resource-quota'),{RaftDBClient}=require('./raftdb-client'),{EncryptedRaftStorage}=require('./encrypted-storage'),{KeyRingController,MountedKeyRingProvider}=require('./key-provider');
async function main(){
 let time=0;const q=new PrincipalQuota({burst:2,perSecond:1,maxConcurrent:1,maxPrincipals:2,idleMs:2000,clock:()=>time});
 const a=q.acquire('alice');assert.throws(()=>q.acquire('alice'),e=>e.statusCode===429);a();a();q.acquire('alice')();assert.throws(()=>q.acquire('alice'),e=>e.statusCode===429);
 q.acquire('bob')();assert.throws(()=>q.acquire('new'),e=>e.statusCode===429);time=1000;q.acquire('alice')();time=4000;q.acquire('new')();
 const c=new RaftDBClient({endpoints:['https://a.example','https://b.example'],token:()=> 'signed.token.value',timeout:100,deadline:500,rounds:1});let seen=[];
 c.send=async(origin,route,body,token,key)=>{seen.push({origin,body,key});return origin.includes('a.example')?{status:503,value:{}}:{status:200,value:{result:{id:5}}}};
 assert.deepEqual(await c.write([{op:'set'}],'request-123'),{id:5});assert.equal(seen.length,2);assert.equal(seen[0].body,seen[1].body);assert.equal(seen[0].key,seen[1].key);
 seen=[];c.send=async(origin)=>{seen.push(origin);return {status:429,value:{}}};await assert.rejects(c.query({op:'scan'}),e=>e.statusCode===429);assert.equal(seen.length,1);assert.equal(seen[0],'https://b.example');
 c.send=async()=>{throw Object.assign(Error('certificate invalid'),{code:'CERT_HAS_EXPIRED'})};await assert.rejects(c.query({op:'scan'}),/transport failed/);
 await assert.rejects(c.write([],undefined),/Idempotency/);
 const dir=fs.mkdtempSync(path.join(os.tmpdir(),'raftdb-keys-'));try{
  const a=crypto.randomBytes(32),b=crypto.randomBytes(32),storage=new EncryptedRaftStorage(path.join(dir,'data'),{clusterId:'ci',keys:{a},activeKey:'a'}),file=path.join(dir,'keys.json');
  const r={raft:new Uint8Array(64).fill(3),snapshot:new Uint8Array([1,2,3])};storage.save(0,r);
  await fsp.writeFile(file,JSON.stringify({activeKey:'b',keys:{a:a.toString('base64'),b:b.toString('base64')}}),{mode:0o600});
  const controller=new KeyRingController(storage,new MountedKeyRingProvider(file));const first=controller.refresh(),second=controller.refresh();assert.equal(first,second);await first;assert.equal(storage.activeKey,'b');assert.deepEqual(storage.load(0),r);storage.rotate(0,'b');
  await fsp.writeFile(file,JSON.stringify({activeKey:'b',keys:{b:b.toString('base64')}}));await controller.refresh();assert.deepEqual(storage.load(0),r);
  await fsp.writeFile(file,JSON.stringify({activeKey:'b',keys:{b:a.toString('base64')}}));await assert.rejects(controller.refresh(),/immutable/);assert.deepEqual(storage.load(0),r);
  await fsp.chmod(file,0o644);await assert.rejects(controller.refresh(),/Insecure/);
 }finally{fs.rmSync(dir,{recursive:true,force:true})}
 console.log('PASS: principal quotas, stable client retry/routing, fail-closed TLS errors, mounted key provider reload and key rotation');
}
main().catch(e=>{console.error(e);process.exitCode=1});
