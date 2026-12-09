'use strict';
const crypto=require('node:crypto'),fs=require('node:fs'),path=require('node:path');
function authError(){return new Error('Authentication required')}
function part(s){
 if(typeof s!=='string'||!s.length||!/^[A-Za-z0-9_-]+$/.test(s))throw authError();
 const b=Buffer.from(s,'base64url');if(b.toString('base64url')!==s)throw authError();return b;
}
function jsonPart(s){const o=JSON.parse(new TextDecoder('utf-8',{fatal:true}).decode(part(s)));if(!o||typeof o!=='object'||Array.isArray(o))throw authError();return o}
/* OIDC-compatible JWT access token verifier with pinned issuer/audience/JWKS.
 * Trusted configuration refreshes keys; no token-supplied URLs or algorithms. */
class JwtIdentityProvider{
 constructor({issuer,audience,jwks,subjects,clock=Date.now,skew=30,requireAccessTokenType=true}){
  if(typeof issuer!=='string'||!issuer.startsWith('https://')||typeof audience!=='string'||!audience||!Number.isInteger(skew)||skew<0||skew>60)throw Error('Invalid JWT configuration');
  this.issuer=issuer;this.audience=audience;this.subjects=new Map(Object.entries(subjects||{}));this.clock=clock;this.skew=skew;this.requireAccessTokenType=requireAccessTokenType;this.replaceKeys(jwks);
 }
 replaceKeys(jwks){
  if(!Array.isArray(jwks?.keys)||!jwks.keys.length||jwks.keys.length>64)throw Error('Invalid trusted JWKS');
  const keys=new Map();for(const jwk of jwks.keys){
   if(jwk.kty!=='RSA'||(jwk.use&&jwk.use!=='sig')||(jwk.alg&&jwk.alg!=='RS256')||(jwk.key_ops&&!jwk.key_ops.includes('verify')))continue;
   if(typeof jwk.kid!=='string'||!jwk.kid||keys.has(jwk.kid))throw Error('Invalid or duplicate key ID');
   const key=crypto.createPublicKey({key:jwk,format:'jwk'});if((key.asymmetricKeyDetails?.modulusLength??0)<2048)throw Error('RSA key too short');keys.set(jwk.kid,key);
  }
  if(!keys.size)throw Error('No supported trusted signing keys');this.keys=keys;
 }
 authenticate(token){
  try{
   if(typeof token!=='string'||token.length>16384)throw authError();const p=token.split('.');if(p.length!==3)throw authError();
   const h=jsonPart(p[0]);if(h.alg!=='RS256'||typeof h.kid!=='string'||h.crit!==undefined||h.jku!==undefined||h.jwk!==undefined||h.x5u!==undefined)throw authError();
   if(this.requireAccessTokenType&&!['at+jwt','application/at+jwt'].includes(String(h.typ).toLowerCase()))throw authError();
   const key=this.keys.get(h.kid);if(!key||!crypto.verify('RSA-SHA256',Buffer.from(p[0]+'.'+p[1]),key,part(p[2])))throw authError();
   const c=jsonPart(p[1]),now=Math.floor(this.clock()/1000);
   const aud=Array.isArray(c.aud)?c.aud:[c.aud];
   if(!Number.isSafeInteger(now)||c.iss!==this.issuer||!aud.every(v=>typeof v==='string')||!aud.includes(this.audience)||!Number.isSafeInteger(c.exp)||now>=c.exp+this.skew)throw authError();
   if(c.nbf!==undefined&&(!Number.isSafeInteger(c.nbf)||c.nbf>now+this.skew))throw authError();
   if(c.iat!==undefined&&(!Number.isSafeInteger(c.iat)||c.iat>now+this.skew||c.iat>=c.exp))throw authError();
   if(typeof c.sub!=='string'||!c.sub)throw authError();const subject=this.subjects.get(c.sub);
   if(typeof subject!=='string'||!/^[A-Za-z0-9][A-Za-z0-9_-]{0,47}$/.test(subject))throw authError();
   return subject; // roles/tenant are never accepted from the JWT
  }catch{throw authError()}
 }
}
const ZERO='0'.repeat(64);
function auditMac(key,record){return crypto.createHmac('sha256',key).update(JSON.stringify(record)).digest('hex')}
/* Single-writer, fsync'ed append-only audit. The chain detects edits/reordering;
 * a separately protected expected head is needed to detect suffix truncation. */
class FileSecurityAudit{
 constructor(file,key,{expectedHead}={}){
  if(!Buffer.isBuffer(key)||key.length<32)throw Error('Audit key must be at least 256 bits');
  this.file=path.resolve(file);this.key=Buffer.from(key);this.entries=[];this.head=ZERO;this.failed=false;
  fs.mkdirSync(path.dirname(this.file),{recursive:true,mode:0o700});
  let data='';try{data=fs.readFileSync(this.file,'utf8')}catch(e){if(e.code!=='ENOENT')throw e;}
  if(data&&!data.endsWith('\n'))throw Error('Incomplete audit record');
  for(const line of data.split('\n').filter(Boolean)){
   const r=JSON.parse(line),body={seq:r.seq,previous:r.previous,event:r.event};
   if(r.seq!==this.entries.length+1||r.previous!==this.head||typeof r.mac!=='string'||!(/^[a-f0-9]{64}$/).test(r.mac)||!crypto.timingSafeEqual(Buffer.from(r.mac,'hex'),Buffer.from(auditMac(this.key,body),'hex')))throw Error('Audit integrity failure');
   this.entries.push(body.event);this.head=r.mac;
  }
  if(expectedHead!==undefined&&expectedHead!==this.head)throw Error('Audit head mismatch');
 }
 append(event){
  if(this.failed)throw Error('Audit sink unavailable');
  const clean={actor:event.actor??null,action:String(event.action),outcome:String(event.outcome),at:event.at};
  if(!Number.isSafeInteger(clean.at)||!['attempted','allowed','denied'].includes(clean.outcome))throw Error('Invalid audit event');
  const body={seq:this.entries.length+1,previous:this.head,event:clean},mac=auditMac(this.key,body);
  let fd;
  try{
   fd=fs.openSync(this.file,'a',0o600);fs.writeFileSync(fd,JSON.stringify({...body,mac})+'\n');fs.fsyncSync(fd);fs.closeSync(fd);fd=undefined;
   const dir=fs.openSync(path.dirname(this.file),'r');try{fs.fsyncSync(dir)}finally{fs.closeSync(dir)}
   this.head=mac;this.entries.push(clean);
  }catch(e){this.failed=true;if(fd!==undefined)try{fs.closeSync(fd)}catch{}throw e}
 }
 list(){return this.entries.map(e=>({...e}))}
 checkpoint(){return this.head}
}
module.exports={JwtIdentityProvider,FileSecurityAudit};
