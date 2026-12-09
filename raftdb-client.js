'use strict';
const https=require('node:https'),{performance}=require('node:perf_hooks'),{setTimeout:delay}=require('node:timers/promises');
const {compileTemporalSelect}=require('./query-compiler');
const MUTATIONS=new Set(['/write','/identity','/policy','/constraint']);
const ROUTES=new Set([...MUTATIONS,'/query','/sql','/export','/audit','/policy-history']);
const RETRY_CODES=new Set(['ECONNREFUSED','ECONNRESET','ETIMEDOUT','EPIPE','EHOSTUNREACH','ENETUNREACH','ERR_STREAM_PREMATURE_CLOSE']);
class RaftDBClientError extends Error {
 constructor(message,{statusCode,requestKey,uncertain=false,cause}={}){super(message,{cause});this.statusCode=statusCode;this.requestKey=requestKey;this.uncertain=uncertain}
}
class RaftDBClient{
 constructor({endpoints,token,ca,timeout=5000,deadline=20000,rounds=3,maxResponse=4*1024*1024}){
  if(!Array.isArray(endpoints)||!endpoints.length||endpoints.length>16||typeof token!=='function')throw Error('Explicit HTTPS endpoints and token provider required');
  this.endpoints=endpoints.map(value=>{const u=new URL(value);if(u.protocol!=='https:'||u.username||u.password||u.search||u.hash||u.pathname!=='/')throw Error('Expected HTTPS node origin');return u.origin});
  if(new Set(this.endpoints).size!==this.endpoints.length||!Number.isInteger(rounds)||rounds<1||rounds>10||!Number.isInteger(timeout)||timeout<100||timeout>60000||!Number.isInteger(deadline)||deadline<timeout||deadline>120000||!Number.isInteger(maxResponse)||maxResponse<1024||maxResponse>16*1024*1024)throw Error('Invalid client limits');
  Object.assign(this,{token,ca,timeout,deadline,rounds,maxResponse});this.preferred=0;
 }
 send(origin,route,body,token,key,timeout){
  return new Promise((resolve,reject)=>{
   let settled=false;const finish=(error,result)=>{if(settled)return;settled=true;clearTimeout(timer);error?reject(error):resolve(result)};
   const req=https.request(new URL(route,origin),{method:'POST',ca:this.ca,minVersion:'TLSv1.3',rejectUnauthorized:true,headers:{'content-type':'application/json','content-length':Buffer.byteLength(body),authorization:'Bearer '+token,...(key?{'idempotency-key':key}:{})}},res=>{
    let size=0;const chunks=[];res.on('data',c=>{size+=c.length;if(size>this.maxResponse){finish(new Error('Response limit exceeded'));res.destroy()}else chunks.push(c)});
    res.on('aborted',()=>finish(Object.assign(Error('Incomplete response'),{code:'ECONNRESET'})));
    res.on('error',e=>finish(e));
    res.on('end',()=>{let value;try{value=JSON.parse(Buffer.concat(chunks).toString('utf8'))}catch{finish(Error('Invalid gateway response'));return}finish(null,{status:res.statusCode,value})});
   });
   const timer=setTimeout(()=>req.destroy(Object.assign(Error('Request timed out'),{code:'ETIMEDOUT'})),timeout);
   req.on('error',e=>finish(e));req.end(body);
  });
 }
 async request(route,payload={},key){
  if(!ROUTES.has(route))throw Error('Unsupported gateway route');
  const mutation=MUTATIONS.has(route);
  if(mutation&&(typeof key!=='string'||!/^[A-Za-z0-9_-]{8,64}$/.test(key)))throw Error('Stable caller-supplied Idempotency-Key required');
  if(!mutation&&key!==undefined)throw Error('Unexpected request key');
  const body=JSON.stringify(payload);if(Buffer.byteLength(body)>65536)throw Error('Request body too large');
  const token=await this.token();if(typeof token!=='string'||!/^[A-Za-z0-9_.-]+$/.test(token)||token.length>16384)throw Error('Invalid access token');
  const end=performance.now()+this.deadline,initial=this.preferred;let last,uncertain=false;
  for(let round=0;round<this.rounds;round++){
   for(let j=0;j<this.endpoints.length;j++){
    const remaining=Math.floor(end-performance.now());if(remaining<=0)break;
    const i=(initial+j)%this.endpoints.length;let r;
    try{r=await this.send(this.endpoints[i],route,body,token,key,Math.min(this.timeout,remaining))}
    catch(e){last=e;if(mutation)uncertain=true;if(!RETRY_CODES.has(e.code))throw new RaftDBClientError('Gateway transport failed',{requestKey:key,uncertain,cause:e});continue}
    if(r.status===200&&r.value&&Object.hasOwn(r.value,'result')){this.preferred=i;return r.value.result}
    if(r.status===503){if(mutation)uncertain=true;last=new Error('Leader unavailable');continue}
    // Never follow redirects, retry an authorization denial, bypass a quota,
    // or change request identity/key within an operation.
    throw new RaftDBClientError('Gateway rejected request',{statusCode:r.status,requestKey:key,uncertain});
   }
   const remaining=end-performance.now();if(remaining<=0)break;
   if(round+1<this.rounds)await delay(Math.min(remaining,100*(round+1)));
  }
  throw new RaftDBClientError('No available leader',{statusCode:503,requestKey:key,uncertain,cause:last});
 }
 query(plan,options={}){return this.request('/query',{plan,options})}
 select(sql,params=[],options={}){return this.query(compileTemporalSelect(sql,params),options)}
 sql(request,options={}){return this.request('/sql',{request,options})}
 write(changes,key){return this.request('/write',{changes},key)}
 export(plan,options={}){return this.request('/export',{plan,options})}
}
module.exports={RaftDBClient,RaftDBClientError};
