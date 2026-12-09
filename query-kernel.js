/* Host marshalling only. Operator loops execute in compiled C++ WASM.
 * One synchronous instance per host; no await/reentrancy within a call.
 * The reference engine remains available for differential testing. */
class WasmQueryKernel{
 constructor(module){const x=new WebAssembly.Instance(module,{}).exports;if(x.qk_abi()!==1)throw Error('Unsupported query kernel ABI');this.x=x;this.capacity=x.qk_capacity();this.calls={filter:0,aggregate:0,sort:0,join:0};}
 view(name,Type,length=this.capacity){return new Type(this.x.memory.buffer,this.x[name](),length)}
 check(n){if(n<0||n>this.capacity)throw Error('Query kernel capacity exceeded')}
 filter(rows,p,get){
  this.check(rows.length);const op={eq:0,ne:1,lt:2,le:3,gt:4,ge:5,isNull:6}[p.op];if(typeof op!=='number')throw Error('Unsupported kernel filter');
  const a=this.view('qk_lhs',Float64Array),b=this.view('qk_rhs',Float64Array),k=this.view('qk_kinds',Int32Array);
  // Dictionary ranks preserve JavaScript UTF-16 lexical order for strings.
  const values=rows.map(r=>[get(r,p.field),op===6?null:Object.hasOwn(p,'other')?get(r,p.other):p.value]);
  const strings=[...new Set(values.flat().filter(v=>typeof v==='string'))].sort(),rank=new Map(strings.map((v,i)=>[v,i]));
  for(let i=0;i<values.length;i++){const [x,y]=values[i];k[i]=op===6?(x===null?2:0):x!==null&&y!==null&&typeof x===typeof y&&['number','string','boolean'].includes(typeof x)?1:0;if(k[i]===1){a[i]=typeof x==='string'?rank.get(x):Number(x);b[i]=typeof y==='string'?rank.get(y):Number(y)}}
  const n=this.x.qk_filter(rows.length,op);if(n<0)throw Error('Query kernel filter failed');this.calls.filter++;const ix=this.view('qk_index',Int32Array,n);return Array.from(ix,i=>rows[i]);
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
 if(process.env.RAFTDB_REFERENCE_ONLY!=='1')installQueryKernel(new WebAssembly.Module(fs.readFileSync(path.join(__dirname,'query-kernel.wasm'))));
 module.exports={WasmQueryKernel,installQueryKernel,currentQueryKernel,withReferenceQueryKernel};
}
