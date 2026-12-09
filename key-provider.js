'use strict';
const fs=require('node:fs/promises');
// A provider is an async trusted-host adapter, not a network call inside the
// Raft WASM persist callback. The returned data keys are held only in memory.
class KeyRingController{
 constructor(storage,provider){
  if(typeof storage?.replaceKeyRing!=='function'||typeof provider?.loadKeyRing!=='function')throw Error('Invalid key provider');
  this.storage=storage;this.provider=provider;this.pending=null;
 }
 refresh(){
  if(this.pending)return this.pending;
  this.pending=Promise.resolve().then(()=>this.provider.loadKeyRing()).then(ring=>{this.storage.replaceKeyRing(ring);return {activeKey:ring.activeKey}}).finally(()=>{this.pending=null});
  return this.pending;
 }
}
// For secrets supplied by a trusted external agent/KMS sidecar via a private
// mounted file. The sidecar is responsible for retrieving/rotating the keys.
class MountedKeyRingProvider{
 constructor(file){if(typeof file!=='string'||!file)throw Error('Expected private key ring path');this.file=file}
 async loadKeyRing(){
  const fd=await fs.open(this.file,'r');try{
   const st=await fd.stat();if(!st.isFile()||st.size>65536||(st.mode&0o077)!==0)throw Error('Insecure or oversized key ring file');
   const raw=JSON.parse(await fd.readFile('utf8'));if(!raw||!raw.keys||typeof raw.keys!=='object'||Array.isArray(raw.keys))throw Error('Invalid mounted key ring');
   const entries=Object.entries(raw.keys);if(!entries.length||entries.length>64)throw Error('Invalid key ring size');
   const keys=Object.fromEntries(entries.map(([id,value])=>{
    if(typeof value!=='string'||!/^[A-Za-z0-9+/]{43}=$/.test(value))throw Error('Expected base64 AES-256 data key');
    const key=Buffer.from(value,'base64');if(key.length!==32||key.toString('base64')!==value)throw Error('Invalid data key');return [id,key]
   }));
   return {keys,activeKey:raw.activeKey}
  }finally{await fd.close()}
 }
}
module.exports={KeyRingController,MountedKeyRingProvider};
