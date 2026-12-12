# Authenticated native HTTPS client integration, real Raft processes.
import base64,http.client,json,os,select,signal,socket,sqlite3,ssl,subprocess,sys,tempfile,time
from pathlib import Path
exe=str(Path(sys.argv[1]).resolve())
def b64(b):return base64.urlsafe_b64encode(b).rstrip(b'=').decode()
def port_range():
    for _ in range(100):
        ss=[socket.socket() for i in range(6)]
        try:
            for s in ss:s.setsockopt(socket.SOL_SOCKET,socket.SO_REUSEADDR,1)
            ss[0].bind(('127.0.0.1',0));p=ss[0].getsockname()[1]
            if p>65529:
                for s in ss:s.close()
                continue
            for i in range(1,6):ss[i].bind(('127.0.0.1',p+i))
            return p,ss
        except OSError:
            for s in ss:s.close()
    raise RuntimeError('No ports')
def reserve_port(port):
    end=time.monotonic()+5
    while time.monotonic()<end:
        s=socket.socket()
        s.setsockopt(socket.SOL_SOCKET,socket.SO_REUSEADDR,1)
        try:
            s.bind(('127.0.0.1',port));return s
        except OSError:
            s.close();time.sleep(.05)
    raise RuntimeError(f'Cannot reserve localhost port {port}')
with tempfile.TemporaryDirectory() as d:
    p=Path(d);port,reservations=port_range();nodes={}
    def openssl(*args):subprocess.run(['openssl',*map(str,args)],check=True,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    openssl('req','-x509','-newkey','rsa:2048','-nodes','-days','2','-subj','/CN=Test CA','-addext','basicConstraints=critical,CA:TRUE','-addext','keyUsage=critical,keyCertSign,cRLSign','-keyout',p/'ca.key','-out',p/'ca.pem')
    graphql_test = '--ontology-graphql' in sys.argv[2:]
    workflow_draft_validation = '--workflow-draft-validation' in sys.argv[2:]
    workflow_decision_evidence = '--workflow-decision-evidence-acceptance' in sys.argv[2:]
    workflow_token_binding_acceptance = '--workflow-token-binding-acceptance' in sys.argv[2:]
    workflow_candidate_dmn = '--workflow-candidate-dmn-preview' in sys.argv[2:]
    workflow_external_checkpoint_acceptance = '--workflow-external-checkpoint-acceptance' in sys.argv[2:]
    workflow_impact_focus = os.environ.get('WORKFLOW_IMPACT_FOCUS', '').lower() in ('1', 'true')
    workflow_operation_impact_mcp = os.environ.get('RAFTDB_TEST_WORKFLOW_OPERATION_IMPACT_MCP', '').lower() in ('1', 'true')
    if workflow_impact_focus:
        assert workflow_operation_impact_mcp, 'workflow-impact CI focus must run the MCP operation-impact HTTPS acceptance'
    workflow_editor_test = ('--workflow-publication' in sys.argv[2:] or workflow_draft_validation or
                            workflow_candidate_dmn or '--workflow-feel-decimal-acceptance' in sys.argv[2:] or
                            '--ontology-catalog' in sys.argv[2:])
    memory_mcp = '--ontology-memory' in sys.argv[2:] and '--mcp' in sys.argv[2:]
    impact_mcp = '--ontology-impact' in sys.argv[2:] and '--mcp' in sys.argv[2:]
    workflow_mcp = '--workflow-mcp' in sys.argv[2:]
    workflow_publication_mcp = '--workflow-publication' in sys.argv[2:] and '--mcp' in sys.argv[2:]
    workflow_action_acceptance = '--workflow-action-acceptance' in sys.argv[2:]
    workflow_feel_decimal_acceptance = '--workflow-feel-decimal-acceptance' in sys.argv[2:]
    vault_fixture = '--vault-fixture' in sys.argv[2:]
    for i in range(3):
        openssl('req','-newkey','rsa:2048','-nodes','-subj',f'/CN=node{i}','-keyout',p/f'node{i}.key','-out',p/f'node{i}.csr')
        extra = []
        if vault_fixture or graphql_test or memory_mcp or impact_mcp or workflow_mcp or workflow_editor_test or workflow_external_checkpoint_acceptance or workflow_operation_impact_mcp:
            extensions = p/'gateway.cnf'
            extensions.write_text('subjectAltName=IP:127.0.0.1\n')
            extra = ['-extfile', extensions]
        openssl('x509','-req','-in',p/f'node{i}.csr','-CA',p/'ca.pem','-CAkey',p/'ca.key','-CAcreateserial','-days','2','-out',p/f'node{i}.pem',*extra)
    openssl('genpkey','-algorithm','RSA','-pkeyopt','rsa_keygen_bits:2048','-out',p/'jwt.key')
    openssl('pkey','-in',p/'jwt.key','-pubout','-out',p/'jwt.pem')
    def token(sub='alice',**kw):
        h=b64(json.dumps({'alg':'RS256','kid':'test','typ':'JWT'}).encode())
        payload=b64(json.dumps({'sub':sub,'iss':'test-issuer','aud':'raftdb','exp':int(time.time())+600,**kw}).encode())
        raw=h+'.'+payload
        sig=subprocess.run(['openssl','dgst','-sha256','-sign',str(p/'jwt.key')],input=raw.encode(),capture_output=True,check=True).stdout
        return raw+'.'+b64(sig)
    def read(q):
        assert select.select([q.stdout],[],[],8)[0],'Node timeout'
        line=q.stdout.readline();assert line,(q.poll(),q.stderr.read() if q.poll() is not None else '')
        return json.loads(line)
    def start(i):
        needed=(i,3+i)
        assert all(reservations[n] is not None for n in needed)
        for n in needed:
            reservations[n].close();reservations[n]=None
        a=[exe,str(p/f'node{i}.sqlite'),str(i),'3',str(port),'--tls',str(p/'ca.pem'),str(p/f'node{i}.pem'),str(p/f'node{i}.key'),str(p),'--api',str(port+3+i),str(p/f'node{i}.pem'),str(p/f'node{i}.key'),str(p/'jwt.pem'),'test-issuer','raftdb','test']
        try:
            q=subprocess.Popen(a,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,
                               text=True,bufsize=1,start_new_session=True)
        except OSError:
            for n in needed:reservations[n]=reserve_port(port+n)
            raise
        nodes[i]=q
        assert read(q)=={'ready':i}
    def call(i,line):
        q=nodes[i];q.stdin.write(line+'\n');q.stdin.flush();return read(q)
    def stop(i, graceful=False):
        q=nodes.pop(i)
        if graceful:
            # Close the operator pipe so the sidecar's Child destructor stops
            # and reaps a Wasmer guest before its SQLite file is reopened.
            try:
                q.stdin.close()
            except (BrokenPipeError, OSError):
                pass
            try:
                q.wait(timeout=10)
            except subprocess.TimeoutExpired:
                try:
                    os.killpg(q.pid,signal.SIGKILL)
                except ProcessLookupError:
                    pass
                q.wait(timeout=5)
        else:
            # Crash tests deliberately kill both the sidecar and guest.
            try:
                os.killpg(q.pid,signal.SIGKILL)
            except ProcessLookupError:
                pass
            q.wait(timeout=5)
            q.stdin.close()
        q.stdout.close();q.stderr.close()
        for n in (i,3+i):reservations[n]=reserve_port(port+n)
    def until(f,seconds=12):
        end=time.monotonic()+seconds
        while time.monotonic()<end:
            r=f()
            if r is not None:return r
            time.sleep(.05)
        raise AssertionError('condition timeout')
    def leader():
        a=[i for i in nodes if call(i,'status')['role']==2]
        return a[0] if len(a)==1 else None
    ctx=ssl.create_default_context(cafile=str(p/'ca.pem'));ctx.check_hostname=False
    def api(i,body,tok):
        c=http.client.HTTPSConnection('127.0.0.1',port+3+i,context=ctx,timeout=8)
        try:
            c.request('POST','/v1/execute',json.dumps(body),{'Authorization':'Bearer '+tok,'Content-Type':'application/json'})
            r=c.getresponse();return r.status,json.loads(r.read())
        finally:c.close()
    try:
        for i in range(3):start(i)
        l=until(leader);seq=0
        def submit(op,**kw):
            global seq,l
            seq+=1
            request='submit '+str(seq)+' '+json.dumps({'op':op,'ts':1000+seq,**kw},separators=(',',':'))
            last=None
            for _ in range(10):
                l=until(leader)
                last=call(l,request)
                if last=={'accepted':seq}:break
                if last!={'error':'Not leader'}:assert last=={'accepted':seq},last
                time.sleep(.05)
            else:
                raise AssertionError(f'leader changed during write sequence {seq}: {last!r}')
            accepted_leader=l
            receipt=until(lambda:call(accepted_leader,f'receipt {seq}'));assert receipt['outcome']=='applied',receipt
            return receipt['revision']
        submit('secBootstrap',subject='root',tenant='A')
        submit('secIdentity',actor='root',subject='alice',value={'tenant':'A','roles':['writer']})
        for action in ['read','write']:
            submit('secPolicy',actor='root',key=action,value={'effect':'allow','action':action,'role':'writer','table':'records','columns':'*'})
        submit('secPolicy',actor='root',key='deny-secret',value={'effect':'deny','action':'read','role':'writer','table':'records','columns':['secret']})
        if workflow_external_checkpoint_acceptance:
            submit('secIdentity',actor='root',subject='bob',value={'tenant':'B','roles':['writer']})
            from workflow.secured_tests import exercise_cases
            verify_workflow=exercise_cases(api,submit,token,l,mcp=True,ca=p/'ca.pem',first_gateway_port=port+3)
            verify_workflow(until(leader))
            sys.exit(0)
        if ('--workflow-publication' in sys.argv[2:] or workflow_draft_validation or
                workflow_decision_evidence or workflow_candidate_dmn or workflow_feel_decimal_acceptance):
            from workflow.publication_tests import verify_publication
            def verify_editor_gateway(alice, ontology_scope, workflow_scope, definition, denied, draft_id=None):
                from workflow.editor.https_tests import verify_gateway
                verify_gateway(port+3+until(leader),p/'ca.pem',alice,ontology_scope,workflow_scope,
                               definition,denied,draft_id)
            verify_publication(api,submit,token,leader,until,call,start,stop,verify_editor_gateway,
                              decision_mcp=(p/'ca.pem', port+3) if workflow_publication_mcp or
                              ((workflow_candidate_dmn or workflow_feel_decimal_acceptance) and '--mcp' in sys.argv[2:]) else None,
                              focus_actions=workflow_action_acceptance,
                              focus_feel_decimal=workflow_feel_decimal_acceptance,
                              draft_validation_only=workflow_draft_validation,
                              focus_decision_evidence=workflow_decision_evidence,
                              focus_candidate_dmn=workflow_candidate_dmn)
            sys.exit(0)
        if workflow_token_binding_acceptance:
            from workflow.token_journal_tests import verify_token_binding_outputs
            executor = sys.argv[sys.argv.index('--workflow-token-binding-acceptance')+1]
            verify_token_binding_outputs(executor,api,submit,token,leader,until)
            sys.exit(0)
        if '--bpmn-token-journal' in sys.argv[2:]:
            from workflow.token_journal_tests import verify_token_journal
            executor = sys.argv[sys.argv.index('--bpmn-token-journal')+1]
            verify_token_journal(executor,api,submit,token,leader,until,call,start,stop,
                                 mcp={'ca':p/'ca.pem','gateway_port':port+3} if workflow_operation_impact_mcp else None)
            # This scenario changes the test cluster's workflow permissions
            # and exercises failover. Keep the generic client suite isolated.
            sys.exit(0)
        if vault_fixture:
            from vault_replication_tests import verify_vault
            fixture=str(Path(sys.argv[sys.argv.index('--vault-fixture')+1]).resolve())
            verify_vault(api,token,leader,until,call,start,stop,p,fixture,port+3)
            sys.exit(0)
        if '--ontology-catalog' in sys.argv[2:]:
            from ontology_catalog_tests import verify_catalog
            def temporal_record(relation, key, revision):
                db=p/f'node{until(leader)}.sqlite'
                with sqlite3.connect(db.as_uri()+'?mode=ro', uri=True) as conn:
                    rows=conn.execute(
                        'SELECT value_json FROM temporal_versions WHERE relation=? AND entity_key=? '
                        'AND tx_from<=? AND (tx_to IS NULL OR tx_to>?)',
                        (relation,key,revision,revision),
                    ).fetchall()
                assert len(rows)==1,(relation,key,revision,rows)
                return json.loads(rows[0][0])
            verify_catalog(api,token,leader,until,call,start,stop,temporal_record)
            # verify_catalog intentionally leaves model-reader revoked; use a
            # separate least-privilege reader for the editor adapter check.
            l=until(leader)
            submit('secIdentity',actor='root',subject='editor-reader',value={'tenant':'A','roles':['ontology-reader']})
            from workflow.editor.https_tests import verify_gateway
            verify_gateway(port+3+until(leader),p/'ca.pem',token('editor-reader'),
                           {'tenant':'A','catalog':'purchasing','version':'v1'},None,None,token('tenant-b-author'))
            sys.exit(0)
        if '--ontology-memory' in sys.argv[2:]:
            from ontology_memory_tests import verify_memory
            verify_memory(api, token, leader, until, call, start, stop, p/'ca.pem', port+3, mcp=memory_mcp)
            sys.exit(0)
        if '--ontology-schema' in sys.argv[2:]:
            from ontology_schema_tests import verify_schema
            verify_schema(api,token,leader,until,call,start,stop)
            sys.exit(0)
        if '--ontology-interchange' in sys.argv[2:]:
            from ontology_interchange_tests import verify_interchange
            verify_interchange(api,token,leader,until,call,start,stop)
            sys.exit(0)
        if '--ontology-dependencies' in sys.argv[2:]:
            from ontology_dependency_tests import verify_dependencies
            verify_dependencies(api,token,leader,until,call,start,stop)
            sys.exit(0)
        if graphql_test:
            from interfaces.graphql.raft_tests import verify_graphql
            verify_graphql(api, token, leader, until, p/'ca.pem', port+3, test_mcp='--mcp' in sys.argv[2:])
            sys.exit(0)
        if '--ontology-impact' in sys.argv[2:]:
            from ontology_impact_tests import verify_impact
            verify_impact(api,token,leader,until,call,start,stop,mcp=impact_mcp,
                          ca=p/'ca.pem',first_gateway_port=port+3)
            sys.exit(0)
        if '--profile-analytics' in sys.argv[2:]:
            from analytics_profile import profile, workload
            fixture=workload()
            for action in ('read','history'):
                submit('secPolicy',actor='root',key='analytics-'+action,
                       value={'effect':'allow','action':action,'role':'writer','table':'analyticsSamples','columns':'*'})
            size=fixture['batchSize']
            for start in range(0,len(fixture['changes']),size):
                revision=submit('temporal',changes=fixture['changes'][start:start+size])
            auth=token()
            def distributed_profile():
                current=l
                quorum_retries=0
                def query(coordinates,plan):
                    body={'op':'query','revision':revision,**coordinates,'plan':plan}
                    def attempt():
                        nonlocal current,quorum_retries
                        if current is None:current=leader()
                        if current is None:return None
                        code,result=api(current,body,auth)
                        if code==200:return result
                        if code!=503 or not isinstance(result,dict) or result.get('error') not in (
                                'Leader/quorum unavailable','Quorum unavailable; retry with same idempotency key'):
                            raise RuntimeError((code,result))
                        quorum_retries+=1
                        current=None
                        return None
                    # Measure the complete successful read, including any
                    # quorum retry, against the same pinned revision.
                    return until(attempt)
                report=profile(fixture,query,'three-native-raft-processes-https')
                report['quorumRetries']=quorum_retries
                return report
            print(json.dumps(distributed_profile(),indent=2))
            sys.exit(0)
        def change(k,tenant,v):return {'op':'set','table':'records','key':k,'from':0,'value':{'tenant':tenant,'v':v,'secret':99}}
        rev=submit('temporal',changes=[change('a','A',1),change('b','B',2)])
        tok=token();q={'op':'query','plan':{'op':'scan','table':'records'}}
        code,r=api(l,q,tok);assert code==200 and [x['values'] for x in r['rows']]==[{'tenant':'A','v':1}],(code,r)
        analytics={'op':'columnarGroup','input':q['plan'],'by':[],
                   'measures':[{'fn':'count','as':'n'},{'fn':'sum','field':'v','as':'total'}]}
        code,r=api(l,{**q,'plan':analytics},tok)
        assert code==200 and [x['values'] for x in r['rows']]==[{'n':1,'total':1}],(code,r)
        hidden={**analytics,'measures':[{'fn':'count','field':'secret','as':'n'}]}
        assert api(l,{**q,'plan':hidden},tok)[0]==400
        window={'op':'window','input':q['plan'],'partitionBy':[],'orderBy':[{'field':'v'}],
                'measures':[{'fn':'row_number','as':'n'},{'fn':'sum','field':'v','as':'total'}]}
        code,r=api(l,{**q,'plan':window},tok)
        assert code==200 and [x['values'] for x in r['rows']]==[{'tenant':'A','v':1,'n':1,'total':1}],(code,r)
        assert api(l,{**q,'plan':{**window,'orderBy':[{'field':'secret'}]}},tok)[0]==400
        framed={**window,'frame':{'unit':'rows','start':1,'end':'unboundedFollowing'}}
        code,r=api(l,{**q,'plan':framed},tok)
        assert code==200 and len(r['rows'])==1 and r['rows'][0]['values']['total'] is None,(code,r)
        hidden_frame={**framed,'measures':[{'fn':'sum','field':'secret','as':'hidden'}]}
        assert api(l,{**q,'plan':hidden_frame},tok)[0]==400
        compiled={'op':'query','select':'SELECT v FROM records WHERE v >= ?','params':[1]}
        code,r=api(l,compiled,tok)
        assert code==200 and [x['values'] for x in r['rows']]==[{'v':1}],(code,r)
        assert api(l,{'op':'query','select':'SELECT secret FROM records','params':[]},tok)[0]==400
        assert api(l,{'op':'query','select':'SELECT v FROM records; DELETE FROM records','params':[]},tok)[0]==400
        assert api(l,{**compiled,'plan':q['plan']},tok)[0]==400
        assert api(l,q,token(exp=1))[0]==401
        assert api(l,q,token(aud='wrong'))[0]==401
        assert api(l,q,tok[:-2]+'aa')[0]==401
        assert api(l,{**q,'actor':'root'},tok)[0]==400
        assert api(l,{'op':'secBootstrap','subject':'evil','tenant':'B'},tok)[0]==400
        assert api(l,{**q,'revision':rev,'at':50},tok)[1]['rows']==[]
        submit('secPolicy',actor='root',key='history',value={'effect':'allow','action':'history','role':'writer','table':'records','columns':'*'})
        code,r=api(l,{**q,'plan':analytics,'revision':rev,'from':0,'to':100},tok)
        assert code==200 and r['rows']==[{'values':{'n':1,'total':1},'validFrom':0,'validTo':100}],(code,r)
        submit('secIdentity',actor='root',subject='bob',value={'tenant':'B','roles':['writer']})
        submit('secIdentity',actor='root',subject='carol',value={'tenant':'A','roles':['writer']})
        for action in ['read','history','write']:
            submit('secPolicy',actor='root',key='view-'+action,value={
                'effect':'allow','action':action,'role':'writer','table':'MaterializedView','columns':'*'})
        view_change={'op':'set','table':'MaterializedView','key':'sales','from':0,
                     'value':{'tenant':'A','select':'SELECT COUNT(*) AS n, SUM(v) AS total FROM records'}}
        code,published=api(l,{'op':'secWrite','ik':'views-0001','changes':[view_change]},tok)
        assert code==200,(code,published)
        view={'op':'query','view':'sales','revision':published['revision'],'at':50}
        expected=[{'values':{'n':1,'total':1},'validFrom':50,'validTo':51}]
        assert api(l,{'op':'query','view':'sales','at':50},tok)[0]==400
        assert api(l,{**view,'plan':q['plan']},tok)[0]==400
        assert api(l,{**view,'op':'export'},tok)[0]==400
        for cache_hit in [False,True]:
            code,r=api(l,view,tok)
            assert code==200 and r['view']=='sales' and r['rows']==expected and r['cacheHit']==cache_hit,(code,r)
        view_interval={'op':'query','view':'sales','revision':published['revision'],'from':0,'to':100}
        for cache_hit in [False,True]:
            code,r=api(l,view_interval,tok)
            assert code==200 and r['cacheHit']==cache_hit and r['rows']==[
                {'values':{'n':1,'total':1},'validFrom':0,'validTo':100}],(code,r)
        code,r=api(l,view,token('carol'))
        assert code==200 and r['rows']==expected and not r['cacheHit'],(code,r)
        assert api(l,view,token('bob'))[0]==400
        for table,field in [('records','v'),('MaterializedView','select')]:
            submit('secPolicy',actor='root',key='view-deny',value={
                'effect':'deny','action':'read','role':'writer','table':table,'columns':[field]})
            assert api(l,view,tok)[0]==400
            submit('secPolicy',actor='root',key='view-deny',value=None)
        assert api(l,view,tok)[1]['rows']==expected
        submit('secIdentity',actor='root',subject='carol',value=None)
        assert api(l,view,token('carol'))[0]==403
        updated={**view_change,'from':25,'to':75,'value':{'tenant':'A','select':'SELECT COUNT(*) AS n FROM records'}}
        code,new_definition=api(l,{'op':'secWrite','ik':'views-0002','changes':[updated]},tok)
        assert code==200,(code,new_definition)
        code,r=api(l,{**view,'revision':new_definition['revision']},tok)
        assert code==200 and r['rows']==[{'values':{'n':1},'validFrom':50,'validTo':51}],(code,r)
        assert api(l,{**view_interval,'revision':new_definition['revision']},tok)[0]==400
        code,r=api(l,{**view_interval,'revision':new_definition['revision'],'from':25,'to':75},tok)
        assert code==200 and r['rows']==[{'values':{'n':1},'validFrom':25,'validTo':75}],(code,r)
        w={'op':'secWrite','ik':'client-0001','changes':[change('a','A',3)]}
        assert api(l,w,tok)[0]==200
        assert api(l,w,tok)[0]==200
        assert api(l,{**w,'changes':[change('a','A',4)]},tok)[0]==409
        assert api(l,{'op':'secWrite','ik':'client-0002','changes':[change('b','A',4)]},tok)[0]==403
        assert api(l,q,tok)[1]['rows'][0]['values']['v']==3
        def fact(table,key,tenant,**values):
            return {'op':'set','table':table,'key':key,'from':0,'value':{'tenant':tenant,**values}}
        for table in ('assertedTypes','subclasses'):
            submit('secPolicy',actor='root',key='read-'+table,value={
                'effect':'allow','action':'read','role':'writer','table':table,'columns':'*'})
        submit('temporal',changes=[
            fact('assertedTypes','car','A',entity='car',type='EV'),
            fact('assertedTypes','truck','B',entity='truck',type='EV'),
            fact('subclasses','vehicle','A',child='EV',parent='Vehicle'),
            fact('subclasses','private','B',child='Vehicle',parent='PrivateAsset'),
        ])
        ontology={'op':'ontologyClosure','kind':'type','input':{'op':'scan','table':'assertedTypes'},
                  'hierarchy':{'op':'scan','table':'subclasses'}}
        code,r=api(l,{'op':'query','plan':ontology},tok)
        assert code==200 and [x['values'] for x in r['rows']]==[
            {'entity':'car','type':'EV'},{'entity':'car','type':'Vehicle'}],(code,r)
        submit('secPolicy',actor='root',key='deny-parent',value={
            'effect':'deny','action':'read','role':'writer','table':'subclasses','columns':['parent']})
        assert api(l,{'op':'query','plan':ontology},tok)[0]==400
        assert api(next(i for i in nodes if i!=l),q,tok)[0]==503
        from workflow.secured_tests import exercise_cases
        verify_workflow=exercise_cases(api,submit,token,l,mcp=workflow_mcp,ca=p/'ca.pem',first_gateway_port=port+3)
        stop(l);l=until(leader);assert api(l,q,tok)[0]==200
        verify_workflow(l)
        code,r=api(l,view,tok)
        assert code==200 and r['rows']==expected and not r['cacheHit'],(code,r)
        assert api(l,view,tok)[1]['cacheHit']
        other=next(i for i in nodes if i!=l);stop(other)
        assert api(l,q,tok)[0]==503
        assert api(l,view,tok)[0]==503
        print('PASS: authenticated materialized views, revision pinning, tenant isolation, policy revocation and leader failover')
        print('PASS: native HTTPS JWT RS256, tenant/column authorization, temporal history denial, idempotency, leader failover and fresh quorum read fence')
    finally:
        for i in list(nodes):stop(i)
        for s in reservations:
            if s is not None:s.close()
