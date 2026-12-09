'use strict';
const https=require('node:https');
/* HTTPS adapter around a trusted SecurityGateway instance. Deliberately
 * exposes no raw SQL mutation, node/debug/backup or bootstrap endpoints. */
function createSecureApiServer(gateway,{key,cert,maxBody=65536,maxConcurrent=16}){
 if(!key||!cert)throw Error('HTTPS certificate and key required');
 let active=0;
 return https.createServer({key,cert,minVersion:'TLSv1.3'},(req,res)=>{
  res.setHeader('content-type','application/json; charset=utf-8');res.setHeader('cache-control','no-store');res.setHeader('x-content-type-options','nosniff');
  const answer=(status,value)=>{res.statusCode=status;res.end(JSON.stringify(value))};
  const match=/^Bearer ([A-Za-z0-9_.-]+)$/.exec(req.headers.authorization||'');
  if(!match){req.resume();return answer(401,{error:'Authentication required'})}
  if(req.method!=='POST'||!['/query','/sql','/export','/write','/identity','/policy','/constraint','/audit','/policy-history'].includes(req.url)){req.resume();return answer(404,{error:'Unknown endpoint'})}
  if(active>=maxConcurrent){req.resume();return answer(429,{error:'Request limit exceeded'})}
  active++;let size=0,chunks=[],done=false;
  const finish=()=>{if(!done){done=true;active--}};
  req.on('error',finish);res.on('close',finish);
  req.setTimeout(10000,()=>req.destroy());
  req.on('data',chunk=>{if(done)return;size+=chunk.length;if(size>maxBody){finish();answer(413,{error:'Request too large'});req.resume()}else chunks.push(chunk)});
  req.on('end',()=>{
   if(done)return;
   try{
    const b=JSON.parse(Buffer.concat(chunks).toString('utf8'));if(!b||typeof b!=='object'||Array.isArray(b))throw Error('Invalid request');
    const t=match[1];let value;
    switch(req.url){
     case'/query':value=gateway.query(t,b.plan,b.options);break;
     case'/sql':value=gateway.sql(t,b.request,b.options);break;
     case'/export':value=JSON.parse(gateway.export(t,b.plan,b.options));break;
     case'/write':value=gateway.write(t,b.changes);break;
     case'/identity':value=gateway.setIdentity(t,b.subject,b.value,b.interval);break;
     case'/policy':value=gateway.setPolicy(t,b.key,b.value,b.interval);break;
     case'/constraint':value=gateway.setConstraint(t,b.key,b.value);break;
     case'/audit':value=gateway.auditTrail(t);break;
     case'/policy-history':value=gateway.policyHistory(t);break;
    }
    answer(200,{result:value});
   }catch{answer(403,{error:'Request denied or unavailable'})}
   finally{finish()}
  });
 });
}
module.exports={createSecureApiServer};
