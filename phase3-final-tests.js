function runPhase3FinalTests(module,provider){
 const results=[],check=(v,m)=>{if(!v)throw Error(m)},same=(a,b)=>check(JSON.stringify(a)===JSON.stringify(b),JSON.stringify([a,b])),throws=(fn)=>{let ok=false;try{fn()}catch{ok=true}check(ok,'expected rejection')};
 const fact=(table,key,value,from=0,to)=>({op:'set',table,key,value,from,to});
 const test=(name,fn)=>{let x;try{x=new DatabaseCluster(module,provider,42,()=>1000,{storage:new MemoryRaftStorage()});x.step(3500);
 const put=changes=>{let id=x.submitTemporal(x.leaders()[0],changes);x.step(3500);return x.status(id).outcome};
 const ids=new StaticIdentityProvider();ids.register('admin-token','root');ids.register('alice-token','alice');const g=new SecurityGateway(x,ids);g.bootstrap('root','A');g.setIdentity('admin-token','alice',{tenant:'A',roles:['reader'],attrs:{}});
 fn({x,put,g});x.step(3500);check(x.equal()&&!x.viol&&!x.fatal,'replica mismatch');results.push({name:'Phase 3: '+name,pass:true})}catch(e){results.push({name:'Phase 3: '+name,pass:false,error:e.message})}finally{x?.close()}};
 test('Indexed scalar attributes preserve type and historical visibility',({x,put})=>{
 put([fact('records','A',{v:1}),fact('records','B',{v:'1'}),fact('records','C',{v:true}),fact('records','D',{v:null})]);const s=x.databases[0].temporal,old=s.latest().tx;put([fact('records','A',{v:2})]);
 for(const [v,k] of [[1,'A'],['1','B'],[true,'C'],[null,'D']])same(s.query({table:'records',asOf:old,attribute:{field:'v',equals:v}}).map(r=>r.key),[k]);
 same(s.query({table:'records',attribute:{field:'v',equals:1}}),[]);check(s.explainScan({table:'records',attribute:{field:'v',equals:2}}).some(r=>r.detail.includes('temporal_attribute_lookup')),'index not selected');
 for(let i=0;i<3;i++)check(x.compact(i),'compact');x.restart(1);x.step(3500);same(x.databases[1].temporal.query({table:'records',attribute:{field:'v',equals:2}}).map(r=>r.key),['A']);
 });
 test('Secured attribute scan never returns hidden or foreign-tenant matches',({g,put})=>{
 put([fact('records','A',{tenant:'A',name:'Alpha',v:3}),fact('records','B',{tenant:'B',name:'Beta',v:3})]);
 g.setPolicy('admin-token','read',{effect:'allow',action:'read',role:'reader',table:'records',columns:['name']});
 const p={op:'scan',table:'records',attribute:{field:'v',equals:3}};same(g.query('alice-token',p).rows,[]);
 g.setPolicy('admin-token','read',{effect:'allow',action:'read',role:'reader',table:'records',columns:['name','v']});same(g.query('alice-token',p).rows.map(r=>r.values),[{name:'Alpha',v:3}]);
 same(g.query('alice-token',{op:'limit',count:1,input:p}).rows.map(r=>r.values),[{name:'Alpha',v:3}]);
 });
 const fk=(child,parent)=>({child,parent,fields:['pid'],references:['id'],onDelete:'cascade'});
 test('Cascade removes only lost coverage, recursively and bitemporally',({x,g,put})=>{
 put([fact('parents','p',{tenant:'A',id:1},0,300),fact('children','c',{tenant:'A',id:2,pid:1},0,300),fact('leaves','l',{tenant:'A',pid:2},0,300)]);
 g.setConstraint('admin-token','fk1',fk('children','parents'));g.setConstraint('admin-token','fk2',fk('leaves','children'));x.step(3500);const s=x.databases[0].temporal,old=s.latest().tx;
 same(put([{op:'delete',table:'parents',key:'p',from:100,to:200}]),'applied');
 for(const table of ['parents','children','leaves']){same(s.query({table,validAt:150}),[]);check(s.query({table,validAt:150,asOf:old}).length===1,'history erased');same(s.during({table,from:0,to:300}).map(r=>[r.validFrom,r.validTo]),[[0,100],[200,300]])}
 same(put([fact('children','orphan',{tenant:'A',pid:99},0,100)]),'rejected: temporal referential integrity');
 });
 test('Alternative parent coverage prevents unnecessary cascade',({g,put,x})=>{
 put([fact('parents','p',{tenant:'A',id:1},0,300),fact('parents','q',{tenant:'A',id:1},100,200),fact('children','c',{tenant:'A',pid:1},0,300)]);
 g.setConstraint('admin-token','fk',fk('children','parents'));same(put([{op:'delete',table:'parents',key:'p',from:50,to:250}]),'applied');
 same(x.databases[0].temporal.during({table:'children',from:0,to:300}).map(r=>[r.validFrom,r.validTo]),[[0,50],[100,200],[250,300]]);
 });
 test('Secured cascade requires child write rights and rolls back atomically',({g,put,x})=>{
 put([fact('parents','p',{tenant:'A',id:1}),fact('children','c',{tenant:'A',pid:1})]);g.setConstraint('admin-token','fk',fk('children','parents'));
 g.setPolicy('admin-token','parent',{effect:'allow',action:'write',role:'reader',table:'parents'});const d=[{op:'delete',table:'parents',key:'p',from:100}];throws(()=>g.write('alice-token',d));x.step(3500);check(x.databases[0].temporal.query({table:'parents'}).length===1,'partial cascade');
 g.setPolicy('admin-token','child',{effect:'allow',action:'write',role:'reader',table:'children'});g.write('alice-token',d);x.step(3500);same(x.databases[0].temporal.query({table:'children'}),[]);
 });
 return results;
}
if(typeof module!=='undefined')module.exports=runPhase3FinalTests;
