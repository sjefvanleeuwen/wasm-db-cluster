/* Transport contract: endpoint(id, onFrame) -> {send(Uint8Array), close()}.
   Each frame is an immutable copy, one binary WebSocket message, 552 bytes. */
const FRAME_BYTES=552;
function frameFields(bytes){if(bytes.byteLength!==FRAME_BYTES)return null;const v=new DataView(bytes.buffer,bytes.byteOffset,bytes.byteLength);return Array.from({length:10},(_,i)=>v.getInt32(i*4,true));}
class VirtualNetwork {
 constructor(n,seed){this.n=n;this.now=0;this.seed=seed>>>0||1;this.latency=35;this.loss=0;this.sent=0;this.dropped=0;this.queue=[];this.links=Array.from({length:n},()=>Array(n).fill(true));this.endpoints=new Map();}
 random(n){let r=this.seed;r^=r<<13;r^=r>>>17;r^=r<<5;this.seed=r>>>0;return this.seed%n;}
 endpoint(id,onFrame){if(this.endpoints.has(id))throw Error('duplicate endpoint');const ep={onFrame,online:true,send:bytes=>{this.sent++;const f=frameFields(bytes);if(!f||f[1]!==id||f[2]<0||f[2]>=this.n||!ep.online||!this.links[id][f[2]]||!this.endpoints.get(f[2])?.online||this.random(100)<this.loss||this.queue.length>=4096){this.dropped++;return;}this.queue.push({bytes:bytes.slice(),f,due:this.now+this.latency+this.random(this.latency+1)});},close:()=>{this.disconnect(id);this.endpoints.delete(id)}};this.endpoints.set(id,ep);return ep;}
 disconnect(id){const ep=this.endpoints.get(id);if(ep)ep.online=false;const old=this.queue.length;this.queue=this.queue.filter(p=>p.f[1]!==id&&p.f[2]!==id);this.dropped+=old-this.queue.length;}
 reconnect(id){this.endpoints.get(id).online=true;}
 link(i,j,up){this.links[i][j]=this.links[j][i]=!!up; if(!up){const old=this.queue.length;this.queue=this.queue.filter(p=>!((p.f[1]===i&&p.f[2]===j)||(p.f[1]===j&&p.f[2]===i)));this.dropped+=old-this.queue.length;}}
 advance(time){this.now=time;const due=[],later=[];for(const p of this.queue)(p.due<=time?due:later).push(p);this.queue=later;for(const p of due){const [,a,b]=p.f,ep=this.endpoints.get(b);if(ep?.online&&this.links[a][b])ep.onFrame(p.bytes);else this.dropped++;}}
}
// Same endpoint contract, actual WebSocket binary frames. URL identifies a relay.
// Relay must authenticate/bind the sender identity and route by destination.
class WebSocketProvider {
 constructor(url,Socket=globalThis.WebSocket){this.url=url;this.Socket=Socket;}
 endpoint(id,onFrame){const url=new URL(this.url);url.searchParams.set('node',id);const socket=new this.Socket(url.toString());socket.binaryType='arraybuffer';const ep={socket,send:bytes=>{if(socket.readyState===1)socket.send(bytes);},close:()=>socket.close()};socket.addEventListener('message',e=>{if(!(e.data instanceof ArrayBuffer))return;const bytes=new Uint8Array(e.data),f=frameFields(bytes);if(f&&f[2]===id)onFrame(bytes);});return ep;}
}
class RaftNode {
 constructor(module,id,n,seed,provider,clock,onEvent=()=>{},hooks={}){
  this.id=id;this.clock=clock;this.hooks=hooks;this.seen=new Set();this.snapshot=new Uint8Array();this.stage=null;this.faulted=false;
  const record=hooks.restore?hooks.storage?.load(id):null;if(hooks.restore&&!record)throw Error('Missing durable state for node '+id);
  this.initializing=!!record;this.endpoint=provider.endpoint(id,bytes=>this.receive(bytes));
  try{
   this.instance=new WebAssembly.Instance(module,{host:{
    send:(ptr,len)=>{if(this.faulted)throw Error('Faulted node');this.endpoint.send(this.bytes(ptr,len));},
    event:(...args)=>onEvent(...args),
    persist:(ptr,len)=>{if(this.initializing||!hooks.storage)return;try{hooks.storage.save(id,{raft:this.bytes(ptr,len),snapshot:this.snapshot})}catch(e){this.faulted=true;throw e}},
    seen:id=>+this.seen.has(id),mark:id=>{this.seen.add(id)},
    snapshot_create:(index,term,state)=>{const bytes=encodeNodeSnapshot(index,term,state,this.seen,hooks.capture?.(index)??null);this.snapshot=bytes;return 1},
    snapshot_size:()=>this.snapshot.length,
    snapshot_read:(offset,ptr,len)=>{if(offset<0||len<0||offset+len>this.snapshot.length)throw Error('Snapshot read out of bounds');new Uint8Array(this.x.memory.buffer,ptr,len).set(this.snapshot.subarray(offset,offset+len))},
    snapshot_receive:(sender,leaderTerm,index,term,state,offset,total,ptr,len)=>this.receiveSnapshot(sender,leaderTerm,index,term,state,offset,total,this.bytes(ptr,len))
   }});
   this.x=this.instance.exports;this.x.init(id,n,seed);
   if(record){
    if(record.raft.length>this.x.state_capacity())throw Error('Raft record too large');
    new Uint8Array(this.x.memory.buffer,this.x.state_ptr(),record.raft.length).set(record.raft);
    if(!this.x.restore(this.clock(),record.raft.length))throw Error('Invalid Raft durable state');
    const base=this.x.get(16,0);
    if(base){const s=decodeNodeSnapshot(record.snapshot,base,this.x.get(11,base),this.x.get(7,0));this.install(s,record.snapshot)}
    else if(record.snapshot.length)throw Error('Unexpected snapshot for uncompacted log');
   }
   this.initializing=false;
  }catch(e){this.endpoint.close();throw e}
 }
 bytes(ptr,len){return new Uint8Array(this.x.memory.buffer,ptr,len).slice()}
 install(s,bytes){this.hooks.install?.(s.app,s.index);this.seen=new Set(s.seen);this.snapshot=bytes.slice();this.stage=null;}
 receiveSnapshot(sender,leaderTerm,index,term,state,offset,total,bytes){
  const key=[sender,leaderTerm,index,term,state,total].join(':');
  if(!this.stage||this.stage.key!==key){if(offset!==0)return 0;this.stage={key,bytes:new Uint8Array(total),next:0}}
  const p=this.stage;if(offset!==p.next)return p.next;
  p.bytes.set(bytes,offset);p.next+=bytes.length;
  if(p.next===total){const s=decodeNodeSnapshot(p.bytes,index,term,state);this.install(s,p.bytes);return total}
  return p.next;
 }
 replay(){this.x.replay()}
 receive(bytes){if(this.faulted)return;const f=frameFields(bytes);if(!f||f[2]!==this.id||!this.x.get(0,0))return;new Uint8Array(this.x.memory.buffer,this.x.inbox_ptr(),FRAME_BYTES).set(bytes);this.x.deliver(this.clock(),bytes.length)}
 tick(){if(!this.faulted)this.x.tick(this.clock())}
 close(){this.endpoint.close()}
}
// Lab harness only: safety observer and controls are NOT accessible to the nodes.
class Cluster {
 constructor(module,storage=null){this.module=module;this.nodes=[];this.storage=storage;}
 reset(n,seed,restore=false){
  if(!Number.isInteger(n)||n<3||n>7)throw Error('Cluster size must be 3–7');
  for(const node of this.nodes)node.close();this.nodes=[];this.n=n;this.seed=seed;this.now=0;this.nextId=1;this.events=[];this.ec=0;this.viol=0;this.leaderTerms=new Map();this.committed=new Map();this.transport=new VirtualNetwork(n,seed);
  if(restore&&(!this.storage||Array.from({length:n},(_,i)=>this.storage.load(i)).some(r=>!r)))throw Error('Complete durable cluster state required for resume');
  if(!restore&&this.storage)for(let i=0;i<n;i++)this.storage.clear(i);
  this.nodes=Array.from({length:n},(_,i)=>this.makeNode(i,restore));
  if(restore){for(const node of this.nodes)node.replay();this.refreshIds()}
  this.event(17,n);
 }
 makeNode(i,restore){return new RaftNode(this.module,i,this.n,(Math.imul(this.seed||1,0x9e3779b9)+Math.imul(i+1,0x85ebca6b))>>>0,this.transport,()=>this.now,(...args)=>this.event(...args),{storage:this.storage,restore,...this.snapshotHooks(i)})}
 snapshotHooks(i){return {}}
 refreshIds(){for(const node of this.nodes){for(const id of node.seen)this.nextId=Math.max(this.nextId,id+1);for(let k=node.x.get(16,0)+1;k<=node.x.get(4,0);k++)this.nextId=Math.max(this.nextId,node.x.get(13,k)+1)}}
 restart(i){if(!this.storage)throw Error('A durable storage provider is required');if(!this.nodes[i])throw Error('Unknown node');this.nodes[i].close();this.beforeRestart?.(i);this.nodes[i]=this.makeNode(i,true);this.nodes[i].replay();this.refreshIds();this.event(13,i,this.nodes[i].x.get(2,0));}
 compact(i){return !!this.nodes[i]?.x.compact_log()}

 event(k,a,b=0,c=0,d=0){this.events[this.ec++%256]=[this.now,k,a,b,c,d];if(k===18){this.viol++;return;}const x=this.nodes[a]?.x;if(!x)return;if(k===5){const old=this.leaderTerms.get(b);if(old!==undefined&&old!==a)this.bad(a,2,b);this.leaderTerms.set(b,a);for(const [idx,entry] of this.committed){if(idx>x.get(16,0)&&(x.get(4,0)<idx||this.entry(x,idx)!==entry))this.bad(a,3,idx);}}if(k===10){const entry=this.entry(x,b),old=this.committed.get(b);if(old!==undefined&&old!==entry)this.bad(a,1,b);this.committed.set(b,entry);}}
 entry(x,k){return [11,12,13].map(f=>x.get(f,k)).join(':')+':'+Array.from(new Uint8Array(x.memory.buffer,x.payload_ptr(k),512)).join(',');}
 bad(a,b,c){this.viol++;this.events[this.ec++%256]=[this.now,18,a,b,c,0];}
 step(ms){const end=this.now+ms;while(this.now<end){this.now=Math.min(end,this.now+10);this.transport.advance(this.now);for(const node of this.nodes)node.tick();}}
 crash(i){if(!this.get(i,0))return;this.transport.disconnect(i);this.nodes[i].x.crash();}
 recover(i){if(this.get(i,0))return;this.transport.reconnect(i);this.nodes[i].x.recover(this.now);}
 link(i,j,up){this.transport.link(i,j,up);this.event(14,i,j,+!!up);}
 isolate(i){for(let j=0;j<this.n;j++)if(i!==j)this.link(i,j,false);}
 heal(){for(let i=0;i<this.n;i++)for(let j=0;j<this.n;j++)this.transport.links[i][j]=true;this.event(15,0);}
 network(latency,loss){this.transport.latency=Math.max(1,Math.min(500,latency));this.transport.loss=Math.max(0,Math.min(100,loss));}
 submit(i,value,id=0){if(!this.nodes[i])return 0;if(id<=0)id=this.nextId++;else this.nextId=Math.max(this.nextId,id+1);return this.nodes[i].x.submit(value,id);}
 force_timeout(i){this.nodes[i].x.force_timeout();}
 get(i,f,j=0){if(i<0)return [this.n,this.now,this.ec,this.viol,this.transport.sent,this.transport.dropped,this.transport.queue.length][f]??0;if(!this.nodes[i])return 0;return f===10?+this.transport.links[i][j]:this.nodes[i].x.get(f,j);}
 logevent(k,f){return k>=Math.max(0,this.ec-256)&&k<this.ec?this.events[k%256][f]:-1;}
 packet(slot,f){const p=this.transport.queue[slot];return p?[p.f[0],p.f[1],p.f[2],p.due,p.f[3]][f]??0:0;}
}
if(typeof module!=='undefined')module.exports={Cluster,RaftNode,VirtualNetwork,WebSocketProvider,frameFields};
