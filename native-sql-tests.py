import json,re,sqlite3,subprocess,sys,tempfile
from contextlib import closing
from pathlib import Path
exe=str(Path(sys.argv[1]).resolve())
with tempfile.TemporaryDirectory() as d:
    db=str(Path(d)/'sql.sqlite')
    request=0
    def run(*a,expected=0,db_path=db):
        r=subprocess.run([exe,db_path,*map(str,a)],capture_output=True,text=True)
        assert r.returncode==expected,(a,r.stdout,r.stderr)
        return json.loads(r.stdout) if r.stdout.strip() else None
    run('init')
    def send(c,expected='applied'):
        global request
        request+=1
        r=run('apply',request,json.dumps(c),expected=0 if expected=='applied' else 2)
        assert r['outcome']==expected,r
        return r['revision']
    def plan(rev,sql,params=[],at=0,to='null'):
        return run('sql-plan',rev,at,to,1000+request+1,sql,json.dumps(params))
    def query(rev,at,sql,params=[]):
        return run('sql-query',rev,at,sql,json.dumps(params))
    ddl='CREATE TABLE items(id INTEGER PRIMARY KEY, qty INTEGER NOT NULL CHECK(qty>=0), label TEXT UNIQUE, data BLOB)'
    schema=plan(0,ddl)
    rev1=send(schema)
    insert=plan(rev1,'INSERT INTO items VALUES(?,?,?,?)',[1,10,'one',{'$blob':'AQI='}])
    rev2=send(insert)
    assert query(rev2,50,'SELECT id,qty,label,data FROM items')==[{'id':1,'qty':10,'label':'one','data':{'$blob':'AQI='}}]
    update=plan(rev2,'UPDATE items SET qty=? WHERE id=?',[20,1],25,75)
    rev3=send(update)
    assert query(rev2,50,'SELECT qty FROM items')==[{'qty':10}]
    assert query(rev3,50,'SELECT qty FROM items')==[{'qty':20}]
    assert query(rev3,75,'SELECT qty FROM items')==[{'qty':10}]
    send(insert,'rejected: stale SQL snapshot')
    latest=request
    send({'op':'sqlPatch','base':latest,'ts':2000,'changes':[{'op':'set','table':'items','key':'[1]','from':0,'value':{'id':1,'qty':-1,'label':'one','data':None}}]},'rejected: temporal SQL schema or constraint violation')
    send({'op':'temporal','ts':2000,'changes':[{'op':'set','table':'Items','key':'[2]','from':0,'value':{'id':2}}]},'rejected: use temporal SQL for managed relations')
    assert query(request,50,'SELECT qty FROM items')==[{'qty':20}]
    run('sql-query',request,50,'DELETE FROM items','[]',expected=1)
    run('sql-query',request,50,'SELECT randomblob(8)','[]',expected=1)
    run('sql-plan',request,0,'null',3000,'CREATE TABLE forbidden(id INTEGER PRIMARY KEY, x DEFAULT CURRENT_TIMESTAMP)','[]',expected=1)
    run('sql-plan',request,0,'null',3000,
        'CREATE TABLE quoted(id INTEGER PRIMARY KEY, x DEFAULT (hex("randomblob"(8))))','[]',expected=1)

    before=request
    replica=str(Path(d)/'replica.sqlite')
    with closing(sqlite3.connect(db)) as source,closing(sqlite3.connect(replica)) as destination:
        source.backup(destination)
    patch=plan(before,
        "INSERT INTO items VALUES(2, (random() & 65535), hex(randomblob(8)) || ':' || CURRENT_DATE, randomblob(4))",
        at=25,to=75)
    assert patch['op']=='sqlPatch' and patch['base']==before and len(patch['changes'])==1
    expected=patch['changes'][0]['value']
    assert expected['id']==2 and 0<=expected['qty']<=65535
    assert re.fullmatch(r'[0-9A-F]{16}:\d{4}-\d{2}-\d{2}',expected['label'])
    assert set(expected['data'])=={'$blob'} and len(expected['data']['$blob'])==8
    assert run('latest')==before
    revision=send(patch)
    command=json.dumps(patch)
    for _ in range(2):
        assert run('apply',request,command,db_path=replica)=={'revision':revision,'outcome':'applied'}
    read_generated='SELECT id,qty,label,data FROM items WHERE id=2'
    for path in (db,replica):
        assert run('sql-query',before,50,read_generated,'[]',db_path=path)==[]
        assert run('sql-query',revision,50,read_generated,'[]',db_path=path)==[expected]
        assert run('sql-query',revision,75,read_generated,'[]',db_path=path)==[]
    print('PASS: managed DML evaluates clock and random values during planning and replays the exact data patch')
    print('PASS: native managed SQL DDL, isolated DML planning, BLOB round-trip, historical revisions, stale/constraint rollback and managed-table guard')
