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
  active++;let size=0,chunks=[],done=false,processing=false;
  const finish=()=>{if(!done){done=true;active--}};
  req.on('error',()=>{if(!processing)finish()});res.on('close',()=>{if(!processing)finish()});
  req.setTimeout(10000,()=>req.destroy());
  req.on('data',chunk=>{if(done)return;size+=chunk.length;if(size>maxBody){finish();answer(413,{error:'Request too large'});req.resume()}else chunks.push(chunk)});
  req.on('end',async()=>{
   if(done)return;processing=true;
   try{
    const b=JSON.parse(Buffer.concat(chunks).toString('utf8'));if(!b||typeof b!=='object'||Array.isArray(b))throw Error('Invalid request');
    const t=match[1],ik=req.headers['idempotency-key'];let value;
    switch(req.url){
     case'/query':value=gateway.query(t,b.plan,b.options);break;
     case'/sql':value=gateway.sql(t,b.request,b.options);break;
     case'/export':value=JSON.parse(await gateway.export(t,b.plan,b.options));break;
     case'/write':value=gateway.write(t,b.changes,ik);break;
     case'/identity':value=gateway.setIdentity(t,b.subject,b.value,b.interval,ik);break;
     case'/policy':value=gateway.setPolicy(t,b.key,b.value,b.interval,ik);break;
     case'/constraint':value=gateway.setConstraint(t,b.key,b.value,ik);break;
     case'/audit':value=gateway.auditTrail(t);break;
     case'/policy-history':value=gateway.policyHistory(t);break;
    }
    value=await value;if(!res.destroyed)answer(200,{result:value});
   }catch(e){const status=[409,429,503].includes(e?.statusCode)?e.statusCode:403;if(!res.destroyed)answer(status,{error:status===503?'Leader or quorum unavailable; retry with the same request key':status===409?'Idempotency key conflict':status===429?'Principal request quota exceeded':'Request denied or unavailable'})}
   finally{finish()}
  });
 });
}
module.exports={createSecureApiServer};
