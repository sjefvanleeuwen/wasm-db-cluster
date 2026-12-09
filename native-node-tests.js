'use strict';
const assert=require('node:assert/strict'),fs=require('node:fs'),os=require('node:os'),path=require('node:path'),crypto=require('node:crypto'),{fork,execFileSync}=require('node:child_process');
const {EncryptedRaftStorage}=require('./encrypted-storage'),{NativeDatabaseNode}=require('./native-node'),{MutualTlsProvider}=require('./tls-transport');
const https=require('node:https'),{JwtIdentityProvider,FileSecurityAudit}=require('./native-security'),{NativeSecurityGateway}=require('./native-async-gateway'),{createSecureApiServer}=require('./native-gateway');
const {RaftDBClient}=require('./raftdb-client'),{PrincipalQuota}=require('./resource-quota'),{EncryptedSpillWorkspace}=require('./encrypted-spill');
const wait=ms=>new Promise(r=>setTimeout(r,ms));
async function child(){
 let host,transport,api;
 process.on('message',async m=>{
  try{
   let value;
   if(m.op==='init'){
    const cfg=m.config,read=n=>fs.readFileSync(path.join(cfg.dir,n));
    transport=new MutualTlsProvider({nodeId:cfg.id,key:read('n'+cfg.id+'.key'),cert:read('n'+cfg.id+'.pem'),ca:read('ca.pem'),port:cfg.port||0});
    const addr=await transport.start(),SQL=await require('sql.js')(),provider=new SQLJsProvider(SQL);
    const storage=new EncryptedRaftStorage(path.join(cfg.dir,'state-'+cfg.id),{clusterId:'ci-native',keys:{k:Buffer.from(cfg.secret,'hex')},activeKey:'k'});
    host=new NativeDatabaseNode({module:new WebAssembly.Module(fs.readFileSync(__dirname+'/raft-node.wasm')),provider,transport,storage,nodeId:cfg.id,resume:cfg.resume});
    value=addr.port;
   }else if(m.op==='peers'){transport.setPeers(m.peers);host.start();value=true}
   else if(m.op==='api'){
    const cfg=m.config,read=n=>fs.readFileSync(path.join(cfg.dir,n));
    const identity=new JwtIdentityProvider(cfg.auth);
    const audit=new FileSecurityAudit(path.join(cfg.dir,'audit-'+cfg.id+'.jsonl'),Buffer.from(cfg.auditKey,'hex'));
    api=createSecureApiServer(new NativeSecurityGateway(host,identity,{audit,maxWait:2500,quota:new PrincipalQuota({burst:50,perSecond:20,maxConcurrent:4}),engineOptions:{spillFactory:()=>new EncryptedSpillWorkspace({directory:cfg.dir}),spillOptions:{runRows:2}}}),{key:read('n'+cfg.id+'.key'),cert:read('n'+cfg.id+'.pem')});
    await new Promise(r=>api.listen(0,'127.0.0.1',r));value=api.address().port;
   }
   else if(m.op==='status')value=host.status();
   else if(m.op==='submit')value=host.submit(m.command);
   else if(m.op==='receipt')value=host.receipt(m.id);
   else if(m.op==='compact')value=host.compact();
   else if(m.op==='read')value=host.state.temporal.query(m.query);
   else if(m.op==='history')value=host.state.temporal.canonical();
   else if(m.op==='close'){if(api)await new Promise(r=>api.close(r));host?.close();process.send({seq:m.seq,value:true});process.disconnect();return}
   else throw Error('Unknown test operation');
   process.send({seq:m.seq,value});
  }catch(e){process.send({seq:m.seq,error:e.message})}
 });
}
function openssl(dir,...args){execFileSync('openssl',args,{cwd:dir,stdio:'ignore'})}
function certs(dir){
 openssl(dir,'req','-x509','-newkey','rsa:2048','-nodes','-keyout','ca.key','-out','ca.pem','-days','1','-subj','/CN=RaftDB native test CA','-addext','basicConstraints=critical,CA:TRUE');
 fs.writeFileSync(path.join(dir,'ext.cnf'),'subjectAltName=DNS:localhost,IP:127.0.0.1\nextendedKeyUsage=serverAuth,clientAuth\n');
 for(let i=0;i<3;i++){openssl(dir,'req','-new','-newkey','rsa:2048','-nodes','-keyout','n'+i+'.key','-out','n'+i+'.csr','-subj','/CN=localhost');openssl(dir,'x509','-req','-in','n'+i+'.csr','-CA','ca.pem','-CAkey','ca.key','-set_serial',String(i+20),'-out','n'+i+'.pem','-days','1','-extfile','ext.cnf')}
}
function encryptionTests(dir){
 const a=crypto.randomBytes(32),b=crypto.randomBytes(32),d=path.join(dir,'encryption'),s=new EncryptedRaftStorage(d,{clusterId:'cluster1',keys:{a,b},activeKey:'a'}),record={raft:new Uint8Array(64).fill(7),snapshot:new TextEncoder().encode('private-price-information')};
 s.save(0,record);const first=fs.readFileSync(s.file(0));assert(!first.includes(Buffer.from('private-price-information')));assert.deepEqual(s.load(0),record);
 s.save(0,record);const second=fs.readFileSync(s.file(0));assert(!first.equals(second),'nonce reused');
 fs.writeFileSync(s.file(1),second);assert.throws(()=>s.load(1),/authentication/);
 const foreign=new EncryptedRaftStorage(d,{clusterId:'other',keys:{a,b},activeKey:'a'});assert.throws(()=>foreign.load(0),/authentication/);
 const corrupt=Buffer.from(second);corrupt[corrupt.length-1]^=1;fs.writeFileSync(s.file(0),corrupt);assert.throws(()=>s.load(0),/authentication/);
 fs.writeFileSync(s.file(0),second);s.rotate(0,'b');const newOnly=new EncryptedRaftStorage(d,{clusterId:'cluster1',keys:{b},activeKey:'b'});assert.deepEqual(newOnly.load(0),record);
 const oldOnly=new EncryptedRaftStorage(d,{clusterId:'cluster1',keys:{a},activeKey:'a'});assert.throws(()=>oldOnly.load(0),/authentication/);
 console.log('PASS: AES-256-GCM storage, random nonce, node/cluster binding, corruption rejection and key rotation');
}
async function main(){
 const dir=fs.mkdtempSync(path.join(os.tmpdir(),'raftdb-native-nodes-')),children=[],ports=[],apiPorts=[],secret=crypto.randomBytes(32).toString('hex'),auditKey=crypto.randomBytes(32).toString('hex');let seq=0;
 const {privateKey,publicKey}=crypto.generateKeyPairSync('rsa',{modulusLength:2048}),issuer='https://native-ci.example.test',audience='raftdb-native';
 const auth={issuer,audience,jwks:{keys:[{...publicKey.export({format:'jwk'}),kid:'k',alg:'RS256',use:'sig'}]},subjects:{root:'root',alice:'alice'}};
 const token=sub=>{const h=Buffer.from(JSON.stringify({alg:'RS256',kid:'k',typ:'at+jwt'})).toString('base64url'),p=Buffer.from(JSON.stringify({iss:issuer,aud:audience,sub,exp:Math.floor(Date.now()/1000)+600})).toString('base64url');return h+'.'+p+'.'+crypto.sign('RSA-SHA256',Buffer.from(h+'.'+p),privateKey).toString('base64url')};
 const rootToken=token('root'),aliceToken=token('alice');
 function http(i,who,url,body,key){
  return new Promise((resolve,reject)=>{const req=https.request({hostname:'127.0.0.1',port:apiPorts[i],path:url,method:'POST',ca:fs.readFileSync(path.join(dir,'ca.pem')),headers:{'content-type':'application/json',authorization:'Bearer '+who,...(key?{'idempotency-key':key}:{})}},r=>{let s='';r.on('data',d=>s+=d);r.on('end',()=>{try{resolve({status:r.statusCode,body:JSON.parse(s)})}catch(e){reject(e)}})});req.on('error',reject);req.setTimeout(8000,()=>req.destroy(Error('HTTPS timeout')));req.end(JSON.stringify(body))});
 }
 async function startApi(i){apiPorts[i]=await rpc(children[i],'api',{config:{dir,id:i,auth,auditKey}});}
 async function call(i,who,url,body,key){const r=await http(i,who,url,body,key);assert.equal(r.status,200,JSON.stringify(r.body));return r.body.result;}

 function rpc(p,op,extra={}){
  return new Promise((resolve,reject)=>{const s=++seq,t=setTimeout(()=>{cleanup();reject(Error('IPC timeout '+op))},12000);
   const cleanup=()=>{clearTimeout(t);p.off('message',on);p.off('exit',exit)};
   const exit=()=>{cleanup();reject(Error('Child exited '+op))};
   const on=m=>{if(m.seq!==s)return;cleanup();m.error?reject(Error(m.error)):resolve(m.value)};
   p.on('message',on);p.once('exit',exit);p.send({seq:s,op,...extra});
  });
 }
 async function start(i,resume=false){
  const p=fork(__filename,['child'],{stdio:['ignore','inherit','inherit','ipc']});children[i]=p;
  ports[i]=await rpc(p,'init',{config:{dir,id:i,port:resume?ports[i]:0,resume,secret}});return p;
 }
 const peers=i=>ports.flatMap((port,j)=>j===i?[]:[{id:j,host:'127.0.0.1',port,servername:'localhost',fingerprint:new crypto.X509Certificate(fs.readFileSync(path.join(dir,'n'+j+'.pem'))).fingerprint256}]);
 async function until(fn,ms=20000){const end=Date.now()+ms;while(Date.now()<end){const v=await fn();if(v!==false&&v!==undefined&&v!==null)return v;await wait(40)}throw Error('Timed out waiting for cluster')}
 const live=()=>children.map((p,i)=>p&&p.exitCode===null&&p.signalCode===null?i:-1).filter(i=>i>=0);
 async function leader(){return until(async()=>{const statuses=await Promise.all(live().map(i=>rpc(children[i],'status')));const a=statuses.filter(s=>s.up&&s.role===2);return a.length===1?a[0].id:false})}
 async function submit(i,command){const id=await rpc(children[i],'submit',{command});await until(async()=>{const r=await rpc(children[i],'receipt',{id});if(r&&r.outcome!=='applied')throw Error(r.outcome);return r||false});return id}
 async function allValue(value,ids=live()){
  return until(async()=>{const a=await Promise.all(ids.map(i=>rpc(children[i],'read',{query:{table:'prices',key:'A',validAt:150}})));return a.every(r=>r[0]?.value.price===value)?true:false},30000)
 }
 try{
  encryptionTests(dir);certs(dir);for(let i=0;i<3;i++)await start(i);for(let i=0;i<3;i++)await rpc(children[i],'peers',{peers:peers(i)});
  for(let i=0;i<3;i++)await startApi(i);
  let l=await leader();await submit(l,{op:'temporal',changes:[{op:'set',table:'prices',key:'A',from:0,value:{price:100}}]});await allValue(100);
  await submit(l,{op:'temporal',changes:[{op:'set',table:'prices',key:'A',from:100,to:200,value:{price:85}}]});await allValue(85);
  await submit(l,{op:'secBootstrap',subject:'root',tenant:'A'});
  await call(l,rootToken,'/identity',{subject:'alice',value:{tenant:'A',roles:['reader'],attrs:{}}},'identity-alice');
  await call(l,rootToken,'/policy',{key:'read',value:{effect:'allow',action:'read',role:'reader',table:'records',columns:['name']}},'policy-read');
  await call(l,rootToken,'/policy',{key:'write',value:{effect:'allow',action:'write',role:'reader',table:'records',columns:'*'}},'policy-write');
  const mutation={changes:[{op:'set',table:'records',key:'A',from:0,value:{tenant:'A',name:'Alpha',secret:99}}]};
  assert.equal((await http(l,aliceToken,'/write',mutation)).status,403);
  const client=new RaftDBClient({endpoints:[l,...[0,1,2].filter(i=>i!==l)].map(i=>'https://127.0.0.1:'+apiPorts[i]),token:()=>aliceToken,ca:fs.readFileSync(path.join(dir,'ca.pem')),timeout:4000,deadline:15000});
  const first=await client.write(mutation.changes,'client-write-01');assert.equal(first.replayed,false);
  const query={plan:{op:'limit',count:1,input:{op:'sort',by:[{field:'name'}],input:{op:'scan',table:'records',key:'A'}}}};
  assert.deepEqual((await call(l,aliceToken,'/query',query)).rows.map(r=>r.values),[{name:'Alpha'}]);
  assert.equal((await http((l+1)%3,aliceToken,'/query',query)).status,503);
  await wait(300);assert(await rpc(children[l],'compact'));const old=l,p=children[old];
  await new Promise(resolve=>{p.once('exit',resolve);p.kill('SIGKILL')});
  l=await leader();assert.notEqual(l,old);
  const retry=await client.write(mutation.changes,'client-write-01');assert.equal(retry.id,first.id);assert.equal(retry.revision,first.revision);assert.equal(retry.replayed,true);
  assert.equal((await http(l,aliceToken,'/write',{changes:[{op:'set',table:'records',key:'A',from:0,value:{tenant:'A',name:'Changed'}}]},'client-write-01')).status,409);
  assert.deepEqual((await client.query(query.plan)).rows.map(r=>r.values),[{name:'Alpha'}]);
  await submit(l,{op:'temporal',changes:[{op:'set',table:'prices',key:'A',from:100,to:200,value:{price:75}}]});await allValue(75);
  await wait(300);assert(await rpc(children[l],'compact'));
  await start(old,true);await rpc(children[old],'peers',{peers:peers(old)});await startApi(old);await allValue(75,[0,1,2]);
  const current=await leader();await call(current,rootToken,'/identity',{subject:'alice',value:null},'revoke-alice');assert.equal((await http(current,aliceToken,'/query',query)).status,403);
  await wait(800);
  console.log('PASS: JWT HTTPS native gateway, quorum reads, durable idempotency receipt across leader crash, key conflict and revocation');
  const histories=await Promise.all(children.map(p=>rpc(p,'history')));assert.deepEqual(histories[0],histories[1]);assert.deepEqual(histories[1],histories[2]);
  assert(histories[0][1].some(r=>r.value_json.includes('100'))&&histories[0][1].some(r=>r.value_json.includes('85')),'historical data lost');
  for(let i=0;i<3;i++){const f=fs.readFileSync(path.join(dir,'state-'+i,'node-'+i+'.raft'));assert.equal(f.subarray(0,4).toString(),'RDE1');assert(!f.includes(Buffer.from('"price"')))}
  console.log('PASS: three OS-process SQL.js/Raft WASM nodes over mTLS, encrypted durable state, SIGKILL failover, snapshot catch-up and historical equality');
 }finally{
  for(const p of children)if(p&&p.exitCode===null&&p.signalCode===null){try{await rpc(p,'close')}catch{p.kill('SIGKILL')}}
  for(const p of children)if(p&&p.exitCode===null&&p.signalCode===null)await new Promise(r=>{p.once('exit',r);setTimeout(()=>p.kill('SIGKILL'),1000).unref()});
  fs.rmSync(dir,{recursive:true,force:true});
 }
}
if(process.argv[2]==='child')child();else main().catch(e=>{console.error(e);process.exitCode=1});
