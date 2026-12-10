/* Host marshalling only. Operator loops execute in compiled C++ WASM.
 * One synchronous instance per host; no await/reentrancy within a call.
 * The reference engine remains available for differential testing. */
class WasmQueryKernel{
 constructor(module){this.module=module;const x=new WebAssembly.Instance(module,{}).exports;if(x.qk_abi()!==6)throw Error('Unsupported query kernel ABI');this.x=x;this.capacity=x.qk_capacity();this.calls={filter:0,aggregate:0,sort:0,join:0,compound:0,coalesce:0,coverage:0,traverse:0,stream:0,estimate:0,plan:0,group:0,accumulator:0,policyMatch:0,policyColumns:0,surgery:0,integrity:0};}
 view(name,Type,length=this.capacity){return new Type(this.x.memory.buffer,this.x[name](),length)}
 check(n){if(n<0||n>this.capacity)throw Error('Query kernel capacity exceeded')}
 encodeComparison(rows,p,get){
  this.check(rows.length);const op={eq:0,ne:1,lt:2,le:3,gt:4,ge:5,isNull:6}[p.op];if(typeof op!=='number')throw Error('Unsupported kernel filter');
  const a=this.view('qk_lhs',Float64Array),b=this.view('qk_rhs',Float64Array),k=this.view('qk_kinds',Int32Array);
  // Dictionary ranks preserve JavaScript UTF-16 lexical order for strings.
  const values=rows.map(r=>[get(r,p.field),op===6?null:Object.hasOwn(p,'other')?get(r,p.other):p.value]);
  const strings=[...new Set(values.flat().filter(v=>typeof v==='string'))].sort(),rank=new Map(strings.map((v,i)=>[v,i]));
  for(let i=0;i<values.length;i++){const [x,y]=values[i];k[i]=op===6?(x===null?2:0):x!==null&&y!==null&&typeof x===typeof y&&['number','string','boolean'].includes(typeof x)?1:0;if(k[i]===1){a[i]=typeof x==='string'?rank.get(x):Number(x);b[i]=typeof y==='string'?rank.get(y):Number(y)}}
  return op;
 }
 filter(rows,p,get){const op=this.encodeComparison(rows,p,get);const n=this.x.qk_filter(rows.length,op);if(n<0)throw Error('Query kernel filter failed');this.calls.filter++;const ix=this.view('qk_index',Int32Array,n);return Array.from(ix,i=>rows[i]);
 }
 compound(rows,p,get){
  this.check(rows.length);if(!rows.length)return [];
  const x=this.x;let nodes=0;x.qk_truth_reset();
  const visit=(v,depth=0)=>{
   if(!v||depth>32||++nodes>1024)throw Error('Invalid predicate');
   if(v.op==='and'||v.op==='or'){
    if(!Array.isArray(v.args)||!v.args.length||v.args.length>32)throw Error('Invalid predicate operands');
    visit(v.args[0],depth+1);
    for(let i=1;i<v.args.length;i++){visit(v.args[i],depth+1);if(x.qk_truth_combine(rows.length,v.op==='and'?0:1)!==0)throw Error('Predicate stack overflow')}
   }else if(v.op==='not'){visit(v.arg,depth+1);if(x.qk_truth_combine(rows.length,2)!==0)throw Error('Predicate stack overflow')}
   else if(x.qk_truth_push(rows.length,this.encodeComparison(rows,v,get))!==0)throw Error('Predicate stack overflow');
  };
  try{visit(p);const n=x.qk_truth_finish(rows.length);if(n<0)throw Error('Query kernel predicate failed');this.calls.compound++;return Array.from(this.view('qk_index',Int32Array,n),i=>rows[i])}finally{x.qk_truth_reset()}
 }
 encodeIntervals(rows,side,key){
  this.check(rows.length);const keys=this.view('qk_'+side+'_keys',Int32Array),from=this.view('qk_'+side+'_from',Float64Array),to=this.view('qk_'+side+'_to',Float64Array);
  for(let i=0;i<rows.length;i++){const r=rows[i];keys[i]=key(r,i);from[i]=r.from;to[i]=r.to===null?Infinity:r.to}
 }
 readSpans(n,project){
  if(n===-2)throw Error('Temporal query row limit exceeded');if(n===-3)throw Error('Query kernel work limit exceeded');if(n<0)throw Error('Query kernel interval operation failed');
  const l=this.view('qk_out_left',Int32Array,n),r=this.view('qk_out_right',Int32Array,n),f=this.view('qk_out_from',Float64Array,n),t=this.view('qk_out_to',Float64Array,n);
  return Array.from({length:n},(_,i)=>({values:project(l[i],r[i]),from:f[i],to:t[i]===Infinity?null:t[i]}));
 }
 coalesce(rows,keyOf){
  const ids=new Map();this.encodeIntervals(rows,'left',r=>{const k=keyOf(r.values);if(!ids.has(k))ids.set(k,ids.size+1);return ids.get(k)});
  const n=this.x.qk_coalesce(rows.length);this.calls.coalesce++;return this.readSpans(n,i=>rows[i].values);
 }
 coverage(a,b,on,mode,fields,get,keyOf){
  const ids=new Map(),id=v=>{const k=keyOf(v);if(!ids.has(k))ids.set(k,ids.size+1);return ids.get(k)};
  const key=(r,side)=>{if(on===null)return id(r.values);const v=on.map(p=>get(r,p[side]));return v.some(x=>x===null||typeof x==='object')?0:id(v)};
  this.encodeIntervals(b,'right',r=>key(r,'right'));this.encodeIntervals(a,'left',r=>key(r,'left'));
  const n=this.x.qk_coverage_join(a.length,b.length,mode);this.calls.coverage++;
  return this.readSpans(n,(i,j)=>{
   const l=a[i];if(mode!==0)return l.values;
   if(fields.some(k=>Object.hasOwn(l.values,k)))throw Error('Use distinct scan aliases');
   return {...l.values,...Object.fromEntries(fields.map(k=>[k,j<0?null:get(b[j],k)]))};
  });
 }
 intersect(a,b,keyOf){
  // Exact tuple equality is represented by a shared synthetic key. The
  // C++ join intersects intervals; the host retains the left tuple.
  const ids=new Map(),key=r=>{const k=keyOf(r.values);if(!ids.has(k))ids.set(k,ids.size+1);return ids.get(k)};
  this.encodeIntervals(b,'right',key);this.encodeIntervals(a,'left',key);
  const n=this.x.qk_join(a.length,b.length);this.calls.join++;return this.readSpans(n,i=>a[i].values);
 }
 traverse(edges,p,c,get,keyOf){
  this.check(edges.length);const ids=new Map(),vertices=[null],id=v=>{if(!['string','number'].includes(typeof v))throw Error('Invalid graph endpoint');const k=keyOf(v);if(!ids.has(k)){ids.set(k,vertices.length);vertices.push(v)}return ids.get(k)};
  const root=id(p.start);this.encodeIntervals(edges,'left',r=>id(get(r,p.fromField)));
  const dest=this.view('qk_right_keys',Int32Array);for(let i=0;i<edges.length;i++)dest[i]=id(get(edges[i],p.toField));
  const n=this.x.qk_traverse(edges.length,root,p.maxDepth??4,c.from,c.to===null?Infinity:c.to);
  if(n<0)return this.readSpans(n,()=>null);
  const nodes=this.view('qk_path_nodes',Int32Array,n*9),lengths=this.view('qk_path_length',Int32Array,n),f=this.view('qk_out_from',Float64Array,n),t=this.view('qk_out_to',Float64Array,n);
  this.calls.traverse++;
  return Array.from({length:n},(_,i)=>{const path=Array.from(nodes.subarray(i*9,i*9+lengths[i]),v=>vertices[v]);return {values:{start:p.start,end:path[path.length-1],depth:path.length-1,path},from:f[i],to:t[i]===Infinity?null:t[i]}});
 }
 // A cursor owns separate linear memory because nested generators can
 // suspend while another operator calls the default kernel.
 buildProbe(right,key){
  const child=new WasmQueryKernel(this.module),dict=new Map();
  child.encodeIntervals(right,'right',r=>{const k=key(r);if(k===null)return 0;if(!dict.has(k))dict.set(k,dict.size+1);return dict.get(k)});
  if(child.x.qk_build(right.length)!==0)throw Error('Query kernel build failed');this.calls.stream++;
  return {
   *matches(row,k,budget){
    const x=child.x,id=k===null?0:dict.get(k)||0;
    if(x.qk_probe_start(id,row.from,row.to===null?Infinity:row.to)!==0)throw Error('Query kernel probe failed');
    while(true){
     const n=x.qk_probe_next(budget.remaining());budget.spend(x.qk_probe_work());
     if(n===-3)throw Error(budget.message);if(n<0)throw Error('Query kernel probe failed');if(!n)return;
     const j=child.view('qk_out_right',Int32Array,1)[0],from=child.view('qk_out_from',Float64Array,1)[0],end=child.view('qk_out_to',Float64Array,1)[0];
     yield {right:right[j],from,to:end===Infinity?null:end};
    }
   }
  };
 }
 estimatePairs(a,b,on,get,keyOf){
  this.check(a.length);this.check(b.length);const ids=new Map(),key=(r,side)=>{const v=on.map(p=>get(r,p[side]));if(v.some(x=>x===null||typeof x==='object'))return 0;const k=keyOf(v);if(!ids.has(k))ids.set(k,ids.size+1);return ids.get(k)};
  const l=this.view('qk_left_keys',Int32Array),r=this.view('qk_right_keys',Int32Array);
  for(let i=0;i<b.length;i++)r[i]=key(b[i],'right');for(let i=0;i<a.length;i++)l[i]=key(a[i],'left');
  const pairs=this.x.qk_estimate_pairs(a.length,b.length);if(pairs<0)throw Error('Join estimate failed');this.calls.estimate++;return pairs;
 }
 plan(counts,edges,rates){
  this.view('qk_plan_counts',Float64Array,8).set(counts);this.view('qk_plan_rates',Float64Array,32).set(rates);
  this.view('qk_plan_x',Int32Array,32).set(edges.map(e=>e.x));this.view('qk_plan_y',Int32Array,32).set(edges.map(e=>e.y));
  const n=this.x.qk_plan(counts.length,edges.length);if(n===-2)throw Error('Disconnected join graph');if(n<0)throw Error('Invalid join graph estimates');
  this.calls.plan++;const [cost,rows,states]=this.view('qk_plan_result',Float64Array,3);
  return {order:Array.from(this.view('qk_plan_order',Int32Array,n)),cost,rows,states};
 }
 measureFns(measures){
  const map={count:0,sum:1,avg:2,min:3,max:4};return measures.map(m=>map[m.fn]);
 }
 measureValue(row,m,get){
  const v=m.field===undefined?1:get(row,m.field);if(v===null)return [0,0];
  if(m.fn==='count')return [1,1];
  if(typeof v!=='number'||!Number.isFinite(v))throw Error('Numeric aggregation requires numbers');return [1,v];
 }
 intervalGroup(rows,measures,budget,get){
  this.check(rows.length);const n=rows.length,x=this.x,cap=this.capacity,values=this.view('qk_group_values',Float64Array,cap*16),present=this.view('qk_group_present',Int32Array,cap*16);
  this.view('qk_group_fns',Int32Array,16).set(this.measureFns(measures));
  this.encodeIntervals(rows,'left',()=>1);
  for(let m=0;m<measures.length;m++)for(let i=0;i<n;i++){const [p,v]=this.measureValue(rows[i],measures[m],get);present[m*cap+i]=p;values[m*cap+i]=v}
  const count=x.qk_group(n,measures.length,budget);if(count===-2)throw Error('Temporal query row limit exceeded');if(count===-3)throw Error('Group work limit exceeded');if(count===-4)throw Error('Aggregate overflow');if(count<0)throw Error('Query kernel grouping failed');
  this.calls.group++;
  const result=this.view('qk_group_results',Float64Array,cap*16),valid=this.view('qk_group_result_present',Int32Array,cap*16),from=this.view('qk_out_from',Float64Array,count),to=this.view('qk_out_to',Float64Array,count);
  return {work:x.qk_group_work(),rows:Array.from({length:count},(_,i)=>({values:Object.fromEntries(measures.map((m,j)=>[m.as,valid[j*cap+i]?result[j*cap+i]:null])),from:from[i],to:to[i]===Infinity?null:to[i]}))};
 }
 accumulator(measures,get){
  const child=new WasmQueryKernel(this.module),x=child.x,parent=this;
  child.view('qk_group_fns',Int32Array,16).set(this.measureFns(measures));this.calls.accumulator++;
  const reset=()=>{if(x.qk_acc_reset(measures.length)!==0)throw Error('Query accumulator reset failed')};reset();
  return {reset,add(row){
   const values=child.view('qk_acc_input',Float64Array,16),present=child.view('qk_acc_present',Int32Array,16);
   for(let i=0;i<measures.length;i++){const [p,v]=parent.measureValue(row,measures[i],get);values[i]=v;present[i]=p}
   if(x.qk_acc_add()!==0)throw Error('Query accumulator input limit exceeded');
  },finish(){
   const rc=x.qk_acc_finish();if(rc===-4)throw Error('Aggregate overflow');if(rc!==0)throw Error('Query accumulator failed');
   const values=child.view('qk_acc_output',Float64Array,16),present=child.view('qk_acc_output_present',Int32Array,16);
   return Object.fromEntries(measures.map((m,i)=>[m.as,present[i]?values[i]:null]));
  }};
 }
 policyMatch(rules,identity,table,action,row){
  const ids=new Map(),id=v=>{if(v===undefined)return 0;if(!ids.has(v))ids.set(v,ids.size+1);return ids.get(v)};
  const actionId=id(action),tableId=id(table),subject=id(identity.subject),tenant=id(identity.tenant),rowTenant=id(row.tenant),roles=identity.roles.map(id),out=[];
  for(let start=0;start<rules.length;start+=this.capacity){
   const batch=rules.slice(start,start+this.capacity),views=Object.fromEntries(['action','table','subject','role','actual','expected','condition'].map(k=>[k,this.view('qk_policy_'+k,Int32Array)]));
   this.view('qk_policy_roles',Int32Array,16).set(roles);
   for(let i=0;i<batch.length;i++){
    const p=batch[i];views.action[i]=id(p.action);views.table[i]=p.table==='*'?0:id(p.table);views.subject[i]=id(p.subject);views.role[i]=id(p.role);
    views.condition[i]=p.where?1:0;views.actual[i]=p.where&&Object.hasOwn(row,p.where.field)?id(row[p.where.field]):0;
    views.expected[i]=!p.where?0:Object.hasOwn(p.where,'equals')?id(p.where.equals):Object.hasOwn(identity.attrs,p.where.attr)?id(identity.attrs[p.where.attr]):0;
   }
   const n=this.x.qk_policy_match(batch.length,actionId,tableId,subject,tenant,rowTenant,roles.length);if(n<0)throw Error('Policy kernel rejected input');this.calls.policyMatch++;
   for(const i of this.view('qk_index',Int32Array,n))out.push(batch[i]);
  }return out;
 }
 policyColumns(rules,fields){
  // Chunk both axes; combine allow/deny bits across rule batches.
  const ids=new Map(),id=v=>{if(!ids.has(v))ids.set(v,ids.size+1);return ids.get(v)},out=[];
  for(let f=0;f<fields.length;f+=this.capacity){
   const names=fields.slice(f,f+this.capacity),mask=new Int32Array(names.length);
   for(let r=0;r<rules.length;r+=this.capacity){
    const batch=rules.slice(r,r+this.capacity),effect=this.view('qk_policy_effect',Int32Array),count=this.view('qk_policy_col_count',Int32Array),columns=this.view('qk_policy_cols',Int32Array,this.capacity*32);
    this.view('qk_policy_fields',Int32Array).set(names.map(id));
    for(let i=0;i<batch.length;i++){const p=batch[i];effect[i]=p.effect==='allow'?1:2;count[i]=p.columns==='*'?-1:p.columns.length;if(count[i]>=0)for(let j=0;j<count[i];j++)columns[i*32+j]=id(p.columns[j])}
    const n=this.x.qk_policy_columns(batch.length,names.length);if(n!==names.length)throw Error('Policy column kernel rejected input');this.calls.policyColumns++;
    const bits=this.view('qk_policy_decisions',Int32Array,n);for(let i=0;i<n;i++)mask[i]|=bits[i];
   }
   for(let i=0;i<names.length;i++)if(mask[i]===1)out.push(names[i]);
  }return out.sort();
 }
 surgery(rows,from,to){
  const result=[];
  for(let offset=0;offset<rows.length;offset+=this.capacity){
   const part=rows.slice(offset,offset+this.capacity),f=this.view('qk_left_from',Float64Array),t=this.view('qk_left_to',Float64Array);
   for(let i=0;i<part.length;i++){f[i]=part[i].valid_from;t[i]=part[i].valid_to===null?Infinity:part[i].valid_to}
   const n=this.x.qk_surgery(part.length,from,to===null?Infinity:to);if(n!==part.length)throw Error('Temporal surgery kernel rejected input');this.calls.surgery++;
   result.push(...this.view('qk_index',Int32Array,n));
  }return result;
 }
 integrity(rows,children,keyParent,keyChild,budget){
  const n=rows.length+(children?.length??0),cap=this.x.qk_integrity_capacity();if(n>cap)throw Error('Constraint scan limit exceeded');
  const keys=this.view('qk_integrity_keys',Int32Array,cap),f=this.view('qk_integrity_from',Float64Array,cap),t=this.view('qk_integrity_to',Float64Array,cap),dict=new Map();
  const encode=(list,key,offset)=>{for(let i=0;i<list.length;i++){const r=list[i],k=key(r.value);if(k!==null&&!dict.has(k))dict.set(k,dict.size+1);keys[offset+i]=k===null?0:dict.get(k);f[offset+i]=r.validFrom;t[offset+i]=r.validTo===null?Infinity:r.validTo}};
  encode(rows,keyParent,0);if(children!==null)encode(children,keyChild,rows.length);
  const rc=children===null?this.x.qk_integrity_unique(n,budget):this.x.qk_integrity_fk(rows.length,children.length,budget);
  this.calls.integrity++;return {code:rc,work:this.x.qk_integrity_work()};
 }
 integrityGaps(from,to,spans,budget){
  const cap=this.x.qk_integrity_capacity();if(spans.length>cap)throw Error('Cascade scan limit');
  const f=this.view('qk_integrity_from',Float64Array,cap),t=this.view('qk_integrity_to',Float64Array,cap),k=this.view('qk_integrity_keys',Int32Array,cap);
  for(let i=0;i<spans.length;i++){f[i]=spans[i][0];t[i]=spans[i][1];k[i]=1}
  const n=this.x.qk_integrity_gaps(spans.length,from,to??Infinity,budget);this.calls.integrity++;
  if(n<0)return {code:n,work:this.x.qk_integrity_work(),gaps:[]};
  const a=this.view('qk_integrity_gap_from',Float64Array,n),b=this.view('qk_integrity_gap_to',Float64Array,n);
  return {code:0,work:this.x.qk_integrity_work(),gaps:Array.from({length:n},(_,i)=>[a[i],b[i]])};
 }
 aggregate(values,fn){
  this.check(values.length);this.view('qk_numbers',Float64Array,values.length).set(values);if(this.x.qk_aggregate(values.length)!==0)throw Error('Query kernel aggregate failed');this.calls.aggregate++;
  const r=this.view('qk_result',Float64Array,5);const v=r[{sum:1,avg:2,min:3,max:4}[fn]];if(!Number.isFinite(v))throw Error('Aggregate overflow');return v;
 }
 sort(rows,fields,getKeys,compare){
  this.check(rows.length);const ranks=this.view('qk_sort_ranks',Int32Array,this.capacity*16),directions=this.view('qk_sort_directions',Int32Array,16),keys=rows.map(r=>getKeys(r,fields));
  for(let c=0;c<fields.length;c++){
   const values=[...new Set(keys.map(k=>k[c]))];values.sort((a,b)=>compare([a],[b],[fields[c]]));const map=new Map(values.map((v,i)=>[v,i]));
   directions[c]=1;for(let i=0;i<rows.length;i++)ranks[c*this.capacity+i]=map.get(keys[i][c]);
  }
  const n=this.x.qk_sort(rows.length,fields.length);if(n<0)throw Error('Query kernel sort failed');this.calls.sort++;return Array.from(this.view('qk_index',Int32Array,n),i=>rows[i]);
 }
 join(a,b,on,get,keyOf){
  this.check(a.length);this.check(b.length);const dict=new Map();
  const encode=(rows,side)=>{
   const keys=this.view('qk_'+side+'_keys',Int32Array),from=this.view('qk_'+side+'_from',Float64Array),to=this.view('qk_'+side+'_to',Float64Array);
   for(let i=0;i<rows.length;i++){const r=rows[i],vals=on.map(p=>get(r,p[side]));let id=0;if(!vals.some(v=>v===null||typeof v==='object')){const k=keyOf(vals);if(!dict.has(k))dict.set(k,dict.size+1);id=dict.get(k)}keys[i]=id;from[i]=r.from;to[i]=r.to===null?Infinity:r.to;}
  };
  encode(b,'right');encode(a,'left');const n=this.x.qk_join(a.length,b.length);
  if(n===-2)throw Error('Temporal query row limit exceeded');if(n===-3)throw Error('Join work limit exceeded');if(n<0)throw Error('Query kernel join failed');this.calls.join++;
  const l=this.view('qk_out_left',Int32Array,n),r=this.view('qk_out_right',Int32Array,n),f=this.view('qk_out_from',Float64Array,n),t=this.view('qk_out_to',Float64Array,n);
  return Array.from({length:n},(_,i)=>{const x=a[l[i]],y=b[r[i]];if(Object.keys(x.values).some(k=>Object.hasOwn(y.values,k)))throw Error('Use distinct scan aliases for join columns');return {values:{...x.values,...y.values},from:f[i],to:t[i]===Infinity?null:t[i]}});
 }
}
let activeQueryKernel=null;
function installQueryKernel(module){activeQueryKernel=new WasmQueryKernel(module);return activeQueryKernel}
function currentQueryKernel(){return activeQueryKernel}
function withReferenceQueryKernel(fn){const previous=activeQueryKernel;activeQueryKernel=null;try{return fn()}finally{activeQueryKernel=previous}}
if(typeof module!=='undefined'){
 const fs=require('node:fs'),path=require('node:path');
 // Fail explicitly when configured; development tools can opt out for reference-only runs.
 if(process.env.RAFTDB_REFERENCE_ONLY!=='1')installQueryKernel(new WebAssembly.Module(fs.readFileSync(path.join(__dirname,'..','query-kernel.wasm'))));
 module.exports={WasmQueryKernel,installQueryKernel,currentQueryKernel,withReferenceQueryKernel};
}
