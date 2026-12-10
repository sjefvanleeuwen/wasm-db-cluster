# Actual Raft host processes. CI also runs the experimental host in three network namespaces.
import json
import os
import select
import socket
import sqlite3
import ssl
import struct
import subprocess
import sys
import tempfile
import time
from pathlib import Path

exe = str(Path(sys.argv[1]).resolve())
local = str(Path(sys.argv[2]).resolve())
tls = len(sys.argv)>3 and sys.argv[3]=='--tls'
namespace_prefix = os.environ.get('RAFTDB_TEST_NETNS_PREFIX')
namespace_binds = os.environ['RAFTDB_TEST_NAMESPACE_BINDS'].split(',') if namespace_prefix else []
if namespace_prefix and (not tls or len(namespace_binds)!=3):
    raise RuntimeError('The namespace test requires TLS and three peer binds')
def choose_port():
    for _ in range(100):
        sockets = [socket.socket(socket.AF_INET, socket.SOCK_STREAM if tls else socket.SOCK_DGRAM) for i in range(3)]
        try:
            sockets[0].bind(('127.0.0.1', 0))
            p = sockets[0].getsockname()[1]
            if p > 65532:
                continue
            for i in (1, 2):
                sockets[i].bind(('127.0.0.1', p+i))
            return p
        except OSError:
            pass
        finally:
            for s in sockets: s.close()
    raise RuntimeError('No contiguous loopback ports')

with tempfile.TemporaryDirectory() as d:
    port = int(namespace_binds[0].rsplit(':',1)[1]) if namespace_prefix else choose_port()
    certs=Path(d)/'certs';certs.mkdir()
    registry=Path(d)/'identity';registry.mkdir(mode=0o700)
    started=set()
    if tls:
        def openssl(*args):
            subprocess.run(['openssl',*map(str,args)],check=True,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
        openssl('req','-x509','-newkey','rsa:2048','-nodes','-days','2','-subj','/CN=Raft Test CA','-keyout',certs/'ca.key','-out',certs/'ca.pem')
        for name in [*(f'node{i}' for i in range(7 if namespace_prefix else 3)),'unlisted']:
            openssl('req','-newkey','rsa:2048','-nodes','-subj','/CN='+name,'-keyout',certs/(name+'.key'),'-out',certs/(name+'.csr'))
            openssl('x509','-req','-in',certs/(name+'.csr'),'-CA',certs/'ca.pem','-CAkey',certs/'ca.key','-CAcreateserial','-days','2','-out',certs/(name+'.pem'))
    def tls_args(i):
        return ['--tls',str(certs/'ca.pem'),str(certs/f'node{i}.pem'),str(certs/f'node{i}.key'),str(certs)] if tls else []

    nodes = {}
    paths = [str(Path(d) / f'node{i}.sqlite') for i in range(3)]
    def read(p):
        if not select.select([p.stdout], [], [], 5)[0]:
            raise RuntimeError('Native node response timeout')
        line = p.stdout.readline()
        assert line, (p.poll(), p.stderr.read() if p.poll() is not None else '')
        return json.loads(line)
    def start(i):
        command=[exe,paths[i],str(i),'3',str(port),*tls_args(i)]
        env=None
        if namespace_prefix:
            command=['ip','netns','exec',f'{namespace_prefix}{i}',*command]
            env=dict(os.environ,RAFTDB_IDENTITY_DIR=str(registry),RAFTDB_PEER_BIND=namespace_binds[i],
                     RAFTDB_IDENTITY_MODE='resume' if i in started else 'new')
        p=subprocess.Popen(command,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,
                           text=True,bufsize=1,env=env)
        nodes[i]=p
        assert read(p)=={'ready':i}
        started.add(i)
    def stop(i):
        p = nodes.pop(i)
        p.kill()
        p.wait(timeout=5)
        p.stdin.close(); p.stdout.close(); p.stderr.close()
    def call(i, line):
        p = nodes[i]
        p.stdin.write(line+'\n'); p.stdin.flush()
        return read(p)
    def until(fn, timeout=12):
        end = time.monotonic()+timeout
        while time.monotonic()<end:
            result = fn()
            if result is not None: return result
            time.sleep(.05)
        raise AssertionError('condition timeout')
    def leader():
        a = [i for i in nodes if call(i,'status')['role']==2]
        return a[0] if len(a)==1 else None
    def cmd(price, a=0, b=None, ts=1000):
        return json.dumps({'op':'temporal','ts':ts,'changes':[{'op':'set','table':'products','key':'A','from':a,'to':b,'value':{'price':price}}]},separators=(',',':'))
    def all_receipts(r):
        a = [call(i,f'receipt {r}') for i in nodes]
        return a[0] if a and a[0] is not None and all(x==a[0] for x in a) else None
    try:
        for i in range(3): start(i)
        l = until(leader)
        if namespace_prefix:
            assert all(call(i,'status')['transport']=='mtls13' for i in nodes)
            until(lambda:True if all(call(i,'status')['tlsReceived']>0 for i in nodes) else None)
        elif tls:
            assert all(call(i,'status')['transport']=='mtls13' for i in nodes)
            target=next(i for i in nodes if i!=l)
            before=call(target,'status')['tlsRejected']
            def probe(name, claimed):
                ctx=ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
                ctx.minimum_version=ssl.TLSVersion.TLSv1_3
                ctx.maximum_version=ssl.TLSVersion.TLSv1_3
                ctx.check_hostname=False
                ctx.load_verify_locations(cafile=str(certs/'ca.pem'))
                if name:ctx.load_cert_chain(str(certs/(name+'.pem')),str(certs/(name+'.key')))
                try:
                    with socket.create_connection(('127.0.0.1',port+target),timeout=3) as sock:
                        with ctx.wrap_socket(sock,server_hostname='localhost') as conn:
                            # A frame claiming a different peer must be rejected,
                            # even with a valid certificate for another member.
                            conn.sendall(struct.pack('<10i512s',1,claimed,target,0,0,0,0,0,0,0,b''))
                            try:conn.recv(1)
                            except (OSError,ssl.SSLError):pass
                except (OSError,ssl.SSLError):pass
            probe(None,l)
            probe('unlisted',l)
            probe(f'node{l}',target)
            until(lambda:True if call(target,'status')['tlsRejected']>=before+3 else None)
            assert all(call(i,'status')['tlsReceived']>0 for i in nodes)
            print('PASS: native TLS 1.3 mutual peer authentication, missing/unpinned certificate and forged sender rejection')
        assert call(l,'submit 101 '+cmd(100)) == {'accepted':101}
        rev1 = until(lambda: all_receipts(101))['revision']
        assert call(l,'submit 102 '+cmd(85,100,200,900)) == {'accepted':102}
        rev2 = until(lambda: all_receipts(102))['revision']
        assert rev2>rev1
        for i in nodes:
            assert call(i,f'get products A {rev1} 150')[0]['value']=={'price':100}
            assert call(i,f'get products A {rev2} 150')[0]['value']=={'price':85}
        # Kill leader, elect remaining quorum, and persist another correction.
        stop(l)
        leader2=until(leader)
        assert call(leader2,'submit 103 '+cmd(75,125,175,1100))=={'accepted':103}
        rev3=until(lambda: all_receipts(103))['revision']
        start(l)
        assert until(lambda: all_receipts(103))['revision']==rev3
        # A lone leader cannot commit; restore quorum and verify log replay.
        current=until(leader)
        peers=[i for i in nodes if i!=current]
        for i in peers: stop(i)
        assert call(current,'submit 104 '+cmd(60,140,160,1200))=={'accepted':104}
        time.sleep(.4)
        assert call(current,'receipt 104') is None
        start(peers[0]); start(peers[1])
        until(leader)
        # The uncommitted command may be overwritten after election. Resubmit
        # the same request ID to the current leader until accepted/committed.
        def retry():
            l2=leader()
            if l2 is None:return None
            if call(l2,'receipt 104') is None:
                call(l2,'submit 104 '+cmd(60,140,160,1200))
            return all_receipts(104)
        rev4=until(retry)['revision']
        for i in nodes:
            assert call(i,f'get products A {rev4} 150')[0]['value']=={'price':60}
            assert call(i,f'get products A {rev2} 150')[0]['value']=={'price':85}
        current=until(leader)
        assert 'error' in call(current,'submit 104 '+cmd(99))
        for i in list(nodes): stop(i)
        for i in range(3): start(i)
        until(leader); assert until(lambda:all_receipts(104))['revision']==rev4
        for i in nodes: assert call(i,f'get products A {rev4} 150')[0]['value']=={'price':60}
        # Isolate a follower before the leader advances beyond the automatic
        # compaction threshold. Commit in bounded batches to exercise a
        # genuine retained-log gap, then explicitly compact at the boundary.
        current=until(leader)
        lag=next(i for i in nodes if i!=current)
        stop(lag)
        for start_id in range(200, 332, 12):
            end_id=min(start_id+12,332)
            for request in range(start_id,end_id):
                raw=json.dumps({'op':'temporal','ts':2000+request,'changes':[{'op':'set','table':'bulk','key':str(request),'from':0,'value':{'v':request}}]},separators=(',',':'))
                def submit():
                    l2=leader()
                    if l2 is None:return None
                    result=call(l2,f'submit {request} '+raw)
                    return result if result.get('accepted')==request else None
                until(submit)
            until(lambda:all_receipts(end_id-1),timeout=15)
        current=until(leader)
        status=call(current,'status')
        assert status['base']>0 and status['snapshotBytes']>0, status
        compacted=call(current,'compact')
        assert compacted['base']>=status['base']
        base=compacted['base']
        assert call(current,'submit 332 '+cmd(55,145,155,3000))=={'accepted':332}
        rev5=until(lambda:all_receipts(332))['revision']
        assert rev5>base
        start(lag)
        assert until(lambda:all_receipts(332),timeout=30)['revision']==rev5
        assert call(lag,'status')['base']>=base
        for i in nodes:
            assert call(i,f'get products A {rev1} 150')[0]['value']=={'price':100}
            assert call(i,f'get products A {rev2} 150')[0]['value']=={'price':85}
            assert call(i,f'get products A {rev5} 150')[0]['value']=={'price':55}
            assert call(i,'receipt 200')['outcome']=='applied'
        # Restart all replicas with compacted logs and verify history,
        # retained suffix replay and receipts survived the snapshot install.
        for i in list(nodes):stop(i)
        for i in range(3):start(i)
        until(leader)
        assert until(lambda:all_receipts(332))['revision']==rev5
        for i in nodes:
            assert call(i,f'get products A {rev2} 150')[0]['value']=={'price':85}
            assert call(i,f'get products A {rev5} 150')[0]['value']=={'price':55}
        # Compare application tables, not node-specific Raft metadata.
        def canonical(path):
            with sqlite3.connect(path) as db:
                assert db.execute('PRAGMA integrity_check').fetchone()[0]=='ok'
                return [db.execute(q).fetchall() for q in (
                    'SELECT * FROM temporal_transactions ORDER BY tx',
                    'SELECT * FROM temporal_versions ORDER BY version_id',
                    'SELECT * FROM local_receipts ORDER BY request_id')]
        assert canonical(paths[0])==canonical(paths[1])==canonical(paths[2])
        print('PASS: native snapshot auto-compaction, chunked catch-up beyond retained log, historical equality, atomic durable snapshot recovery and retained suffix replay')
        assert subprocess.run([local,paths[0],'init'],capture_output=True).returncode!=0
        if tls:
            for i in list(nodes):stop(i)
            # A TLS-initialized database must never silently open as UDP.
            r=subprocess.run([exe,paths[0],'0','3',str(port)],input='',capture_output=True,text=True,timeout=5)
            expected='requires pinned mutual TLS' if namespace_prefix else 'transport mode'
            assert r.returncode!=0 and expected in r.stderr, r.stderr
            print('PASS: persisted native TLS configuration rejects silent downgrade')

        print('PASS: three native C++ Raft/SQLite OS processes, quorum writes, temporal corrections, leader crash/restart, minority no-commit, durable replay and isolated DB format')
        if namespace_prefix:
            print('PASS: real Raft failover, minority denial and snapshot catch-up over mTLS across three Linux network namespaces')
    finally:
        for i in list(nodes):stop(i)
