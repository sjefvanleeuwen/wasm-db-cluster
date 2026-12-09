function runScaleTests(module,provider){
 const results=[],check=(v,m)=>{if(!v)throw Error(m)},same=(a,b)=>check(JSON.stringify(a)===JSON.stringify(b),JSON.stringify([a,b])),throws=(fn)=>{let ok=false;try{fn()}catch{ok=true}check(ok,'expected failure')};
 const test=(name,fn)=>{try{fn();results.push({name:'Scale: '+name,pass:true})}catch(e){results.push({name:'Scale: '+name,pass:false,error:e.message})}};
 const row=(values,from=0,to=100)=>({values,from,to}),scan=(table,alias)=>({op:'scan',table,...(alias?{alias}:{})});
 const factory=stats=>()=>{const buckets=new Map();stats.open++;return {append(k,v){if(!buckets.has(k))buckets.set(k,[]);buckets.get(k).push(JSON.parse(JSON.stringify(v)))},*read(k){yield* buckets.get(k)||[]},close(){stats.closed++;buckets.clear()}}};
 const make=(data,context,stats,options={})=>new TemporalAlgebra(t=>data[t]||[],context,t=>(data[t]||[]).values(),{spillFactory:factory(stats),spillOptions:{runRows:3,partitions:4,...options}});
 const normalize=r=>r.rows.map(x=>JSON.stringify([Object.entries(x.values).sort(),x.validFrom,x.validTo])).sort();
 const snapshot={mode:'snapshot',validAt:0,from:0,to:1,revision:1},interval={mode:'interval',from:0,to:100,revision:1};
 test('Spill snapshot aggregation exceeds materialized row cap',()=>{
  const data={a:Array.from({length:11000},(_,i)=>row({v:1},0,1))},stats={open:0,closed:0},e=make(data,snapshot,stats,{runRows:128});
  const p={op:'group',input:scan('a'),by:[],measures:[{fn:'sum',field:'v',as:'s'},{fn:'count',as:'n'}]};
  same(e.execute(p).rows,[{values:{s:11000,n:11000},validFrom:0,validTo:1}]);same(stats.open,stats.closed);
 });
 test('External interval aggregation matches reference with overlap and open end',()=>{
  const data={a:[row({g:'A',v:2},0,50),row({g:'A',v:4},25,75),row({g:'A',v:null},75,null),row({g:'B',v:3},50,null)]},stats={open:0,closed:0},c={...interval,to:null};
  const p={op:'group',input:scan('a'),by:['g'],measures:[{fn:'count',as:'n'},{fn:'sum',field:'v',as:'s'},{fn:'avg',field:'v',as:'a'}]};
  const e=make(data,c,stats),plain=new TemporalAlgebra(t=>data[t],c);same(normalize(e.execute(p)),normalize(plain.execute(p)));same(stats.open,stats.closed);
 });
 test('Group overlap quota closes workspace',()=>{
  const data={a:[row({v:1}),row({v:2}),row({v:3})]},stats={open:0,closed:0},e=make(data,interval,stats,{maxActiveRows:2});
  throws(()=>e.execute({op:'group',input:scan('a'),by:[],measures:[{fn:'count',as:'n'}]}));same(stats.open,stats.closed);
 });
 test('Spill multi-relation DP applies all equality edges and preserves temporal bag results',()=>{
  const data={a:[row({'a.id':1,'a.x':2}),row({'a.id':1,'a.x':2})],b:[row({'b.aid':1,'b.cid':7},10,90)],c:[row({'c.id':7,'c.x':2},25,80),row({'c.id':7,'c.x':9})]},stats={open:0,closed:0};
  const p={op:'joinGraph',inputs:[scan('a','a'),scan('b','b'),scan('c','c')],edges:[{left:'a.id',right:'b.aid'},{left:'b.cid',right:'c.id'},{left:'a.x',right:'c.x'}]};
  const e=make(data,interval,stats),plain=new TemporalAlgebra(t=>data[t],interval);same(normalize(e.execute(p)),normalize(plain.execute(p)));const d=e.explain(p);same(d.joinPlans[0].strategy,'bounded-left-deep-dp');check(d.spill.filter(x=>x.operator==='join').length===2,'joins not spilled');same(stats.open,stats.closed);
 });
 test('Spill multi-join can probe more than 10,000 rows without materializing scans',()=>{
  const data={a:Array.from({length:11000},(_,i)=>row({'a.id':i})),b:[row({'b.aid':10999,'b.cid':7})],c:[row({'c.id':7})]},stats={open:0,closed:0},e=make(data,interval,stats,{runRows:128,partitions:16});
  const p={op:'joinGraph',inputs:[scan('a','a'),scan('b','b'),scan('c','c')],edges:[{left:'a.id',right:'b.aid'},{left:'b.cid',right:'c.id'}]};
  same(e.execute({op:'limit',count:1,input:p}).rows.map(r=>r.values['a.id']),[10999]);same(stats.open,stats.closed);
 });
 return results;
}
if(typeof module!=='undefined')module.exports=runScaleTests;
