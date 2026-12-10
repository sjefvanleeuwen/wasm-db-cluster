import json,subprocess,sys,tempfile
from pathlib import Path
exe=str(Path(sys.argv[1]).resolve())
with tempfile.TemporaryDirectory() as d:
    db=str(Path(d)/'domain.sqlite')
    request=0
    def run(*a,expected=0):
        r=subprocess.run([exe,db,*map(str,a)],capture_output=True,text=True)
        assert r.returncode==expected,(a,r.stdout,r.stderr)
        return json.loads(r.stdout) if r.stdout.strip() else None
    def send(op,expected='applied',**kw):
        global request
        request+=1
        r=run('apply',request,json.dumps({'op':op,'ts':1000+request,**kw}),expected=0 if expected=='applied' else 2)
        assert r['outcome']==expected,r
        return r['revision']
    def set_(table,key,value,from_=0,to=None):
        return {'op':'set','table':table,'key':key,'value':value,'from':from_,'to':to}
    def delete(table,key,from_=0,to=None):
        return {'op':'delete','table':table,'key':key,'from':from_,'to':to}
    def policy(key,effect,action,role='writer',table='records',columns='*',**kw):
        return send('secPolicy',actor='root',key=key,value={'effect':effect,'action':action,'role':role,'table':table,'columns':columns,**kw})
    send('secBootstrap',subject='root',tenant='A')
    send('secBootstrap',subject='other',tenant='B',expected='rejected: security already initialized')
    send('secIdentity',actor='root',subject='alice',value={'tenant':'A','roles':['writer'],'attrs':{'team':'x'}})
    send('secIdentity',actor='alice',subject='root',value=None,expected='rejected: authorization denied')
    policy('write','allow','write')
    policy('read','allow','read',where={'field':'team','attr':'team'})
    policy('history','allow','history')
    policy('deny','deny','read',columns=['secret'])
    a={'tenant':'A','team':'x','v':1,'secret':99}
    b={'tenant':'B','team':'x','v':2,'secret':88}
    rev=send('temporal',changes=[set_('records','a',a),set_('records','b',b)])
    p=json.dumps({'op':'scan','table':'records'})
    r=run('secure-snapshot','alice',rev,50,p)
    assert [x['values'] for x in r['rows']]==[{'tenant':'A','team':'x','v':1}]
    send('secWrite',actor='alice',changes=[set_('records','a',{**a,'v':3}),set_('records','b',{**a,'v':4})],expected='rejected: authorization denied')
    assert run('get','records','a',request,50)[0]['value']['v']==1
    rev=send('secWrite',actor='alice',ik='write-1234',changes=[set_('records','a',{**a,'v':3})])
    send('secWrite',actor='alice',ik='write-1234',changes=[set_('records','a',{**a,'v':3})])
    send('secWrite',actor='alice',ik='write-1234',changes=[set_('records','a',{**a,'v':4})],expected='rejected: idempotency key conflict')
    assert run('get','records','a',request,50)[0]['value']['v']==3
    send('secPolicy',actor='root',key='history',value=None)
    assert run('secure-snapshot','alice',rev,50,p)['rows']==[]
    send('secIdentity',actor='root',subject='alice',value=None)
    run('secure-snapshot','alice',rev,50,p,expected=1)
    send('secConstraint',actor='root',key='uniq',value={'kind':'unique','table':'parents','fields':['id']})
    send('secConstraint',actor='root',key='fk',value={'parent':'parents','child':'children','fields':['pid'],'references':['id'],'onDelete':'cascade'})
    send('secConstraint',actor='root',key='fk2',value={'parent':'children','child':'leaves','fields':['pid'],'references':['id'],'onDelete':'cascade'})
    good=send('temporal',changes=[set_('parents','p',{'tenant':'A','id':1}),set_('children','c',{'tenant':'A','id':2,'pid':1}),set_('leaves','l',{'tenant':'A','pid':2})])
    send('temporal',changes=[set_('parents','q',{'tenant':'A','id':1})],expected='rejected: temporal referential integrity')
    send('temporal',changes=[set_('children','d',{'tenant':'A','id':3,'pid':99})],expected='rejected: temporal referential integrity')
    rev=send('temporal',changes=[delete('parents','p',100,200)])
    assert run('get','leaves','l',rev,150)==[]
    assert run('get','leaves','l',good,150)[0]['value']['pid']==2
    assert run('get','leaves','l',rev,250)[0]['value']['pid']==2
    print('PASS: native temporal identity/policy, deny/ABAC/tenant masking, atomic secured writes, client idempotency, history revocation, unique/FK and recursive cascades')

    stocked=send('put',sku='A',label='Alpha',qty=10)
    send('put',sku='B',label='Beta',qty=5)
    moved=send('transfer',sku='A',to='B',qty=4)
    send('adjust',sku='A',qty=-20,expected='rejected: missing item or quantity out of range')
    send('transfer',sku='A',to='B',qty=99,expected='rejected: invalid transfer')
    send('adjust',sku='A',qty=2)
    send('delete',sku='B')
    assert run('get','inventory','A',stocked,1000+stocked)[0]['value']['quantity']==10
    assert run('get','inventory','A',moved,1000+moved)[0]['value']['quantity']==6
    assert run('get','inventory','A',request,1000+request)[0]['value']['quantity']==8
    assert run('get','inventory','B',request,1000+request)==[]
    assert run('sql-query',request,1000+request,'SELECT sku,quantity FROM inventory','[]')==[{'sku':'A','quantity':8}]
    print('PASS: native inventory put/delete/adjust/transfer, rejection receipts, temporal history and SQL snapshot')
