import json,subprocess,sys,tempfile
from contextlib import closing
from pathlib import Path
exe=str(Path(sys.argv[1]).resolve())
with tempfile.TemporaryDirectory() as d:
    db=str(Path(d)/'q.sqlite')
    def run(*a,expected=0,error=None):
        r=subprocess.run([exe,db,*map(str,a)],capture_output=True,text=True)
        assert r.returncode==expected,(a,r.stdout,r.stderr)
        if error is not None:
            assert error in r.stderr,(a,r.stderr)
        return json.loads(r.stdout) if r.stdout.strip() else None
    def apply(i,*changes):
        return run('apply',i,json.dumps({'op':'temporal','ts':1000+i,'changes':list(changes)}))['revision']
    def set_(table,key,value,from_=0,to=None):
        return {'op':'set','table':table,'key':key,'value':value,'from':from_,'to':to}
    def scan(table,alias=None):
        return {'op':'scan','table':table,**({'alias':alias} if alias else {})}
    def query(plan,rev=2,start=0,end=100):
        return run('query',rev,start,end,json.dumps(plan))['rows']
    def snap(plan,rev=2,at=50):
        return run('snapshot',rev,at,json.dumps(plan))['rows']
    def values(rows):return [r['values'] for r in rows]
    assert apply(1,set_('products','a',{'id':1,'price':10,'name':'A','v':None}),set_('products','b',{'id':2,'price':20,'name':'B','v':1}),set_('orders','a',{'pid':1,'qty':3}),set_('orders','b',{'pid':2,'qty':4}),set_('edges','a',{'a':1,'b':2}),set_('edges','b',{'a':2,'b':3}))==1
    assert apply(2,set_('products','a',{'id':1,'price':15,'name':'A','v':None},25,75))==2
    assert values(snap(scan('products'),1))==[{'id':1,'price':10,'name':'A','v':None},{'id':2,'price':20,'name':'B','v':1}]
    f={'op':'filter','input':scan('products'),'where':{'op':'and','args':[{'op':'ge','field':'price','value':15},{'op':'not','arg':{'op':'isNull','field':'v'}}]}}
    assert values(snap(f))==[{'id':2,'price':20,'name':'B','v':1}]
    j={'op':'join','left':scan('products','p'),'right':scan('orders','o'),'on':[{'left':'p.id','right':'o.pid'}]}
    rows=query(j);assert len(rows)==4 and any(r['validFrom']==25 and r['validTo']==75 and r['values']['p.price']==15 for r in rows)
    for op,n in [('leftJoin',4),('semiJoin',4),('antiJoin',0)]:
        assert len(query({**j,'op':op,'rightFields':['o.pid','o.qty']}))==n
    group={'op':'group','input':scan('products'),'by':[],'measures':[{'fn':'count','as':'n'},{'fn':'sum','field':'price','as':'total'},{'fn':'avg','field':'price','as':'avg'}]}
    assert sorted((r['validFrom'],r['validTo'],r['values']['total']) for r in query(group))==[(0,25,30),(25,75,35),(75,100,30)]
    assert values(snap(group))==[{'n':2,'total':35,'avg':17.5}]
    columnar={**group,'op':'columnarGroup'}
    assert snap(columnar)==snap(group)
    assert snap(columnar,rev=1)==snap(group,rev=1)
    assert snap(columnar,at=75)==snap(group,at=75)
    assert query(columnar)==query(group)
    assert query(columnar,rev=1)==query(group,rev=1)
    assert query(columnar,start=75,end='null')==query(group,start=75,end='null')
    all_measures=[
        {'fn':'count','field':'v','as':'present'},
        {'fn':'min','field':'v','as':'lowest'},
        {'fn':'max','field':'v','as':'highest'},
        {'fn':'sum','field':'v','as':'total'},
        {'fn':'avg','field':'v','as':'mean'},
    ]
    nullable={**columnar,'by':['id'],'measures':all_measures}
    assert values(snap(nullable))==[
        {'id':1,'present':0,'lowest':None,'highest':None,'total':None,'mean':None},
        {'id':2,'present':1,'lowest':1,'highest':1,'total':1,'mean':1},
    ]
    empty={**columnar,'input':scan('missing')}
    assert values(snap(empty))==[{'n':0,'total':None,'avg':None}]
    assert not snap({**empty,'by':['id']})
    assert not query(empty)
    for invalid in [
        {**nullable,'by':['id','id']},
        {**nullable,'measures':[{'fn':'sum','as':'x','field':'name'}]},
        {**nullable,'measures':[{'fn':'count','as':'id'}]},
    ]:
        run('snapshot',2,50,json.dumps(invalid),expected=1)
    encoded_columnar=json.dumps(columnar)
    assert run('view-refresh-snapshot','totals',1,50,encoded_columnar)=={'name':'totals','revision':1,'rowCount':1}
    old_view=run('view-read','totals',1)
    assert old_view['rows']==snap(columnar,rev=1) and old_view['from']==50 and old_view['to']==51
    run('view-read','totals',2,expected=1)
    run('view-refresh-snapshot','totals',2,60,encoded_columnar,expected=1)
    assert run('view-read','totals',1)==old_view
    assert run('view-refresh-snapshot','totals',2,50,encoded_columnar)['revision']==2
    assert run('view-read','totals',2)['rows']==snap(columnar)
    run('view-read','totals',1,expected=1)
    run('view-refresh-snapshot','totals',1,50,encoded_columnar,expected=1)
    run('view-drop','totals',1,expected=1)
    assert run('view-drop','totals',2)=={'name':'totals','dropped':True}
    run('view-read','totals',2,expected=1)
    assert run('view-refresh','series',2,0,'null',encoded_columnar)['rowCount']==3
    stored_intervals=run('view-read','series',2)
    assert stored_intervals['to'] is None and stored_intervals['rows']==query(columnar,start=0,end='null')
    print('PASS: standalone analytical materialized views, revision-aware refresh, rollback and persistence')
    assert values(snap({'op':'sort','input':scan('products'),'by':[{'field':'price','direction':'desc'}]}))[0]['id']==2
    assert len(query({'op':'traverse','input':scan('edges'),'fromField':'a','toField':'b','start':1}))==2
    assert len(query({'op':'joinGraph','inputs':[scan('products','p'),scan('orders','o')],'edges':j['on']}))==4
    for op,n in [('union',4),('intersect',4),('difference',0)]:
        assert len(query({'op':op,'left':scan('products'),'right':scan('products')}))==n
    plan={'op':'project','input':scan('products'),'fields':[{'field':'price','as':'amount'}]}
    assert values(snap(plan))==[{'amount':15},{'amount':20}]
    assert len(query({'op':'limit','count':1,'input':scan('products')}))==1
    assert len(query({**scan('products'),'attribute':{'field':'id','equals':1}}))==3
    run('snapshot',2,50,json.dumps({'op':'scan','table':'SecurityIdentity'}),expected=1)
    run('snapshot',2,50,json.dumps({'op':'filter','input':scan('products'),'where':{'op':'eq','field':'missing','value':1}}),expected=1)
    run('apply',3,json.dumps({'op':'temporal','ts':1003,'changes':[set_('products','c',{'id':3}),set_('products','c',{'id':4})]}),expected=1)
    assert run('latest')==2
    print('PASS: native C++ temporal algebra materialized scan/filter/project/sort/join/coverage/set/group/traverse/joinGraph, history, atomic batch validation')

    select=run('select',2,0,100,'SELECT id, SUM(price) AS total FROM products GROUP BY id ORDER BY id','[]')
    assert len(select['rows'])==4 and {r['values']['id'] for r in select['rows']}=={1,2}
    assert run('select-snapshot',2,50,'SELECT name FROM products WHERE price >= ? ORDER BY name LIMIT 1','[20]')['rows'][0]['values']=={'name':'B'}
    for sql,params in [('SELECT * FROM products; DELETE FROM products','[]'),('SELECT * FROM products WHERE price=1','[]'),('SELECT * FROM products WHERE price=?','[]'),('SELECT * FROM products','[1]'),('SELECT * FROM products LIMIT 10001','[]')]:
        run('compile-select',sql,params,expected=1)
    print('PASS: native parameterized SELECT compiler, temporal execution and unsupported syntax rejection')

    # Construct an isolated trusted test fixture using SQLite directly. No
    # per-row process overhead; all rows share the known committed revision.
    # This is deliberately not a public mutation path.
    import sqlite3
    with closing(sqlite3.connect(db)) as fixture, fixture:
        fixture.executemany("INSERT INTO temporal_versions(relation,entity_key,valid_from,valid_to,tx_from,tx_to,value_json) VALUES('big',?,0,NULL,2,NULL,?)",
            [(f'{i:05}',json.dumps({'id':i,'v':i,'bucket':i%3})) for i in range(12000)])
        ranks=[('a','X',20),('b','X',10),('c','X',20),('d','Y',3),('e','X',None)]
        fixture.executemany("INSERT INTO temporal_versions(relation,entity_key,valid_from,valid_to,tx_from,tx_to,value_json) VALUES('ranking',?,0,NULL,2,NULL,?)",
            [(k,json.dumps({'id':k,'region':region,'score':score})) for k,region,score in ranks])
    run('snapshot',2,50,json.dumps(scan('big')),expected=1)
    stream={'op':'limit','count':3,'input':{'op':'project','fields':['id'],'input':{'op':'filter','where':{'op':'ge','field':'v','value':11000},'input':scan('big')}}}
    assert values(snap(stream))==[{'id':11000},{'id':11001},{'id':11002}]
    limited_join={'op':'limit','count':1,'input':{'op':'join','left':scan('big','b'),'right':scan('products','p'),'on':[{'left':'b.id','right':'p.id'}]}}
    assert values(snap(limited_join))[0]['b.id']==1
    print('PASS: native streaming scan/filter/project/limit and hash-probe join over 12000 rows')
    big_group={**columnar,'input':scan('big'),'measures':[
        {'fn':'count','as':'n'},{'fn':'sum','field':'v','as':'total'},
    ]}
    assert values(snap(big_group))==[{'n':12000,'total':71994000}]
    big_filter={'op':'filter','where':{'op':'ge','field':'v','value':11000},'input':scan('big')}
    assert values(snap({**big_group,'input':big_filter}))==[{'n':1000,'total':11499500}]
    run('snapshot',2,50,json.dumps({**big_group,'by':['id']}),expected=1)
    run('query',2,0,100,json.dumps(big_group),expected=1)
    interval_buckets=values(query({**big_group,'by':['bucket']}))
    assert sorted((v['bucket'],v['n'],v['total']) for v in interval_buckets)==[
        (bucket,4000,sum(range(bucket,12000,3))) for bucket in range(3)
    ]
    print('PASS: columnar snapshot and interval grouping, history, aggregate parity, nulls and group budgets')

    window={'op':'window','input':scan('ranking'),'partitionBy':['region'],
            'orderBy':[{'field':'score','direction':'desc','nulls':'last'}],
            'measures':[{'fn':'row_number','as':'position'},{'fn':'rank','as':'r'},
                        {'fn':'dense_rank','as':'dense'},{'fn':'sum','field':'score','as':'running'},
                        {'fn':'count','field':'score','as':'scored'}]}
    assert [(v['id'],v['position'],v['r'],v['dense'],v['running'],v['scored']) for v in values(snap(window))]==[
        ('a',1,1,1,20,1),('b',3,3,2,50,3),('c',2,1,1,40,2),('d',1,1,1,3,1),('e',4,4,3,50,3),
    ]
    assert not snap(window,rev=1)
    run('query',2,0,100,json.dumps(window),expected=1)
    for invalid in [
        {**window,'partitionBy':['region','region']},
        {**window,'orderBy':[]},
        {**window,'measures':[{'fn':'rank','as':'id'}]},
        {**window,'measures':[{'fn':'rank','as':'r'},{'fn':'sum','field':'r','as':'running'}]},
    ]:
        run('snapshot',2,50,json.dumps(invalid),expected=1)
    framed_measures=[
        {'fn':'rank','as':'ranking'},{'fn':'count','as':'rowsInFrame'},
        {'fn':'count','field':'score','as':'scored'},
        *({'fn':fn,'field':'score','as':fn+'Score'} for fn in ('sum','avg','min','max')),
    ]
    frame_cases=[
        ('rows',-1,1,'1 PRECEDING AND 1 FOLLOWING'),
        ('rows',-4,-2,'4 PRECEDING AND 2 PRECEDING'),
        ('rows',1,'unboundedFollowing','1 FOLLOWING AND UNBOUNDED FOLLOWING'),
        ('rows','unboundedPreceding',0,'UNBOUNDED PRECEDING AND CURRENT ROW'),
        ('groups',-1,0,'1 PRECEDING AND CURRENT ROW'),
        ('groups',0,1,'CURRENT ROW AND 1 FOLLOWING'),
        ('groups',2,3,'2 FOLLOWING AND 3 FOLLOWING'),
        ('range',0,0,'CURRENT ROW AND CURRENT ROW'),
        ('range',-9.5,10.5,'9.5 PRECEDING AND 10.5 FOLLOWING'),
        ('range','unboundedPreceding',0,'UNBOUNDED PRECEDING AND CURRENT ROW'),
        ('range','unboundedPreceding','unboundedFollowing','UNBOUNDED PRECEDING AND UNBOUNDED FOLLOWING'),
    ]
    rows_fields=['id','ranking','rowsInFrame','scored','sumScore','avgScore','minScore','maxScore']
    with closing(sqlite3.connect(":memory:")) as oracle:
        oracle.execute("CREATE TEMP TABLE ranks (id TEXT, region TEXT, score REAL)")
        oracle.executemany("INSERT INTO ranks VALUES(?,?,?)",ranks)
        for direction,nulls in [('desc','last'),('asc','first')]:
            for unit,start,end,sql_bounds in frame_cases:
                frame={'unit':unit,'start':start,'end':end}
                order=[{'field':'score','direction':direction,'nulls':nulls}]
                sql_order=f'score {direction} NULLS {nulls}'
                if unit=='rows':
                    order.append({'field':'id'})
                    sql_order+=', id'
                actual=values(snap({**window,'orderBy':order,'frame':frame,'measures':framed_measures}))
                sql=f"""
                    SELECT id, rank() OVER w, count(*) OVER w, count(score) OVER w,
                           sum(score) OVER w, avg(score) OVER w, min(score) OVER w, max(score) OVER w
                    FROM ranks
                    WINDOW w AS (PARTITION BY region ORDER BY {sql_order}
                                 {unit} BETWEEN {sql_bounds})
                    ORDER BY id
                """
                assert [tuple(row[f] for f in rows_fields) for row in actual]==list(oracle.execute(sql)),frame
    assert snap({**window,'frame':{'unit':'range','start':0,'end':0},
                 'orderBy':[{'field':'score'},{'field':'id'}]})
    for invalid in [
        {'unit':'unknown','start':0,'end':0},
        {'unit':'rows','start':1,'end':-1},
        {'unit':'rows','start':-1.5,'end':0},
        {'unit':'groups','start':-10001,'end':0},
        {'unit':'rows','start':'unboundedFollowing','end':'unboundedFollowing'},
        {'unit':'range','start':0},
        {'unit':'rows','start':0,'end':0,'exclude':'ties'},
    ]:
        run('snapshot',2,50,json.dumps({**window,'frame':invalid}),expected=1)
    for ordering in [[{'field':'region'}],[{'field':'score'},{'field':'id'}]]:
        run('snapshot',2,50,json.dumps({**window,'orderBy':ordering,
            'frame':{'unit':'range','start':-1,'end':1}}),expected=1)
    print('PASS: snapshot windows, stable ranks and ROWS, GROUPS, RANGE parity with SQLite')

    ontology_revision=apply(4,
        set_('assertedTypes','car',{'entity':'car','type':'ElectricVehicle'},0,100),
        set_('subclasses','evVehicle',{'child':'ElectricVehicle','parent':'Vehicle'},10,70),
        set_('subclasses','vehicleAsset',{'child':'Vehicle','parent':'Asset'},20,80),
        set_('subclasses','evAsset',{'child':'ElectricVehicle','parent':'Asset'},60,90),
        set_('subclasses','cycle',{'child':'Asset','parent':'ElectricVehicle'}),
        set_('assertedRelations','charger',{'source':'charger','predicate':'smartCharges','target':'car'}),
        set_('subproperties','smartCharges',{'child':'smartCharges','parent':'charges'},20,40),
        set_('subproperties','charges',{'child':'charges','parent':'interactsWith'},30,50),
    )
    types={'op':'ontologyClosure','kind':'type','input':scan('assertedTypes'),'hierarchy':scan('subclasses')}
    assert sorted((r['values']['type'],r['validFrom'],r['validTo']) for r in query(types,rev=ontology_revision))==[
        ('Asset',20,90),('ElectricVehicle',0,100),('Vehicle',10,70),
    ]
    assert {v['type'] for v in values(snap(types,rev=ontology_revision,at=70))}=={'Asset','ElectricVehicle'}
    relationships={'op':'ontologyClosure','kind':'relationship','input':scan('assertedRelations'),'hierarchy':scan('subproperties')}
    relations=query(relationships,rev=ontology_revision)
    assert sorted((r['values']['predicate'],r['validFrom'],r['validTo']) for r in relations)==[
        ('charges',20,40),('interactsWith',30,40),('smartCharges',0,100),
    ]
    assert all(r['values']['source']=='charger' and r['values']['target']=='car' for r in relations)
    corrected=apply(5,set_('subclasses','evVehicle',{'child':'ElectricVehicle','parent':'Equipment'},35,45))
    assert {v['type'] for v in values(snap(types,rev=ontology_revision,at=40))}=={'Asset','ElectricVehicle','Vehicle'}
    assert {v['type'] for v in values(snap(types,rev=corrected,at=40))}=={'ElectricVehicle','Equipment'}
    assert not query(types,rev=2)
    run('snapshot',corrected,40,json.dumps({**types,'kind':'unknown'}),expected=1)
    run('snapshot',corrected,40,json.dumps({**types,'hierarchy':scan('products')}),expected=1)
    print('PASS: bitemporal ontology closure, subclass and subproperty inference, cycles and policy-compatible inputs')

    # The scratch path is opt-in and trusted local only. Do not silently use
    # plaintext scratch for authenticated queries.
    import os
    if not os.environ.get('RAFTDB_SKIP_NATIVE_SPILL_TEST'):
        def spill(plan):
            return run('spill-snapshot',2,50,json.dumps(plan))['rows']
        sort={'op':'limit','count':3,'input':{'op':'sort','by':[{'field':'v','direction':'desc'}],'input':scan('big')}}
        assert [v['id'] for v in values(spill(sort))]==[11999,11998,11997]
        j={'op':'join','left':scan('products','p'),'right':scan('big','b'),'on':[{'left':'p.id','right':'b.id'}]}
        assert sorted(v['b.id'] for v in values(spill(j)))==[1,2]
        g={'op':'group','input':scan('big'),'by':[],'measures':[{'fn':'count','as':'n'},{'fn':'sum','field':'v','as':'total'}]}
        assert values(spill(g))==[{'n':12000,'total':71994000}]
        g2={'op':'group','input':scan('products'),'by':['id'],'measures':[{'fn':'sum','field':'price','as':'s'}]}
        assert values(spill(g2))==values(snap(g2))
        assert sorted(run('spill-query',2,0,100,json.dumps(group))['rows'],key=lambda x:x['validFrom'])==sorted(query(group),key=lambda x:x['validFrom'])
        print('PASS: native opt-in bounded SQLite scratch sort, indexed interval join and group')

        # 12,000 facts in one group, but only one active per segment.
        with closing(sqlite3.connect(db)) as fixture, fixture:
            fixture.executemany("INSERT INTO temporal_versions(relation,entity_key,valid_from,valid_to,tx_from,tx_to,value_json) VALUES('events',?,?,?,2,NULL,?)",
              [(str(i),i,i+1,'{"v":1}') for i in range(12000)])
        eventplan={'op':'group','input':scan('events'),'by':[],'measures':[{'fn':'sum','field':'v','as':'sum'}]}
        assert run('spill-query',2,0,12000,json.dumps(eventplan))['rows']==[{'values':{'sum':1},'validFrom':0,'validTo':12000}]
        graph={'op':'joinGraph','inputs':[scan('big','b'),scan('products','p'),scan('orders','o')],'edges':[{'left':'b.id','right':'p.id'},{'left':'p.id','right':'o.pid'}]}
        assert sorted(v['b.id'] for v in values(spill(graph)))==[1,2]
        print('PASS: native external event sweep beyond 10000 rows per group and spill-aware C++ DP join graph')

    def typed(kind,value):
        return {'$raftdb.scalar/v1':{'type':kind,'value':value}}

    malformed={'$raftdb.scalar/v1':{'type':'date','value':'1900-02-29'}}
    legacy=apply(31,set_('payloads','legacy',{'metadata':malformed}))
    assert run('get','payloads','legacy',legacy,50)[0]['value']=={'metadata':malformed}
    amount=typed('decimal','0.10')
    earlier=typed('instant','2024-02-29T23:59:59.123456788Z')
    later=typed('instant','2024-02-29T23:59:59.123456789Z')
    first={
        'name':'early','id':typed('bigint','9007199254740992'),'amount':amount,
        'data':typed('bytes','/w=='),'calendar':typed('date','2024-02-29'),
        'start':typed('time','01:02:03.123456789'),'moment':earlier,
        'zone':typed('zone','Europe/Amsterdam'),'optional':None,
    }
    second={
        **{k:v for k,v in first.items() if k!='optional'},
        'name':'late','id':typed('bigint','9007199254740993'),
        'amount':typed('decimal','0.1'),'moment':later,'data':typed('bytes','//8='),
    }
    def write_typed(request,*changes,expected=0):
        return run('apply',request,json.dumps({'op':'temporal','ts':1000+request,
            'valueFormat':'raftdb-scalar/v1','changes':list(changes)}),expected=expected)

    typed_rev=write_typed(32,set_('typedValues','b',first),set_('typedValues','a',second),
                          set_('typedLookup','a',{'amount':typed('decimal','0.100')}))['revision']
    assert run('get','typedValues','b',typed_rev,50)[0]['value']==first
    assert run('get','typedValues','a',typed_rev,50)[0]['value']==second
    assert run('get','typedValues','b',legacy,50)==[]
    select=run('select-snapshot',typed_rev,50,'SELECT id, amount FROM typedValues WHERE id >= ? ORDER BY id',
               json.dumps([first['id']]))
    assert values(select['rows'])==[{k:row[k] for k in ('id','amount')} for row in (first,second)]
    assert values(run('select-snapshot',typed_rev,50,'SELECT name FROM typedValues WHERE id = ?',
                      json.dumps([second['id']]))['rows'])==[{'name':'late'}]
    assert not run('select-snapshot',typed_rev,50,'SELECT id FROM typedValues WHERE id = ?',
                   json.dumps([9007199254740992]))['rows']
    for field in ('moment','data'):
        assert [x['name'] for x in values(snap({'op':'sort','input':scan('typedValues'),
            'by':[{'field':field}]},rev=typed_rev))]==['early','late']
    assert len(snap({**scan('typedValues'),'attribute':{'field':'amount','equals':typed('decimal','0.1000')}},
                    rev=typed_rev))==2
    calendar_rev=write_typed(33,
        set_('typedCalendar','early',{'name':'early','calendar':typed('date','2024-02-28'),
                                      'start':typed('time','01:02:03.09')}),
        set_('typedCalendar','middle',{'name':'middle','calendar':typed('date','2024-02-29'),
                                       'start':typed('time','01:02:03.1')}),
        set_('typedCalendar','late',{'name':'late','calendar':typed('date','2024-03-01'),
                                     'start':typed('time','01:02:03.11')}))['revision']
    for field in ('calendar','start'):
        assert [row['name'] for row in values(snap({'op':'sort','input':scan('typedCalendar'),
            'by':[{'field':field}]},rev=calendar_rev))]==['early','middle','late']
    assert [row['name'] for row in values(snap({**scan('typedCalendar'),
        'attribute':{'field':'calendar','equals':typed('date','2024-02-29')}},rev=calendar_rev))]==['middle']
    assert [row['name'] for row in values(snap({**scan('typedCalendar'),
        'attribute':{'field':'start','equals':typed('time','01:02:03.100')}},rev=calendar_rev))]==['middle']
    assert not snap({**scan('typedCalendar'),
        'attribute':{'field':'calendar','equals':typed('time','01:02:03')}},rev=calendar_rev)
    for op in ('group','columnarGroup'):
        typed_group={'op':op,'input':scan('typedValues'),'by':['amount'],'measures':[{'fn':'count','as':'n'}]}
        assert values(snap(typed_group,rev=typed_rev))==[{'amount':second['amount'],'n':2}]
    typed_join={'op':'join','left':scan('typedValues','src'),'right':scan('typedLookup','lookup'),
                'on':[{'left':'src.amount','right':'lookup.amount'}]}
    assert len(snap(typed_join,rev=typed_rev))==2
    assert len(snap({'op':'limit','count':3,'input':typed_join},rev=typed_rev))==2

    for i,bad in enumerate([
        malformed, typed('decimal','1e-1'), typed('decimal','0.'+'1'*65),
        typed('bigint','1'+'0'*128), typed('bytes','/x=='), typed('time','24:00:00'),
        typed('instant','2024-02-29T00:00:00.1234567890Z'), typed('zone','../Europe/Amsterdam'),
    ],start=40):
        write_typed(i,set_('typedValues','invalid',{'value':bad}),expected=1)
    assert run('latest')==calendar_rev
    print('PASS: lossless typed scalar histories, SELECT, temporal comparisons and bounds')

    def compute(alias,op,left,right):
        return {'as':alias,'compute':{'op':op,'left':left,'right':right}}

    calculation={'op':'project','input':scan('typedValues'),'fields':[
        'name',
        compute('next','add',{'field':'id'},{'value':typed('bigint','1')}),
        compute('balance','subtract',{'field':'amount'},{'value':typed('decimal','0.29')}),
        compute('product','multiply',{'field':'amount'},{'value':typed('decimal','-12.40')}),
        compute('empty','add',{'field':'id'},{'value':None}),
    ]}
    assert values(snap(calculation,rev=typed_rev))==[
        {'name':'late','next':typed('bigint','9007199254740994'),
         'balance':typed('decimal','-0.19'),'product':typed('decimal','-1.240'),'empty':None},
        {'name':'early','next':typed('bigint','9007199254740993'),
         'balance':typed('decimal','-0.19'),'product':typed('decimal','-1.2400'),'empty':None},
    ]
    assert values(snap({'op':'limit','count':1,'input':calculation},rev=typed_rev))[0]['name']=='late'
    for kind,op,left,right,expected in [
        ('bigint','add','-123456789012345678901234567890','123456789012345678901234567891','1'),
        ('bigint','multiply','12345678901234567890','12345678901234567890','152415787532388367501905199875019052100'),
        ('bigint','subtract','-9999999999999999999','-9999999999999999999','0'),
        ('decimal','add','-0.10','0.10000','0.00000'),
        ('decimal','subtract','-0.10','-1.00001','0.90001'),
    ]:
        p={'op':'project','input':scan('typedLookup'),'fields':[
            compute('value',op,{'value':typed(kind,left)},{'value':typed(kind,right)})]}
        assert values(snap(p,rev=typed_rev))==[{'value':typed(kind,expected)}]
    for left,right,op in [
        (typed('decimal','1.0'),typed('bigint','1'),'add'),
        (typed('bigint','9'*128),typed('bigint','1'),'add'),
        (typed('decimal','0.'+'1'*64),typed('decimal','0.1'),'multiply'),
        (typed('decimal','1.0'),typed('decimal','3.0'),'divide'),
    ]:
        p={'op':'project','input':scan('typedLookup'),'fields':[
            compute('value',op,{'value':left},{'value':right})]}
        run('snapshot',typed_rev,50,json.dumps(p),expected=1)
    print('PASS: bounded exact arithmetic through public temporal projection')

    # EU's 2024 transitions in the published 2024a IANA data, fixed as
    # query inputs so native and portable guests use the same test rules.
    amsterdam={'zone':'Europe/Amsterdam','version':'2024a',
               'fromUtc':'2024-01-01T00:00:00Z','toUtc':'2025-01-01T00:00:00Z',
               'initialOffsetSeconds':3600,'transitions':[
                   {'at':'2024-03-31T01:00:00Z','offsetSeconds':7200},
                   {'at':'2024-10-27T01:00:00Z','offsetSeconds':3600},
               ]}
    zone=typed('zone','Europe/Amsterdam')
    local_time=typed('time','02:30:00.123456789')
    def schedule(date,time=local_time,region=zone):
        return {'date':typed('date',date),'time':time,'zone':region}
    schedule_rev=write_typed(60,
        set_('schedules','fold',schedule('2024-10-27')),
        set_('schedules','gap',schedule('2024-03-31')),
        set_('schedules','normal',schedule('2024-02-29',typed('time','00:01:00.0020'))),
        set_('schedules','outside',schedule('2024-01-01')),
        set_('schedules','unknown',schedule('2024-10-27',region=typed('zone','America/New_York'))))['revision']
    def resolve_plan(entity,fold=None,rules=amsterdam):
        conversion={'op':'resolveZone','date':{'field':'date'},'time':{'field':'time'},'zone':{'field':'zone'}}
        if rules is not None:
            conversion['rules']=rules
        if fold is not None:
            conversion['fold']=fold
        return {'op':'project','input':{**scan('schedules'),'key':entity},'fields':[
            {'as':'occurrence','compute':conversion}]}
    def resolve_schedule(entity,fold=None):
        return values(snap(resolve_plan(entity,fold),rev=schedule_rev))[0]['occurrence']
    for fold,offset,utc in [
        ('earlier',7200,'2024-10-27T00:30:00.123456789Z'),
        ('later',3600,'2024-10-27T01:30:00.123456789Z'),
    ]:
        assert resolve_schedule('fold',fold)=={**schedule('2024-10-27'),
            'instant':typed('instant',utc),'zoneRulesVersion':'2024a','offsetSeconds':offset}
    assert resolve_schedule('normal')=={**schedule('2024-02-29',typed('time','00:01:00.0020')),
        'instant':typed('instant','2024-02-28T23:01:00.0020Z'),'zoneRulesVersion':'2024a','offsetSeconds':3600}
    for p,error in [
        (resolve_plan('fold'),'Ambiguous local time'),
        (resolve_plan('gap','earlier'),'Local time does not exist'),
        (resolve_plan('outside'),'outside complete pinned'),
        (resolve_plan('unknown'),'No pinned rules for the named time zone'),
        (resolve_plan('fold',rules=None),'Named time zone requires pinned rules'),
        (resolve_plan('fold',rules={**amsterdam,'transitions':list(reversed(amsterdam['transitions']))}),
         'transitions must be in increasing UTC order'),
    ]:
        run('snapshot',schedule_rev,50,json.dumps(p),expected=1,error=error)
    print('PASS: pinned named time-zone rules, fold, gap and fractional UTC resolution')

