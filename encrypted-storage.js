'use strict';
const fs=require('node:fs'),path=require('node:path'),crypto=require('node:crypto');
const {encodeDurableRecord,decodeDurableRecord}=require('./durability');
const MAGIC=Buffer.from('RDE1'),MAX=20*1024*1024;
// Single exclusive writer per node. AAD binds ciphertext to a cluster and node.
// Keys are injected by trusted configuration; never persisted alongside data.
class EncryptedRaftStorage{
 constructor(directory,{clusterId,keys,activeKey}){
  if(typeof clusterId!=='string'||!/^[A-Za-z0-9_-]{1,80}$/.test(clusterId))throw Error('Invalid cluster identifier');
  this.dir=path.resolve(directory);this.clusterId=clusterId;this.keys=new Map();
  this.replaceKeyRing({keys,activeKey});fs.mkdirSync(this.dir,{recursive:true,mode:0o700});
 }
 replaceKeyRing({keys,activeKey}){
  const next=new Map();for(const [id,key] of Object.entries(keys||{})){
   if(!/^[A-Za-z0-9_-]{1,40}$/.test(id)||!Buffer.isBuffer(key)||key.length!==32||next.size>=64)throw Error('Invalid encryption key ring');next.set(id,Buffer.from(key))
  }
  if(!next.has(activeKey))throw Error('Unknown active encryption key');
  for(const [id,key] of this.keys){if(next.has(id)&&!crypto.timingSafeEqual(key,next.get(id)))throw Error('Key IDs are immutable')}
  const previous=this.keys;this.keys=next;this.activeKey=activeKey;for(const key of previous.values())key.fill(0);
 }
 addKey(id,key){if(typeof id!=='string'||!/^[A-Za-z0-9_-]{1,40}$/.test(id)||!Buffer.isBuffer(key)||key.length!==32||this.keys.has(id))throw Error('Invalid or duplicate AES-256 key');this.keys.set(id,Buffer.from(key))}
 useKey(id){if(!this.keys.has(id))throw Error('Unknown active encryption key');this.activeKey=id}
 file(id){if(!Number.isInteger(id)||id<0||id>6)throw Error('Invalid node id');return path.join(this.dir,'node-'+id+'.raft')}
 aad(id,header){return Buffer.concat([Buffer.from(JSON.stringify(['raftdb-encrypted-v1',this.clusterId,id])+'\0'),header])}
 seal(id,record){
  this.file(id);const keyId=Buffer.from(this.activeKey),nonce=crypto.randomBytes(12),header=Buffer.concat([MAGIC,Buffer.from([keyId.length]),keyId,nonce]);
  const cipher=crypto.createCipheriv('aes-256-gcm',this.keys.get(this.activeKey),nonce);cipher.setAAD(this.aad(id,header));
  const data=Buffer.from(encodeDurableRecord(record)),body=Buffer.concat([cipher.update(data),cipher.final()]);
  if(header.length+body.length+16>MAX)throw Error('Encrypted record too large');return Buffer.concat([header,cipher.getAuthTag(),body]);
 }
 open(id,bytes){
  this.file(id);
  try{
   if(bytes.length<34||bytes.length>MAX||!bytes.subarray(0,4).equals(MAGIC))throw Error();
   const n=bytes[4],end=5+n+12;if(n<1||n>40||end+16>=bytes.length)throw Error();
   const kid=bytes.subarray(5,5+n).toString('ascii'),key=this.keys.get(kid);if(!key)throw Error();
   const nonce=bytes.subarray(5+n,end),dec=crypto.createDecipheriv('aes-256-gcm',key,nonce);
   dec.setAAD(this.aad(id,bytes.subarray(0,end)));dec.setAuthTag(bytes.subarray(end,end+16));
   return decodeDurableRecord(new Uint8Array(Buffer.concat([dec.update(bytes.subarray(end+16)),dec.final()])));
  }catch{throw Error('Encrypted Raft record authentication failed')}
 }
 load(id){try{const file=this.file(id);if(fs.statSync(file).size>MAX)throw Error('Encrypted record too large');return this.open(id,fs.readFileSync(file))}catch(e){if(e.code==='ENOENT')return null;throw e}}
 syncDir(){const fd=fs.openSync(this.dir,'r');try{fs.fsyncSync(fd)}finally{fs.closeSync(fd)}}
 save(id,record){
  const file=this.file(id),tmp=file+'.tmp-'+crypto.randomBytes(12).toString('hex');let fd;
  try{const bytes=this.seal(id,record);fd=fs.openSync(tmp,'wx',0o600);fs.writeFileSync(fd,bytes);fs.fsyncSync(fd);fs.closeSync(fd);fd=undefined;fs.renameSync(tmp,file);this.syncDir()}
  finally{if(fd!==undefined)fs.closeSync(fd);try{fs.unlinkSync(tmp)}catch(e){if(e.code!=='ENOENT')throw e}}
 }
 clear(id){try{fs.unlinkSync(this.file(id));this.syncDir()}catch(e){if(e.code!=='ENOENT')throw e}}
 rotate(id,newKey){if(!this.keys.has(newKey))throw Error('Unknown key');const record=this.load(id);if(!record)throw Error('Missing record');this.useKey(newKey);this.save(id,record)}
}
module.exports={EncryptedRaftStorage};
