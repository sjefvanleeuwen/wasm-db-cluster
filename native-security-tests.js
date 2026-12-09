'use strict';
const assert=require('node:assert/strict'),crypto=require('node:crypto'),fs=require('node:fs'),os=require('node:os'),path=require('node:path'),https=require('node:https'),tls=require('node:tls'),{execFileSync}=require('node:child_process');
const {JwtIdentityProvider,FileSecurityAudit}=require('./native-security'),{MutualTlsProvider}=require('./tls-transport'),{createSecureApiServer}=require('./native-gateway');
Object.assign(global,require('./runtime'),require('./durability'),require('./clock'),require('./providers'),require('./temporal'),require('./temporal-sql'),require('./security'),require('./algebra'),require('./integrity'),require('./secure-sql'));Object.assign(global,require('./database'));
const {NativeSQLiteProvider}=require('./native-provider');
const moduleWasm=new WebAssembly.Module(fs.readFileSync(__dirname+'/raft-node.wasm'));
const dir=fs.mkdtempSync(path.join(os.tmpdir(),'raftdb-security-'));
function openssl(...args){execFileSync('openssl',args,{cwd:dir,stdio:'ignore'})}
function read(n){return fs.readFileSync(path.join(dir,n))}
function wait(ms){return new Promise(r=>setTimeout(r,ms))}
async function until(fn,ms=8000){const end=Date.now()+ms;while(Date.now()<end){if(fn())return;await wait(20)}throw Error('Timed out')}
function sign(key,h,c){const a=Buffer.from(JSON.stringify(h)).toString('base64url'),b=Buffer.from(JSON.stringify(c)).toString('base64url');return a+'.'+b+'.'+crypto.sign('RSA-SHA256',Buffer.from(a+'.'+b),key).toString('base64url')}
function certs(){
 openssl('req','-x509','-newkey','rsa:2048','-nodes','-keyout','ca.key','-out','ca.pem','-days','1','-subj','/CN=RaftDB Test CA','-addext','basicConstraints=critical,CA:TRUE');
 fs.writeFileSync(path.join(dir,'ext.cnf'),'subjectAltName=DNS:localhost,IP:127.0.0.1\nextendedKeyUsage=serverAuth,clientAuth\n');
 for(let i=0;i<4;i++){openssl('req','-new','-newkey','rsa:2048','-nodes','-keyout','n'+i+'.key','-out','n'+i+'.csr','-subj','/CN=localhost');openssl('x509','-req','-in','n'+i+'.csr','-CA','ca.pem','-CAkey','ca.key','-set_serial',String(i+10),'-out','n'+i+'.pem','-days','1','-extfile','ext.cnf')}
}
async function request(port,token,url,body){
 return new Promise((resolve,reject)=>{const req=https.request({hostname:'127.0.0.1',port,path:url,method:'POST',ca:read('ca.pem'),headers:{'content-type':'application/json',...(token?{authorization:'Bearer '+token}:{})}},r=>{let s='';r.on('data',d=>s+=d);r.on('end',()=>{try{resolve({status:r.statusCode,body:JSON.parse(s)})}catch(e){reject(e)}})});req.on('error',reject);req.end(JSON.stringify(body))});
}
async function main(){
 const {privateKey,publicKey}=crypto.generateKeyPairSync('rsa',{modulusLength:2048});
 const jwk={...publicKey.export({format:'jwk'}),kid:'k1',alg:'RS256',use:'sig'};
 const issuer='https://identity.example.test',audience='raftdb',h={alg:'RS256',kid:'k1',typ:'at+jwt'},c={iss:issuer,aud:audience,sub:'alice-external',exp:2000,iat:900};
 const idp=new JwtIdentityProvider({issuer,audience,jwks:{keys:[jwk]},subjects:{'alice-external':'alice'},clock:()=>1000000,skew:0});
 const token=sign(privateKey,h,c);assert.equal(idp.authenticate(token),'alice');
 for(const [header,claims] of [[{...h,alg:'none'},c],[h,{...c,iss:'https://wrong.test'}],[h,{...c,aud:'wrong'}],[h,{...c,exp:1000}],[h,{...c,nbf:1001}],[h,{...c,sub:'unknown'}],[{...h,typ:'JWT'},c],[{...h,jku:'https://untrusted.test'},c]])assert.throws(()=>idp.authenticate(sign(privateKey,header,claims)));
 const p=token.split('.');p[1]=Buffer.from(JSON.stringify({...c,sub:'root'})).toString('base64url');assert.throws(()=>idp.authenticate(p.join('.')));
 const auditFile=path.join(dir,'audit','events.jsonl'),auditKey=crypto.randomBytes(32),a=new FileSecurityAudit(auditFile,auditKey);
 a.append({actor:'alice',action:'query',outcome:'allowed',at:1000});a.append({actor:'alice',action:'write',outcome:'denied',at:1001});
 const recovered=new FileSecurityAudit(auditFile,auditKey,{expectedHead:a.checkpoint()});assert.equal(recovered.list().length,2);
 const original=fs.readFileSync(auditFile,'utf8');fs.writeFileSync(auditFile,original.replace('allowed','denied'));assert.throws(()=>new FileSecurityAudit(auditFile,auditKey));fs.writeFileSync(auditFile,original.split('\n')[0]+'\n');assert.throws(()=>new FileSecurityAudit(auditFile,auditKey,{expectedHead:a.checkpoint()}));fs.writeFileSync(auditFile,original);
 console.log('PASS: pinned JWT signature, issuer, audience, expiry, subject mapping and durable authenticated audit');
 certs();
 const providers=[],nodes=[],timers=[];let api,cluster;
 try{
  for(let i=0;i<3;i++){const p=new MutualTlsProvider({nodeId:i,key:read('n'+i+'.key'),cert:read('n'+i+'.pem'),ca:read('ca.pem')});providers.push(p);await p.start()}
  for(let i=0;i<3;i++)providers[i].setPeers(providers.flatMap((p,j)=>j===i?[]:[{id:j,host:'127.0.0.1',port:p.server.address().port,servername:'localhost',fingerprint:new crypto.X509Certificate(read('n'+j+'.pem')).fingerprint256}]));
  const base=Date.now();for(let i=0;i<3;i++){const n=new RaftNode(moduleWasm,i,3,42+i*131,providers[i],()=>Date.now()-base);nodes.push(n);timers.push(setInterval(()=>n.tick(),10))}
  const leaders=()=>nodes.filter(n=>n.x.get(0,0)&&n.x.get(1,0)===2);
  await until(()=>leaders().length===1);const l=leaders()[0];assert(l.x.submit(7,1)>0);await until(()=>nodes.every(n=>n.x.get(7,0)===7));
  const other=providers[(l.id+1)%3];const before=other.received;const spoof=Buffer.alloc(552);spoof.writeInt32LE(1,0);spoof.writeInt32LE(l.id,4);spoof.writeInt32LE(other.id,8);
  await new Promise(resolve=>{const s=tls.connect({host:'127.0.0.1',port:other.server.address().port,servername:'localhost',ca:read('ca.pem'),key:read('n3.key'),cert:read('n3.pem'),minVersion:'TLSv1.3'});s.on('error',()=>{});s.on('close',resolve);s.on('secureConnect',()=>s.write(spoof));setTimeout(()=>s.destroy(),1000).unref()});
  assert(other.rejected>0);assert.throws(()=>other.send(spoof));assert(other.received>=before);
  l.x.crash();providers[l.id].close();await until(()=>leaders().length===1&&leaders()[0]!==l);assert(leaders()[0].x.submit(5,2)>0);await until(()=>nodes.filter(n=>n!==l).every(n=>n.x.get(7,0)===12));
  console.log('PASS: actual TLS 1.3 mutual-authenticated Raft election, replication, unauthorized certificate rejection and failover');
  cluster=new DatabaseCluster(moduleWasm,new NativeSQLiteProvider(),42,()=>1000);cluster.step(3500);
  const admin=new StaticIdentityProvider();admin.register('admin-token','root');const setup=new SecurityGateway(cluster,admin);setup.bootstrap('root','A');setup.setIdentity('admin-token','alice',{tenant:'A',roles:['reader'],attrs:{}});setup.setPolicy('admin-token','read',{effect:'allow',action:'read',role:'reader',table:'records',columns:['name']});
  cluster.submitTemporal(cluster.leaders()[0],[{op:'set',table:'records',key:'A1',from:0,value:{tenant:'A',name:'Allowed',secret:99}},{op:'set',table:'records',key:'B1',from:0,value:{tenant:'B',name:'Denied'}}]);cluster.step(3500);
  const gateway=new SecurityGateway(cluster,idp,{audit:recovered});api=createSecureApiServer(gateway,{key:read('n0.key'),cert:read('n0.pem')});await new Promise(r=>api.listen(0,'127.0.0.1',r));const port=api.address().port;
  const plan={op:'scan',table:'records'};
  assert.equal((await request(port,null,'/query',{plan})).status,401);assert.equal((await request(port,'invalid','/query',{plan})).status,403);
  const q=await request(port,token,'/query',{plan});assert.equal(q.status,200);assert.deepEqual(q.body.result.rows.map(r=>r.values),[{name:'Allowed'}]);
  assert.equal((await request(port,token,'/raw',{sql:'SELECT * FROM temporal_versions'})).status,404);
  assert.equal((await request(port,token,'/policy',{key:'bad',value:{effect:'allow',action:'read',role:'reader',table:'records'}})).status,403);
  console.log('PASS: HTTPS authenticated gateway exposes only secured operations and filters tenant/column data');
 }finally{for(const t of timers)clearInterval(t);for(const n of nodes)n.close();for(const p of providers)p.close();if(api)await new Promise(r=>api.close(r));cluster?.close()}
}
main().catch(e=>{console.error(e);process.exitCode=1}).finally(()=>fs.rmSync(dir,{recursive:true,force:true}));
