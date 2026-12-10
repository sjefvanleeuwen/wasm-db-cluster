/* Original dashboard presentation and browser controls. Every database read,
 * mutation, policy decision, SQL plan and history operation calls C++ WASM. */
'use strict';
const $=id=>document.getElementById(id);
const esc=x=>String(x??'').replace(/[&<>"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
let cluster=null,running=true,busy=false,loading=false,durableName=null,saving=false,lastSaved='',policyLab=null,inspections=new Map();
const nodeCardData=new WeakMap();
const now=()=>Date.now(), wait=ms=>new Promise(r=>setTimeout(r,ms));
function utc(s,fallback=now()){if(!s)return fallback;if(!/(Z|[+-]\d{2}:\d{2})$/i.test(s))throw Error('Use an explicit UTC offset or Z');const t=Date.parse(s);if(!Number.isSafeInteger(t))throw Error('Invalid timestamp');return t;}
function leader(){return cluster.leader();}
function at(id,request){return cluster.call(id,request);}
function info(id,s){if(!s.up)return inspections.get(id)?.data||{inventory:[],log:[]};const key=[s.term,s.last,s.commit,s.applied,s.base,s.vote,s.revision].join(':');let old=inspections.get(id);if(!old||old.key!==key){old={key,data:at(id,{op:'inspect'})};inspections.set(id,old);}return old.data;}
function settings(){cluster.network(Number($('latency').value),Number($('loss').value));}
function status(s){$('status').textContent=s;}
function leaderMaybe(){let a=cluster.leaders();return a.length===1?a[0]:-1;}
function readRev(id){let rev=$('tt-asof').value,known=$('tt-known').value;if(rev!==''&&known)throw Error('Choose one transaction-time selector');return at(id,{op:'resolve',...(rev!==''?{revision:Number(rev)}:known?{knownAt:utc(known)}:{})});}
function factQuery(id,table,key,t,rev){return at(id,{op:'facts',table,...(key?{key}:{}),at:t,revision:rev});}
function output(id,fn){try{$(id).textContent=JSON.stringify(fn(),null,2);}catch(e){$(id).textContent='Error: '+e.message;}}
function requireIdle(){if(!cluster||busy)throw Error('Another operation is in progress');}
function submit(c,id=leader()){const rid=cluster.nextId();cluster.submit(id,{...c,ts:c.ts??now()},rid);return rid;}
function commit(c){const r=cluster.commit({...c,ts:c.ts??now()});if(r.outcome!=='applied')throw Error(r.outcome);return r.revision;}
function equal(){const s=cluster.visible();return s.every(x=>x.up)&&new Set(s.map(x=>info(x.id,x).fingerprint)).size===1;}
function renderNodes(nodes,data,activeMask){
 const list=$('nodes'),visible=new Set(nodes.map(n=>n.id)),cards=new Map();
 for(const card of [...list.children]){
  const id=Number(card.dataset.node);
  if(visible.has(id))cards.set(id,card);
  else card.remove();
 }
 for(const [position,n] of nodes.entries()){
  const i=n.id,v=data[position],up=n.up,leading=up&&n.role===2;
  let card=cards.get(i);
  // Keep the controls mounted while the simulation ticks. A user can press
  // a button before a tick and release it after the node status updates.
  if(!card){
   card=document.createElement('article');card.className='node';card.dataset.node=i;
   card.innerHTML='<div class="row spread"><h3>Node '+(i+1)+'</h3><span data-node-role></span></div>'+
    '<p class="mono small"><span data-node-term></span><br><span data-node-log></span></p>'+
    '<table><thead><tr><th>SKU</th><th>Label</th><th>Qty</th></tr></thead><tbody></tbody></table>'+
    '<div class="row" style="margin-top:12px"><button data-node-power data-act="crash" data-i="'+i+'">Crash</button>'+
    '<button data-act="isolate" data-i="'+i+'">Isolate</button><button data-act="export" data-i="'+i+'">Export .db</button></div>'+
    '<details style="margin-top:12px"><summary class="small muted">Raft log / payload</summary><pre></pre></details>';
   list.insertBefore(card,list.children[position]??null);
  }
  card.classList.toggle('leader',leading);
  card.classList.toggle('offline',!up);
  const role=card.querySelector('[data-node-role]'),vote=n.vote??v.vote??-1;
  role.className=leading?'green':'muted';
  role.textContent=!up?'OFFLINE':!(activeMask&(1<<i))?'LEARNER':['FOLLOWER','CANDIDATE','LEADER'][n.role];
  card.querySelector('[data-node-term]').textContent='Term '+(n.term??v.term??'—')+' · vote '+(vote<0?'—':vote+1);
  card.querySelector('[data-node-log]').textContent='Log '+(n.last??v.last??0)+' · base '+(n.base??v.base??0)+' · commit '+(n.commit??v.commit??0)+' · applied '+(n.applied??v.applied??0);
  if(nodeCardData.get(card)!==v){
   card.querySelector('tbody').innerHTML=(v.inventory||[]).length?v.inventory.map(a=>'<tr><td>'+esc(a.sku)+'</td><td>'+esc(a.label)+'</td><td>'+esc(a.quantity)+'</td></tr>').join(''):'<tr><td colspan="3" class="muted">Empty database</td></tr>';
   card.querySelector('pre').textContent=(v.log||[]).map(l=>l.index+' T'+l.term+' '+(l.committed?'✓':'…')+' '+(l.payload||'(no-op)')).join('\n');
   nodeCardData.set(card,v);
  }
  const button=card.querySelector('[data-node-power]'),action=up?'crash':'recover';
  if(button.dataset.act!==action){button.dataset.act=action;button.textContent=up?'Crash':'Recover';}
  button.disabled=busy;
  card.querySelector('[data-act="isolate"]').disabled=busy;
 }
}
function render(){
 if(!cluster)return;const x=cluster,s=x.visible(),leaders=s.filter(n=>n.up&&n.role===2).map(n=>n.id),d=s.map(n=>info(n.id,n));const cfg=x.membership(),pop=m=>m.toString(2).replace(/0/g,'').length;const oldMask=cfg?.committedVoters||0,newMask=cfg?.committedJoint||cfg?.jointVoters||0,activeMask=oldMask|newMask;const pending=x.pendingMembership,transition=!!pending||!!newMask||cfg?.configIndex!==cfg?.committedConfigIndex;const count=pop(oldMask);$('quorum-count').textContent=newMask?'Joint '+(Math.floor(count/2)+1)+' + '+(Math.floor(pop(newMask)/2)+1):(Math.floor(count/2)+1)+' / '+count;$('membership-status').textContent=(newMask?'Joint consensus · old '+count+' / new '+pop(newMask)+' voters':count+' voting members')+(pending?' · '+pending.action+' N'+(pending.id+1)+' pending':'');$('add-node').disabled=busy||!cfg||transition||pop(activeMask)>=7;$('remove-node').disabled=busy||!cfg||transition||count<=3;$('resume-membership').disabled=busy||!pending;const choices=s.map(n=>({id:n.id,label:'Node '+(n.id+1)+(activeMask&(1<<n.id)?'':' · learner')}));for(const key of ['target','readnode','tt-node','remove-target']){let el=$(key),prev=el.value,opts=(key==='target'?[{id:'auto',label:'Automatic leader'}]:[]).concat(key==='remove-target'?choices.filter(n=>n.id!==leaders[0]&&(activeMask&(1<<n.id))):choices);if(el.options.length!==opts.length||opts.some((o,i)=>el.options[i]?.value!==String(o.id))){el.replaceChildren(...opts.map(o=>new Option(o.label,o.id)));if(opts.some(o=>String(o.id)===prev))el.value=prev;}}
 $('leaders').textContent=leaders.length?leaders.map(i=>'N'+(i+1)).join(', '):'None';
 $('frames').textContent=x.sent;const eq=s.every(n=>n.up)&&new Set(d.map(n=>n.fingerprint)).size===1;
 $('sync').textContent=eq?'Equal':'Lagging';$('sync').className=eq?'green':'blue';
 $('clock').textContent=(x.ms/1000).toFixed(2)+'s · '+x.dropped+' dropped';
 renderNodes(s,d,activeMask);
 const pos={};if(s.length===3)s.forEach((n,i)=>pos[n.id]=[[100,100],[300,32],[500,100]][i]);else s.forEach((n,i)=>{const a=-Math.PI/2+i*2*Math.PI/s.length;pos[n.id]=[300+235*Math.cos(a),77+52*Math.sin(a)];});let svg='';
 for(let p=0;p<s.length;p++)for(let q=p+1;q<s.length;q++){const i=s[p].id,j=s[q].id,a=pos[i],b=pos[j],ok=!x.blocked.has(i)&&!x.blocked.has(j)&&s[p].up&&s[q].up;svg+='<line x1="'+a[0]+'" y1="'+a[1]+'" x2="'+b[0]+'" y2="'+b[1]+'" stroke="'+(ok?'#486781':'#e56a78')+'" stroke-width="2" '+(ok?'':'stroke-dasharray="6 5"')+'/>';}
 for(const p of x.queue.slice(0,40)){const a=pos[p.from],b=pos[p.to];if(!a||!b)continue;const f=Math.max(0,Math.min(1,1-(p.due-x.ms)/Math.max(1,x.latency)));svg+='<circle cx="'+(a[0]+(b[0]-a[0])*f)+'" cy="'+(a[1]+(b[1]-a[1])*f)+'" r="4" fill="#8fc5ff"/>';}
 for(const n of s){const i=n.id,[a,b]=pos[i],color=!n.up?'#aa5463':n.role===2?'#39bc91':'#528dc9';svg+='<circle cx="'+a+'" cy="'+b+'" r="26" fill="#142436" stroke="'+color+'" stroke-width="3"/><text x="'+a+'" y="'+(b+5)+'" text-anchor="middle" fill="#e5edf7" font-size="14">N'+(i+1)+'</text>';}
 $('network').innerHTML=svg;
 $('receipts').innerHTML=[...x.pending].reverse().slice(0,20).map(([id,p])=>{const r=x.status(id);return '<tr><td>'+id+'</td><td>N'+(p.node+1)+'</td><td>'+esc(p.text)+'</td><td>'+r.applied+'/'+count+'</td><td class="'+(r.applied?'green':'muted')+'">'+esc(r.outcome||'Pending / not committed')+'</td></tr>';}).join('');
 const names={1:'Election started',2:'Vote granted',3:'Vote denied',4:'Vote received',5:'Leader elected',6:'Log appended',7:'Step down',8:'Log mismatch',9:'Quorum commit',10:'Applied',11:'Conflict truncated',12:'Crash',13:'Recovery',14:'Link change',15:'Network healed',16:'Client submission',18:'Safety violation',19:'Log compacted',20:'Snapshot installed',21:'Joint configuration proposed',22:'Final configuration proposed',23:'Learner provisioned',24:'Voter removed'};
 $('trace').textContent=x.events.slice(-70).reverse().map(e=>(e[0]/1000).toFixed(2)+'s N'+(e[2]+1)+' '+(names[e[1]]||'Init')+' ['+e.slice(3).join(', ')+']').join('\n');
}
async function fresh(images=null){const n=await UnifiedCluster.open(images);const old=cluster;cluster=n;globalThis.unifiedCluster=n;inspections.clear();old?.close();settings();n.step(600);render();}
async function persist(force=false){if(!durableName||saving||cluster.visible().some(n=>!n.up))return;const x=cluster,name=durableName,stamp=x.statuses().map(n=>[n.term,n.vote,n.last,n.commit,n.base,n.committedConfigIndex,n.retired].join(':')).join('|')+JSON.stringify(x.pendingMembership);if(!force&&stamp===lastSaved)return;saving=true;try{await saveUnifiedCheckpoint(name,x);if(cluster===x&&durableName===name)lastSaved=stamp;}catch(e){$('durable-status').textContent='Checkpoint error: '+e.message;throw e;}finally{saving=false;}}
async function flush(){while(saving)await wait(15);await persist(true);}
async function exclusive(fn){requireIdle();busy=true;try{return await fn();}finally{busy=false;render();}}
async function load(){if(loading||cluster)return;loading=true;$('retry').disabled=true;$('provider').disabled=true;try{await fresh();$('load').textContent='Unified C++ WASM · SQLite '+info(0,cluster.statuses()[0]).sqliteVersion+' · Independent engines, each with its own Raft and SQLite.';$('engine').textContent='WASM ONLINE';$('engine').className='small green';$('controls').hidden=false;render();}catch(e){$('load').textContent='Unable to initialize C++ WASM: '+e.message;$('retry').disabled=false;}finally{loading=false;}}
function command(){let op=$('op').value,c={op,sku:$('sku').value.trim()};if(op==='put')c.label=$('label').value;if(op==='transfer')c.to=$('to').value.trim();if(op!=='delete')c.qty=Number($('qty').value);return c;}
function preview(){const c=command();$('labwrap').style.display=c.op==='put'?'':'none';$('towrap').style.display=c.op==='transfer'?'':'none';$('towrap').hidden=c.op!=='transfer';$('qtywrap').style.display=c.op==='delete'?'none':'';$('sql').textContent=({put:'INSERT INTO inventory(sku,label,quantity) VALUES(?,?,?) ON CONFLICT(sku) DO UPDATE SET label=excluded.label, quantity=excluded.quantity;',adjust:'UPDATE inventory SET quantity=quantity+? WHERE sku=?;',delete:'DELETE FROM inventory WHERE sku=?;',transfer:'BEGIN; UPDATE inventory SET quantity=quantity-? WHERE sku=?; UPDATE inventory SET quantity=quantity+? WHERE sku=?; COMMIT;'})[c.op]+'\nPayload: '+JSON.stringify(c);}
$('op').onchange=preview;for(const id of ['sku','label','qty','to'])$(id).oninput=preview;preview();
$('retry').onclick=load;$('pause').onclick=()=>{running=!running;$('pause').textContent=running?'Pause':'Resume';};
$('step').onclick=()=>{if(!busy){cluster.step(100);render();}};$('heal').onclick=()=>{cluster.heal();render();};
$('loss').onchange=$('latency').onchange=()=>{try{settings();}catch(e){status(e.message);}};
$('add-node').onclick=()=>exclusive(async()=>{status('Provisioning learner and synchronizing committed log…');const id=await cluster.addNode();inspections.clear();await flush();status('Node '+(id+1)+' joined through committed joint consensus.');}).catch(e=>status(e.message));
$('resume-membership').onclick=()=>exclusive(async()=>{status('Resuming membership transition from the persisted Raft log…');const id=await cluster.resumeMembership();inspections.clear();await flush();status('Membership transition for node '+(id+1)+' completed.');}).catch(e=>status(e.message));
$('remove-node').onclick=()=>exclusive(async()=>{const id=Number($('remove-target').value);status('Committing joint membership removal…');await cluster.removeNode(id);inspections.clear();await flush();status('Node '+(id+1)+' removed through committed joint consensus.');}).catch(e=>status(e.message));
$('reset').onclick=()=>exclusive(async()=>{if(durableName)throw Error('Reset is disabled for named storage');await fresh();status('Fresh cluster.');}).catch(e=>status(e.message));
$('submit').onclick=()=>{try{requireIdle();let t=$('target').value,i=t==='auto'?leader():Number(t);let id=submit(command(),i);status('Request '+id+' accepted into Raft log; awaiting commitment.');render();}catch(e){status(e.message);}};
$('seed').onclick=()=>{try{requireIdle();let i=leader(),n=0;for(const [sku,label,qty] of [['SSD-01','NVMe SSD',24],['RAM-01','64 GB RAM',16],['CPU-01','Processor',8],['GPU-01','Graphics card',6],['NET-01','Network adapter',32]]){submit({op:'put',sku,label,qty},i);n++;}status(n+' of 5 sample writes accepted; awaiting quorum.');render();}catch(e){status(e.message);}};
$('compact').onclick=()=>{try{requireIdle();let n=0;for(const s of cluster.visible())if(s.up&&at(s.id,{op:'compact'}).compacted)n++;status('Compacted '+n+' replicas; temporal history preserved.');render();}catch(e){status(e.message);}};
$('nodes').onclick=async e=>{const b=e.target.closest('button[data-act]');if(!b)return;const i=Number(b.dataset.i),a=b.dataset.act;
 try{
  if(a==='export'){
   const data=cluster.nodes[i]?.up?cluster.nodes[i].image():cluster.images.get(i);
   if(!data)throw Error('No replica image');
   const url=URL.createObjectURL(new Blob([data],{type:'application/x-sqlite3'})),link=document.createElement('a');
   link.href=url;link.download='node-'+(i+1)+'.sqlite';link.click();setTimeout(()=>URL.revokeObjectURL(url),1000);
  }else await exclusive(async()=>{
   if(a==='recover'){
    status('Recovering node '+(i+1)+'…');render();
    await cluster.restart(i);
    status('Node '+(i+1)+' restarted.');
   }else if(a==='crash'){
    cluster.crash(i);
    status('Node '+(i+1)+' is offline.');
   }else cluster.isolate(i);
  });
 }catch(e){status(e.message);}
};
$('demo').onclick=()=>exclusive(async()=>{if(durableName)throw Error('Partition demo is disabled for named storage');running=false;$('pause').textContent='Resume';$('demo').disabled=true;try{await fresh();const x=cluster,advance=async(ms)=>{for(let k=0;k<ms;k+=100){x.step(100);render();await wait(15);}};let a=leader();submit({op:'put',sku:'DEMO',label:'Inventory demo',qty:10},a);await advance(1600);x.isolate(a);const bad=submit({op:'put',sku:'DEMO',label:'Uncommitted old leader',qty:999},a);status('Old leader isolated; tries to write 999 without quorum.');await advance(2600);const b=x.leaders().find(i=>i!==a);if(b===undefined)throw Error('No new leader');submit({op:'put',sku:'DEMO',label:'Committed majority',qty:17},b);status('New leader writes 17 through majority.');await advance(1600);x.heal();await advance(2600);const s=x.statuses();status(equal()&&x.status(bad).applied===0&&s.every(n=>info(n.id,n).inventory[0]?.quantity===17)?'PASS: all databases contain 17; the isolated write of 999 was never applied.':'FAIL: inspect replica state');}finally{$('demo').disabled=false;}}).catch(e=>status(e.message));
const readQueries={inventory:'SELECT sku,label,quantity FROM inventory ORDER BY sku',totals:'SELECT COUNT(*) AS items, COALESCE(SUM(quantity),0) AS total_quantity FROM inventory',audit:'SELECT request_id,log_index,command,outcome FROM local_receipts ORDER BY log_index',schema:"SELECT name,sql FROM sqlite_master WHERE type='table' ORDER BY name"};
$('query').onchange=()=>{$('readsql').textContent=readQueries[$('query').value];};$('query').onchange();
$('read').onclick=()=>{try{const rows=at(Number($('readnode').value),{op:'explore',kind:$('query').value}),keys=Object.keys(rows[0]||{});$('readresults').innerHTML=rows.length?'<thead><tr>'+keys.map(k=>'<th>'+esc(k)+'</th>').join('')+'</tr></thead><tbody>'+rows.map(r=>'<tr>'+keys.map(k=>'<td>'+esc(r[k])+'</td>').join('')+'</tr>').join('')+'</tbody>':'<tbody><tr><td>No rows</td></tr></tbody>';}catch(e){$('readresults').textContent=e.message;}};
function ttWrite(op){try{requireIdle();const c={op,table:$('tt-table').value,key:$('tt-key').value};if($('tt-from').value)c.from=utc($('tt-from').value);if($('tt-to').value)c.to=utc($('tt-to').value);if(op==='set')c.value=JSON.parse($('tt-value').value);const id=submit({op:'temporal',changes:[c]});$('tt-write-status').textContent='Request '+id+' submitted; see transaction receipts.';render();}catch(e){$('tt-write-status').textContent=e.message;}}
$('tt-set').onclick=()=>ttWrite('set');$('tt-delete').onclick=()=>ttWrite('delete');
$('tt-read').onclick=()=>output('tt-output',()=>{let id=Number($('tt-node').value);return factQuery(id,$('tt-table').value,$('tt-key').value,utc($('tt-at').value),readRev(id));});
$('tt-history').onclick=()=>output('tt-output',()=>at(Number($('tt-node').value),{op:'history',table:$('tt-table').value,key:$('tt-key').value||null}));
$('tt-timeline').onclick=()=>output('tt-output',()=>at(Number($('tt-node').value),{op:'timeline'}));
$('temporal-demo').onclick=()=>output('tt-output',()=>{requireIdle();const table='prices',key='DEMO-'+cluster.nextId(),from='2025-01-01T00:00:00Z',to='2025-03-01T00:00:00Z',atTime='2025-02-15T00:00:00Z';const a=commit({op:'temporal',changes:[{op:'set',table,key,from:utc(from),value:{price:100,currency:'EUR'}}]});cluster.step(1000);const b=commit({op:'temporal',changes:[{op:'set',table,key,from:utc('2025-02-01T00:00:00Z'),to:utc(to),value:{price:85,currency:'EUR'}}]});cluster.step(1000);$('tt-table').value=table;$('tt-key').value=key;$('tt-at').value=atTime;$('tt-asof').value=b;$('tt-known').value='';const before=factQuery(0,table,key,utc(atTime),a),after=factQuery(0,table,key,utc(atTime),b);render();return {result:before[0]?.value.price===100&&after[0]?.value.price===85&&equal()?'PASS: historical knowledge preserved on all replicas':'FAIL',validAt:atTime,before,after,versions:at(0,{op:'history',table,key})};});
function sqlRun(sql,params,t,to=null,rev=null){const read=/^\s*(SELECT|WITH)\b/i.test(sql),i=read?Number($('tt-node').value):leader(),revision=rev??at(i,{op:'resolve'});if(read)return at(i,{op:'sql-query',revision,at:t,sql,params});if(rev!==null)throw Error('Write requires latest revision');const patch=at(i,{op:'sql-plan',revision,at:t,to,ts:now(),sql,params});if(!patch)return {outcome:'no changes'};return {revision:commit(patch),outcome:'applied'};}
$('sql-execute').onclick=()=>output('managed-output',()=>{requireIdle();const r=sqlRun($('managed-sql').value,JSON.parse($('sql-params').value),utc($('sql-at').value),$('sql-to').value?utc($('sql-to').value):null,$('sql-asof').value===''?null:Number($('sql-asof').value));render();return r;});
$('sql-demo').onclick=()=>output('managed-output',()=>{requireIdle();const name='demo_products_'+cluster.nextId(),q='SELECT * FROM '+name;sqlRun('CREATE TABLE '+name+'(id INTEGER PRIMARY KEY,price INTEGER)',[],now());const first=sqlRun('INSERT INTO '+name+' VALUES(1,100)',[],utc('2025-01-01T00:00:00Z')).revision;sqlRun('UPDATE '+name+' SET price=85 WHERE id=1',[],utc('2025-02-01T00:00:00Z'),utc('2025-03-01T00:00:00Z'));cluster.step(1000);const t='2025-02-15T00:00:00Z',before=sqlRun(q,[],utc(t),null,first),after=sqlRun(q,[],utc(t));$('managed-sql').value=q;$('sql-at').value=t;$('sql-asof').value='';$('sql-to').value='';render();return {result:before[0]?.price===100&&after[0]?.price===85&&equal()?'PASS: temporal SQL time travel':'FAIL',before,after,firstRevision:first};});
$('compile').onclick=()=>output('output',()=>at(Number($('tt-node').value),{op:'compile-select',sql:$('select').value,params:JSON.parse($('params').value)}));
$('execute').onclick=()=>output('output',()=>{const id=Number($('tt-node').value);return at(id,{op:'select-snapshot',revision:readRev(id),at:utc($('tt-at').value),sql:$('select').value,params:JSON.parse($('params').value)});});
$('durable-open').onclick=()=>exclusive(async()=>{const name=$('durable-name').value.trim();if(!/^[A-Za-z0-9_-]{1,48}$/.test(name))throw Error('Use a simple 1–48 character namespace');await flush();const images=await loadUnifiedCheckpoint(name);await fresh(images);durableName=name;lastSaved='';await flush();running=true;$('pause').textContent='Pause';$('reset').disabled=true;$('demo').disabled=true;$('durable-status').textContent=images?'Resumed durable cluster':'New durable cluster';}).catch(e=>$('durable-status').textContent=e.message);
$('durable-restart').onclick=()=>exclusive(async()=>{if(!durableName)throw Error('Open a durable cluster first');if(cluster.visible().some(n=>!n.up))throw Error('Recover all replicas before saving');await flush();const images=await loadUnifiedCheckpoint(durableName);await fresh(images);$('durable-status').textContent='All replicas restored from storage';}).catch(e=>$('durable-status').textContent=e.message);
function labQuery(x,actor,plan,opts={}){const r=x.client(actor,{op:'query',plan,...opts},now());if(r.status!==200)throw Error(r.body.error||r.body.outcome);return r.body;}
$('policy-demo').onclick=()=>exclusive(async()=>{policyLab?.close();const x=await UnifiedCluster.open();policyLab=x;const put=(op,body)=>{const r=x.commit({op,ts:now(),...body});if(r.outcome!=='applied')throw Error(r.outcome);return r.revision;};put('secBootstrap',{subject:'root',tenant:'A'});for(const [subject,tenant] of [['alice','A'],['bob','B']])put('secIdentity',{actor:'root',subject,value:{tenant,roles:['reader']}});for(const action of ['read','history'])put('secPolicy',{actor:'root',key:action,value:{effect:'allow',action,role:'reader',table:'records',columns:['name']}});const rev=put('temporal',{changes:[{op:'set',table:'records',key:'A1',from:0,value:{tenant:'A',name:'Alpha',salary:100}},{op:'set',table:'records',key:'B1',from:0,value:{tenant:'B',name:'Beta',salary:200}}]});const scan={op:'scan',table:'records'},a=labQuery(x,'alice',scan).rows,b=labQuery(x,'bob',scan).rows;put('secPolicy',{actor:'root',key:'read',value:{effect:'deny',action:'read',subject:'alice',table:'records',columns:'*'}});const revoked=labQuery(x,'alice',scan,{revision:rev,at:500}).rows;put('secPolicy',{actor:'root',key:'read',value:{effect:'allow',action:'read',role:'reader',table:'records',columns:['name']}});$('policy-output').textContent=JSON.stringify({result:a[0]?.values.name==='Alpha'&&b[0]?.values.name==='Beta'&&!Object.hasOwn(a[0].values,'salary')&&revoked.length===0?'PASS: tenant isolation, column masking and historical revocation':'FAIL',alice:a,bob:b,revokedHistorical:revoked},null,2);}).catch(e=>$('policy-output').textContent='Denied or unavailable: '+e.message);
function requireLab(){if(!policyLab)throw Error('Start the isolated lab first');return policyLab;}
$('policy-query').onclick=()=>output('policy-output',()=>labQuery(requireLab(),$('policy-user').value,{op:'scan',table:'records'}));
$('policy-aggregate').onclick=()=>output('policy-output',()=>labQuery(requireLab(),$('policy-user').value,{op:'group',input:{op:'scan',table:'records'},by:[],measures:[{fn:'count',as:'visibleCount'}]}));
$('policy-revoke').onclick=()=>output('policy-output',()=>{const x=requireLab();const r=x.commit({op:'secIdentity',ts:now(),actor:'root',subject:'alice',value:null});return {result:'Alice identity revoked',receipt:r,audit:x.call(x.leader(),{op:'explore',kind:'audit'})};});
$('tests').onclick=()=>exclusive(async()=>{const button=$('tests');button.disabled=true;$('results').textContent='Running actual C++ WASM checks…';let x,rs=[];const test=(name,fn)=>{try{if(!fn())throw Error('Assertion failed');rs.push({name,pass:true});}catch(e){rs.push({name,pass:false,error:e.message});}};try{x=await UnifiedCluster.open();test('Three replicas and one leader',()=>x.statuses().length===3&&x.leaders().length===1);let a=x.commit({op:'temporal',ts:1000,changes:[{op:'set',table:'facts',key:'A',from:0,value:{v:10}}]});test('Committed temporal record',()=>a.outcome==='applied');let b=x.commit({op:'temporal',ts:1100,changes:[{op:'set',table:'facts',key:'A',from:25,to:75,value:{v:20}}]});let query=(r,t)=>x.call(x.leader(),{op:'select-snapshot',revision:r,at:t,sql:'SELECT v FROM facts',params:[]}).rows[0].values.v;test('Historical revision preserved',()=>query(a.revision,50)===10);test('Valid-time correction',()=>query(b.revision,50)===20&&query(b.revision,75)===10);test('Parameterized C++ SELECT compiler',()=>x.call(x.leader(),{op:'compile-select',sql:'SELECT v FROM facts WHERE v >= ?',params:[10]}).op==='project');test('Malformed SELECT rejected',()=>{try{x.call(x.leader(),{op:'compile-select',sql:'SELECT * FROM facts; DELETE FROM facts',params:[]});return false;}catch{return true;}});const old=x.leader();x.crash(old);x.step(1800);test('Leader failover',()=>x.leader()!==old);await x.restart(old);x.step(1200);test('Recovered replicas preserve revision',()=>x.statuses().every(s=>s.revision>=b.revision));test('Replica compaction',()=>x.statuses().every(s=>x.call(s.id,{op:'compact'}).base>0));const images=x.checkpoint();test('Three SQLite checkpoint images',()=>images.every(i=>i.length>0));}finally{x?.close();button.disabled=false;$('results').innerHTML='<p class="'+(rs.every(r=>r.pass)?'green':'red')+'">'+rs.filter(r=>r.pass).length+'/'+rs.length+' passed (unified engine checks)</p>'+rs.map(r=>'<p class="'+(r.pass?'green':'red')+'">'+(r.pass?'PASS':'FAIL')+' · '+esc(r.name)+' '+esc(r.error||'')+'</p>').join('');}}).catch(e=>$('results').textContent=e.message);
setInterval(()=>{if(cluster&&running&&!busy){try{cluster.step(100);render();persist().catch(()=>{});}catch(e){running=false;$('pause').textContent='Resume';status('Fatal state-machine error: '+e.message);}}},100);
load();
