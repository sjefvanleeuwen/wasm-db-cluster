const {DatabaseSync}=require('node:sqlite');
const fs=require('node:fs'),os=require('node:os'),path=require('node:path');
class NativeSQLiteProvider {
 constructor(){this.name='Native SQLite (Node.js)';}
 create(){const dir=fs.mkdtempSync(path.join(os.tmpdir(),'raftdb-')),file=path.join(dir,'replica.sqlite'),d=new DatabaseSync(file);return {
 exec:s=>d.exec(s),run:(s,...p)=>d.prepare(s).run(...p),all:(s,...p)=>d.prepare(s).all(...p).map(r=>({...r})),
 *iterate(s,...p){for(const row of d.prepare(s).iterate(...p))yield {...row}},
 export:()=>new Uint8Array(fs.readFileSync(file)),close:()=>{d.close();fs.rmSync(dir,{recursive:true,force:true});}
 };}
}
module.exports={NativeSQLiteProvider};
