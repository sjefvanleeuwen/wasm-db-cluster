/* Deliberately small SELECT grammar; compiles into the secured algebra AST,
 * never executes SQL or emits raw SQL. Historical selectors remain API options.
 * Grammar: SELECT columns FROM table [AS alias] [JOIN ... ON col=col [AND ...]]
 * [WHERE col op ? [AND ...]] [LIMIT integer]. Identifiers only, bound values only. */
function compileTemporalSelect(sql,params=[]){
 if(typeof sql!=='string'||sql.length>8192||!Array.isArray(params)||params.length>64)throw Error('Invalid SELECT input');
 const tokens=[];let i=0,pi=0;
 while(i<sql.length){
  if(/\s/.test(sql[i])){i++;continue}
  const rest=sql.slice(i),m=/^(?:[A-Za-z][A-Za-z0-9_]{0,47}|\d+|<=|>=|<>|!=|[.,?*=<>;])/.exec(rest);
  if(!m)throw Error('Unsupported SELECT token');tokens.push(m[0]);i+=m[0].length;
  if(tokens.length>1024)throw Error('SELECT token limit');
 }
 let pos=0;const peek=()=>tokens[pos],is=s=>peek()?.toUpperCase()===s,accept=s=>{if(is(s)){pos++;return true}return false},need=s=>{if(!accept(s))throw Error('Expected '+s)};
 const reserved=new Set(['SELECT','FROM','AS','JOIN','INNER','ON','WHERE','AND','LIMIT','IS','NULL','NOT','OR','ORDER','GROUP','BY','UNION','HAVING','LEFT','RIGHT','OUTER','DISTINCT','OFFSET']);
 const name=()=>{const x=tokens[pos++];if(!x||!/^[A-Za-z][A-Za-z0-9_]{0,47}$/.test(x)||reserved.has(x.toUpperCase())||['constructor','prototype','__proto__'].includes(x))throw Error('Expected simple identifier');return x};
 const field=()=>{const a=name();return accept('.')?a+'.'+name():a};
 const relation=()=>{const table=name();return {op:'scan',table,...(accept('AS')?{alias:name()}:{})}};
 need('SELECT');let fields=null;
 if(!accept('*')){fields=[];do{const f=field();fields.push(accept('AS')?{field:f,as:name()}:f);if(fields.length>64)throw Error('Projection limit')}while(accept(','))}
 need('FROM');let plan=relation(),joins=0;
 while(is('JOIN')||is('INNER')){
  if(accept('INNER'))need('JOIN');else need('JOIN');
  if(++joins>8)throw Error('Join limit');const right=relation();need('ON');const on=[];
  do{const left=field();need('=');on.push({left,right:field()});if(on.length>16)throw Error('Join key limit')}while(accept('AND'));
  plan={op:'join',left:plan,right,on};
 }
 if(accept('WHERE')){
  const args=[];do{
   const f=field();let pred;
   if(accept('IS')){const neg=accept('NOT');need('NULL');pred={op:'isNull',field:f};if(neg)pred={op:'not',arg:pred}}
   else{const op={'=':'eq','!=':'ne','<>':'ne','<':'lt','<=':'le','>':'gt','>=':'ge'}[tokens[pos++]];if(typeof op!=='string')throw Error('Expected comparison');need('?');if(pi>=params.length)throw Error('Missing bound value');const value=params[pi++];if(value!==null&&!['string','number','boolean'].includes(typeof value)||typeof value==='number'&&!Number.isFinite(value))throw Error('Invalid bound value');pred={op,field:f,value}}
   args.push(pred);if(args.length>32)throw Error('Predicate limit')
  }while(accept('AND'));
  plan={op:'filter',input:plan,where:args.length===1?args[0]:{op:'and',args}}
 }
 if(fields)plan={op:'project',input:plan,fields};
 if(accept('LIMIT')){const n=tokens[pos++];if(!/^\d+$/.test(n||'')||!Number.isSafeInteger(Number(n))||Number(n)>10000)throw Error('Invalid limit');plan={op:'limit',input:plan,count:Number(n)}}
 accept(';');if(pos!==tokens.length||pi!==params.length)throw Error('Unexpected SELECT clause or parameter count');return plan;
}
if(typeof module!=='undefined')module.exports={compileTemporalSelect};
