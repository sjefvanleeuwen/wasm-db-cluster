'use strict';
const {performance}=require('node:perf_hooks');
class QuotaExceeded extends Error{constructor(){super('Principal request quota exceeded');this.statusCode=429}}
class PrincipalQuota{
 constructor({burst=30,perSecond=10,maxConcurrent=4,maxPrincipals=10000,idleMs=300000,clock=()=>performance.now()}={}){
  if(!Number.isInteger(burst)||burst<1||burst>100000||!Number.isFinite(perSecond)||perSecond<=0||!Number.isInteger(maxConcurrent)||maxConcurrent<1||!Number.isInteger(maxPrincipals)||maxPrincipals<1||!Number.isFinite(idleMs)||idleMs<1000||typeof clock!=='function')throw Error('Invalid quota configuration');
  Object.assign(this,{burst,perSecond,maxConcurrent,maxPrincipals,idleMs,clock});this.entries=new Map();
 }
 acquire(subject){
  if(typeof subject!=='string'||!subject)throw Error('Authenticated principal required');
  const now=this.clock();if(!Number.isFinite(now))throw Error('Quota clock unavailable');
  let e=this.entries.get(subject);
  if(!e){
   if(this.entries.size>=this.maxPrincipals){for(const [k,v] of this.entries)if(v.active===0&&now-v.last>=this.idleMs&&now-v.last>=this.burst/this.perSecond*1000)this.entries.delete(k)}
   if(this.entries.size>=this.maxPrincipals)throw new QuotaExceeded();
   e={tokens:this.burst,active:0,last:now};this.entries.set(subject,e);
  }
  const elapsed=Math.max(0,now-e.last);e.tokens=Math.min(this.burst,e.tokens+elapsed*this.perSecond/1000);e.last=Math.max(now,e.last);
  if(e.active>=this.maxConcurrent||e.tokens<1)throw new QuotaExceeded();
  e.tokens--;e.active++;let released=false;return ()=>{if(!released){released=true;e.active--}};
 }
}
module.exports={PrincipalQuota,QuotaExceeded};
