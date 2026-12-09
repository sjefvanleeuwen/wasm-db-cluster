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
 constructor(module,id,n,seed,provider,clock,onEvent=()=>{}){this.id=id;this.clock=clock;this.endpoint=provider.endpoint(id,bytes=>this.receive(bytes));this.instance=new WebAssembly.Instance(module,{host:{send:(ptr,len)=>{const bytes=new Uint8Array(this.x.memory.buffer,ptr,len).slice();this.endpoint.send(bytes);},event:(...args)=>onEvent(...args)}});this.x=this.instance.exports;this.x.init(id,n,seed);}
 receive(bytes){const f=frameFields(bytes);if(!f||f[2]!==this.id||!this.x.get(0,0))return;new Uint8Array(this.x.memory.buffer,this.x.inbox_ptr(),FRAME_BYTES).set(bytes);this.x.deliver(this.clock(),bytes.length);}
 tick(){this.x.tick(this.clock());} close(){this.endpoint.close();}
}
// Lab harness only: safety observer and controls are NOT accessible to the nodes.
class Cluster {
 constructor(module){this.module=module;this.nodes=[];}
 reset(n,seed){for(const node of this.nodes)node.close();this.n=n;this.now=0;this.nextId=1;this.events=[];this.ec=0;this.viol=0;this.leaderTerms=new Map();this.committed=new Map();this.transport=new VirtualNetwork(n,seed);this.nodes=Array.from({length:n},(_,i)=>new RaftNode(this.module,i,n,(Math.imul(seed||1,0x9e3779b9)+Math.imul(i+1,0x85ebca6b))>>>0,this.transport,()=>this.now,(...args)=>this.event(...args)));this.event(17,n);}
 event(k,a,b=0,c=0,d=0){this.events[this.ec++%256]=[this.now,k,a,b,c,d];if(k===18){this.viol++;return;}const x=this.nodes[a]?.x;if(!x)return;if(k===5){const old=this.leaderTerms.get(b);if(old!==undefined&&old!==a)this.bad(a,2,b);this.leaderTerms.set(b,a);for(const [idx,entry] of this.committed){if(x.get(4,0)<idx||this.entry(x,idx)!==entry)this.bad(a,3,idx);}}if(k===10){const entry=this.entry(x,b),old=this.committed.get(b);if(old!==undefined&&old!==entry)this.bad(a,1,b);this.committed.set(b,entry);}}
 entry(x,k){return [11,12,13].map(f=>x.get(f,k)).join(':')+':'+Array.from(new Uint8Array(x.memory.buffer,x.payload_ptr(k),512)).join(',');}
 bad(a,b,c){this.viol++;this.events[this.ec++%256]=[this.now,18,a,b,c,0];}
 step(ms){const end=this.now+ms;while(this.now<end){this.now=Math.min(end,this.now+10);this.transport.advance(this.now);for(const node of this.nodes)node.tick();}}
 crash(i){if(!this.get(i,0))return;this.transport.disconnect(i);this.nodes[i].x.crash();}
 recover(i){if(this.get(i,0))return;this.transport.reconnect(i);this.nodes[i].x.recover(this.now);}
 link(i,j,up){this.transport.link(i,j,up);this.event(14,i,j,+!!up);}
 isolate(i){for(let j=0;j<this.n;j++)if(i!==j)this.link(i,j,false);}
 heal(){for(let i=0;i<this.n;i++)for(let j=0;j<this.n;j++)this.transport.links[i][j]=true;this.event(15,0);}
 network(latency,loss){this.transport.latency=Math.max(1,Math.min(500,latency));this.transport.loss=Math.max(0,Math.min(100,loss));}
 submit(i,value,id){if(!this.nodes[i])return 0;if(id<=0)id=this.nextId++;else this.nextId=Math.max(this.nextId,id+1);return this.nodes[i].x.submit(value,id);}
 force_timeout(i){this.nodes[i].x.force_timeout();}
 get(i,f,j=0){if(i<0)return [this.n,this.now,this.ec,this.viol,this.transport.sent,this.transport.dropped,this.transport.queue.length][f]??0;if(!this.nodes[i])return 0;return f===10?+this.transport.links[i][j]:this.nodes[i].x.get(f,j);}
 logevent(k,f){return k>=Math.max(0,this.ec-256)&&k<this.ec?this.events[k%256][f]:-1;}
 packet(slot,f){const p=this.transport.queue[slot];return p?[p.f[0],p.f[1],p.f[2],p.due,p.f[3]][f]??0:0;}
}
if(typeof module!=='undefined')module.exports={Cluster,RaftNode,VirtualNetwork,WebSocketProvider,frameFields};
