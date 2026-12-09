# Shared real-process test for the native dynamic host and Wasmer sidecar.
# All seven TLS identities are pinned before bootstrap; only the initial
# three voters are running. No JavaScript or simulated transport.
import json, os, select, socket, subprocess, sys, tempfile, time
from pathlib import Path
exe=str(Path(sys.argv[1]).resolve())
def choose_port():
    for _ in range(100):
        sockets=[socket.socket() for i in range(7)]
        try:
            sockets[0].bind(('127.0.0.1',0))
            p=sockets[0].getsockname()[1]
            if p>65528: continue
            for i in range(1,7): sockets[i].bind(('127.0.0.1',p+i))
            return p
        except OSError: pass
        finally:
            for s in sockets:s.close()
    raise RuntimeError('No contiguous TLS ports')
with tempfile.TemporaryDirectory() as d:
    root=Path(d);certs=root/'certs';certs.mkdir();port=choose_port()
    def ssl(*args):
        subprocess.run(['openssl',*map(str,args)],check=True,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    ssl('req','-x509','-newkey','rsa:2048','-nodes','-days','2','-subj','/CN=Dynamic Raft CA','-keyout',certs/'ca.key','-out',certs/'ca.pem')
    for i in range(7):
        name=f'node{i}'
        ssl('req','-newkey','rsa:2048','-nodes','-subj','/CN='+name,'-keyout',certs/(name+'.key'),'-out',certs/(name+'.csr'))
        ssl('x509','-req','-in',certs/(name+'.csr'),'-CA',certs/'ca.pem','-CAkey',certs/'ca.key','-CAcreateserial','-days','2','-out',certs/(name+'.pem'))
    nodes={}
    def args(i,initial=3):
        return [exe,str(root/f'node{i}.sqlite'),str(i),str(initial),str(port),'--tls',str(certs/'ca.pem'),str(certs/f'node{i}.pem'),str(certs/f'node{i}.key'),str(certs)]
    def read(p,timeout=25):
        if not select.select([p.stdout],[],[],timeout)[0]:raise RuntimeError('Process response timeout')
        line=p.stdout.readline()
        assert line,(p.poll(),p.stderr.read() if p.poll() is not None else '')
        return json.loads(line)
    def start(i):
        p=subprocess.Popen(args(i),stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True,bufsize=1)
        nodes[i]=p;assert read(p)=={'ready':i}
    def stop(i):
        p=nodes.pop(i)
        # Graceful stdin EOF first, then kill if the host cannot stop. This
        # lets the WASI sidecar reap its guest rather than orphaning it.
        p.stdin.close()
        try:p.wait(timeout=10)
        except subprocess.TimeoutExpired:p.kill();p.wait(timeout=5)
        p.stdout.close();p.stderr.close()
    def call(i,line):
        p=nodes[i];p.stdin.write(line+'\n');p.stdin.flush();return read(p)
    def until(fn,timeout=40):
        end=time.monotonic()+timeout
        while time.monotonic()<end:
            r=fn()
            if r is not None and r is not False:return r
            time.sleep(.05)
        raise AssertionError('Condition timeout: '+str({i:call(i,'membership') for i in nodes}))
    def leader():
        a=[i for i in nodes if call(i,'status')['role']==2]
        return a[0] if len(a)==1 else None
    def stable(mask,ids=None):
        ids=list(nodes) if ids is None else ids
        for i in ids:
            m=call(i,'membership')
            if m['committedVoters']!=mask or m['committedJoint'] or m['jointVoters'] or m['configIndex']!=m['committedConfigIndex']:return None
        return True
    def change(mask,learner=None):
        def try_change():
            l=leader()
            if l is None:return None
            m=call(l,'membership')
            if m['last']!=m['commit'] or m['jointVoters']:return None
            if learner is not None and m['match'][learner]<m['commit']:return None
            result=call(l,'membership-propose '+str(mask))
            return result if 'index' in result else None
        until(try_change);until(lambda:stable(mask))
    def command(v,ts):
        return json.dumps({'op':'temporal','ts':ts,'changes':[{'op':'set','table':'membershipFacts','key':'A','from':0,'value':{'v':v}}]},separators=(',',':'))
    def receipt_all(r):
        rows=[call(i,f'receipt {r}') for i in nodes]
        return rows[0] if rows and rows[0] and all(x==rows[0] for x in rows) else None
    def commit(r,v):
        raw=command(v,1000+r)
        def submit():
            l=leader()
            if l is None:return None
            if call(l,f'receipt {r}') is None:
                result=call(l,f'submit {r} '+raw)
                if result.get('accepted')!=r:return None
            return receipt_all(r)
        return until(submit)
    try:
        for i in range(3):start(i)
        l=until(leader);until(lambda:stable(7))
        first=commit(101,1)['revision']
        for i in nodes:call(i,'compact')
        start(3)
        assert not call(3,'membership')['voting']
        change(15,3)
        assert call(3,'membership')['voting'] and call(3,'status')['base']>0
        assert call(3,f'get membershipFacts A {first} 50')[0]['value']=={'v':1}
        # In a four-member configuration, two remaining voters cannot commit.
        l=until(leader);stopped=[i for i in nodes if i!=l][:2]
        for i in stopped:stop(i)
        assert call(l,'submit 102 '+command(2,1102))=={'accepted':102}
        time.sleep(1.0);assert call(l,'receipt 102') is None
        for i in stopped:start(i)
        until(leader);commit(102,2)
        start(4);assert not call(4,'membership')['voting'];change(31,4)
        l=until(leader);stop(l);until(leader);commit(103,3);start(l);until(lambda:receipt_all(103))
        l=until(leader);removed=next(i for i in (4,3,2,1,0) if i!=l);target=31&~(1<<removed)
        change(target);assert not call(removed,'membership')['voting']
        stop(removed);commit(104,4)
        start(removed);assert not call(removed,'membership')['voting'];change(31,removed)
        for i in list(nodes):call(i,'compact')
        for i in list(nodes):stop(i)
        # Bootstrap mismatch must not silently reinterpret an existing journal.
        p=subprocess.run(args(0,4),input='',capture_output=True,text=True,timeout=30)
        assert p.returncode!=0,(p.returncode,p.stdout,p.stderr)
        for i in range(5):start(i)
        until(leader);until(lambda:stable(31));until(lambda:receipt_all(104))
        for i in nodes:
            assert call(i,f'get membershipFacts A {first} 50')[0]['value']=={'v':1}
            assert call(i,'status')['transport']=='mtls13'
        print('PASS: authenticated dynamic Raft processes, learner snapshot, 3→4→5 voters, minority rejection, failover, removal/rejoin, persisted membership, bootstrap mismatch and historical recovery')
    finally:
        for i in list(nodes):stop(i)
