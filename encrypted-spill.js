'use strict';
const fs=require('node:fs'),path=require('node:path'),os=require('node:os'),crypto=require('node:crypto');
const MAX_RECORD=1024*1024;
// Ephemeral key per workspace; ciphertext never shares the durable data key.
// A record is length + nonce + tag + ciphertext. AAD binds bucket and sequence.
class EncryptedSpillWorkspace{
 constructor({directory=os.tmpdir(),maxBytes=64*1024*1024,maxBuckets=1024}={}){
  if(!Number.isSafeInteger(maxBytes)||maxBytes<64||maxBytes>1024*1024*1024||!Number.isInteger(maxBuckets)||maxBuckets<1||maxBuckets>2048)throw Error('Invalid spill quota');
  this.directory=fs.mkdtempSync(path.join(directory,'raftdb-spill-'));fs.chmodSync(this.directory,0o700);
  this.key=crypto.randomBytes(32);this.maxBytes=maxBytes;this.maxBuckets=maxBuckets;this.buckets=new Map();this.bytes=0;this.closed=false;this.readers=new Set();
 }
 check(bucket){if(this.closed||typeof bucket!=='string'||!/^[a-z][0-9]{1,5}$/.test(bucket))throw Error('Invalid spill bucket');return path.join(this.directory,bucket)}
 aad(bucket,seq){return Buffer.from('raftdb-spill-v1:'+bucket+':'+seq)}
 append(bucket,row){
  const file=this.check(bucket);let seq=this.buckets.get(bucket);
  if(seq===undefined){if(this.buckets.size>=this.maxBuckets)throw Error('Spill bucket quota exceeded');seq=0}
  const plain=Buffer.from(JSON.stringify(row));if(plain.length>MAX_RECORD)throw Error('Spill record too large');
  const nonce=crypto.randomBytes(12),cipher=crypto.createCipheriv('aes-256-gcm',this.key,nonce);cipher.setAAD(this.aad(bucket,seq));
  const body=Buffer.concat([cipher.update(plain),cipher.final()]),header=Buffer.alloc(32);header.writeUInt32LE(body.length,0);nonce.copy(header,4);cipher.getAuthTag().copy(header,16);
  const bytes=header.length+body.length;if(this.bytes+bytes>this.maxBytes)throw Error('Spill byte quota exceeded');
  fs.appendFileSync(file,Buffer.concat([header,body]),{mode:0o600});this.buckets.set(bucket,seq+1);this.bytes+=bytes;
 }
 *read(bucket){
  const file=this.check(bucket),count=this.buckets.get(bucket);if(count===undefined)return;
  const fd=fs.openSync(file,'r');this.readers.add(fd);
  const exact=n=>{const b=Buffer.alloc(n);let p=0;while(p<n){const r=fs.readSync(fd,b,p,n-p,null);if(!r)throw Error('Truncated spill record');p+=r}return b};
  try{
   for(let seq=0;seq<count;seq++){
    const header=exact(32),n=header.readUInt32LE(0);if(n>MAX_RECORD||!n)throw Error('Invalid spill record size');
    const body=exact(n),dec=crypto.createDecipheriv('aes-256-gcm',this.key,header.subarray(4,16));dec.setAAD(this.aad(bucket,seq));dec.setAuthTag(header.subarray(16));
    yield JSON.parse(Buffer.concat([dec.update(body),dec.final()]).toString('utf8'));
   }
   if(fs.readSync(fd,Buffer.alloc(1),0,1,null)!==0)throw Error('Unexpected spill suffix');
  }finally{if(this.readers.delete(fd))fs.closeSync(fd)}
 }
 close(){
  if(this.closed)return;this.closed=true;
  try{for(const fd of this.readers){try{fs.closeSync(fd)}catch{}}this.readers.clear();fs.rmSync(this.directory,{recursive:true,force:true})}
  finally{this.key.fill(0)}
 }
}
module.exports={EncryptedSpillWorkspace};
