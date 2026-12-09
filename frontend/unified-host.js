/* Browser platform adapter only: isolated module instances, message delivery,
 * simulation clock and explicit IndexedDB checkpointing. No database operators. */
(function(global){
 'use strict';
 class Replica{
  static async open(id,count,image){
   const module=await global.createRaftDb({locateFile:name=>new URL(name,document.baseURI).href});
   if(module.ccall('br_abi','number',[],[])!==1)throw Error('Unexpected unified engine ABI');
   if(image)module.FS.writeFile('/raft.db',new Uint8Array(image));
   const r=new Replica(id,count,module);const reply=JSON.parse(module.ccall('br_open','string',['number','number'],[id,count]));
   r.read(reply);return r;
  }
  constructor(id,count,module){this.id=id;this.count=count;this.module=module;this.frames=[];this.up=true;}
  read(reply){if(reply.error){if(reply.fatal)this.up=false;throw Error(reply.error);}this.frames.push(...reply.frames);return reply.result;}
  call(request){if(!this.up)throw Error('Replica unavailable');return this.read(JSON.parse(this.module.ccall('br_call','string',['string'],[JSON.stringify(request)])));}
  take(){const frames=this.frames;this.frames=[];return frames;}
  image(){this.call({op:'checkpoint'});return this.module.FS.readFile('/raft.db').slice();}
  close(){if(this.module){this.module.ccall('br_close',null,[],[]);this.module=null;}this.up=false;this.frames=[];}
 }
 class UnifiedCluster{
  static async open(images=null,count=3){
   const c=new UnifiedCluster(count);try{
    for(let i=0;i<count;i++)c.nodes.push(await Replica.open(i,count,images?.[i]));
    c.step(1800);return c;
   }catch(e){c.close();throw e;}
  }
  constructor(count){this.count=count;this.nodes=[];this.ms=0;this.blocked=new Set();this.queue=[];this.images=new Map();this.sequence=1;}
  statuses(){return this.nodes.map((n,id)=>n?.up?n.call({op:'status'}):{id,up:false});}
  leaders(){return this.statuses().filter(n=>n.up&&n.role===2).map(n=>n.id);}
  leader(){const leaders=this.leaders();if(leaders.length!==1)throw Error('No unique leader');return leaders[0];}
  collect(){for(const n of this.nodes)if(n?.up)for(const f of n.take())if(this.queue.length<16384)this.queue.push({from:n.id,...f});}
  pump(){
   this.collect();let work=0;
   while(this.queue.length&&work++<8192){
    const f=this.queue.shift(),to=this.nodes[f.to];
    if(!to?.up||!this.nodes[f.from]?.up||this.blocked.has(f.from)||this.blocked.has(f.to))continue;
    to.call({op:'deliver',ms:this.ms,hex:f.hex});this.collect();
   }
   if(this.queue.length)throw Error('Transport work limit');
  }
  step(duration=600){if(!Number.isInteger(duration)||duration<0||duration>30000)throw Error('Invalid clock step');const end=this.ms+duration;
   do{this.ms=Math.min(end,this.ms+20);for(const n of this.nodes)if(n?.up)n.call({op:'tick',ms:this.ms});this.pump();}while(this.ms<end);return this.statuses();}
  until(fn,max=6000){for(let elapsed=0;elapsed<=max;elapsed+=40){const result=fn();if(result!==null&&result!==undefined&&result!==false)return result;this.step(40);}throw Error('Quorum or response deadline');}
  call(id,request){const result=this.nodes[id].call(request);this.pump();return result;}
  submit(id,command,requestId){return this.call(id,{op:'submit',id:requestId,command});}
  receipt(id,requestId){return this.call(id,{op:'receipt',id:requestId});}
  commit(command,requestId=null){
   const leader=this.leader();if(requestId===null){requestId=Math.max(this.sequence,...this.nodes.filter(n=>n?.up).map(n=>n.call({op:'next-id'})));this.sequence=requestId+1;}
   this.submit(leader,command,requestId);return this.until(()=>this.nodes[leader]?.up?this.receipt(leader,requestId):null);
  }
  client(actor,body,ts=Date.now()){
   const leader=this.leader();let r=this.call(leader,{op:'client-begin',actor,body,ts});if(!r.pending)return r;
   const id=r.pending;
   try{return this.until(()=>{const p=this.call(leader,{op:'client-poll',id});return p.pending?null:p;});}
   catch(e){if(this.nodes[leader]?.up)this.call(leader,{op:'client-cancel',id});return {status:503,body:{error:e.message}};}
  }
  isolate(id){this.blocked.add(id);}
  heal(id){this.blocked.delete(id);}
  crash(id){const n=this.nodes[id];if(!n?.up)return;this.images.set(id,n.image());n.close();this.nodes[id]=null;this.queue=this.queue.filter(f=>f.from!==id&&f.to!==id);}
  async restart(id){if(this.nodes[id]?.up)throw Error('Replica is already online');const image=this.images.get(id);if(!image)throw Error('No checkpoint');this.nodes[id]=await Replica.open(id,this.count,image);this.nodes[id].call({op:'tick',ms:this.ms});this.pump();}
  checkpoint(){if(this.nodes.some(n=>!n?.up))throw Error('All replicas must be online to checkpoint');return this.nodes.map(n=>n.image());}
  close(){for(const n of this.nodes)n?.close();this.nodes=[];this.queue=[];}
 }
 function storage(){return new Promise((resolve,reject)=>{const req=indexedDB.open('raftdb-unified-checkpoints',1);req.onupgradeneeded=()=>req.result.createObjectStore('clusters');req.onerror=()=>reject(req.error);req.onsuccess=()=>resolve(req.result);});}
 async function saveCheckpoint(name,cluster){const images=cluster.checkpoint(),db=await storage();try{await new Promise((resolve,reject)=>{const tx=db.transaction('clusters','readwrite');tx.objectStore('clusters').put({version:1,images},name);tx.oncomplete=resolve;tx.onerror=()=>reject(tx.error);tx.onabort=()=>reject(tx.error||Error('Checkpoint aborted'));});}finally{db.close();}}
 async function loadCheckpoint(name){const db=await storage();try{return await new Promise((resolve,reject)=>{const tx=db.transaction('clusters','readonly'),req=tx.objectStore('clusters').get(name);req.onerror=()=>reject(req.error);req.onsuccess=()=>{const v=req.result;if(!v)return resolve(null);if(v.version!==1||!Array.isArray(v.images)||v.images.length!==3)return reject(Error('Invalid checkpoint'));resolve(v.images);};});}finally{db.close();}}
 Object.assign(global,{UnifiedCluster,saveUnifiedCheckpoint:saveCheckpoint,loadUnifiedCheckpoint:loadCheckpoint});
})(globalThis);
