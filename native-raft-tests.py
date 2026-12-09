# Actual native OS processes and loopback UDP; no Node.js, WASM or browser.
import json
import os
import select
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

exe = str(Path(sys.argv[1]).resolve())
local = str(Path(sys.argv[2]).resolve())
def choose_port():
    for _ in range(100):
        sockets = [socket.socket(socket.AF_INET, socket.SOCK_DGRAM) for i in range(3)]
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
    nodes = {}
    paths = [str(Path(d) / f'node{i}.sqlite') for i in range(3)]
    def read(p):
        if not select.select([p.stdout], [], [], 5)[0]:
            raise RuntimeError('Native node response timeout')
        line = p.stdout.readline()
        assert line, (p.poll(), p.stderr.read() if p.poll() is not None else '')
        return json.loads(line)
    def start(i):
        p = subprocess.Popen([exe, paths[i], str(i), '3', str(port)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True, bufsize=1)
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
        assert subprocess.run([local,paths[0],'init'],capture_output=True).returncode!=0
        print('PASS: three native C++ Raft/SQLite OS processes, quorum writes, temporal corrections, leader crash/restart, minority no-commit, durable replay and isolated DB format')
    finally:
        for i in list(nodes):stop(i)
