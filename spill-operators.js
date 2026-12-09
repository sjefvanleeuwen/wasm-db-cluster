/* Provider-neutral bounded external sort and partitioned temporal equijoin.
 * A workspace implements append(bucket,row), read(bucket) -> iterator, close().
 * The caller supplies already-authorized rows and an exclusive workspace factory.
 */
function spillSettings(options={}){
 const runRows=options.runRows??256,partitions=options.partitions??32,maxRuns=options.maxRuns??512,maxWork=options.maxWork??1000000,maxRows=options.maxRows??50000;
 if(!Number.isInteger(runRows)||runRows<2||runRows>4096||!Number.isInteger(partitions)||partitions<2||partitions>128||!Number.isInteger(maxRuns)||maxRuns<1||maxRuns>1024||!Number.isInteger(maxWork)||maxWork<1||maxWork>10000000||!Number.isInteger(maxRows)||maxRows<1||maxRows>100000)throw Error('Invalid spill settings');
 return {runRows,partitions,maxRuns,maxWork,maxRows};
}
function spillWorkspace(factory){
 const w=factory();if(!w||typeof w.append!=='function'||typeof w.read!=='function'||typeof w.close!=='function')throw Error('Invalid spill workspace');return w;
}
function spillHash(s,n){let h=2166136261;for(let i=0;i<s.length;i++)h=Math.imul(h^s.charCodeAt(i),16777619)>>>0;return h%n;}
function* externalTemporalSort(input,by,factory,options,stats){
 const c=spillSettings(options),spec=algSortSpec(by),w=spillWorkspace(factory),readers=[];
 let buffer=[],runs=0,seen=0,work=0,heap=[];
 const cmp=(a,b)=>{if(++work>c.maxWork)throw Error('External sort work limit exceeded');return algCompareKeys(a.keys,b.keys,spec)||a.seq-b.seq};
 const flush=()=>{if(!buffer.length)return;if(runs>=c.maxRuns)throw Error('External sort run limit exceeded');const kernel=currentQueryKernel();
  if(kernel){
   // Sort wrapper rows by their precomputed scalar keys; stable input order
   // is the global sequence tie-breaker within each run.
   buffer=kernel.sort(buffer,spec,r=>r.keys,algCompareKeys);work+=kernel.x.qk_sort_work();if(work>c.maxWork)throw Error('External sort work limit exceeded');
  }else buffer.sort(cmp);for(const r of buffer)w.append('s'+runs,r);runs++;buffer=[]};
 const push=x=>{heap.push(x);let i=heap.length-1;while(i>0){const p=(i-1)>>1;if(cmp(heap[p].item,x.item)<=0)break;heap[i]=heap[p];i=p}heap[i]=x};
 const pop=()=>{const first=heap[0],last=heap.pop();if(heap.length){let i=0;while(i*2+1<heap.length){let j=i*2+1;if(j+1<heap.length&&cmp(heap[j+1].item,heap[j].item)<0)j++;if(cmp(last.item,heap[j].item)<=0)break;heap[i]=heap[j];i=j}heap[i]=last}return first};
 try{
  for(const r of input){if(seen>=c.maxRows)throw Error('External sort input limit exceeded');buffer.push({r,keys:algSortKeys(r,spec),seq:seen++});stats.peakBufferRows=Math.max(stats.peakBufferRows,buffer.length);if(buffer.length===c.runRows)flush()}
  flush();stats.runs=runs;stats.inputRows=seen;
  for(let i=0;i<runs;i++){const it=w.read('s'+i)[Symbol.iterator]();readers.push(it);const r=it.next();if(!r.done)push({item:r.value,run:i})}
  stats.peakMergeHeads=heap.length;
  while(heap.length){const x=pop();stats.outputRows++;yield x.item.r;const next=readers[x.run].next();if(!next.done)push({item:next.value,run:x.run})}
 }finally{try{for(const r of readers)r.return?.()}finally{w.close()}}
}
function* externalTemporalJoin(left,right,on,factory,options,stats){
 if(!Array.isArray(on)||!on.length||on.length>16)throw Error('Join keys required');on.forEach(k=>{algField(k.left);algField(k.right)});
 const c=spillSettings(options),w=spillWorkspace(factory);
 const key=(r,side)=>{const a=on.map(k=>algGet(r,k[side]));return a.some(v=>v===null||typeof v==='object')?null:algKey(a)};
 let work=0;const spend=()=>{if(++work>c.maxWork)throw Error('External join work limit exceeded')};
 const counts={l:Array(c.partitions).fill(0),r:Array(c.partitions).fill(0)};
 const partition=(rows,side)=>{
  for(const r of rows){spend();if(++stats.inputRows>c.maxRows)throw Error('External join input limit exceeded');const k=key(r,side==='l'?'left':'right');if(k===null)continue;const p=spillHash(k,c.partitions);w.append(side+p,{k,r});counts[side][p]++}
 };
 // Build right partitions in bounded blocks. Re-read the left partition for
 // each block, so even a skewed key never creates an unbounded hash table.
 function* probe(partition,block){
  const kernel=currentQueryKernel();
  if(kernel){
   const cursor=kernel.buildProbe(block.map(x=>x.r),r=>key(r,'right'));
   stats.peakBuildRows=Math.max(stats.peakBuildRows,block.length);stats.probePasses++;
   const budget={remaining:()=>c.maxWork-work,spend:n=>{work+=n},message:'External join work limit exceeded'};
   for(const l of w.read('l'+partition)){spend();for(const hit of cursor.matches(l.r,l.k,budget)){
    if(Object.keys(l.r.values).some(k=>Object.hasOwn(hit.right.values,k)))throw Error('Use distinct scan aliases for join columns');
    stats.outputRows++;yield {values:{...l.r.values,...hit.right.values},from:hit.from,to:hit.to};
   }}return;
  }
  const index=new Map();for(const x of block){if(!index.has(x.k))index.set(x.k,[]);index.get(x.k).push(x.r)}
  stats.peakBuildRows=Math.max(stats.peakBuildRows,block.length);stats.probePasses++;
  for(const l of w.read('l'+partition)){spend();for(const r of index.get(l.k)||[]){spend();const span=algIntersect(l.r,r);if(!span)continue;
   if(Object.keys(l.r.values).some(k=>Object.hasOwn(r.values,k)))throw Error('Use distinct scan aliases for join columns');
   stats.outputRows++;yield {values:{...l.r.values,...r.values},...span};
  }}
 }
 try{
  partition(left,'l');partition(right,'r');stats.partitions=c.partitions;
  for(let p=0;p<c.partitions;p++){
   if(!counts.l[p]||!counts.r[p])continue;let block=[];
   for(const r of w.read('r'+p)){spend();block.push(r);if(block.length===c.runRows){yield* probe(p,block);block=[]}}
   if(block.length)yield* probe(p,block);
  }
 }finally{w.close()}
}
/* Grouping uses external ordering of keys/events. Snapshot aggregate state is
 * constant per measure; interval active rows have an explicit overlap bound. */
function* externalTemporalGroup(input,by,measures,context,factory,options,stats){
 if(!Array.isArray(by)||by.length>16||new Set(by).size!==by.length||!Array.isArray(measures)||!measures.length||measures.length>16)throw Error('Invalid grouping');
 by.forEach(algField);const names=new Set(by);
 for(const m of measures){algField(m.as);if(names.has(m.as)||!['count','sum','avg','min','max'].includes(m.fn))throw Error('Invalid aggregate');names.add(m.as);if(m.field!==undefined||m.fn!=='count')algField(m.field)}
 const c=spillSettings(options),maxActive=options.maxActiveRows??4096;
 if(!Number.isInteger(maxActive)||maxActive<1||maxActive>10000)throw Error('Invalid active group bound');
 const sortStats={peakBufferRows:0,peakMergeHeads:0,inputRows:0,outputRows:0,runs:0};stats.sort=sortStats;
 function* events(){
  let seq=0;
  for(const row of input){
   if(++stats.inputRows>c.maxRows)throw Error('External group input limit exceeded');
   const group=Object.fromEntries(by.map(k=>[k,algGet(row,k)])),key=algKey(group);
   // Validate all measures on input, including rows that will later be filtered by LIMIT.
   for(const m of measures)if(m.field!==undefined){const v=algGet(row,m.field);if(m.fn!=='count'&&v!==null&&(typeof v!=='number'||!Number.isFinite(v)))throw Error('Numeric aggregation requires numbers')}
   const n=seq++;
   yield {values:{key,at:row.from,kind:1,seq:n,group,row},from:row.from,to:row.to};
   if(context.mode==='interval')yield {values:{key,at:row.to,kind:0,seq:n,group},from:row.from,to:row.to};
  }
 }
 const sorted=externalTemporalSort(events(),[{field:'key'},{field:'at',nulls:'last'},{field:'kind'},{field:'seq'}],factory,{...options,maxRows:Math.min(100000,c.maxRows*(context.mode==='interval'?2:1))},sortStats);
 const kernel=currentQueryKernel(),nativeAcc=context.mode==='snapshot'&&kernel?kernel.accumulator(measures,algGet):null;
 let key,group,at,active=new Map(),acc=[],pending=null,work=0,seen=false;
 const reset=()=>{active=new Map();nativeAcc?.reset();acc=measures.map(()=>({n:0,sum:0,min:Infinity,max:-Infinity}));at=undefined};
 const accumulate=r=>{if(nativeAcc){nativeAcc.add(r);return}for(let i=0;i<measures.length;i++){const m=measures[i],a=acc[i],v=m.field===undefined?1:algGet(r,m.field);if(v===null)continue;a.n++;if(m.fn==='sum'||m.fn==='avg')a.sum+=v;if(m.fn==='min')a.min=Math.min(a.min,v);if(m.fn==='max')a.max=Math.max(a.max,v)}};
 const finish=()=>nativeAcc?nativeAcc.finish():Object.fromEntries(measures.map((m,i)=>{const a=acc[i],v=m.fn==='count'?a.n:!a.n?null:m.fn==='sum'?a.sum:m.fn==='avg'?a.sum/a.n:m.fn==='min'?a.min:a.max;if(v!==null&&!Number.isFinite(v))throw Error('Aggregate overflow');return [m.as,v]}));
 function* emit(r){if(pending&&pending.to===r.from&&algKey(pending.values)===algKey(r.values)){pending.to=r.to;return}if(pending){stats.outputRows++;yield pending}pending=r}
 function* flush(){if(pending){stats.outputRows++;yield pending;pending=null}}
 try{
  for(const event of sorted){
   const e=event.values;
   if(e.key!==key){
    if(seen&&context.mode==='snapshot')yield* emit({values:{...group,...finish()},from:context.from,to:context.to});
    yield* flush();key=e.key;group=e.group;reset();seen=true;
   }
   if(context.mode==='snapshot'){accumulate(e.row);continue}
   if(at!==undefined&&at!==e.at&&at!==null&&active.size){
    work+=active.size*measures.length;if(work>c.maxWork)throw Error('External group work limit exceeded');
    const rows=[...active].sort((a,b)=>a[0]-b[0]).map(x=>x[1]);
    yield* emit({values:{...group,...algAggregate(rows,measures)},from:at,to:e.at});
   }
   at=e.at;
   if(e.kind===0)active.delete(e.seq);else{active.set(e.seq,e.row);if(active.size>maxActive)throw Error('External group overlap limit exceeded');stats.peakActiveRows=Math.max(stats.peakActiveRows,active.size)}
  }
  if(context.mode==='snapshot'){if(seen)yield* emit({values:{...group,...finish()},from:context.from,to:context.to});else if(!by.length){reset();yield* emit({values:finish(),from:context.from,to:context.to})}}
  yield* flush();
 }finally{sorted.return?.()}
}
if(typeof module!=='undefined')module.exports={spillSettings,externalTemporalSort,externalTemporalJoin,externalTemporalGroup};
