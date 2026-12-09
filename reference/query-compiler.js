/* Restricted parameterized SELECT -> temporal algebra; no raw SQL execution.
 * Explicit aliases for joins. Temporal selectors are separate API options. */
function compileTemporalSelect(sql,params=[]){
 if(typeof sql!=='string'||sql.length>8192||!Array.isArray(params)||params.length>64)throw Error('Invalid SELECT input');
 const tokens=[];let i=0,pi=0;
 while(i<sql.length){
  if(/\s/.test(sql[i])){i++;continue}
  const rest=sql.slice(i),m=/^(?:[A-Za-z][A-Za-z0-9_]{0,47}|\d+|<=|>=|<>|!=|[.,?*=<>;()])/.exec(rest);
  if(!m)throw Error('Unsupported SELECT token');tokens.push(m[0]);i+=m[0].length;
  if(tokens.length>1024)throw Error('SELECT token limit');
 }
 let pos=0;const peek=()=>tokens[pos],is=s=>peek()?.toUpperCase()===s,accept=s=>{if(is(s)){pos++;return true}return false},need=s=>{if(!accept(s))throw Error('Expected '+s)};
 const reserved=new Set(['SELECT','FROM','AS','JOIN','INNER','ON','WHERE','AND','LIMIT','IS','NULL','NOT','OR','ORDER','GROUP','BY','UNION','HAVING','LEFT','RIGHT','OUTER','DISTINCT','OFFSET','ASC','DESC','NULLS','FIRST','LAST']);
 const name=()=>{const x=tokens[pos++];if(!x||!/^[A-Za-z][A-Za-z0-9_]{0,47}$/.test(x)||reserved.has(x.toUpperCase())||['constructor','prototype','__proto__'].includes(x))throw Error('Expected simple identifier');return x};
 const field=()=>{const a=name();return accept('.')?a+'.'+name():a};
 const relation=()=>{const table=name();return {op:'scan',table,...(accept('AS')?{alias:name()}:{})}};
 const aggregates=new Set(['COUNT','SUM','AVG','MIN','MAX']);
 need('SELECT');const distinct=accept('DISTINCT');let fields=null,measures=[],selected=[];
 if(!accept('*')){
  fields=[];do{
   if(aggregates.has(peek()?.toUpperCase())&&tokens[pos+1]==='('){
    const fn=tokens[pos++].toLowerCase();need('(');let f;if(accept('*')){if(fn!=='count')throw Error('Only COUNT supports *')}else f=field();need(')');need('AS');const as=name();
    measures.push({fn,...(f===undefined?{}:{field:f}),as});fields.push(as);selected.push({aggregate:true,field:as});
   }else{
    const f=field(),as=accept('AS')?name():undefined;fields.push(as?{field:f,as}:f);selected.push({aggregate:false,field:f});
   }
   if(fields.length>64||measures.length>16)throw Error('Projection limit');
  }while(accept(','))
 }
 need('FROM');let plan=relation(),joins=0,inputs=[plan],edges=[];
 while(is('JOIN')||is('INNER')){
  if(accept('INNER'))need('JOIN');else need('JOIN');
  if(++joins>7)throw Error('Join limit');const right=relation();need('ON');const on=[];
  do{const left=field();need('=');on.push({left,right:field()});if(on.length>16)throw Error('Join key limit')}while(accept('AND'));
  inputs.push(right);edges.push(...on);plan={op:'join',left:plan,right,on};
 }
 if(inputs.length>=3&&inputs.every(p=>p.alias)&&edges.every(e=>e.left.includes('.')&&e.right.includes('.')))plan={op:'joinGraph',inputs,edges};
 if(accept('WHERE')){
  const args=[];do{
   const f=field();let pred;
   if(accept('IS')){const neg=accept('NOT');need('NULL');pred={op:'isNull',field:f};if(neg)pred={op:'not',arg:pred}}
   else{const op={'=':'eq','!=':'ne','<>':'ne','<':'lt','<=':'le','>':'gt','>=':'ge'}[tokens[pos++]];if(typeof op!=='string')throw Error('Expected comparison');need('?');if(pi>=params.length)throw Error('Missing bound value');const value=params[pi++];if(value!==null&&!['string','number','boolean'].includes(typeof value)||typeof value==='number'&&!Number.isFinite(value))throw Error('Invalid bound value');pred={op,field:f,value}}
   args.push(pred);if(args.length>32)throw Error('Predicate limit')
  }while(accept('AND'));
  plan={op:'filter',input:plan,where:args.length===1?args[0]:{op:'and',args}}
 }
 let by=null;
 if(accept('GROUP')){need('BY');by=[];do{by.push(field());if(by.length>16)throw Error('Group key limit')}while(accept(','));if(new Set(by).size!==by.length)throw Error('Duplicate group key')}
 if(by!==null||measures.length){
  if(!fields)throw Error('Grouped SELECT requires explicit fields');
  const keys=by??[];
  if(selected.some(x=>!x.aggregate&&!keys.includes(x.field)))throw Error('Ungrouped SELECT field');
  if(!measures.length){
   // Group without measures is projection + temporal set coalescing.
   plan={op:'project',input:plan,fields:keys};plan={op:'coalesce',input:plan};
  }else{
   if(measures.some(m=>keys.includes(m.as)))throw Error('Aggregate alias conflicts with group key');
   plan={op:'group',input:plan,by:keys,measures};
  }
 }
 if(fields)plan={op:'project',input:plan,fields};
 if(distinct)plan={op:'coalesce',input:plan};
 if(accept('ORDER')){
  need('BY');const order=[];do{
   const f=field(),direction=accept('DESC')?'desc':(accept('ASC'),'asc');
   let nulls='last';if(accept('NULLS')){if(accept('FIRST'))nulls='first';else{need('LAST');nulls='last'}}
   order.push({field:f,direction,nulls});if(order.length>16)throw Error('Sort key limit');
  }while(accept(','));
  plan={op:'sort',input:plan,by:order};
 }
 if(accept('LIMIT')){const n=tokens[pos++];if(!/^\d+$/.test(n||'')||!Number.isSafeInteger(Number(n))||Number(n)>10000)throw Error('Invalid limit');plan={op:'limit',input:plan,count:Number(n)}}
 accept(';');if(pos!==tokens.length||pi!==params.length)throw Error('Unexpected SELECT clause or parameter count');return plan;
}
if(typeof module!=='undefined')module.exports={compileTemporalSelect};
