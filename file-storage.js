const fs=require('node:fs'),path=require('node:path');
const {encodeDurableRecord,decodeDurableRecord}=require('./durability');
// One exclusive process per node identity. Atomic same-filesystem replacement,
// fsync file and directory. No distributed/shared filesystem assumptions.
class FileRaftStorage {
 constructor(directory){this.dir=path.resolve(directory);fs.mkdirSync(this.dir,{recursive:true});}
 file(id){if(!Number.isInteger(id)||id<0)throw Error('Invalid node id');return path.join(this.dir,'node-'+id+'.raft')}
 load(id){try{return decodeDurableRecord(new Uint8Array(fs.readFileSync(this.file(id))))}catch(e){if(e.code==='ENOENT')return null;throw e}}
 syncDir(){const fd=fs.openSync(this.dir,'r');try{fs.fsyncSync(fd)}finally{fs.closeSync(fd)}}
 save(id,r){const file=this.file(id),tmp=file+'.tmp-'+process.pid;let fd;
  try{fd=fs.openSync(tmp,'w',0o600);fs.writeFileSync(fd,encodeDurableRecord(r));fs.fsyncSync(fd);fs.closeSync(fd);fd=undefined;fs.renameSync(tmp,file);this.syncDir()}
  finally{if(fd!==undefined)fs.closeSync(fd);try{fs.unlinkSync(tmp)}catch(e){if(e.code!=='ENOENT')throw e}}
 }
 clear(id){try{fs.unlinkSync(this.file(id));this.syncDir()}catch(e){if(e.code!=='ENOENT')throw e}}
}
module.exports={FileRaftStorage};
