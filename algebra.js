/* Language-neutral temporal algebra. No direct SQL or provider dependency.
 * Scans must be supplied by a trusted host; the secured gateway filters before
 * any relational operator runs. Intervals are half-open, null = infinity. */
const ALG_LIMIT=10000,ALG_DEPTH=32,ALG_MIN=-8640000000000000;
function algName(v){if(typeof v!=='string'||!/^[A-Za-z][A-Za-z0-9_]{0,47}$/.test(v)||['constructor','prototype','__proto__'].includes(v))throw Error('Invalid relation/alias');return v}
function algField(v){if(typeof v!=='string'||!v.split('.').every(p=>/^[A-Za-z][A-Za-z0-9_]{0,47}$/.test(p)&&!['constructor','prototype','__proto__'].includes(p)))throw Error('Invalid field');return v}
function algEnd(v){return v===null?Infinity:v}
function algIntersect(a,b){const from=Math.max(a.from,b.from),end=Math.min(algEnd(a.to),algEnd(b.to));return from<end?{from,to:end===Infinity?null:end}:null}
function algKey(v){return JSON.stringify(temporalJSON(v))}
function algGet(row,k){algField(k);if(!Object.hasOwn(row.values,k))throw Error('Unavailable query field');return row.values[k]}
function algCap(rows){if(rows.length>ALG_LIMIT)throw Error('Temporal query row limit exceeded');return rows}
function algCompare(a,b){if(a===null||b===null||typeof a!==typeof b||!['string','number','boolean'].includes(typeof a))return null;return a===b?0:a<b?-1:1}
function algPredicate(p,r,depth=0){
 if(!p||depth>ALG_DEPTH)throw Error('Invalid predicate');
 if(['and','or'].includes(p.op)){if(!Array.isArray(p.args)||!p.args.length||p.args.length>32)throw Error('Invalid predicate operands');const args=p.args.map(q=>algPredicate(q,r,depth+1));return p.op==='and'?(args.includes(false)?false:args.includes(null)?null:true):(args.includes(true)?true:args.includes(null)?null:false)}
 if(p.op==='not'){const v=algPredicate(p.arg,r,depth+1);return v===null?null:!v;}
 const a=algGet(r,p.field);if(p.op==='isNull')return a===null;
 const b=Object.hasOwn(p,'other')?algGet(r,p.other):p.value;
 if(!['eq','ne','lt','le','gt','ge'].includes(p.op))throw Error('Unknown predicate');const c=algCompare(a,b);if(c===null)return null;
 switch(p.op){case'eq':return c===0;case'ne':return c!==0;case'lt':return c<0;case'le':return c<=0;case'gt':return c>0;case'ge':return c>=0;default:throw Error('Unknown predicate')}
}
function algebraContext(store,o={},maxRevision=store.latest().tx){
 if(!o||typeof o!=='object'||Array.isArray(o))throw Error('Invalid temporal context');
 if(o.mode!==undefined&&!['snapshot','interval'].includes(o.mode))throw Error('Invalid temporal query mode');
 if(o.mode!=='interval'&&(o.from!==undefined||o.to!==undefined))throw Error('Interval bounds require interval mode');
 if(o.mode==='interval'&&o.validAt!==undefined)throw Error('Choose validAt or interval');
 const revision=store.resolve(o);if(revision>maxRevision)throw Error('Revision unavailable');
 const explicitTime=['validAt','asOf','knownAt','knownHlc','from','to'].some(k=>o[k]!==undefined);
 if(o.mode==='interval'){const from=temporalInstant(o.from??ALG_MIN),to=o.to==null?null:temporalInstant(o.to);if(to!==null&&to<=from)throw Error('Invalid interval');return {mode:'interval',from,to,revision,explicitTime:true}}
 const validAt=temporalInstant(o.validAt??store.clock());return {mode:'snapshot',validAt,from:validAt,to:validAt+1,revision,explicitTime};
}
function* algebraScanRows(store,c,table,alias,filter=x=>x,key=undefined,attribute=undefined){
 algName(table);if(alias!==undefined)algName(alias);
 const o=c.mode==='interval'?{table,from:c.from,to:c.to,asOf:c.revision}:{table,validAt:c.validAt,asOf:c.revision};
 if(key!==undefined)o.key=temporalKey(key);if(attribute!==undefined)o.attribute=temporalAttribute(attribute);
 let work=0;
 for(const fact of store.scanFacts(o,c.mode==='interval')){
  if(++work>50000)throw Error('Raw temporal scan budget exceeded');
  const values=filter(fact.value);if(!values)continue;
  const span=c.mode==='snapshot'?{from:c.from,to:c.to}:algIntersect({from:fact.validFrom,to:fact.validTo},c);if(!span)continue;
  yield {values:alias?Object.fromEntries(Object.entries(values).map(([k,v])=>[alias+'.'+k,v])):values,...span};
 }
}
function algebraScan(store,c,table,alias,filter=x=>x,key=undefined,attribute=undefined){
 const out=[];for(const row of algebraScanRows(store,c,table,alias,filter,key,attribute)){out.push(row);algCap(out)}return out;
}
function algProjection(fields){
 if(!Array.isArray(fields)||!fields.length||fields.length>64)throw Error('Invalid projection');
 const f=fields.map(v=>typeof v==='string'?{field:algField(v),as:algField(v)}:{field:algField(v.field),as:algField(v.as)});
 if(new Set(f.map(x=>x.as)).size!==f.length)throw Error('Duplicate projection alias');return f;
}
function algProject(row,fields){return {...row,values:Object.fromEntries(fields.map(f=>[f.as,algGet(row,f.field)]))}}
function algStreamable(p,depth=0,spill=false){return !!p&&depth<=ALG_DEPTH&&(p.op==='scan'||(['filter','project','limit'].includes(p.op)&&algStreamable(p.input,depth+1,spill))||(p.op==='join'&&(spill||algStreamable(p.left,depth+1,spill)))||(spill&&['sort','group','joinGraph'].includes(p.op)))}
function algCoalesce(rows){
 const kernel=currentQueryKernel();if(kernel)return kernel.coalesce(rows,algKey);
 const groups=new Map();for(const r of rows){const k=algKey(r.values);if(!groups.has(k))groups.set(k,[]);groups.get(k).push(r)}
 const result=[];for(const a of groups.values()){
  a.sort((x,y)=>x.from-y.from||algEnd(x.to)-algEnd(y.to));let current;
  for(const r of a){if(!current||r.from>algEnd(current.to)){current={values:r.values,from:r.from,to:r.to};result.push(current)}else{const end=Math.max(algEnd(current.to),algEnd(r.to));current.to=end===Infinity?null:end}}
 }return algCap(result);
}
function algSubtract(a,b){
 let spans=[{from:a.from,to:a.to}];for(const r of b){const next=[];for(const s of spans){const overlap=algIntersect(s,r);if(!overlap){next.push(s);continue}if(s.from<overlap.from)next.push({from:s.from,to:overlap.from});if(algEnd(overlap.to)<algEnd(s.to))next.push({from:overlap.to,to:s.to})}spans=next}return spans.map(s=>({values:a.values,...s}));
}
function algJoin(a,b,on){
 if(!Array.isArray(on)||!on.length||on.length>16)throw Error('Join keys required');for(const p of on){algField(p.left);algField(p.right)}
 if(b.length>a.length){const swapped=algJoin(b,a,on.map(p=>({left:p.right,right:p.left})));return swapped.map(r=>({...r,values:Object.fromEntries(Object.entries(r.values).sort(([a],[b])=>a<b?-1:a>b?1:0))}));}
 const kernel=currentQueryKernel();if(kernel)return kernel.join(a,b,on,algGet,algKey);
 const index=new Map(),key=(row,side)=>{const a=on.map(p=>algGet(row,p[side]));return a.some(v=>v===null||typeof v==='object')?null:algKey(a)};
 for(const r of b){const k=key(r,'right');if(k===null)continue;if(!index.has(k))index.set(k,[]);index.get(k).push(r)}
 const result=[];let work=0;
 for(const l of a){const k=key(l,'left');if(k===null)continue;for(const r of index.get(k)||[]){if(++work>1000000)throw Error('Join work limit exceeded');const span=algIntersect(l,r);if(!span)continue;if(Object.keys(l.values).some(k=>Object.hasOwn(r.values,k)))throw Error('Use distinct scan aliases for join columns');result.push({values:{...l.values,...r.values},...span});algCap(result)}}return result;
}
/* Adaptive connected join order. Estimates use only already-authorized rows.
 * Pair estimate counts matching equality-key pairs before interval overlap.
 * Re-estimate after each actual intermediate. No cross-policy statistics. */
function algJoinEstimate(a,b,on,budget){
 const kernel=currentQueryKernel();if(kernel){budget.steps+=a.length+b.length;if(budget.steps>1000000)throw Error('Join planning work limit exceeded');const pairs=kernel.estimatePairs(a,b,on,algGet,algKey);return {pairs,cost:a.length+b.length+pairs}}
 const freq=new Map(),key=(r,side)=>{
  if(++budget.steps>1000000)throw Error('Join planning work limit exceeded');
  const vals=on.map(k=>algGet(r,k[side]));
  return vals.some(v=>v===null||typeof v==='object')?null:algKey(vals);
 };
 for(const r of b){const k=key(r,'right');if(k!==null)freq.set(k,(freq.get(k)||0)+1)}
 let pairs=0;for(const r of a){const k=key(r,'left');if(k!==null)pairs+=freq.get(k)||0}
 return {pairs,cost:a.length+b.length+pairs};
}
/* Bounded left-deep subset DP for spill-enabled plans. Scan cardinalities
 * and up to 64 sample rows per alias are computed after authorization.
 * Pair selectivity is estimated from those samples; no hidden raw statistics. */
function algSpillGraphPlan(inputs,edges,engine,depth){
 if(!Array.isArray(inputs)||inputs.length<2||inputs.length>8||!Array.isArray(edges)||!edges.length||edges.length>32)throw Error('Invalid join graph');
 const aliases=new Map();
 inputs.forEach((p,i)=>{if(!p||p.op!=='scan'||!p.alias)throw Error('Join graph requires explicitly aliased scans');const alias=algName(p.alias);if(aliases.has(alias))throw Error('Duplicate join alias');aliases.set(alias,i)});
 const owner=f=>{algField(f);const [alias,col,...extra]=f.split('.');if(!col||extra.length||!aliases.has(alias))throw Error('Unknown join graph field');return aliases.get(alias)};
 const graph=edges.map(e=>{const x=owner(e.left),y=owner(e.right);if(x===y)throw Error('Join edge must connect two aliases');return {...e,x,y}});
 const counts=[],samples=[],n=inputs.length,all=(1<<n)-1;
 for(let i=0;i<n;i++){
  const fields=new Set(graph.flatMap(e=>[...(e.x===i?[e.left]:[]),...(e.y===i?[e.right]:[])])),sample=[];let count=0;
  for(const r of engine.inputRows(inputs[i],depth+1)){for(const f of fields)algGet(r,f);count++;if(sample.length<64)sample.push(r)}
  counts.push(count);samples.push(sample);
 }
 const rates=graph.map(e=>{
  let matches=0;for(const x of samples[e.x])for(const y of samples[e.y])if(algCompare(algGet(x,e.left),algGet(y,e.right))===0)matches++;
  const pairs=samples[e.x].length*samples[e.y].length;
  return pairs?Math.max(matches/pairs,1/Math.max(1,counts[e.x]*counts[e.y])):0;
 });
 const kernel=currentQueryKernel();
 if(kernel){
  const best=kernel.plan(counts,graph,rates),used=new Set([best.order[0]]);let plan=inputs[best.order[0]];
  for(const i of best.order.slice(1)){
   const on=graph.flatMap(e=>e.y===i&&used.has(e.x)?[{left:e.left,right:e.right}]:e.x===i&&used.has(e.y)?[{left:e.right,right:e.left}]:[]);
   plan={op:'join',left:plan,right:inputs[i],on};used.add(i);
  }
  engine.joinPlans.push({strategy:'bounded-left-deep-dp',order:best.order.map(i=>inputs[i].alias),estimatedCost:best.cost,estimatedRows:best.rows,authorizedCardinalities:counts,states:best.states});
  return plan;
 }
 const estimate=mask=>{
  let rows=1;for(let i=0;i<n;i++)if(mask&(1<<i))rows*=counts[i];
  for(let j=0;j<graph.length;j++){const e=graph[j];if((mask&(1<<e.x))&&(mask&(1<<e.y)))rows*=rates[j]}
  return Math.min(Number.MAX_SAFE_INTEGER,rows);
 };
 const dp=new Map();for(let i=0;i<n;i++)dp.set(1<<i,{cost:counts[i],rows:counts[i],order:[i],plan:inputs[i]});
 for(let mask=1;mask<=all;mask++){
  const prev=dp.get(mask);if(!prev)continue;
  for(let i=0;i<n;i++)if(!(mask&(1<<i))){
   const on=graph.flatMap(e=>e.y===i&&(mask&(1<<e.x))?[{left:e.left,right:e.right}]:e.x===i&&(mask&(1<<e.y))?[{left:e.right,right:e.left}]:[]);
   if(!on.length)continue;
   const next=mask|(1<<i),rows=estimate(next),cost=prev.cost+prev.rows+counts[i]+rows;
   if(!dp.has(next)||cost<dp.get(next).cost)dp.set(next,{cost,rows,order:[...prev.order,i],plan:{op:'join',left:prev.plan,right:inputs[i],on}});
  }
 }
 const best=dp.get(all);if(!best)throw Error('Disconnected join graph');
 engine.joinPlans.push({strategy:'bounded-left-deep-dp',order:best.order.map(i=>inputs[i].alias),estimatedCost:best.cost,estimatedRows:best.rows,authorizedCardinalities:counts,states:dp.size});
 return best.plan;
}
function algJoinGraph(inputs,edges,engine,depth){
 if(!Array.isArray(inputs)||inputs.length<2||inputs.length>8||!Array.isArray(edges)||!edges.length||edges.length>32)throw Error('Invalid join graph');
 const aliases=new Set(),parts=inputs.map(i=>{
  if(!i||i.op!=='scan'||!i.alias)throw Error('Join graph requires explicitly aliased scans');
  const alias=algName(i.alias);if(aliases.has(alias))throw Error('Duplicate join alias');aliases.add(alias);
  return {alias,plan:i,rows:null};
 });
 const owner=f=>{algField(f);const [alias,col,...extra]=f.split('.');if(!col||extra.length||!aliases.has(alias))throw Error('Unknown join graph field');return alias};
 const graph=edges.map(e=>{const left=owner(e.left),right=owner(e.right);if(left===right)throw Error('Join edge must connect two aliases');return {left:e.left,right:e.right,a:left,b:right}});
 const reached=new Set([parts[0].alias]);let changed=true;
 while(changed){changed=false;for(const e of graph){if(reached.has(e.a)&&!reached.has(e.b)){reached.add(e.b);changed=true}if(reached.has(e.b)&&!reached.has(e.a)){reached.add(e.a);changed=true}}}
 if(reached.size!==parts.length)throw Error('Disconnected join graph');
 for(const p of parts){
  p.rows=engine.eval(p.plan,depth+1);
  // Validate all join fields before considering reordering or empty joins.
  const fields=new Set(graph.flatMap(e=>[...(e.a===p.alias?[e.left]:[]),...(e.b===p.alias?[e.right]:[])]));
  for(const row of p.rows)for(const f of fields)algGet(row,f);
 }
 const connectors=(left,right)=>graph.flatMap(e=>left.has(e.a)&&right.has(e.b)?[{left:e.left,right:e.right}]:left.has(e.b)&&right.has(e.a)?[{left:e.right,right:e.left}]:[]);
 const budget={steps:0},steps=[];let best=null;
 const consider=(a,b,on,left,right)=>{
  if(!on.length)return;
  const est=algJoinEstimate(left,right,on,budget);
  if(!best||est.cost<best.cost||(est.cost===best.cost&&est.pairs<best.pairs))best={a,b,on,...est};
 };
 for(let i=0;i<parts.length;i++)for(let j=i+1;j<parts.length;j++)consider(i,j,connectors(new Set([parts[i].alias]),new Set([parts[j].alias])),parts[i].rows,parts[j].rows);
 if(!best)throw Error('No connected join');
 const order=[parts[best.a].alias,parts[best.b].alias],used=new Set(order);
 let current=algJoin(parts[best.a].rows,parts[best.b].rows,best.on);
 steps.push({left:[order[0]],right:order[1],estimatedPairs:best.pairs,estimatedCost:best.cost,actualRows:current.length});
 while(used.size<parts.length){
  best=null;for(let i=0;i<parts.length;i++){const p=parts[i];if(!used.has(p.alias))consider(-1,i,connectors(used,new Set([p.alias])),current,p.rows)}
  if(!best)throw Error('No connected join');
  const p=parts[best.b],left=[...used];current=algJoin(current,p.rows,best.on);
  steps.push({left,right:p.alias,estimatedPairs:best.pairs,estimatedCost:best.cost,actualRows:current.length});
  used.add(p.alias);order.push(p.alias);
 }
 engine.joinPlans.push({order,steps,planningRows:budget.steps});
 // Field order is canonical regardless of the physical join order.
 return current.map(r=>({...r,values:Object.fromEntries(Object.keys(r.values).sort().map(k=>[k,r.values[k]]))}));
}
function algSortSpec(by){
 if(!Array.isArray(by)||!by.length||by.length>16)throw Error('Invalid sort keys');
 return by.map(x=>{if(!x||!['asc','desc'].includes(x.direction??'asc')||!['first','last'].includes(x.nulls??'last'))throw Error('Invalid sort key');return {field:algField(x.field),direction:x.direction??'asc',nulls:x.nulls??'last'}});
}
function algSortKeys(row,fields){return fields.map(f=>{const v=algGet(row,f.field);if(v!==null&&!['number','string','boolean'].includes(typeof v))throw Error('Sort keys must be scalar');return v})}
function algCompareKeys(a,b,fields){
 const rank={boolean:0,number:1,string:2};
 for(let i=0;i<fields.length;i++){
  const x=a[i],y=b[i],f=fields[i];if(x===y)continue;
  if(x===null||y===null)return (x===null?-1:1)*(f.nulls==='first'?1:-1);
  const cmp=typeof x!==typeof y?rank[typeof x]-rank[typeof y]:x<y?-1:1;
  if(cmp)return f.direction==='desc'?-cmp:cmp;
 }return 0;
}
function algSort(rows,by){
 const fields=algSortSpec(by),kernel=currentQueryKernel();if(kernel)return kernel.sort(rows,fields,algSortKeys,algCompareKeys);const decorated=rows.map((r,i)=>({r,i,keys:algSortKeys(r,fields)}));
 decorated.sort((a,b)=>algCompareKeys(a.keys,b.keys,fields)||a.i-b.i);return decorated.map(x=>x.r);
}
function algAggregate(rows,measures){
 return Object.fromEntries(measures.map(m=>{
  if(m.fn==='count'&&m.field===undefined)return [m.as,rows.length];
  const values=rows.map(r=>algGet(r,m.field)).filter(v=>v!==null);
  if(m.fn==='count')return [m.as,values.length];if(!values.length)return [m.as,null];
  if(values.some(v=>typeof v!=='number'||!Number.isFinite(v)))throw Error('Numeric aggregation requires numbers');
  const kernel=currentQueryKernel();if(kernel)return [m.as,kernel.aggregate(values,m.fn)];
  let value;if(m.fn==='sum'||m.fn==='avg'){value=values.reduce((a,b)=>a+b,0);if(m.fn==='avg')value/=values.length}else if(m.fn==='min')value=Math.min(...values);else if(m.fn==='max')value=Math.max(...values);else throw Error('Unknown aggregate');
  if(!Number.isFinite(value))throw Error('Aggregate overflow');return [m.as,value];
 }));
}
function algGroup(rows,by,measures,context){
 if(!Array.isArray(by)||by.length>16||!Array.isArray(measures)||!measures.length||measures.length>16)throw Error('Invalid grouping');
 by.forEach(algField);const names=new Set(by);for(const m of measures){algField(m.as);if(names.has(m.as)||!['count','sum','avg','min','max'].includes(m.fn))throw Error('Invalid aggregate');names.add(m.as);if(m.field!==undefined||m.fn!=='count')algField(m.field)}
 const groups=new Map();for(const r of rows){const values=Object.fromEntries(by.map(k=>[k,algGet(r,k)])),key=algKey(values);if(!groups.has(key))groups.set(key,{values,rows:[]});groups.get(key).rows.push(r)}
 if(!groups.size&&!by.length&&context.mode==='snapshot')groups.set('{}',{values:{},rows:[]});
 const out=[];let work=0;
 for(const g of groups.values()){
  if(context.mode==='snapshot'){out.push({values:{...g.values,...algAggregate(g.rows,measures)},from:context.from,to:context.to});continue}
  const kernel=currentQueryKernel();
  if(kernel){const result=kernel.intervalGroup(g.rows,measures,1000000-work,algGet);work+=result.work;
   for(const r of result.rows){out.push({...r,values:{...g.values,...r.values}});algCap(out)}continue;
  }
  const events=new Map(),event=t=>{if(!events.has(t))events.set(t,{start:[],end:[]});return events.get(t)};
  for(let i=0;i<g.rows.length;i++){const r=g.rows[i];event(r.from).start.push(i);event(algEnd(r.to)).end.push(i)}
  const points=[...events.keys()].sort((a,b)=>a-b),active=new Set();
  for(let i=0;i+1<points.length;i++){
   const from=points[i],end=points[i+1],e=events.get(from);
   // Half-open intervals: remove endings before adding starts at the same instant.
   for(const j of e.end)active.delete(j);for(const j of e.start)active.add(j);
   work+=e.start.length+e.end.length+active.size*measures.length;if(work>1000000)throw Error('Group work limit exceeded');
   if(active.size){
    const rows=[...active].sort((a,b)=>a-b).map(j=>g.rows[j]);
    out.push({values:{...g.values,...algAggregate(rows,measures)},from,to:end===Infinity?null:end});
   }algCap(out);
  }
 }
 return algCoalesce(out);
}
function algGraph(edges,p,context){
 const fromField=algField(p.fromField),toField=algField(p.toField),maxDepth=p.maxDepth??4;
 if(!Number.isInteger(maxDepth)||maxDepth<1||maxDepth>8||!['string','number'].includes(typeof p.start))throw Error('Invalid graph traversal');
 const kernel=currentQueryKernel();if(kernel)return algCoalesce(kernel.traverse(edges,{...p,fromField,toField,maxDepth},context,algGet,algKey));
 const index=new Map();for(const r of edges){const a=algGet(r,fromField),b=algGet(r,toField);if(!['string','number'].includes(typeof a)||!['string','number'].includes(typeof b))throw Error('Invalid graph endpoint');const k=algKey(a);if(!index.has(k))index.set(k,[]);index.get(k).push({r,b})}
 let frontier=[{node:p.start,path:[p.start],from:context.from,to:context.to}],out=[],work=0;
 for(let depth=1;depth<=maxDepth&&frontier.length;depth++){
  const next=[];for(const f of frontier)for(const e of index.get(algKey(f.node))||[]){if(++work>1000000)throw Error('Graph work limit exceeded');if(f.path.includes(e.b))continue;const span=algIntersect(f,e.r);if(!span)continue;const path=[...f.path,e.b];out.push({values:{start:p.start,end:e.b,depth,path},...span});next.push({node:e.b,path,...span});algCap(out)}
  frontier=next;
 }return algCoalesce(out);
}
class TemporalAlgebra {
 constructor(scan,context,scanIterator=null,options={}){if(typeof scan!=='function')throw Error('Scan provider required');this.scan=scan;this.context=context;this.scanIterator=scanIterator;this.spillFactory=options.spillFactory??null;this.spillOptions=options.spillOptions??{};if(this.spillFactory&&typeof this.spillFactory!=='function')throw Error('Invalid spill factory');}
 execute(plan){this.nodes=0;this.scanCache=new Map();this.metrics={scans:0,scanRows:0,cacheHits:0};this.joinPlans=[];this.spillStats=[];const rows=this.eval(plan,0);return {mode:this.context.mode,revision:this.context.revision,rows:rows.map(r=>({values:r.values,validFrom:r.from,validTo:r.to}))}}
 explain(plan){const result=this.execute(optimizeTemporalPlan(plan));return {plan:optimizeTemporalPlan(plan),mode:result.mode,revision:result.revision,outputRows:result.rows.length,metrics:{...this.metrics},...(this.joinPlans.length?{joinPlans:this.joinPlans}:{}),...(this.spillStats.length?{spill:this.spillStats}:{})}}
 *inputRows(p,depth){if(this.scanIterator&&algStreamable(p,depth,!!this.spillFactory))yield* this.stream(p,depth);else yield* this.eval(p,depth)}
 *spillSort(p,depth){const stats={operator:'sort',runs:0,inputRows:0,outputRows:0,peakBufferRows:0,peakMergeHeads:0};this.spillStats.push(stats);yield* externalTemporalSort(this.inputRows(p.input,depth+1),p.by,this.spillFactory,this.spillOptions,stats)}
 *spillGroup(p,depth){const stats={operator:'group',inputRows:0,outputRows:0,peakActiveRows:0};this.spillStats.push(stats);yield* externalTemporalGroup(this.inputRows(p.input,depth+1),p.by,p.measures,this.context,this.spillFactory,this.spillOptions,stats)}
 *spillGraph(p,depth){const plan=algSpillGraphPlan(p.inputs,p.edges,this,depth);for(const r of this.inputRows(plan,depth+1))yield {...r,values:Object.fromEntries(Object.keys(r.values).sort().map(k=>[k,r.values[k]]))}}
 *spillJoin(p,depth){const stats={operator:'join',inputRows:0,outputRows:0,partitions:0,peakBuildRows:0,probePasses:0};this.spillStats.push(stats);yield* externalTemporalJoin(this.inputRows(p.left,depth+1),this.inputRows(p.right,depth+1),p.on,this.spillFactory,this.spillOptions,stats)}
 collect(rows){const out=[];for(const row of rows){out.push(row);algCap(out)}return out}
 *stream(p,depth){
  if(!p||depth>ALG_DEPTH||++this.nodes>128)throw Error('Invalid or oversized query plan');
  if(p.op==='scan'){
   const table=algName(p.table),alias=p.alias===undefined?undefined:algName(p.alias),key=p.key===undefined?undefined:temporalKey(p.key);
   const attribute=p.attribute===undefined?undefined:temporalAttribute(p.attribute);this.metrics.scans++;
   for(const r of (this.scanIterator||this.scan)(table,alias,key,attribute)){if(++this.metrics.scanRows>50000)throw Error('Query scan budget exceeded');yield r}
   return;
  }
  if(p.op==='filter'){const kernel=currentQueryKernel();for(const r of this.stream(p.input,depth+1)){if(kernel?(['and','or','not'].includes(p.where?.op)?kernel.compound([r],p.where,algGet):kernel.filter([r],p.where,algGet)).length:algPredicate(p.where,r)===true)yield r}return}
  if(p.op==='project'){const fields=algProjection(p.fields);for(const r of this.stream(p.input,depth+1))yield algProject(r,fields);return}
  if(p.op==='group'&&this.spillFactory){yield* this.spillGroup(p,depth);return}
  if(p.op==='joinGraph'&&this.spillFactory){yield* this.spillGraph(p,depth);return}
  if(p.op==='sort'&&this.spillFactory){yield* this.spillSort(p,depth);return}
  if(p.op==='join'){
   if(this.spillFactory){yield* this.spillJoin(p,depth);return}
   if(!Array.isArray(p.on)||!p.on.length||p.on.length>16)throw Error('Join keys required');p.on.forEach(k=>{algField(k.left);algField(k.right)});
   const right=this.eval(p.right,depth+1),index=new Map();
   const key=(r,side)=>{const a=p.on.map(k=>algGet(r,k[side]));return a.some(v=>v===null||typeof v==='object')?null:algKey(a)};
   const kernel=currentQueryKernel();
   if(kernel){
    const probe=kernel.buildProbe(right,r=>key(r,'right'));let work=0;
    const budget={remaining:()=>1000000-work,spend:n=>{work+=n},message:'Join work limit exceeded'};
    for(const l of this.stream(p.left,depth+1))for(const hit of probe.matches(l,key(l,'left'),budget)){
     if(Object.keys(l.values).some(k=>Object.hasOwn(hit.right.values,k)))throw Error('Use distinct scan aliases for join columns');
     yield {values:{...l.values,...hit.right.values},from:hit.from,to:hit.to};
    }return;
   }
   for(const r of right){const k=key(r,'right');if(k===null)continue;if(!index.has(k))index.set(k,[]);index.get(k).push(r)}
   let work=0;
   for(const l of this.stream(p.left,depth+1)){const k=key(l,'left');if(k===null)continue;for(const r of index.get(k)||[]){
    if(++work>1000000)throw Error('Join work limit exceeded');const span=algIntersect(l,r);if(!span)continue;
    if(Object.keys(l.values).some(k=>Object.hasOwn(r.values,k)))throw Error('Use distinct scan aliases for join columns');
    yield {values:{...l.values,...r.values},...span};
   }}return;
  }
  if(p.op==='limit'){
   if(!Number.isInteger(p.count)||p.count<0||p.count>ALG_LIMIT)throw Error('Invalid limit');
   if(p.count===0)return;let n=0;for(const r of this.stream(p.input,depth+1)){yield r;if(++n===p.count)return}return;
  }
  throw Error('Unsupported streaming operator');
 }
 eval(p,depth){
  if(!p||typeof p!=='object'||depth>ALG_DEPTH||++this.nodes>128)throw Error('Invalid or oversized query plan');
  const input=()=>this.eval(p.input,depth+1),left=()=>this.eval(p.left,depth+1),right=()=>this.eval(p.right,depth+1);
  switch(p.op){
   case'scan':{
    const table=algName(p.table),alias=p.alias===undefined?undefined:algName(p.alias),entityKey=p.key===undefined?undefined:temporalKey(p.key),attribute=p.attribute===undefined?undefined:temporalAttribute(p.attribute),key=JSON.stringify([table,alias??null,entityKey??null,attribute??null]);
    if(this.scanCache.has(key)){this.metrics.cacheHits++;return this.scanCache.get(key)}
    const rows=algCap(this.scan(table,alias,entityKey,attribute));this.metrics.scans++;this.metrics.scanRows+=rows.length;if(this.metrics.scanRows>50000)throw Error('Query scan budget exceeded');this.scanCache.set(key,rows);return rows;
   }
   case'limit':{if(!Number.isInteger(p.count)||p.count<0||p.count>ALG_LIMIT)throw Error('Invalid limit');if(p.count===0)return [];if(this.scanIterator&&algStreamable(p.input,depth+1,!!this.spillFactory)){const out=[];for(const row of this.stream(p.input,depth+1)){out.push(row);if(out.length>=p.count)break}return p.count?out:[]}return input().slice(0,p.count);}
   case'filter':{const rows=input(),kernel=currentQueryKernel();return kernel?(['and','or','not'].includes(p.where?.op)?kernel.compound(rows,p.where,algGet):kernel.filter(rows,p.where,algGet)):rows.filter(r=>algPredicate(p.where,r));}
   case'project':{if(!Array.isArray(p.fields)||!p.fields.length||p.fields.length>64)throw Error('Invalid projection');const fields=p.fields.map(v=>typeof v==='string'?{field:algField(v),as:algField(v)}:{field:algField(v.field),as:algField(v.as)});if(new Set(fields.map(f=>f.as)).size!==fields.length)throw Error('Duplicate projection alias');return input().map(r=>({...r,values:Object.fromEntries(fields.map(f=>[f.as,algGet(r,f.field)]))}))}
   case'joinGraph':return this.spillFactory?this.collect(this.spillGraph(p,depth)):algJoinGraph(p.inputs,p.edges,this,depth);
   case'sort':return this.spillFactory?this.collect(this.spillSort(p,depth)):algSort(input(),p.by);
   case'join':return this.spillFactory?this.collect(this.spillJoin(p,depth)):algJoin(left(),right(),p.on);
   case'leftJoin':case'antiJoin':{
    const a=left(),b=right(),on=p.on;if(!Array.isArray(on)||!on.length||on.length>16)throw Error('Join keys required');on.forEach(k=>{algField(k.left);algField(k.right)});
    const fields=p.op==='leftJoin'?p.rightFields:[];if(!Array.isArray(fields)||fields.length>64)throw Error('Explicit right fields required');fields.forEach(algField);
    if(new Set(fields).size!==fields.length)throw Error('Duplicate right fields');
    const kernel=currentQueryKernel();if(kernel)return kernel.coverage(a,b,on,p.op==='leftJoin'?0:1,fields,algGet,algKey);
    let out=[],work=0;for(const l of a){const hits=[];for(const r of b){
     if(++work>1000000)throw Error('Join work limit exceeded');
     if(!on.every(k=>algCompare(algGet(l,k.left),algGet(r,k.right))===0))continue;
     const span=algIntersect(l,r);if(!span)continue;hits.push({...span,values:l.values});
     if(p.op==='leftJoin'){if(fields.some(k=>Object.hasOwn(l.values,k)))throw Error('Use distinct scan aliases');out.push({values:{...l.values,...Object.fromEntries(fields.map(k=>[k,algGet(r,k)]))},...span})}algCap(out);
    }
    const gaps=algSubtract(l,hits);if(p.op==='antiJoin')out.push(...gaps);else for(const gap of gaps){if(fields.some(k=>Object.hasOwn(gap.values,k)))throw Error('Use distinct scan aliases');out.push({...gap,values:{...gap.values,...Object.fromEntries(fields.map(k=>[k,null]))}})}algCap(out);
    }return out;
   }
   case'intersect':{
    const a=left(),b=right(),kernel=currentQueryKernel();if(kernel)return algCoalesce(kernel.intersect(a,b,algKey));const index=new Map(),out=[];let work=0;
    for(const r of b){const k=algKey(r.values);if(!index.has(k))index.set(k,[]);index.get(k).push(r)}
    for(const l of a)for(const r of index.get(algKey(l.values))||[]){if(++work>1000000)throw Error('Intersection work limit exceeded');const span=algIntersect(l,r);if(span){out.push({values:l.values,...span});algCap(out)}}
    return algCoalesce(out);
   }
   case'semiJoin':{
    const a=left(),b=right(),on=p.on;if(!Array.isArray(on)||!on.length||on.length>16)throw Error('Join keys required');on.forEach(k=>{algField(k.left);algField(k.right)});
    const kernel=currentQueryKernel();if(kernel)return kernel.coverage(a,b,on,2,[],algGet,algKey);
    const index=new Map(),key=(r,side)=>{const v=on.map(k=>algGet(r,k[side]));return v.some(x=>x===null||typeof x==='object')?null:algKey(v)};
    for(const r of b){const k=key(r,'right');if(k===null)continue;if(!index.has(k))index.set(k,[]);index.get(k).push(r)}
    let work=0;const out=[];for(const l of a){const k=key(l,'left');if(k===null)continue;const spans=[];for(const r of index.get(k)||[]){if(++work>1000000)throw Error('Semi join work limit exceeded');const span=algIntersect(l,r);if(span){spans.push({values:l.values,...span});algCap(spans)}}out.push(...algCoalesce(spans));algCap(out)}
    return out;
   }
   case'union':return algCoalesce(algCap([...left(),...right()]));
   case'difference':{const a=left(),b=right(),kernel=currentQueryKernel();if(kernel)return algCoalesce(kernel.coverage(a,b,null,1,[],algGet,algKey));const index=new Map();for(const r of b){const k=algKey(r.values);if(!index.has(k))index.set(k,[]);index.get(k).push(r)}let out=[],work=0;for(const r of a){const hits=index.get(algKey(r.values))||[];work+=hits.length;if(work>1000000)throw Error('Difference work limit exceeded');out.push(...algSubtract(r,hits));algCap(out)}return algCoalesce(out)}
   case'group':return this.spillFactory?this.collect(this.spillGroup(p,depth)):algGroup(input(),p.by,p.measures,this.context);
   case'traverse':return algGraph(input(),p,this.context);
   case'coalesce':return algCoalesce(input());
   default:throw Error('Unsupported temporal algebra operator');
  }
 }
}
function optimizeTemporalPlan(plan,depth=0){
 if(!plan||typeof plan!=='object'||depth>ALG_DEPTH)throw Error('Invalid plan');
 const p={...plan};for(const k of ['input','left','right'])if(p[k]!==undefined)p[k]=optimizeTemporalPlan(p[k],depth+1);
 if(p.op==='coalesce'&&p.input?.op==='coalesce')return p.input;
 // No predicate pushdown across policy scans: hidden-field errors must not be bypassed.
 return p;
}
if(typeof module!=='undefined'){
 const spill=require('./spill-operators');Object.assign(global,require('./query-kernel'));
 // The spill implementation uses the same canonical comparison/interval semantics.
 Object.assign(global,{algSortSpec,algSortKeys,algCompareKeys,algField,algGet,algKey,algIntersect,algAggregate,...spill});
 module.exports={TemporalAlgebra,algebraContext,algebraScan,algebraScanRows,algIntersect,optimizeTemporalPlan};
}
