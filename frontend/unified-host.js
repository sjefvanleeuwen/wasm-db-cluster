/* Browser platform adapter only: isolated module instances, message delivery,
 * simulation clock and explicit IndexedDB checkpointing. No database operators. */
(function(global){
 'use strict';
 class Replica{
  static async open(id,count,image,clock=0){
   const module=await global.createRaftDb({locateFile:name=>new URL(name,document.baseURI).href});
   if(module.ccall('br_abi','number',[],[])!==2)throw Error('Unexpected unified engine ABI');
   if(image)module.FS.writeFile('/raft.db',new Uint8Array(image));
   const r=new Replica(id,count,module);const reply=JSON.parse(module.ccall('br_open','string',['number','number','number'],[id,count,clock]));
   r.read(reply);return r;
  }
  constructor(id,count,module){this.id=id;this.count=count;this.module=module;this.frames=[];this.events=[];this.up=true;}
  read(reply){if(reply.error){if(reply.fatal)this.up=false;throw Error(reply.error);}this.frames.push(...reply.frames);this.events.push(...(reply.events||[]));return reply.result;}
  call(request){if(!this.up)throw Error('Replica unavailable');return this.read(JSON.parse(this.module.ccall('br_call','string',['string'],[JSON.stringify(request)])));}
  take(){const frames=this.frames;this.frames=[];return frames;}
  takeEvents(){const events=this.events;this.events=[];return events;}
  image(){this.call({op:'checkpoint'});return this.module.FS.readFile('/raft.db').slice();}
  close(){if(this.module){this.module.ccall('br_close',null,[],[]);this.module=null;}this.up=false;this.frames=[];}
 }
 const validMask=m=>Number.isInteger(m)&&m>0&&m<128&&m.toString(2).replace(/0/g,'').length>=3;
 function validateIntent(p){
  if(!p||!['add','remove'].includes(p.action)||!Number.isInteger(p.id)||p.id<0||p.id>6||!validMask(p.old)||!validMask(p.target)||(p.old^p.target)!==(1<<p.id)||((p.target&(1<<p.id))!==0)!==(p.action==='add'))throw Error('Invalid membership recovery intent');
  return {action:p.action,id:p.id,old:p.old,target:p.target};
 }
 class UnifiedCluster{
  static async open(images=null,count=3){
   // v1 checkpoints were contiguous fixed clusters. v2 records original
   // bootstrap voters, provisioned slots and retired identities separately.
   const initial=images?.initialCount??(images?images.length:count),c=new UnifiedCluster(initial);
   if(images?.pendingMembership)c.pendingMembership=validateIntent(images.pendingMembership);
   try{
    if(images){
     for(let i=0;i<images.length;i++){
      c.nodes.push(null);if(!images[i])continue;
      if(images.retired?.includes(i)){c.images.set(i,images[i]);c.retired.add(i);}
      else c.nodes[i]=await Replica.open(i,initial,images[i]);
     }
    }else for(let i=0;i<initial;i++)c.nodes.push(await Replica.open(i,initial));
    c.step(1800);return c;
   }catch(e){c.close();throw e;}
  }
  constructor(count){this.count=count;this.initialCount=count;this.retired=new Set();this.pendingMembership=null;this.nodes=[];this.ms=0;this.blocked=new Set();this.queue=[];this.images=new Map();this.sequence=1;this.latency=0;this.loss=0;this.sent=0;this.dropped=0;this.events=[];this.pending=new Map();}
  statuses(){return this.nodes.map((n,id)=>n?.up?n.call({op:'status'}):{id,up:false,retired:this.retired.has(id)});}
  leaders(){return this.statuses().filter(n=>n.up&&n.role===2).map(n=>n.id);}
  leader(){const leaders=this.leaders();if(leaders.length!==1)throw Error('No unique leader');return leaders[0];}
  event(e){this.events.push([this.ms,...e]);if(this.events.length>256)this.events.shift();}
  network(latency,loss){if(!Number.isFinite(latency)||latency<0||latency>500||!Number.isFinite(loss)||loss<0||loss>100)throw Error('Invalid network settings');this.latency=latency;this.loss=loss;}
  collect(){for(const n of this.nodes)if(n?.up){
   for(const e of n.takeEvents())this.event(e);
   for(const f of n.take()){if(f.to>=this.nodes.length||(!this.nodes[f.to]&&!this.images.has(f.to))||this.retired.has(f.to))continue;this.sent++;if(this.queue.length>=16384||Math.random()*100<this.loss){this.dropped++;continue;}this.queue.push({from:n.id,due:this.ms+this.latency,...f});}
  }}
  pump(){
   this.collect();let work=0;
   while(this.queue.length&&work<8192){
    const next=this.queue.findIndex(f=>f.due<=this.ms);if(next<0)break;++work;
    const [f]=this.queue.splice(next,1),to=this.nodes[f.to];
    if(!to?.up||!this.nodes[f.from]?.up||this.blocked.has(f.from)||this.blocked.has(f.to)){this.dropped++;continue;}
    to.call({op:'deliver',ms:this.ms,hex:f.hex});this.collect();
   }
   if(work>=8192&&this.queue.some(f=>f.due<=this.ms))throw Error('Transport work limit');
  }
  step(duration=600){if(!Number.isInteger(duration)||duration<0||duration>30000)throw Error('Invalid clock step');const end=this.ms+duration;
   do{this.ms=Math.min(end,this.ms+20);for(const n of this.nodes)if(n?.up)n.call({op:'tick',ms:this.ms});this.pump();}while(this.ms<end);return this.statuses();}
  until(fn,max=6000){for(let elapsed=0;elapsed<=max;elapsed+=40){const result=fn();if(result!==null&&result!==undefined&&result!==false)return result;this.step(40);}throw Error('Quorum or response deadline');}
  call(id,request){const result=this.nodes[id].call(request);this.pump();return result;}
  nextId(){const id=Math.max(this.sequence,...this.nodes.filter(n=>n?.up).map(n=>n.call({op:'next-id'})));this.sequence=id+1;return id;}
  submit(id,command,requestId=this.nextId()){const result=this.call(id,{op:'submit',id:requestId,command});this.pending.set(requestId,{node:id,text:JSON.stringify(command)});if(this.pending.size>256)this.pending.delete(this.pending.keys().next().value);return result;}
  status(id){const receipts=this.nodes.flatMap((n,i)=>n?.up?[this.receipt(i,id)].filter(Boolean):[]);return {applied:receipts.length,outcome:receipts[0]?.outcome,revision:receipts[0]?.revision};}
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
  isolate(id){this.blocked.add(id);this.event([14,id,0,0,0]);}
  heal(id){if(id===undefined)this.blocked.clear();else this.blocked.delete(id);this.event([15,id??0,0,0,0]);}
  crash(id){const n=this.nodes[id];if(!n?.up)return;this.images.set(id,n.image());n.close();this.nodes[id]=null;this.queue=this.queue.filter(f=>f.from!==id&&f.to!==id);this.event([12,id,0,0,0]);}
  async restart(id){if(this.retired.has(id))throw Error('Removed voter; use Add node to rejoin as learner');if(this.nodes[id]?.up)throw Error('Replica is already online');const image=this.images.get(id);if(!image)throw Error('No checkpoint');this.nodes[id]=await Replica.open(id,this.initialCount,image,this.ms);this.nodes[id].call({op:'tick',ms:this.ms});this.pump();this.event([13,id,0,0,0]);}
  // JS provisions transport endpoints and waits for C++ membership receipts.
  // It never changes a voter mask itself or counts votes for consensus.
  membership(){return this.statuses().filter(n=>n.up).sort((a,b)=>b.committedConfigIndex-a.committedConfigIndex||b.term-a.term||Number(b.role===2)-Number(a.role===2)||b.configIndex-a.configIndex)[0]||null;}
  visible(){const m=this.membership(),mask=m?(m.voters|m.jointVoters|m.committedVoters|m.committedJoint):0;
   return this.statuses().filter(n=>!this.retired.has(n.id)&&((mask&(1<<n.id))||n.up||this.images.has(n.id)));}
  settle(mask,removed=null){
   return this.until(()=>{
    let leader;try{leader=this.leader();}catch{return null;}
    const s=this.statuses(),l=s[leader];if(l.committedVoters!==mask||l.committedJoint||l.jointVoters||l.configIndex!==l.committedConfigIndex)return null;
    // Confirm all online target voters have the final committed config.
    if(s.some(n=>n.up&&(mask&(1<<n.id))&&(n.committedVoters!==mask||n.committedJoint)))return null;
    if(removed!==null){const r=s[removed];if(!r?.up||r.committedVoters!==mask||r.committedJoint)return null;}
    return l;
   },60000);
  }
  async prepareLearner(id){
   if(!Number.isInteger(id)||id<0||id>=7)throw Error('Invalid learner slot');
   if(this.nodes[id]?.up)return;
   const image=this.images.get(id);
   if(id<this.initialCount&&!image)throw Error('Missing retired node journal');
   while(this.nodes.length<=id)this.nodes.push(null);
   const fresh=await Replica.open(id,this.initialCount,image,this.ms);
   this.nodes[id]=fresh;this.retired.delete(id);fresh.call({op:'tick',ms:this.ms});this.pump();
   this.event([23,id,0,0,0]);
  }
  readyLeader(old,id){
   return this.until(()=>{
    let l;try{l=this.leader();}catch{return null;}
    const p=this.statuses()[l];
    return p.committedVoters===old&&!p.committedJoint&&!p.jointVoters&&p.configIndex===p.committedConfigIndex&&p.last===p.commit&&this.call(l,{op:'membership-match',id})>=p.commit?l:null;
   },60000);
  }
  retire(id,mask){
   const r=this.nodes[id]?.up?this.call(id,{op:'status'}):null;
   if(!r||r.committedVoters!==mask||r.committedJoint||r.voting)throw Error('Removed identity has not applied the final configuration; recover it first');
   this.images.set(id,this.nodes[id].image());this.nodes[id].close();this.nodes[id]=null;this.retired.add(id);this.blocked.delete(id);
   this.queue=this.queue.filter(f=>f.from!==id&&f.to!==id);this.event([24,id,0,0,0]);
  }
  // Recoverable host intent is not a voter configuration. Every retry is
  // validated against the elected C++ leader and its persisted log.
  async resumeMembership(){
   if(!this.pendingMembership)throw Error('No pending membership change');
   const p=validateIntent(this.pendingMembership);
   if(p.action==='add')await this.prepareLearner(p.id);
   else if(!this.nodes[p.id]?.up)throw Error('Recover the outgoing replica before resuming removal');
   let l=this.until(()=>{try{return this.leader();}catch{return null;}},60000);
   let s=this.statuses()[l];
   const final=s.committedVoters===p.target&&!s.committedJoint;
   const stableOld=s.committedVoters===p.old&&!s.committedJoint&&!s.jointVoters&&s.configIndex===s.committedConfigIndex;
   const jointMatches=(s.committedVoters===p.old&&s.committedJoint===p.target)||(s.voters===p.old&&s.jointVoters===p.target)||(s.voters===p.target&&!s.jointVoters&&s.committedVoters===p.old);
   if(!final&&!stableOld&&!jointMatches)throw Error('Membership changed since request; refusing stale intent');
   if(!final&&stableOld){
    if(p.action==='remove'&&l===p.id)throw Error('Outgoing member is leader; change leadership before retrying');
    l=this.readyLeader(p.old,p.id);this.call(l,{op:'membership-propose',mask:p.target});
   }
   this.settle(p.target,p.action==='remove'?p.id:null);
   if(p.action==='remove')this.retire(p.id,p.target);
   this.pendingMembership=null;return p.id;
  }
  async addNode(){
   if(this.pendingMembership)throw Error('Resume the pending membership change first');
   const leader=this.leader(),s=this.statuses()[leader],mask=s.committedVoters;
   if(s.jointVoters||s.committedJoint||s.configIndex!==s.committedConfigIndex)throw Error('Previous membership transition still in progress');
   let id=-1;for(let i=0;i<7;i++)if(!(mask&(1<<i))){id=i;break;}
   if(id<0)throw Error('Seven-node capacity reached');
   this.pendingMembership=validateIntent({action:'add',id,old:mask,target:mask|(1<<id)});
   return this.resumeMembership();
  }
  async removeNode(id){
   if(this.pendingMembership)throw Error('Resume the pending membership change first');
   const leader=this.leader(),s=this.statuses()[leader],mask=s.committedVoters;
   if(id===leader)throw Error('Transfer leadership by crashing/recovering first; serving leader removal is disabled');
   if(!Number.isInteger(id)||!(mask&(1<<id))||!this.nodes[id]?.up)throw Error('Select an online voting follower');
   if(mask.toString(2).replace(/0/g,'').length<=3)throw Error('Minimum three voting members');
   if(s.jointVoters||s.committedJoint||s.configIndex!==s.committedConfigIndex)throw Error('Membership transition in progress');
   this.pendingMembership=validateIntent({action:'remove',id,old:mask,target:mask&~(1<<id)});
   return this.resumeMembership();
  }
  checkpoint(){
   if(this.nodes.some((n,id)=>!n?.up&&!this.retired.has(id)&&this.images.has(id)))throw Error('Recover all non-retired replicas before checkpoint');
   const images=this.nodes.map((n,id)=>n?.up?n.image():this.retired.has(id)?this.images.get(id):null);
   images.initialCount=this.initialCount;images.retired=[...this.retired];images.pendingMembership=this.pendingMembership;return images;
  }
  close(){for(const n of this.nodes)n?.close();this.nodes=[];this.queue=[];}
 }
 function storage(){return new Promise((resolve,reject)=>{const req=indexedDB.open('raftdb-unified-checkpoints',1);req.onupgradeneeded=()=>req.result.createObjectStore('clusters');req.onerror=()=>reject(req.error);req.onsuccess=()=>resolve(req.result);});}
 async function saveCheckpoint(name,cluster){const images=cluster.checkpoint(),db=await storage();try{await new Promise((resolve,reject)=>{const tx=db.transaction('clusters','readwrite');tx.objectStore('clusters').put({version:3,images,initialCount:images.initialCount,retired:images.retired,pendingMembership:images.pendingMembership},name);tx.oncomplete=resolve;tx.onerror=()=>reject(tx.error);tx.onabort=()=>reject(tx.error||Error('Checkpoint aborted'));});}finally{db.close();}}
 async function loadCheckpoint(name){const db=await storage();try{return await new Promise((resolve,reject)=>{const tx=db.transaction('clusters','readonly'),req=tx.objectStore('clusters').get(name);req.onerror=()=>reject(req.error);req.onsuccess=()=>{const v=req.result;if(!v)return resolve(null);if(!Array.isArray(v.images)||v.images.length<3||v.images.length>7||![1,2,3].includes(v.version))return reject(Error('Invalid checkpoint'));if(v.version>=2){if(!Number.isInteger(v.initialCount)||v.initialCount<3||v.initialCount>7||!Array.isArray(v.retired))return reject(Error('Invalid membership checkpoint'));v.images.initialCount=v.initialCount;v.images.retired=v.retired;if(v.version===3&&v.pendingMembership){try{v.images.pendingMembership=validateIntent(v.pendingMembership);}catch(e){return reject(e);}}}resolve(v.images);};});}finally{db.close();}}
 Object.assign(global,{UnifiedCluster,saveUnifiedCheckpoint:saveCheckpoint,loadUnifiedCheckpoint:loadCheckpoint});
})(globalThis);
