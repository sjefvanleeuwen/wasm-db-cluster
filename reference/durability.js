/* Synchronous atomic storage contract: load(id), save(id,{raft,snapshot}), clear(id).
 * No acknowledgement may escape a failed save. Durable records include the
 * compacted application snapshot and the Raft suffix in one atomic envelope. */
const SNAPSHOT_MAX=16*1024*1024;
function durableCopy(r){return r?{raft:r.raft.slice(),snapshot:r.snapshot.slice()}:null}
class MemoryRaftStorage {
 constructor(){this.records=new Map()}
 load(id){return durableCopy(this.records.get(id))}
 save(id,r){this.records.set(id,durableCopy(r))}
 clear(id){this.records.delete(id)}
}
function storageChecksum(bytes){let h=2166136261;for(const b of bytes)h=Math.imul(h^b,16777619)>>>0;return h}
function bytesBase64(bytes){let s='';for(let i=0;i<bytes.length;i+=8192)s+=String.fromCharCode(...bytes.subarray(i,i+8192));return btoa(s)}
function base64Bytes(s){return Uint8Array.from(atob(s),c=>c.charCodeAt(0))}
function encodeDurableRecord(r){
 if(!(r.raft instanceof Uint8Array)||!(r.snapshot instanceof Uint8Array)||r.snapshot.length>SNAPSHOT_MAX)throw Error('Invalid durable record');
 const out=new Uint8Array(20+r.raft.length+r.snapshot.length),v=new DataView(out.buffer);
 v.setUint32(0,0x52444232,true);v.setUint32(4,r.raft.length,true);v.setUint32(8,r.snapshot.length,true);v.setUint32(12,storageChecksum(r.raft),true);v.setUint32(16,storageChecksum(r.snapshot),true);
 out.set(r.raft,20);out.set(r.snapshot,20+r.raft.length);return out;
}
function decodeDurableRecord(bytes){
 if(bytes.length<20)throw Error('Truncated durable record');const v=new DataView(bytes.buffer,bytes.byteOffset,bytes.byteLength),a=v.getUint32(4,true),b=v.getUint32(8,true);
 if(v.getUint32(0,true)!==0x52444232||a<20||b>SNAPSHOT_MAX||20+a+b!==bytes.length)throw Error('Invalid durable record envelope');
 const raft=bytes.slice(20,20+a),snapshot=bytes.slice(20+a);
 if(storageChecksum(raft)!==v.getUint32(12,true)||storageChecksum(snapshot)!==v.getUint32(16,true))throw Error('Durable record checksum mismatch');return {raft,snapshot};
}
// localStorage is synchronous and quota-limited. Use an exclusive namespace per
// browser tab/cluster; it is not an fsync guarantee or a multi-process lock.
class BrowserRaftStorage {
 constructor(namespace,storage=globalThis.localStorage){if(!namespace||!storage)throw Error('Browser storage unavailable');this.prefix='raftdb:v2:'+namespace+':';this.storage=storage}
 load(id){const s=this.storage.getItem(this.prefix+id);return s===null?null:decodeDurableRecord(base64Bytes(s))}
 save(id,r){this.storage.setItem(this.prefix+id,bytesBase64(encodeDurableRecord(r)))}
 clear(id){this.storage.removeItem(this.prefix+id)}
}
function encodeNodeSnapshot(index,term,state,seen,app){
 const bytes=new TextEncoder().encode(JSON.stringify({version:1,index,term,state,seen:[...seen].sort((a,b)=>a-b),app}));
 if(bytes.length>SNAPSHOT_MAX)throw Error('Snapshot exceeds 16 MiB');return bytes;
}
function decodeNodeSnapshot(bytes,index,term,state){
 if(!bytes.length||bytes.length>SNAPSHOT_MAX)throw Error('Invalid snapshot length');
 const s=JSON.parse(new TextDecoder('utf-8',{fatal:true}).decode(bytes));
 if(s.version!==1||!Number.isSafeInteger(s.index)||s.index<=0||!Number.isSafeInteger(s.term)||s.term<=0||!Number.isInteger(s.state)||!Array.isArray(s.seen)||s.seen.some(i=>!Number.isInteger(i)||i<=0)||new Set(s.seen).size!==s.seen.length)throw Error('Invalid snapshot metadata');
 if(index!==undefined&&(s.index!==index||s.term!==term||s.state!==state))throw Error('Snapshot metadata mismatch');return s;
}
if(typeof module!=='undefined')module.exports={MemoryRaftStorage,BrowserRaftStorage,encodeDurableRecord,decodeDurableRecord,encodeNodeSnapshot,decodeNodeSnapshot,SNAPSHOT_MAX,bytesBase64,base64Bytes};
