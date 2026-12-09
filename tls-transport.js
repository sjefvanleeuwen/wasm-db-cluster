'use strict';
const tls=require('node:tls');
const FRAME=552;
function fingerprint(v){const s=String(v||'').replace(/:/g,'').toLowerCase();if(!/^[a-f0-9]{64}$/.test(s))throw Error('Invalid certificate fingerprint');return s}
function fields(bytes){if(bytes.byteLength!==FRAME)return null;const v=new DataView(bytes.buffer,bytes.byteOffset,bytes.byteLength);return {kind:v.getInt32(0,true),from:v.getInt32(4,true),to:v.getInt32(8,true)}}
/* Node TLS 1.3 direct-peer transport, same endpoint/send/close contract.
 * Each process owns one node ID and certificate. Both ends pin peer fingerprints.
 * Raft handles retransmission; disconnected queues are dropped, not replayed. */
class MutualTlsProvider{
 constructor({nodeId,key,cert,ca,host='127.0.0.1',port=0,maxQueued=64}){
  if(!Number.isInteger(nodeId)||nodeId<0||nodeId>6||!key||!cert||!ca)throw Error('Invalid TLS endpoint');
  this.id=nodeId;this.host=host;this.port=port;this.maxQueued=maxQueued;this.options={key,cert,ca,minVersion:'TLSv1.3',rejectUnauthorized:true};
  this.peers=new Map();this.outgoing=new Map();this.incoming=new Set();this.onFrame=null;this.closed=false;this.rejected=0;this.sent=0;this.received=0;
 }
 setPeers(peers){
  if(this.outgoing.size||this.incoming.size)throw Error('Configure peers before connecting');
  const ids=new Map(),pins=new Set();
  for(const p of peers){if(!Number.isInteger(p.id)||p.id===this.id||p.id<0||p.id>6||ids.has(p.id)||!Number.isInteger(p.port)||p.port<=0||p.port>65535)throw Error('Invalid peer');
   const pin=fingerprint(p.fingerprint);if(pins.has(pin))throw Error('Duplicate peer certificate');pins.add(pin);ids.set(p.id,{...p,fingerprint:pin});
  }this.peers=ids;
 }
 endpoint(id,onFrame){if(id!==this.id||this.onFrame||this.closed)throw Error('TLS node identity mismatch');this.onFrame=onFrame;return {send:bytes=>this.send(bytes),close:()=>this.close()}}
 async start(){
  if(this.server||this.closed)throw Error('TLS provider already started or closed');
  this.server=tls.createServer({...this.options,requestCert:true,handshakeTimeout:5000},socket=>this.accept(socket));
  this.server.on('tlsClientError',()=>{this.rejected++});
  await new Promise((resolve,reject)=>{this.server.once('error',reject);this.server.listen(this.port,this.host,()=>{this.server.removeListener('error',reject);resolve()})});
  this.server.on('error',()=>{this.rejected++});
  return this.server.address();
 }
 accept(socket){
  let peer;
  try{const pin=fingerprint(socket.getPeerCertificate().fingerprint256);peer=[...this.peers.values()].find(p=>p.fingerprint===pin)}catch{}
  if(!socket.authorized||!peer||this.incoming.size>=32||!this.onFrame){this.rejected++;socket.destroy();return}
  this.incoming.add(socket);socket.on('error',()=>{});socket.on('close',()=>this.incoming.delete(socket));socket.setTimeout(30000,()=>socket.destroy());
  let pending=Buffer.alloc(0);
  socket.on('data',chunk=>{
   if(chunk.length+pending.length>1024*1024){this.rejected++;socket.destroy();return}
   pending=Buffer.concat([pending,chunk]);
   while(pending.length>=FRAME){
    const packet=Uint8Array.from(pending.subarray(0,FRAME));pending=pending.subarray(FRAME);const f=fields(packet);
    if(!f||f.from!==peer.id||f.to!==this.id){this.rejected++;socket.destroy();return}
    try{this.onFrame(packet);this.received++}catch{this.rejected++;socket.destroy();return}
   }
  });
 }
 send(bytes){
  const f=fields(bytes);if(this.closed||!f||f.from!==this.id||!this.peers.has(f.to))throw Error('Invalid peer frame');
  const peer=this.peers.get(f.to);let conn=this.outgoing.get(f.to);
  if(!conn){
   const socket=tls.connect({...this.options,host:peer.host||'127.0.0.1',port:peer.port,servername:peer.servername||'localhost'});
   conn={socket,ready:false,queue:[]};this.outgoing.set(f.to,conn);
   socket.on('error',()=>{});socket.on('close',()=>{if(this.outgoing.get(f.to)===conn)this.outgoing.delete(f.to)});
   socket.setTimeout(30000,()=>socket.destroy());
   socket.on('secureConnect',()=>{
    try{if(!socket.authorized||fingerprint(socket.getPeerCertificate().fingerprint256)!==peer.fingerprint)throw Error('Peer pin mismatch');
     conn.ready=true;for(const packet of conn.queue)socket.write(packet);conn.queue=[];
    }catch{this.rejected++;socket.destroy()}
   });
  }
  if(conn.ready){if(conn.socket.writableLength>FRAME*this.maxQueued){this.rejected++;return}conn.socket.write(Buffer.from(bytes));this.sent++}
  else if(conn.queue.length<this.maxQueued){conn.queue.push(Buffer.from(bytes));this.sent++}
 }
 close(){if(this.closed)return;this.closed=true;for(const c of this.outgoing.values())c.socket.destroy();for(const s of this.incoming)s.destroy();this.outgoing.clear();this.incoming.clear();if(this.server)this.server.close()}
}
module.exports={MutualTlsProvider};
