/* Hybrid logical time. Physical time is UTC ms; logical is a tie-breaker.
 * Observations are bounded against a trusted local clock when configured.
 * Committed ordering is always the Raft index, not clock order. */
class HybridLogicalClock {
 constructor(wall=()=>Date.now(),maxFutureDrift=60000){this.wall=wall;this.maxFutureDrift=maxFutureDrift;this.physical=null;this.logical=0;}
 static validate(t){if(!t||!Number.isSafeInteger(t.physical)||!Number.isSafeInteger(t.logical)||t.logical<0)throw Error('Invalid hybrid timestamp');return t}
 static merge(last,proposal){HybridLogicalClock.validate(proposal);if(!last)return {...proposal};HybridLogicalClock.validate(last);const p=Math.max(last.physical,proposal.physical);const l=p===last.physical&&p===proposal.physical?Math.max(last.logical,proposal.logical)+1:p===last.physical?last.logical+1:proposal.logical;if(!Number.isSafeInteger(l))throw Error('Hybrid logical clock overflow');return {physical:p,logical:l}}
 tick(remote=null,{trusted=false}={}){
  const now=this.wall();if(!Number.isSafeInteger(now))throw Error('Invalid wall clock');
  if(remote){HybridLogicalClock.validate(remote);if(!trusted&&remote.physical>now+this.maxFutureDrift)throw Error('Remote clock exceeds future drift bound')}
  const p=Math.max(now,this.physical??now,remote?.physical??now);let l=0;
  if(p===this.physical&&p===remote?.physical)l=Math.max(this.logical,remote.logical)+1;else if(p===this.physical)l=this.logical+1;else if(p===remote?.physical)l=remote.logical+1;
  if(!Number.isSafeInteger(l))throw Error('Hybrid logical clock overflow');this.physical=p;this.logical=l;return {physical:p,logical:l};
 }
}
if(typeof module!=='undefined')module.exports={HybridLogicalClock};
