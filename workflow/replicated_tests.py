# Actual native OS processes and loopback UDP; no Node.js, WASM or browser.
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
    port = choose_port()
    certs=Path(d)/'certs';certs.mkdir()
    if tls:
        def openssl(*args):
            subprocess.run(['openssl',*map(str,args)],check=True,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
        openssl('req','-x509','-newkey','rsa:2048','-nodes','-days','2','-subj','/CN=Raft Test CA','-keyout',certs/'ca.key','-out',certs/'ca.pem')
        for name in ('node0','node1','node2','unlisted'):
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
        p = subprocess.Popen([exe, paths[i], str(i), '3', str(port), *tls_args(i)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, bufsize=1)
        nodes[i] = p
        assert read(p) == {'ready': i}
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
        if tls:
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
        # Workflow commands are interpreted only after Raft commit.
        graph={'id':'purchase','version':'1','initial':'review','steps':{'review':{'approve':'approved','reject':'rejected'},'approved':{},'rejected':{}}}
        def wf(instance,event,expected,at,definition=None,timer=None,fire=None,activity=None):
            data={'op':'workflow','ts':1000+at,'at':at,'instance':instance,'expected':expected,'event':event}
            if definition is not None:data['definition']=definition
            if timer is not None:data['timer']=timer
            if fire is not None:data['fire']=fire
            if activity is not None:data['activity']=activity
            return json.dumps(data,separators=(',',':'))
        def wf_submit(request,raw,outcome='applied'):
            current=until(leader)
            assert call(current,f'submit {request} '+raw)=={'accepted':request}
            receipt=until(lambda:all_receipts(request))
            assert receipt['outcome']==outcome,receipt
            return receipt['revision']
        timer={'id':'deadline','event':'approve','due':500}
        t1=wf_submit(601,wf('timed','',0,100,graph,timer=timer))
        wf_submit(602,wf('timed','approve',1,499,fire='deadline'),'workflow-invalid')
        wf_submit(603,wf('timed','reject',1,500,fire='deadline'),'workflow-invalid')
        wf_submit(604,wf('bad-timer','',0,100,graph,timer={**timer,'event':'bogus'}),'workflow-invalid')
        wf_submit(605,wf('stale-timer','',0,100,graph,timer=timer))
        wf_submit(606,wf('stale-timer','reject',1,200))
        wf_submit(607,wf('stale-timer','approve',1,500,fire='deadline'),'workflow-conflict')
        for i in nodes:
            assert call(i,'due-timers 499 100')==[]
            assert [x['instance'] for x in call(i,'due-timers 500 100')]==['timed']
            assert call(i,f'get workflow_events bad-timer:1 {t1} 999')==[]
        wf_submit(612,wf('future-stale','',0,100,graph,timer=timer))
        wf_submit(613,wf('future-stale','reject',1,700))
        wf_submit(614,wf('future-stale','approve',1,500,fire='deadline'),'workflow-conflict')
        for i in nodes:
            assert 'future-stale' in [x['instance'] for x in call(i,'due-timers 500 100')]
        wf_submit(615,wf('future-stale','approve',1,700,fire='deadline'),'workflow-conflict')
        for i in nodes:
            assert 'future-stale' not in [x['instance'] for x in call(i,'due-timers 700 100')]
        spec={'id':'job','kind':'charge','success':'approve','failure':'reject','attempts':3,'backoff':10}
        def act(instance,action,now,worker='w1',**kwargs):
            return json.dumps({'op':'activity','instance':instance,'id':'job','action':action,'now':now,'worker':worker,**kwargs},separators=(',',':'))
        a0=wf_submit(701,wf('activity','',0,100,graph,activity=spec))
        wf_submit(702,wf('invalid-activity','',0,100,graph,activity={**spec,'success':'bogus'}),'workflow-invalid')
        a1=wf_submit(703,act('activity','claim',101,duration=20))
        wf_submit(704,act('activity','claim',102,worker='w2',duration=20),'workflow-conflict')
        wf_submit(705,act('activity','complete',102,worker='w2',fence=a1),'workflow-conflict')
        a2=wf_submit(706,act('activity','claim',121,worker='w2',duration=20))
        wf_submit(707,act('activity','complete',122,fence=a1),'workflow-conflict')
        a3=wf_submit(708,act('activity','fail',123,worker='w2',fence=a2))
        wf_submit(709,act('activity','claim',132,duration=20),'workflow-conflict')
        a4=wf_submit(710,act('activity','claim',133,duration=20))
        wf_submit(711,wf('exhausted','',0,100,graph,activity={**spec,'attempts':1}))
        ex=wf_submit(712,act('exhausted','claim',101,duration=5))
        wf_submit(713,act('exhausted','expire',105,fence=ex),'workflow-conflict')
        exdone=wf_submit(714,act('exhausted','expire',106,fence=ex))
        for i in nodes:
            assert call(i,f'get workflow_events exhausted:2 {exdone} 106')[0]['value']['to']=='rejected'
            assert call(i,'ready-activities 140 100')==[]
            assert call(i,f'get workflow_activities activity:job:{a3} {a3} 123')[0]['value']['status']=='ready'
        w1=wf_submit(501,wf('order','',0,100,graph))
        w2=wf_submit(502,wf('order','approve',1,200))
        w3=wf_submit(503,wf('order','reject',1,201),'workflow-conflict')
        wf_submit(504,wf('order','reject',2,202),'workflow-finished')
        wf_submit(505,wf('missing','approve',1,200),'workflow-missing')
        wf_submit(506,wf('second','',0,100,graph))
        wf_submit(507,wf('second','bogus',1,200),'workflow-invalid')
        wf_submit(508,wf('second','approve',1,99),'workflow-conflict')
        changed={**graph,'initial':'approved'}
        wf_submit(509,wf('third','',0,100,changed),'workflow-conflict')
        for i in nodes:
            assert call(i,f'get workflow_events order:1 {w1} 100')[0]['value']['to']=='review'
            assert call(i,f'get workflow_events order:2 {w1} 200')==[]
            assert call(i,f'get workflow_events order:2 {w2} 199')==[]
            assert call(i,f'get workflow_events order:2 {w2} 200')[0]['value']['to']=='approved'
            assert call(i,f'get workflow_events order:3 {w3} 999')==[]
        l=until(leader)
        assert call(l,'submit 502 '+wf('order','approve',1,200))=={'accepted':502}
        assert until(lambda:all_receipts(502))['revision']==w2
        assert 'error' in call(l,'submit 502 '+wf('order','reject',1,200))
        reserved=json.dumps({'op':'temporal','ts':1,'changes':[{'op':'set','table':'@operator/workflow_events','key':'bad','from':0,'value':{}}]})
        assert 'error' in call(l,'submit 510 '+reserved)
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
        wf_submit(511,wf('second','reject',1,300))
        adone=wf_submit(715,act('activity','complete',140,fence=a4))
        wf_submit(716,act('activity','complete',141,fence=a4),'workflow-conflict')
        for i in nodes:
            assert call(i,f'get workflow_events activity:2 {adone} 140')[0]['value']['to']=='approved'
            assert call(i,f'get workflow_activities activity:job:{adone} {adone} 140')[0]['value']['status']=='completed'
        t2=wf_submit(608,wf('timed','approve',1,500,fire='deadline'))
        wf_submit(609,wf('timed','approve',1,501,fire='deadline'),'workflow-invalid')
        for i in nodes:
            assert call(i,'due-timers 999 100')==[]
            assert call(i,f'get workflow_timers timed:deadline:1 {t1} 100')[0]['value']['status']=='pending'
            assert call(i,f'get workflow_timers timed:deadline:2 {t2} 500')[0]['value']['status']=='fired'
            assert call(i,f'get workflow_events timed:2 {t2} 500')[0]['value']['to']=='approved'
        start(l)
        assert until(lambda: all_receipts(103))['revision']==rev3
        # A lone leader cannot commit; restore quorum and verify log replay.
        current=until(leader)
        peers=[i for i in nodes if i!=current]
        for i in peers: stop(i)
        assert call(current,'submit 104 '+cmd(60,140,160,1200))=={'accepted':104}
        assert call(current,'submit 512 '+wf('minority','',0,400,graph))=={'accepted':512}
        time.sleep(.4)
        assert call(current,'receipt 104') is None
        assert call(current,'receipt 512') is None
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
        # Re-submit the identical workflow command if the minority suffix was overwritten.
        def retry_workflow():
            l2=leader()
            if l2 is None:return None
            if call(l2,'receipt 512') is None:call(l2,'submit 512 '+wf('minority','',0,400,graph))
            return all_receipts(512)
        assert until(retry_workflow)['outcome']=='applied'
        assert 'error' in call(current,'submit 104 '+cmd(99))
        for i in list(nodes): stop(i)
        for i in range(3): start(i)
        until(leader); assert until(lambda:all_receipts(104))['revision']==rev4
        for i in nodes: assert call(i,f'get products A {rev4} 150')[0]['value']=={'price':60}
        wf_submit(610,wf('snapshot-timer','',0,600,graph,timer={**timer,'due':2000}))
        wf_submit(717,wf('snapshot-activity','',0,600,graph,activity=spec))
        af=wf_submit(718,act('snapshot-activity','claim',601,duration=20))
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
        for i in nodes:
            assert [x['instance'] for x in call(i,'due-timers 2000 100')]==['snapshot-timer']
        tf=wf_submit(611,wf('snapshot-timer','approve',1,2000,fire='deadline'))
        for i in nodes:
            assert call(i,'due-timers 2000 100')==[]
            assert call(i,f'get workflow_events snapshot-timer:2 {tf} 2000')[0]['value']['to']=='approved'
        for i in nodes:
            assert [x['instance'] for x in call(i,'ready-activities 621 100')]==['snapshot-activity']
        af2=wf_submit(719,act('snapshot-activity','claim',621,worker='w2',duration=20))
        wf_submit(720,act('snapshot-activity','complete',622,fence=af),'workflow-conflict')
        afinal=wf_submit(721,act('snapshot-activity','complete',623,worker='w2',fence=af2))
        for i in nodes:
            assert call(i,'ready-activities 1000 100')==[]
            assert call(i,f'get workflow_events snapshot-activity:2 {afinal} 623')[0]['value']['to']=='approved'
        print('PASS: durable activity scheduling, worker leases, fencing, retry delay, exhaustion, failover and snapshot recovery')
        # A compact product-state graph compiled by the W4 algorithm.
        pg={'id':'parallel','version':'1','initial':'p0','steps':{'p0':{'b0_done':'p1','b1_done':'p2'},'p1':{'b1_done':'p3'},'p2':{'b0_done':'p3'},'p3':{}}}
        p0=wf_submit(801,wf('parallel-a','',0,100,pg))
        p1=wf_submit(802,wf('parallel-a','b1_done',1,110))
        p2=wf_submit(803,wf('parallel-a','b0_done',2,150))
        for i in nodes:
            m=call(i,f'workflow-metrics parallel 1 {p1} 999')
            assert m['instances']==1 and m['completed']==0 and m['transitions']==1,m
            m=call(i,f'workflow-metrics parallel 1 {p2} 999')
            assert m['completed']==1 and m['transitions']==2,m
            alternate=call(i,f'workflow-simulate parallel-a {p0} 100 b0_done b1_done')
            assert alternate=={'baseRevision':1,'state':'p3','applied':2,'terminal':True},alternate
            assert call(i,f'workflow-simulate parallel-a {p1} 110 b1_done')['applied']==0
        wf_submit(804,wf('auto-timer','',0,100,graph,timer={**timer,'due':2000}))
        current=until(leader)
        def tick_scheduler():
            leader_id=leader()
            if leader_id is None:return None
            result=call(leader_id,'scheduler-tick 2000')
            return result['accepted'] or None
        sr=until(tick_scheduler)
        assert sr>=2000000000 and sr%8==7
        st=until(lambda:all_receipts(sr))['revision']
        for i in nodes:
            assert call(i,f'get workflow_events auto-timer:2 {st} 2000')[0]['value']['to']=='approved'
        wf_submit(805,wf('auto-expire','',0,100,graph,activity={**spec,'attempts':1}))
        wf_submit(806,act('auto-expire','claim',101,duration=5))
        sr2=until(tick_scheduler)
        assert sr2>sr
        ex=until(lambda:all_receipts(sr2))['revision']
        for i in nodes:
            assert call(i,f'get workflow_events auto-expire:2 {ex} 2000')[0]['value']['to']=='rejected'
        wall=int(time.time()*1000)
        wf_submit(807,wf('wall-timer','',0,wall,graph,timer={**timer,'due':wall+200}))
        current=until(leader);assert call(current,'scheduler-on')=={'enabled':True}
        def wall_receipt():
            return all_receipts(sr2+8)
        wrev=until(wall_receipt)['revision']
        assert call(current,'scheduler-off')=={'enabled':False}
        for i in nodes:
            assert call(i,f'get workflow_events wall-timer:2 {wrev} {wall+10000}')[0]['value']['to']=='approved'
        print('PASS: parallel product graph, historical metrics, automatic timer scheduler and activity expiry')
        # Compare application tables, not node-specific Raft metadata.
        def canonical(path):
            with sqlite3.connect(path) as db:
                assert db.execute('PRAGMA integrity_check').fetchone()[0]=='ok'
                return [db.execute(q).fetchall() for q in (
                    'SELECT * FROM temporal_transactions ORDER BY tx',
                    'SELECT * FROM temporal_versions ORDER BY version_id',
                    'SELECT * FROM local_receipts ORDER BY request_id')]
        assert canonical(paths[0])==canonical(paths[1])==canonical(paths[2])
        for i in nodes:
            assert call(i,'receipt 503')['outcome']=='workflow-conflict'
            assert call(i,'receipt 507')['outcome']=='workflow-invalid'
            assert call(i,f'get workflow_events order:2 {w2} 200')[0]['value']['to']=='approved'
            assert call(i,f'get workflow_events second:2 {rev5} 300')[0]['value']['to']=='rejected'
            assert call(i,f'get workflow_events order:3 {rev5} 999')==[]
        for i in nodes:
            assert call(i,'due-timers 999 100')==[]
            assert call(i,f'get workflow_timers timed:deadline:2 {rev5} 500')[0]['value']['status']=='fired'
            assert call(i,f'get workflow_timers stale-timer:deadline:2 {rev5} 500')[0]['value']['status']=='stale'
            assert call(i,f'get workflow_events bad-timer:1 {rev5} 999')==[]
        print('PASS: durable timers, atomic schedule and fire, early/wrong event rejection, stale fencing, leader failover and snapshot recovery')
        print('PASS: committed workflow transitions, immutable definitions, rejected receipts, historical reads, failover, minority isolation and compacted snapshot recovery')
        print('PASS: native snapshot auto-compaction, chunked catch-up beyond retained log, historical equality, atomic durable snapshot recovery and retained suffix replay')
        app_value={'instance':'order','revision':1,'note':'application record'}
        app_row={'op':'set','table':'workflow_events','key':'order:1','from':0,'value':app_value}
        app_command=json.dumps({'op':'temporal','ts':2000,'changes':[app_row]},separators=(',',':'))
        l=until(leader)
        assert call(l,'submit 123450 '+app_command)=={'accepted':123450}
        app_revision=until(lambda:all_receipts(123450))['revision']
        for i in nodes:
            assert call(i,f'get workflow_events order:1 {app_revision} 100')[0]['value']==app_value
            assert call(i,f'get @operator/workflow_events order:1 {app_revision} 100')[0]['value']['definition']==graph['id']
        print('PASS: application rows coexist with operator workflow events under the same entity key')
        assert subprocess.run([local,paths[0],'init'],capture_output=True).returncode!=0
        if tls:
            for i in list(nodes):stop(i)
            # A TLS-initialized database must never silently open as UDP.
            r=subprocess.run([exe,paths[0],'0','3',str(port)],input='',capture_output=True,text=True,timeout=5)
            assert r.returncode!=0 and 'transport mode' in r.stderr, r.stderr
            print('PASS: persisted native TLS configuration rejects silent downgrade')

        print('PASS: three native C++ Raft/SQLite OS processes, quorum writes, temporal corrections, leader crash/restart, minority no-commit, durable replay and isolated DB format')
    finally:
        for i in list(nodes):stop(i)
