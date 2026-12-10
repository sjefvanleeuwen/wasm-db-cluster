# Cross-process checks: no Node.js required for this executable or test.
import json
import sqlite3
import subprocess
import sys
import tempfile
from pathlib import Path

exe = str(Path(sys.argv[1]).resolve())
with tempfile.TemporaryDirectory() as d:
    db = str(Path(d) / 'local.sqlite')
    def call(*args, expected=0, path=db):
        r = subprocess.run([exe, path, *map(str, args)], capture_output=True, text=True)
        assert r.returncode == expected, (args, r.returncode, r.stdout, r.stderr)
        return json.loads(r.stdout) if r.stdout.strip() else None
    assert call('init') == {'status': 'ready'}
    assert call('set', 1, 1000, 'products', 'A', 0, 'null', '{"price":100}')['revision'] == 1
    assert call('set', 2, 900, 'products', 'A', 100, 200, '{"price":85}')['revision'] == 2
    assert call('get', 'products', 'A', 1, 150)[0]['value'] == {'price':100}
    assert call('get', 'products', 'A', 2, 150)[0]['value'] == {'price':85}
    assert call('get', 'products', 'A', 2, 200)[0]['value'] == {'price':100}
    assert call('delete', 3, 1000, 'products', 'A', 125, 175)['revision'] == 3
    assert call('get', 'products', 'A', 3, 150) == []
    assert call('get', 'products', 'A', 2, 150)[0]['value'] == {'price':85}
    assert call('delete', 3, 1000, 'products', 'A', 125, 175)['revision'] == 3
    assert call('set', 3, 1000, 'products', 'A', 0, 'null', '{"price":2}', expected=2)['outcome'] == 'rejected: idempotency key conflict'
    assert call('latest') == 3
    assert len(call('history', 'products', 'A')) == 6
    call('set', 4, 1000, 'SecurityPolicy', 'x', 0, 'null', '{}', expected=1)
    call('set', 4, 1000, 'products', 'A', 0, 'null', '[]', expected=1)
    call('get', 'products', 'A', 4, 150, expected=1)
    with sqlite3.connect(db) as c:
        assert c.execute('SELECT recorded_at,logical FROM temporal_transactions ORDER BY tx').fetchall() == [(1000,0),(1000,1),(1000,2)]
        assert c.execute('PRAGMA integrity_check').fetchone()[0] == 'ok'
        assert c.execute('SELECT COUNT(*) FROM local_receipts').fetchone()[0] == 3
        restored = str(Path(d) / 'restored.sqlite')
        with sqlite3.connect(restored) as backup:
            c.backup(backup)
    assert call('latest', path=restored) == 3
    assert call('get', 'products', 'A', 2, 150, path=restored)[0]['value'] == {'price':85}
    assert call('delete', 3, 1000, 'products', 'A', 125, 175, path=restored)['revision'] == 3
    foreign = str(Path(d) / 'foreign.sqlite')
    with sqlite3.connect(foreign) as c:
        c.execute('CREATE TABLE other(x)')
    call('init', path=foreign, expected=1)
    print('PASS: standalone C++ runtime, cross-process persistence, SQLite backup reopening, bitemporal correction/deletion, idempotency, monotonic HLC, reserved relation and foreign database rejection')
