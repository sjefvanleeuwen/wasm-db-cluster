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
 const flush=()=>{if(!buffer.length)return;if(runs>=c.maxRuns)throw Error('External sort run limit exceeded');buffer.sort(cmp);for(const r of buffer)w.append('s'+runs,r);runs++;buffer=[]};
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
if(typeof module!=='undefined')module.exports={spillSettings,externalTemporalSort,externalTemporalJoin};
