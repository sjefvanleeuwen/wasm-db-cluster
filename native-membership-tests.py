# Shared real-process test for the native dynamic host and Wasmer sidecar.
# Only the initial three voters are running at bootstrap. The enrollment
# scenario provisions the remaining slots with an explicit sparse genesis.
import hashlib, json, os, random, select, socket, subprocess, sys, tempfile, time, sqlite3, shutil, ssl as tls_ssl, http.client, base64
from pathlib import Path
current_exe=str(Path(sys.argv[1]).resolve())
previous_exe=os.getenv('RAFTDB_PREVIOUS_IDENTITY_HOST')
if previous_exe:previous_exe=str(Path(previous_exe).resolve())
previous_module=os.getenv('RAFTDB_PREVIOUS_WASI_RAFT_MODULE')
exe=previous_exe or current_exe
experimental="--identity-experiment" in sys.argv[2:]
rotation=experimental and "--rotation-experiment" in sys.argv[2:]
enrollment=rotation and "--enrollment" in sys.argv[2:]
preview_smoke="--preview-smoke" in sys.argv[2:]
if preview_smoke and not enrollment:raise ValueError('Preview verification requires the enrollment scenario')
if previous_exe and (not rotation or enrollment or previous_exe==current_exe):
    raise ValueError('Upgrade verification requires two hosts and the retained-journal rotation scenario')
cluster_id="1"*64
def choose_port():
    slots=14
    try:
        first_ephemeral,last_ephemeral=map(int,Path('/proc/sys/net/ipv4/ip_local_port_range').read_text().split())
    except OSError:
        first_ephemeral,last_ephemeral=49152,65535
    candidates=[
        base for base in range(10000,65536-slots+1)
        if base+slots-1<first_ephemeral or base>last_ephemeral
    ]
    # Later learners start after peer connections are already open. Keep
    # their listener ports out of the system's outgoing source-port pool.
    if not candidates:
        candidates=range(10000,65536-slots+1)
    for base in random.sample(candidates,min(100,len(candidates))):
        sockets=[socket.socket() for _ in range(slots)]
        try:
            for offset,listener in enumerate(sockets):
                listener.bind(('127.0.0.1',base+offset))
            return base
        except OSError: pass
        finally:
            for s in sockets:s.close()
    raise RuntimeError('No contiguous TLS ports')
with tempfile.TemporaryDirectory() as d:
    root=Path(d);certs=root/'certs';certs.mkdir();port=choose_port()
    identity=root/'identities';identity.mkdir(mode=0o700)
    floor_mirror=root/'floor-mirror'
    enrolled=set();mirrored=set()
    if previous_exe:
        floor_mirror.mkdir(mode=0o700)
        mirrored.add(0)
    def env(mode='resume',directory=identity,slot=None):
        result=dict(os.environ,RAFTDB_IDENTITY_DIR=str(directory),RAFTDB_IDENTITY_MODE=mode)
        if slot in mirrored:result['RAFTDB_IDENTITY_FLOOR_MIRROR_DIR']=str(floor_mirror)
        if experimental:result['RAFTDB_CLUSTER_ID']=cluster_id
        if rotation:result['RAFTDB_ROTATION_EXPERIMENT']='1'
        if enrollment:result['RAFTDB_GENESIS_EMPTY_MASK']='24'
        if previous_module and previous_exe and exe==previous_exe:
            result['RAFTDB_WASI_RAFT_MODULE']=str(Path(previous_module).resolve())
        return result
    def read_mirrored_registry(slot,directory=identity):
        return json.loads((directory/f'node{slot}.identity').read_text())
    def ssl(*args):
        subprocess.run(['openssl',*map(str,args)],check=True,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    ssl('req','-x509','-newkey','rsa:2048','-nodes','-days','2','-subj','/CN=Dynamic Raft CA','-keyout',certs/'ca.key','-out',certs/'ca.pem')
    for i in range(7):
        name=f'node{i}'
        ssl('req','-newkey','rsa:2048','-nodes','-subj','/CN='+name,'-keyout',certs/(name+'.key'),'-out',certs/(name+'.csr'))
        ssl('x509','-req','-in',certs/(name+'.csr'),'-CA',certs/'ca.pem','-CAkey',certs/'ca.key','-CAcreateserial','-days','2','-out',certs/(name+'.pem'))
    pins=certs
    if enrollment:
        pins=root/'genesis'
        pins.mkdir()
        for i in (0,1,2,5,6):
            shutil.copyfile(certs/f'node{i}.pem',pins/f'node{i}.pem')
    if experimental and os.getenv('RAFTDB_IDENTITY_TRANSPORT_TEST'):
        ssl('req','-newkey','rsa:2048','-nodes','-subj','/CN=Transport replacement','-keyout',certs/'transport-candidate.key','-out',certs/'transport-candidate.csr')
        ssl('x509','-req','-in',certs/'transport-candidate.csr','-CA',certs/'ca.pem','-CAkey',certs/'ca.key','-CAcreateserial','-days','1','-out',certs/'transport-candidate.pem')
        subprocess.run([os.environ['RAFTDB_IDENTITY_TRANSPORT_TEST'],str(certs),str(port)],check=True,timeout=45)
    ssl('genpkey','-algorithm','RSA','-pkeyopt','rsa_keygen_bits:2048','-out',certs/'jwt.key')
    ssl('pkey','-in',certs/'jwt.key','-pubout','-out',certs/'jwt.pem')
    def token(actor,**extra):
        def b64(b):return base64.urlsafe_b64encode(b).rstrip(b'=').decode()
        raw=b64(json.dumps({'alg':'RS256','kid':'membership','typ':'JWT'}).encode())+'.'+b64(json.dumps({'sub':actor,'iss':'membership-test','aud':'raftdb','exp':int(time.time())+600,**extra}).encode())
        sig=subprocess.run(['openssl','dgst','-sha256','-sign',str(certs/'jwt.key')],input=raw.encode(),capture_output=True,check=True).stdout
        return raw+'.'+b64(sig)
    context=tls_ssl.create_default_context(cafile=str(certs/'ca.pem'));context.check_hostname=False
    def api(i,body,tok):
        c=http.client.HTTPSConnection('127.0.0.1',port+7+i,context=context,timeout=10)
        try:
            c.request('POST','/v1/execute',json.dumps(body),{'Authorization':'Bearer '+tok,'Content-Type':'application/json'})
            r=c.getresponse();return r.status,json.loads(r.read())
        finally:c.close()
    def dashboard_get(i,path,token=None,headers=None):
        c=http.client.HTTPSConnection('127.0.0.1',port+7+i,context=context,timeout=10)
        try:
            request_headers={} if headers is None else dict(headers)
            if token is not None:request_headers['Authorization']='Bearer '+token
            c.request('GET',path,headers=request_headers)
            response=c.getresponse()
            return response.status,dict((k.lower(),v) for k,v in response.getheaders()),response.read().decode()
        finally:c.close()
    nodes={};peer_certificates={}
    def args(i,initial=3):
        name=peer_certificates.get(i,f'node{i}')
        return [exe,str(root/f'node{i}.sqlite'),str(i),str(initial),str(port),'--tls',str(certs/'ca.pem'),str(certs/(name+'.pem')),str(certs/(name+'.key')),str(pins),'--api',str(port+7+i),str(certs/f'node{i}.pem'),str(certs/f'node{i}.key'),str(certs/'jwt.pem'),'membership-test','raftdb','membership']
    def read(p,timeout=25):
        if not select.select([p.stdout],[],[],timeout)[0]:raise RuntimeError('Process response timeout')
        line=p.stdout.readline()
        assert line,(p.poll(),p.stderr.read() if p.poll() is not None else '')
        return json.loads(line)
    def start(i):
        p=subprocess.Popen(args(i),stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True,bufsize=1,env=env('resume' if i in enrolled else 'new',slot=i))
        nodes[i]=p;assert read(p)=={'ready':i};enrolled.add(i)
    def stop(i):
        p=nodes.pop(i)
        # Graceful stdin EOF first, then kill if the host cannot stop. This
        # lets the WASI sidecar reap its guest rather than orphaning it.
        p.stdin.close()
        try:p.wait(timeout=10)
        except subprocess.TimeoutExpired:p.kill();p.wait(timeout=5)
        p.stdout.close();p.stderr.close()
    def reject(command,fragment,mode='resume',directory=identity):
        p=subprocess.run(command,input='',capture_output=True,text=True,timeout=30,env=env(mode,directory,slot=int(command[2])))
        assert p.returncode!=0 and fragment.lower() in p.stderr.lower(),(p.returncode,p.stdout,p.stderr,fragment)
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
    def denied_on_leader(body,tok,expected):
        def attempt():
            l=leader()
            if l is None:return None
            code,reply=api(l,body,tok)
            if code==503:return None
            assert code==expected,(code,reply,body.get('op'),expected,call(l,'membership'))
            return True
        until(attempt)
    def accepted_leader_read(body,tok,expected=200):
        def attempt():
            current=leader()
            if current is None:return None
            code,reply=api(current,body,tok)
            if code==503:return None
            assert code==expected,(code,reply,body.get('op'),expected)
            return current,reply
        return until(attempt)
    def stable(mask,ids=None):
        ids=list(nodes) if ids is None else ids
        for i in ids:
            m=call(i,'membership')
            if m['committedVoters']!=mask or m['committedJoint'] or m['jointVoters'] or m['configIndex']!=m['committedConfigIndex']:return None
        return True
    def propose_membership_api(operation):
        baseline=None
        def attempt():
            nonlocal baseline
            current=leader()
            if current is None:return None
            membership=call(current,'membership')
            if baseline is None:baseline=membership['commit']
            shape=tuple(membership[key] for key in ('voters','jointVoters','committedVoters','committedJoint'))
            predecessor=(operation['expectedMask'],0,operation['expectedMask'],0)
            if shape!=predecessor:
                # The request may have been accepted even though its response
                # was lost. Confirm its committed admin intent before treating
                # the observed joint/final configuration as success.
                with sqlite3.connect(root/f'node{current}.sqlite') as conn:
                    rows=conn.execute('SELECT log_index,command FROM local_receipts WHERE log_index>? ORDER BY log_index',
                                      (baseline,)).fetchall()
                for revision,raw in rows:
                    record=json.loads(raw)
                    if record.get('actor')=='root' and record.get('membershipIntent')==operation:
                        if membership['configIndex']<=operation['expectedConfigIndex']:return None
                        return {'accepted':True,'committed':False,
                                'proposalIndex':membership['configIndex'],
                                'authorizationRevision':revision,'targetMask':operation['targetMask']}
                return None
            if (membership['last']!=membership['commit'] or membership['jointVoters'] or
                    membership['committedJoint'] or membership['configIndex']!=operation['expectedConfigIndex'] or
                    membership['committedConfigIndex']!=operation['expectedConfigIndex']):
                return None
            for slot in range(7):
                if operation['targetMask']&(1<<slot) and not operation['expectedMask']&(1<<slot):
                    if membership['match'][slot]<membership['commit']:return None
            code,reply=api(current,operation,root_token)
            if code==503:return None
            if code==409 and reply.get('error')=='Membership configuration changed or transition in progress':return None
            assert code==202 and reply.get('accepted') and not reply.get('committed'),(code,reply,operation)
            return reply
        return until(attempt)
    def change(mask,learner=None):
        def try_change():
            l=leader()
            if l is None:return None
            m=call(l,'membership')
            if m['last']!=m['commit'] or m['jointVoters'] or m['committedJoint']:return None
            if m['committedVoters']==mask:return stable(mask)
            # A proposal may be overwritten before commitment on leader loss.
            # Only re-propose from a stable one-slot predecessor, never
            # while a transition is pending or after the target is committed.
            assert (m['committedVoters']^mask).bit_count()==1,(mask,m)
            if learner is not None and m['match'][learner]<m['commit']:return None
            call(l,'membership-propose '+str(mask))
            return None
        until(try_change)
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
        # A fresh slot needs explicit enrollment, even if its certificate is pinned.
        reject(args(0),'slot not enrolled')
        assert not (root/'node0.sqlite').exists()
        for i in range(3):start(i)
        duplicate=args(0);duplicate[4]=str(choose_port())
        reject(duplicate,'slot already in use')
        l=until(leader);until(lambda:stable(7))
        def admin_command(r,op,**body):
            raw=json.dumps({'op':op,'ts':1000+r,**body},separators=(',',':'))
            def attempt():
                l=leader()
                if l is None:return None
                if call(l,f'receipt {r}') is None:
                    response=call(l,f'submit {r} '+raw)
                    if response.get('accepted')!=r:return None
                result=receipt_all(r)
                if result:assert result['outcome']=='applied',result
                return result
            return until(attempt)
        admin_command(91,'secBootstrap',subject='root',tenant='A')
        admin_command(92,'secIdentity',actor='root',subject='alice',value={'tenant':'A','roles':['reader']})
        admin_command(93,'secIdentity',actor='root',subject='delegate',value={'tenant':'A','roles':['security-admin']})
        admin_command(94,'secIdentity',actor='root',subject='delegate',value=None)
        root_token=token('root');alice_token=token('alice');revoked_token=token('delegate')
        status_request={'op':'membershipStatus'}
        def completion_request(index):
            return {'op':'identityOperationStatus','proposalIndex':index}
        def read_completion(index, expected=200):
            def attempt():
                current=leader()
                if current is None:return None
                code,body=api(current,completion_request(index),root_token)
                if code==503:return None
                assert code==expected,(code,body,index)
                return body
            return until(attempt)
        def applied_completion(acceptance, operation):
            receipt=read_completion(acceptance['proposalIndex'])
            assert receipt['proposalIndex']==acceptance['proposalIndex']
            assert receipt['authorizationRevision']==acceptance['authorizationRevision']
            assert receipt['actor']=='root' and receipt['committed'] is True
            assert receipt['resultingEpoch']==str(int(operation['expectedEpoch'])+1)
            assert set(receipt).isdisjoint({'certificateDer','signature','nonce'})
            assert all(receipt[k]==v for k,v in operation.items()
                       if k not in ('certificateDer','signature','nonce'))
            return receipt
        def completion_replication(slot,index):
            with sqlite3.connect(root/f'node{slot}.sqlite') as conn:
                row=conn.execute('SELECT replicated FROM identity_operation_completions WHERE proposal_index=?',(index,)).fetchone()
                return row[0] if row else None
        l=until(leader)
        denied_on_leader(status_request,alice_token,403)
        denied_on_leader(status_request,revoked_token,403)
        denied_on_leader(status_request,token('root',exp=1),401)
        denied_on_leader({**status_request,'actor':'root'},alice_token,400)
        assert api(next(i for i in nodes if i!=l),status_request,root_token)[0]==503
        l,config=accepted_leader_read(status_request,root_token)
        assert config['committedVoters']==7,(l,config)
        if experimental:
            code,headers,page=dashboard_get(l,'/identity')
            assert code==200 and headers['content-type'].startswith('text/html') and 'RaftDB cluster identity' in page
            assert headers['cache-control']=='no-store' and "frame-ancestors 'none'" in headers['content-security-policy']
            code,headers,script=dashboard_get(l,'/identity.js')
            assert code==200 and headers['content-type'].startswith('text/javascript') and '/v1/membership' in script
            assert headers['x-content-type-options']=='nosniff' and 'access-control-allow-origin' not in headers
            assert dashboard_get(l,'/v1/membership')[0]==401
            # The gateway must reject the declared body without waiting for it.
            assert dashboard_get(l,'/v1/membership',root_token,headers={'Content-Length':'2'})[0]==400
            assert dashboard_get(l,'/identity?token=example')[0]==400
            def read_dashboard_status(tok,expected):
                def attempt():
                    current=leader()
                    if current is None:return None
                    status,headers,body=dashboard_get(current,'/v1/membership',tok)
                    if status==503:return None
                    assert status==expected,(status,body)
                    assert headers['cache-control']=='no-store'
                    return json.loads(body)
                return until(attempt)
            read_dashboard_status(alice_token,403)
            read_dashboard_status(revoked_token,403)
            status=read_dashboard_status(root_token,200)
            assert status['identityRegistry']['records']==config['identityRegistry']['records']
            assert status['committedConfigIndex']==config['committedConfigIndex']
            print('PASS: read-only identity dashboard routes and authenticated status')
        else:
            assert dashboard_get(l,'/identity')[0]==400
            assert dashboard_get(l,'/v1/membership',root_token)[0]==400
            denied_on_leader(completion_request(2),root_token,400)
        if enrollment:
            target=3
            slot=1<<target
            registry=config['identityRegistry']
            assert registry['emptyGenesisMask']==24 and registry['activeAllowedMask']==103,registry
            assert registry['records'][target]['epoch']=='0'
            assert registry['records'][target]['activeFingerprint']=='0'*64
            assert not (pins/'node3.pem').exists()

            # An independently started host with a different sparse-genesis
            # mask must fail to exchange Raft state with this cluster. Include
            # node3's certificate in its manifest so the mismatch is the
            # genesis digest, not a missing-file startup error.
            mismatch_pins=root/'mismatched-genesis'
            mismatch_pins.mkdir()
            for peer in (0,1,2,5,6):
                shutil.copyfile(certs/f'node{peer}.pem',mismatch_pins/f'node{peer}.pem')
            shutil.copyfile(certs/'node3.pem',mismatch_pins/'node3.pem')
            mismatch_identity=root/'mismatched-identities'
            mismatch_identity.mkdir(mode=0o700)
            mismatch_args=args(6)
            mismatch_args[1]=str(root/'mismatched-node6.sqlite')
            mismatch_args[9]=str(mismatch_pins)
            mismatch_env=env('new',mismatch_identity,slot=6)
            mismatch_env['RAFTDB_GENESIS_EMPTY_MASK']='16'
            mismatched=subprocess.Popen(mismatch_args,stdin=subprocess.PIPE,stdout=subprocess.PIPE,
                                        stderr=subprocess.PIPE,text=True,bufsize=1,env=mismatch_env)
            nodes[6]=mismatched
            try:
                assert read(mismatched)=={'ready':6}
                divergent_before=call(6,'membership')
                authoritative_before=call(leader(),'membership')
                assert divergent_before['identityRegistry']['emptyGenesisMask']==16
                assert authoritative_before['identityRegistry']['emptyGenesisMask']==24
                assert divergent_before['commit']<authoritative_before['commit'],(divergent_before,authoritative_before)
                # Observe through many local reconnect and Raft heartbeat cycles,
                # retaining the learner's pre-catch-up index throughout.
                deadline=time.monotonic()+10.0
                while time.monotonic()<deadline:
                    divergent=call(6,'membership')
                    authoritative=call(leader(),'membership')
                    assert divergent['commit']==divergent_before['commit'],(divergent_before,divergent,authoritative)
                    assert authoritative['commit']>=authoritative_before['commit'],(authoritative_before,authoritative)
                    time.sleep(0.25)
                print('PASS: sparse-genesis mask mismatch stays isolated across repeated peer reconnects')
            finally:
                stop(6)
            reject(args(target),'local certificate pin mismatch',mode='new')
            assert not (root/'node3.sqlite').exists()
            promotion={'op':'membershipPropose','targetMask':7|slot,'expectedMask':7,
                       'expectedConfigIndex':config['committedConfigIndex']}
            denied_on_leader(promotion,root_token,409)
            name=f'node{target}'
            def sign_enrollment(name,message):
                return subprocess.run(['openssl','dgst','-sha256','-sign',str(certs/(name+'.key')),
                                       '-sigopt','rsa_padding_mode:pss','-sigopt','rsa_pss_saltlen:digest'],
                                      input=message,capture_output=True,check=True).stdout.hex()
            der=subprocess.run(['openssl','x509','-in',str(certs/(name+'.pem')),'-outform','DER'],
                               capture_output=True,check=True).stdout
            fingerprint=hashlib.sha256(der).hexdigest()
            request={'op':'identityChallenge','slot':target,'expectedEpoch':'0','action':'enroll',
                     'certificateFingerprint':fingerprint}
            def identity_request(body, expected):
                def attempt():
                    l=leader()
                    if l is None:return None
                    code,reply=api(l,body,root_token)
                    if code==503:return None
                    assert code==expected,(code,reply,body['op'])
                    return reply
                return until(attempt)
            def signed_challenge(op, key=name):
                challenge=identity_request(request,200)
                signature=sign_enrollment(key,bytes.fromhex(challenge['message']))
                return {'op':op,'nonce':challenge['nonce'],'certificateDer':der.hex(),'signature':signature}
            denied_on_leader(request,alice_token,403)
            denied_on_leader({**request,'slot':0},root_token,409)
            verified=identity_request(signed_challenge('identityVerify'),200)
            assert verified['proofVerified'] and not verified['admissionEnabled']
            credential={'slot':target,'expectedEpoch':'0','certificateFingerprint':fingerprint,
                        'publicKeyFingerprint':verified['publicKeyFingerprint']}
            denied_on_leader({**signed_challenge('identityEnroll','node4'),**credential},root_token,403)
            denied_on_leader({**signed_challenge('identityStage'),**credential},root_token,409)
            enroll={**signed_challenge('identityEnroll'),**credential}
            accepted=identity_request(enroll,202)
            assert not accepted['committed'] and not accepted['admissionEnabled']
            until(lambda:all(call(i,'membership')['identityRegistry']['records'][target]['activeFingerprint']==fingerprint
                             for i in nodes))
            enroll_receipt=applied_completion(accepted,enroll)
            if os.getenv('RAFTDB_IDENTITY_DASHBOARD_TEST'):
                current=until(leader)
                browser_input={'origin':f'https://127.0.0.1:{port+7+current}',
                               'admin':root_token,'unprivileged':alice_token,'revoked':revoked_token,
                               'clusterId':cluster_id,'fingerprint':fingerprint}
                subprocess.run(['node',os.environ['RAFTDB_IDENTITY_DASHBOARD_TEST']],
                               input=json.dumps(browser_input),text=True,check=True,timeout=60)
            denied_on_leader(request,root_token,409)
            denied_on_leader(enroll,root_token,403)
            denied_on_leader({**request,'slot':4},root_token,409)
            reject(args(target),'slot not enrolled')
            assert not (root/'node3.sqlite').exists()
            db=root/'node3.sqlite'
            importer=os.environ['RAFTDB_RECOVERY_IMPORTER']
            runtime=os.getenv('RAFTDB_RECOVERY_RUNTIME','native')
            offline_args=[db,target,3,port,runtime,pins]
            floor_mirror.mkdir(mode=0o700)
            mirrored.add(target)
            def offline(op,*args,expected=0,interrupt=None,now=None,clock_step=None):
                settings=env(slot=target)
                if interrupt:settings['RAFTDB_TEST_RECOVERY_INTERRUPT']=interrupt
                if now is not None:settings['RAFTDB_TEST_RECOVERY_TIME']=str(now)
                if clock_step:settings['RAFTDB_TEST_RECOVERY_CLOCK_STEP']=clock_step
                p=subprocess.run([importer,op,*map(str,args)],env=settings,capture_output=True,text=True,timeout=30)
                assert p.returncode==expected,(op,p.returncode,p.stdout,p.stderr)
                return json.loads(p.stdout) if expected==0 else p.stderr
            challenge=offline('--enrollment-challenge',*offline_args)
            assert 'outstanding' in offline('--enrollment-challenge',*offline_args,expected=1)
            reject(args(target),'enrolled database missing')
            assert not db.exists()
            def matching_checkpoints():
                exports=[call(i,'recovery-checkpoint') for i in range(3)]
                if any('snapshot' not in e for e in exports):return None
                if len({(e['snapshot'],e['currentTerm'],e['genesisBinding']) for e in exports})!=1:return None
                return exports
            older_exports=until(matching_checkpoints)
            commit(95,5)
            exports=until(matching_checkpoints)
            checkpoint_paths=[]
            for e in exports:
                assert enroll_receipt['proposalIndex'] in json.loads(e['snapshot'])['replicatedIdentityCompletions']
                path=root/f"enrollment-checkpoint-{e['sourceSlot']}.json"
                path.touch(mode=0o600)
                path.write_text(json.dumps(e))
                checkpoint_paths.append(path)
            generated=offline('--enrollment-manifest',checkpoint_paths[0],target,challenge['nonce'],
                              challenge['issued'],challenge['expires'])
            manifest=generated['manifest']
            ssl('genpkey','-algorithm','RSA','-pkeyopt','rsa_keygen_bits:2048','-out',certs/'authority.key')
            ssl('pkey','-in',certs/'authority.key','-pubout','-out',certs/'authority.pem')
            endorsements=[offline('--recovery-endorse',checkpoint_paths[i],manifest,certs/f'node{i}.pem',certs/f'node{i}.key')
                          for i in range(2)]
            bundle={'checkpoint':exports[0],'manifest':manifest,'endorsements':endorsements,
                    'authoritySignature':sign_enrollment('authority',bytes.fromhex(manifest))}
            bundle_path=root/'enrollment.json'
            bundle_path.touch(mode=0o600)
            def write_enrollment(**changes):
                bundle_path.write_text(json.dumps({**bundle,**changes}))
            extra=[certs/'ca.pem',certs/'node3.pem',certs/'node3.key',certs/'authority.pem',bundle_path]
            write_enrollment(endorsements=endorsements[:1])
            assert 'authorization rejected' in offline('--enrollment-import',*offline_args,*extra,expected=1)
            binding=exports[0]['genesisBinding']
            wrong_genesis={**exports[0],'genesisBinding':binding[:-2]+('0' if binding[-2]!='0' else '1')+':'}
            write_enrollment(checkpoint=wrong_genesis)
            assert 'authorization rejected' in offline('--enrollment-import',*offline_args,*extra,expected=1)
            write_enrollment()
            wrong_key=[*extra[:2],certs/'node4.key',*extra[3:]]
            assert 'authorization rejected' in offline('--enrollment-import',*offline_args,*wrong_key,expected=1)
            assert not db.exists()
            def verify_enrolled_node(published,checkpoint_index,recovered_requests):
                assert published=={'published':True,'slot':target,'checkpointIndex':checkpoint_index,
                                   'voting':False,'networkStarted':False},published
                assert 'absent database' in offline('--enrollment-import',*offline_args,*extra,expected=1)
                enrolled.add(target)
                start(target)
                state=call(target,'membership')
                assert not state['voting'] and state['identityRegistry']['catchupOnly'],state
                assert completion_replication(target,enroll_receipt['proposalIndex'])==1
                assert api(target,status_request,root_token)[0]==503
                for request in recovered_requests:
                    assert call(target,f'receipt {request}')['outcome']=='applied'
                commit(97,7)
                current=until(leader)
                assert 'authenticated membership promotion' in call(current,'membership-propose 15')['error']
                identity_request(promotion,202)
                until(lambda:stable(15))
                assert call(target,'membership')['voting']
                assert not call(target,'membership')['identityRegistry']['catchupOnly']
                commit(98,8)
                stop(target)
                saved=root/'enrolled.backup'
                db.rename(saved)
                assert 'prior floors' in offline('--enrollment-challenge',*offline_args,expected=1)
                reject(args(target),'enrolled database missing')
                saved.rename(db)
                start(target)
                until(lambda:stable(15))
                assert call(target,'receipt 98')['outcome']=='applied'
            if preview_smoke:
                # The packaged importer must ignore the fault-test environment.
                published=offline('--enrollment-import',*offline_args,*extra,interrupt='after-marker',now=1)
                verify_enrolled_node(published,generated['checkpointIndex'],[95])
                print('PASS: packaged identity host enrolled, promoted and restarted a new node')
                sys.exit(0)
            offline('--enrollment-import',*offline_args,*extra,expected=86,interrupt='after-marker')
            binding_name=f'node{target}.identity'
            before_floors=(identity/binding_name).read_bytes()
            (identity/binding_name).unlink()
            reject(args(target),'pending recovery publication')
            assert (identity/binding_name).read_bytes()==before_floors
            expired=challenge['expires']
            assert 'authorization expired' in offline('--recovery-resume',*offline_args,expected=1,now=expired-1,
                                                       clock_step=f'after-file-verification:{expired}')
            assert not db.exists() and not read_mirrored_registry(target)['challenge']['consumed']
            assert (identity/binding_name).read_bytes()==before_floors
            offline('--recovery-resume',*offline_args,expected=86,interrupt='after-floors')
            # A crash can leave the primary one generation behind the mirror.
            # The next start must preserve the newer, consumed challenge.
            (identity/binding_name).write_bytes(before_floors)
            reject(args(target),'pending recovery publication')
            assert read_mirrored_registry(target)['challenge']['consumed']
            assert read_mirrored_registry(target)==read_mirrored_registry(target,floor_mirror)
            assert 'Only expired' in offline('--recovery-renew-challenge',*offline_args,expected=1,now=expired-1)
            assert not db.exists()
            pending=read_mirrored_registry(target)['pending']
            staged_db=Path(pending['scratch'])
            staged_digest=hashlib.sha256(staged_db.read_bytes()).hexdigest()
            assert 'authorization expired' in offline('--recovery-resume',*offline_args,expected=1,now=expired-1,
                                                       clock_step=f'after-floors:{expired}')
            assert not db.exists() and hashlib.sha256(staged_db.read_bytes()).hexdigest()==staged_digest
            assert read_mirrored_registry(target)['pending']==pending
            reject(args(target),'pending recovery publication')
            print('PASS: expiry after file verification or floor sync keeps the exact scratch file fenced')
            assert 'authorization expired' in offline('--recovery-resume',*offline_args,expected=1,now=expired)
            renewal=offline('--recovery-renew-challenge',*offline_args,now=expired)
            assert renewal['firstEnrollment'] and renewal['nonce']!=challenge['nonce']
            assert 'outstanding' in offline('--recovery-renew-challenge',*offline_args,expected=1,now=expired)
            assert 'outside local challenge' in offline('--recovery-renew',*offline_args,*extra,expected=1,now=expired)
            renewed=offline('--enrollment-manifest',checkpoint_paths[0],target,renewal['nonce'],
                            renewal['issued'],renewal['expires'],now=expired)['manifest']
            fresh_votes=[offline('--recovery-endorse',checkpoint_paths[i],renewed,certs/f'node{i}.pem',certs/f'node{i}.key',
                                 now=expired) for i in range(2)]
            old_bundle=bundle
            bundle={**bundle,'manifest':renewed,'endorsements':fresh_votes,
                    'authoritySignature':sign_enrollment('authority',bytes.fromhex(renewed))}
            floors={name:(identity/('node3.'+name)).read_bytes() for name in ('hard-state','security-floor')}
            write_enrollment(endorsements=fresh_votes[:1])
            assert 'renewal authorization rejected' in offline('--recovery-renew',*offline_args,*extra,expected=1,now=expired)
            altered={**exports[0],'snapshot':exports[0]['snapshot']+' '}
            write_enrollment(checkpoint=altered)
            assert 'renewal authorization rejected' in offline('--recovery-renew',*offline_args,*extra,expected=1,now=expired)
            assert all((identity/('node3.'+name)).read_bytes()==data for name,data in floors.items())
            write_enrollment()
            offline('--recovery-renew',*offline_args,*extra,expected=86,interrupt='after-renewal',now=expired)
            (floor_mirror/binding_name).unlink()
            reject(args(target),'pending recovery publication')
            rebuild_time=renewal['expires']
            damaged_scratch=Path(read_mirrored_registry(target)['pending']['scratch'])
            with damaged_scratch.open('r+b') as f:
                f.seek(100);original=f.read(1);f.seek(100);f.write(bytes([original[0]^1]))
            damaged_bytes=damaged_scratch.read_bytes()
            reject(args(target),'pending recovery publication')
            assert 'Pending recovery file missing, ambiguous or changed' in offline('--recovery-resume',*offline_args,expected=1,now=expired)
            assert 'challenge is for a different operation' in offline('--recovery-rebuild',*offline_args,*extra,expected=1,now=rebuild_time)
            rebuild=offline('--recovery-rebuild-challenge',*offline_args,now=rebuild_time)
            assert rebuild['firstEnrollment'] and rebuild['nonce']!=renewal['nonce']
            assert rebuild['retainedPath']==str(damaged_scratch)
            assert 'outside local challenge' in offline('--recovery-rebuild',*offline_args,*extra,expected=1,now=rebuild_time)
            for path,export in zip(checkpoint_paths,older_exports):path.write_text(json.dumps(export))
            stale=offline('--enrollment-manifest',checkpoint_paths[0],target,rebuild['nonce'],
                          rebuild['issued'],rebuild['expires'],now=rebuild_time)['manifest']
            stale_votes=[offline('--recovery-endorse',checkpoint_paths[i],stale,certs/f'node{i}.pem',certs/f'node{i}.key',
                                 now=rebuild_time) for i in range(2)]
            write_enrollment(checkpoint=older_exports[0],manifest=stale,endorsements=stale_votes,
                             authoritySignature=sign_enrollment('authority',bytes.fromhex(stale)))
            assert 'regresses the pending publication' in offline('--recovery-rebuild',*offline_args,*extra,expected=1,now=rebuild_time)
            commit(96,6)
            latest=until(matching_checkpoints)
            for path,export in zip(checkpoint_paths,latest):path.write_text(json.dumps(export))
            replacement=offline('--enrollment-manifest',checkpoint_paths[0],target,rebuild['nonce'],
                                rebuild['issued'],rebuild['expires'],now=rebuild_time)
            assert replacement['checkpointIndex']>generated['checkpointIndex']
            new_proof=replacement['manifest']
            fresh_votes=[offline('--recovery-endorse',checkpoint_paths[i],new_proof,certs/f'node{i}.pem',certs/f'node{i}.key',
                                 now=rebuild_time) for i in range(2)]
            bundle={'checkpoint':latest[0],'manifest':new_proof,'endorsements':fresh_votes,
                    'authoritySignature':sign_enrollment('authority',bytes.fromhex(new_proof))}
            write_enrollment(endorsements=fresh_votes[:1])
            assert 'authorization rejected' in offline('--recovery-rebuild',*offline_args,*extra,expected=1,now=rebuild_time)
            write_enrollment()
            offline('--recovery-rebuild',*offline_args,*extra,expected=86,interrupt='after-marker',now=rebuild_time)
            assert read_mirrored_registry(target)['pending']['scratch']!=str(damaged_scratch)
            reject(args(target),'pending recovery publication')
            published=offline('--recovery-resume',*offline_args,now=rebuild_time)
            assert damaged_scratch.read_bytes()==damaged_bytes
            for suffix in ('hard-state','security-floor'):
                floor=f'node{target}.{suffix}'
                assert (identity/floor).read_bytes()==(floor_mirror/floor).read_bytes()
            bundle=old_bundle
            write_enrollment()
            verify_enrolled_node(published,replacement['checkpointIndex'],[95,96])
            print('PASS: preserved damaged scratch and rebuilt learner provisioning from a newer checkpoint')
            sys.exit(0)
        if experimental:
            registry=config['identityRegistry']
            assert registry['clusterId']==cluster_id and registry['experimental'] and registry['transportEnforced']
            assert registry['transportPolicy']==('committed-credentials' if rotation else 'genesis-pins')
            assert len(registry['records'])==7
            for i,record in enumerate(registry['records']):
                fingerprint=subprocess.run(['openssl','x509','-in',str(certs/f'node{i}.pem'),'-outform','DER'],capture_output=True,check=True).stdout
                assert record['slot']==i and record['epoch']=='1' and not record['revoked']
                assert record['activeFingerprint']==hashlib.sha256(fingerprint).hexdigest()
        if experimental:
            def transient_proof_response(code, reply):
                return code==503 and reply.get('error') in (
                    'Leader/quorum unavailable',
                    'Quorum unavailable; retry with same idempotency key',
                )
            def signed_identity_proof(current,challenge_request,der,key,op):
                code,challenge=api(current,challenge_request,root_token)
                if transient_proof_response(code,challenge):return None
                assert code==200,(code,challenge,challenge_request)
                signature=subprocess.run(['openssl','dgst','-sha256','-sign',str(certs/key),
                                          '-sigopt','rsa_padding_mode:pss','-sigopt','rsa_pss_saltlen:digest'],
                                         input=bytes.fromhex(challenge['message']),capture_output=True,check=True).stdout
                proof={'op':op,'nonce':challenge['nonce'],'certificateDer':der.hex(),'signature':signature.hex()}
                return challenge,proof
            def verify_identity(challenge_request,der,key,expected=200,denied_token=None):
                def attempt():
                    current=leader()
                    if current is None:return None
                    signed=signed_identity_proof(current,challenge_request,der,key,'identityVerify')
                    if signed is None:return None
                    challenge,proof=signed
                    if denied_token is not None:denied_on_leader(proof,denied_token,403)
                    code,reply=api(current,proof,root_token)
                    if transient_proof_response(code,reply):return None
                    assert code==expected,(code,reply,challenge_request)
                    return current,challenge,proof,reply
                return until(attempt)

            def observed_membership():
                current=leader()
                if current is None:return None
                before=call(current,'status')
                membership=call(current,'membership')
                status=call(current,'status')
                term=status['term']
                if status['role']!=2 or before['term']!=term:return None
                return current,term,membership
            def matching_identity_acceptance(after_index,operation):
                # A 503 may arrive after an identity proposal was accepted but
                # before its response reached the test. Find the committed
                # completion by its exact operation fields before attempting
                # the CAS again.
                current=leader()
                if current is None:return None
                with sqlite3.connect(root/f'node{current}.sqlite') as conn:
                    candidates=[row[0] for row in conn.execute(
                        'SELECT proposal_index FROM identity_operation_completions '
                        'WHERE proposal_index>? ORDER BY proposal_index',(after_index,))]
                expected={k:v for k,v in operation.items()
                          if k not in ('certificateDer','signature','nonce')}
                for index in candidates:
                    receipt=read_completion(index)
                    if (receipt.get('actor')=='root' and
                            all(receipt.get(k)==v for k,v in expected.items())):
                        return {'accepted':True,'committed':False,'proposalIndex':index,
                                'authorizationRevision':receipt['authorizationRevision'],
                                'admissionEnabled':False}
                return None
            def propose_identity_transition(operation,before_record,after_record,voter_mask,
                                            proof_request=None,der=None,key=None):
                """Submit an identity CAS, reconciling transient 503s from state."""
                baseline=None
                used_proof=None
                def attempt():
                    nonlocal baseline,used_proof
                    observed=observed_membership()
                    if observed is None:return None
                    current,term,membership=observed
                    if (membership['jointVoters'] or membership['committedJoint'] or
                            membership['configIndex']!=membership['committedConfigIndex']):return None
                    assert membership['committedVoters']==voter_mask,membership
                    registry=membership['identityRegistry']
                    actual=registry['records'][operation['slot']]
                    if actual==after_record:
                        if baseline is None:raise AssertionError(('identity changed before operation baseline',operation))
                        if registry['appliedIndex']!=membership['commit']:return None
                        accepted=matching_identity_acceptance(baseline,operation)
                        if accepted is None:return None
                        return accepted
                    assert actual==before_record,(actual,before_record,operation)
                    if baseline is None:baseline=membership['commit']
                    # Do not issue another proof or CAS while an earlier log
                    # suffix is unresolved. Once caught up, a changed record
                    # above identifies a lost successful response; an
                    # unchanged record makes a fresh attempt safe.
                    if membership['last']!=membership['commit'] or registry['appliedIndex']!=membership['commit']:
                        return None
                    body=operation
                    if proof_request is not None:
                        signed=signed_identity_proof(current,proof_request,der,key,'identityStage')
                        if signed is None:return None
                        _,proof=signed
                        body={**proof,**operation}
                        used_proof=body
                    code,reply=api(current,body,root_token)
                    if transient_proof_response(code,reply):return None
                    if code==409 and reply.get('error')=='Authorization fence superseded':return None
                    assert code==202 and reply.get('accepted') and not reply.get('committed'),(code,reply,operation)
                    return reply
                accepted=until(attempt)
                if used_proof is not None:accepted['_proofRequest']=used_proof
                return accepted
            def acknowledged_proposal(current,term,reply):
                index=reply['proposalIndex']
                assert index==reply['authorizationRevision']+1,(index,reply)
                # The term can change between the status sample and acknowledgement.
                return index,term,call(current,'status')['term'],current
            def superseded_proposal(proposal,current,term,membership,operation):
                index,earliest_term,latest_term,proposer=proposal
                if membership['identityRegistry']['appliedIndex']<index:return False
                assert not (earliest_term==latest_term==term),(
                    f'Same-term {operation} did not apply at acknowledged index',proposal,membership)
                # A different leader in the post-acknowledgement term proves
                # the original proposer accepted in an earlier term.
                successor=earliest_term<latest_term==term and current!=proposer
                return term>latest_term or successor
            def activate_recovery(operation,staged,activated,mask):
                proposal=None
                reply_lost=False
                def attempt():
                    nonlocal proposal,reply_lost
                    observed=observed_membership()
                    if observed is None:return None
                    current,term,membership=observed
                    if (membership['jointVoters'] or membership['committedJoint'] or
                            membership['configIndex']!=membership['committedConfigIndex']):return None
                    assert membership['committedVoters']==mask,membership
                    registry=membership['identityRegistry']
                    actual=registry['records'][operation['slot']]
                    applied=registry['appliedIndex']
                    if actual==activated:
                        assert proposal is not None or reply_lost,actual
                        if proposal is not None:assert applied>=proposal[0],(proposal,applied)
                        return True
                    assert actual==staged,(actual,staged)
                    if proposal is not None and not superseded_proposal(proposal,current,term,membership,'activation'):return None
                    if membership['last']!=membership['commit'] or applied!=membership['commit']:return None
                    proposal=None
                    code,reply=api(current,operation,root_token)
                    if transient_proof_response(code,reply):
                        reply_lost=True
                        return None
                    assert code==202 and reply['accepted'] and not reply['committed'],(code,reply)
                    proposal=acknowledged_proposal(current,term,reply)
                    return None
                until(attempt)

            def promote_recovery(learner,old,target,config_index):
                assert not (old&(1<<learner)) and target==(old|(1<<learner))
                operation={'op':'membershipPropose','targetMask':target,'expectedMask':old,'expectedConfigIndex':config_index}
                proposal=None
                reply_lost=False
                predecessor=(old,0,old,0)
                transitions=((old,target,old,0),(old,target,old,target),(target,0,old,target))
                def attempt():
                    nonlocal proposal,reply_lost
                    observed=observed_membership()
                    if observed is None:return None
                    current,term,membership=observed
                    shape=tuple(membership[key] for key in ('voters','jointVoters','committedVoters','committedJoint'))
                    latest=membership['configIndex']
                    committed=membership['committedConfigIndex']
                    if shape==(target,0,target,0):
                        assert proposal is not None or reply_lost,membership
                        assert latest==committed>config_index,membership
                        if proposal is not None:assert committed>proposal[0],(proposal,membership)
                        return stable(target)
                    if shape in transitions:
                        assert proposal is not None or reply_lost,membership
                        if membership['committedJoint']:
                            assert committed>config_index,membership
                            assert (latest==committed if membership['jointVoters'] else latest>committed),membership
                            joint_index=committed
                        else:
                            assert latest>committed==config_index,membership
                            joint_index=latest
                        if proposal is not None:assert joint_index==proposal[0],(proposal,membership)
                        return None
                    assert shape==predecessor and latest==committed==config_index,membership
                    if proposal is not None and not superseded_proposal(proposal,current,term,membership,'promotion'):return None
                    commit=membership['commit']
                    if (membership['last']!=commit or membership['identityRegistry']['appliedIndex']!=commit or
                            membership['match'][learner]<commit):return None
                    proposal=None
                    code,reply=api(current,operation,root_token)
                    if transient_proof_response(code,reply):
                        reply_lost=True
                        return None
                    assert code==202 and reply['accepted'] and not reply['committed'] and reply['targetMask']==target,(code,reply)
                    proposal=acknowledged_proposal(current,term,reply)
                    return None
                until(attempt)

            ssl('req','-newkey','rsa:2048','-nodes','-subj','/CN=Candidate node3','-keyout',certs/'candidate.key','-out',certs/'candidate.csr')
            ssl('x509','-req','-in',certs/'candidate.csr','-CA',certs/'ca.pem','-CAkey',certs/'ca.key','-CAcreateserial','-days','2','-out',certs/'candidate.pem')
            der=subprocess.run(['openssl','x509','-in',str(certs/'candidate.pem'),'-outform','DER'],capture_output=True,check=True).stdout
            fingerprint=hashlib.sha256(der).hexdigest()
            request={'op':'identityChallenge','slot':3,'expectedEpoch':'1','action':'stage','certificateFingerprint':fingerprint}
            for invalid in (
                {'action':'unknown'},
                {'slot':3.5},
                {'slot':-1},
                {'slot':7},
                {'expectedEpoch':1},
                {'expectedEpoch':'01'},
                {'expectedEpoch':'1x'},
                {'expectedEpoch':'18446744073709551616'},
            ):
                denied_on_leader({**request,**invalid},root_token,400)
            denied_on_leader(request,alice_token,403)
            denied_on_leader(request,revoked_token,403)
            denied_on_leader(request,token('root',exp=1),401)
            denied_on_leader({**request,'expectedEpoch':'0'},root_token,409)
            proof_leader,challenge,verify,verified=verify_identity(request,der,'candidate.key',denied_token=alice_token)
            assert challenge['proofOnly'] and not challenge['admissionEnabled'],challenge
            assert verified['proofVerified'] and not verified['committed'] and not verified['admissionEnabled'],verified
            assert verified['certificateFingerprint']==fingerprint
            denied_on_leader(verify,root_token,403)
            # A different certificate with an already registered public key
            # may receive a challenge, but must fail credential eligibility.
            ssl('x509','-req','-in',certs/'node3.csr','-CA',certs/'ca.pem','-CAkey',certs/'ca.key','-CAcreateserial','-days','2','-out',certs/'reissued.pem')
            reused_der=subprocess.run(['openssl','x509','-in',str(certs/'reissued.pem'),'-outform','DER'],capture_output=True,check=True).stdout
            reused_fp=hashlib.sha256(reused_der).hexdigest()
            assert reused_fp!=registry['records'][3]['activeFingerprint']
            l,_,_,_=verify_identity({**request,'certificateFingerprint':reused_fp},reused_der,'node3.key',409)
            assert registry['records'][3]['activePublicKeyFingerprint']!='0'*64
            assert call(l,'membership')['identityRegistry']['records']==registry['records']
            with sqlite3.connect(root/f'node{proof_leader}.sqlite') as conn:
                raw=conn.execute('SELECT command FROM local_receipts WHERE log_index=?',(verified['authorizationRevision'],)).fetchone()[0]
                record=json.loads(raw)
                assert record['actor']=='root' and record['identityIntent']=={'op':'identityVerify','nonce':challenge['nonce']}
                assert 'signature' not in record and 'certificateDer' not in record
            print('PASS: authenticated proof-only enrollment API, RSA-PSS signature, stale epoch, replay and durable authorization intent')
            def stage_request():
                def attempt():
                    current=leader()
                    if current is None:return None
                    signed=signed_identity_proof(current,request,der,'candidate.key','identityStage')
                    if signed is None:return None
                    _,proof=signed
                    return current,{**proof,'slot':3,'expectedEpoch':'1','certificateFingerprint':fingerprint,
                                    'publicKeyFingerprint':verified['publicKeyFingerprint']}
                return until(attempt)
            # The signed challenge, the committed audit intent and the proposal
            # must agree. A mismatched intent consumes proof but changes nothing.
            l,mismatched=stage_request();mismatched['slot']=4
            denied_on_leader(mismatched,root_token,403)
            assert call(l,'membership')['identityRegistry']['records']==registry['records']
            l,stage=stage_request()
            denied_on_leader(stage,alice_token,403)
            denied_on_leader(stage,revoked_token,403)
            expected_records=json.loads(json.dumps(registry['records']))
            expected_records[3].update(epoch='2',stagedFingerprint=fingerprint,stagedPublicKeyFingerprint=verified['publicKeyFingerprint'])
            stage_fields={'op':'identityStage','slot':3,'expectedEpoch':'1','certificateFingerprint':fingerprint,
                          'publicKeyFingerprint':verified['publicKeyFingerprint']}
            staged=propose_identity_transition(stage_fields,registry['records'][3],expected_records[3],7,
                                               proof_request=request,der=der,key='candidate.key')
            stage=staged.pop('_proofRequest')
            assert staged['accepted'] and not staged['committed'] and not staged['admissionEnabled'],staged
            assert staged['proposalIndex']==staged['authorizationRevision']+1
            def all_staged():
                return all(call(i,'membership')['identityRegistry']['records']==expected_records for i in nodes)
            until(all_staged)
            if previous_exe:
                first=commit(101,1)['revision']
                second=commit(102,2)['revision']
                def snapshot_on_disk(slot):
                    with sqlite3.connect(root/f'node{slot}.sqlite') as conn:
                        payload=conn.execute('SELECT payload FROM native_raft_snapshot').fetchone()[0]
                        return json.loads(payload)
                for i in nodes:
                    call(i,'compact')
                    assert call(i,'status')['base']>=staged['proposalIndex']
                    assert 'identityCompletions' not in snapshot_on_disk(i)
                cancel={'op':'identityCancelStage','slot':3,'expectedEpoch':'2','stagedFingerprint':fingerprint}
                previous_record=expected_records[3].copy()
                next_record={**previous_record,'epoch':'3','stagedFingerprint':'0'*64,
                             'stagedPublicKeyFingerprint':'0'*64}
                cancelled=propose_identity_transition(cancel,previous_record,next_record,7)
                legacy_index=cancelled['proposalIndex']
                expected_records[3]=next_record
                until(all_staged)

                # The previous release compacted identity mutations without writing receipts.
                # Select a quorum with compacted logs and leave one voter with retained evidence.
                for i in (0,1):
                    assert call(i,'compact')['base']>=legacy_index
                    assert 'identityCompletions' not in snapshot_on_disk(i)
                retained=call(2,'status')
                assert retained['base']<legacy_index<=retained['applied']

                # Coordinated upgrade with the original journals, pins and independent records.
                for i in list(nodes):stop(i)
                hard_floors=[json.loads((identity/f'node{i}.hard-state').read_text()) for i in range(3)]
                exe=current_exe
                for i in (0,1):start(i)
                until(leader);until(lambda:stable(7));until(all_staged)
                read_completion(staged['proposalIndex'],404)
                read_completion(legacy_index,404)

                # Commit a new receipt before restarting voter 2, then require snapshot catch-up.
                retire={'op':'identityRetire','slot':4,'expectedEpoch':'1',
                        'activeFingerprint':expected_records[4]['activeFingerprint']}
                code,retirement=api(until(leader),retire,root_token)
                assert code==202,(code,retirement)
                expected_records[4].update(epoch='2',revoked=True)
                until(all_staged)
                new_receipt=applied_completion(retirement,retire)
                replicated_index=new_receipt['proposalIndex']
                commit(103,3)
                for i in nodes:
                    assert call(i,'compact')['base']>retained['last']
                    assert completion_replication(i,legacy_index) is None
                    assert completion_replication(i,replicated_index)==1
                    assert snapshot_on_disk(i)['replicatedIdentityCompletions']==[replicated_index]

                start(2)
                until(lambda:receipt_all(103));until(lambda:stable(7));until(all_staged)
                assert call(2,'status')['base']>retained['last']
                assert completion_replication(2,legacy_index)==0
                assert completion_replication(2,replicated_index)==1
                assert snapshot_on_disk(2)['replicatedIdentityCompletions']==[replicated_index]
                # A fresh snapshot captured by the voter with extra legacy evidence must
                # still match the snapshots captured by the other voters at the same index.
                commit(104,4)
                def matching_upgrade_snapshots():
                    for i in nodes:call(i,'compact')
                    snapshots=[snapshot_on_disk(i) for i in nodes]
                    return snapshots[0] if all(s==snapshots[0] for s in snapshots) else None
                snapshot=until(matching_upgrade_snapshots)
                assert snapshot['replicatedIdentityCompletions']==[replicated_index]
                assert 'identityCompletions' not in snapshot
                for i in nodes:
                    assert call(i,f'get membershipFacts A {first} 50')[0]['value']=={'v':1}
                    assert call(i,f'get membershipFacts A {second} 50')[0]['value']=={'v':2}
                    floor=json.loads((identity/f'node{i}.hard-state').read_text())
                    assert floor['token']==hard_floors[i]['token']
                    assert floor['term']>=hard_floors[i]['term'] and floor['commit']>=hard_floors[i]['commit']
                for i in list(nodes):stop(i)
                for suffix in ('identity','hard-state','security-floor'):
                    record=f'node0.{suffix}'
                    assert (identity/record).read_bytes()==(floor_mirror/record).read_bytes()
                for i in range(3):start(i)
                until(leader);until(lambda:stable(7))
                assert read_completion(replicated_index)==new_receipt
                assert completion_replication(2,legacy_index)==0
                assert until(lambda:receipt_all(104))['outcome']=='applied'
                print('PASS: coordinated upgrade across different compaction points, local legacy receipts and replicated receipts survive snapshot catch-up and restart')
                sys.exit(0)
            stage_request_body=completion_request(staged['proposalIndex'])
            denied_on_leader(stage_request_body,alice_token,403)
            denied_on_leader(stage_request_body,revoked_token,403)
            stage_receipt=applied_completion(staged,stage)
            read_completion(staged['authorizationRevision'],404)
            denied_on_leader(stage,root_token,403)
            denied_on_leader(request,root_token,409)
            with sqlite3.connect(root/f'node{l}.sqlite') as conn:
                raw=conn.execute('SELECT command FROM local_receipts WHERE log_index=?',(staged['authorizationRevision'],)).fetchone()[0]
                audited=json.loads(raw)
                assert audited['actor']=='root' and audited['identityIntent']=={k:v for k,v in stage.items() if k not in ('certificateDer','signature')}
            registry['records']=expected_records
            print('PASS: staged credential committed through Raft, exact audit intent, no active pin change, replay rejected')
        first=commit(101,1)['revision']
        for i in nodes:call(i,'compact')
        start(3)
        assert not call(3,'membership')['voting']
        l=until(leader)
        def ready():
            m=call(l,'membership')
            return m if m['last']==m['commit'] and m['match'][3]>=m['commit'] else None
        m=until(ready)
        proposal={'op':'membershipPropose','targetMask':15,'expectedMask':7,'expectedConfigIndex':m['committedConfigIndex']}
        denied_on_leader(proposal,alice_token,403)
        denied_on_leader(proposal,revoked_token,403)
        # A stale CAS must be rejected even if a concurrent election causes
        # a transient 503. Re-resolve the leader only for this known-invalid
        # request; never retry an unexpected successful mutation.
        stale_proposal={**proposal,'expectedConfigIndex':m['committedConfigIndex']+1}
        def stale_denied():
            current_leader=leader()
            if current_leader is None:return None
            code,reply=api(current_leader,stale_proposal,root_token)
            if code==503:return None
            assert code==409,(code,reply,stale_proposal,call(current_leader,'membership'))
            return True
        until(stale_denied)
        accepted=propose_membership_api(proposal)
        assert accepted['accepted'] and not accepted['committed'] and accepted['proposalIndex']>accepted['authorizationRevision'],accepted
        until(lambda:stable(15))
        denied_on_leader(proposal,root_token,409)
        # The durable application receipt records the authenticated intent,
        # not a false claim of successful configuration commitment.
        l=until(leader)
        with sqlite3.connect(root/f'node{l}.sqlite') as conn:
            raw=conn.execute('SELECT command FROM local_receipts WHERE log_index=?',(accepted['authorizationRevision'],)).fetchone()[0]
            record=json.loads(raw);assert record['actor']=='root' and record['membershipIntent']==proposal
        print('PASS: authenticated admin membership status and CAS proposal, reader/revoked/expired rejection, stale request rejection, 202 acceptance and durable intent provenance')
        assert call(3,'membership')['voting'] and call(3,'status')['base']>0
        if experimental:
            assert call(3,'membership')['identityRegistry']['records']==registry['records']
            assert completion_replication(3,stage_receipt['proposalIndex'])==1
        assert call(3,f'get membershipFacts A {first} 50')[0]['value']=={'v':1}
        # In a four-member configuration, two remaining voters cannot commit.
        l=until(leader);stopped=[i for i in nodes if i!=l][:2]
        for i in stopped:stop(i)
        assert call(l,'submit 102 '+command(2,1102))=={'accepted':102}
        time.sleep(1.0);assert call(l,'receipt 102') is None
        assert api(l,status_request,root_token)[0]==503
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
        reject(args(0,4),'identity binding mismatch')
        # The independent registry survives loss of a database. Neither normal
        # resume nor explicit new enrollment may silently create that voter.
        db=root/'node0.sqlite';saved=root/'node0.saved'
        db.rename(saved)
        reject(args(0),'enrolled database missing')
        reject(args(0),'slot already enrolled',mode='new')
        assert not db.exists()
        shutil.copy2(saved,db)
        with sqlite3.connect(db) as conn:conn.execute("UPDATE native_raft_identity SET token=?",('0'*64,))
        reject(args(0),'identity fence')
        db.unlink();saved.rename(db)
        # Bind an intact pre-registry R4a journal explicitly; an already bound
        # database may not be adopted again under a fresh registry.
        migration=root/'adoption';migration.mkdir(mode=0o700)
        adopted=root/'adopted.sqlite';shutil.copy2(db,adopted)
        adopt_args=args(0);adopt_args[1]=str(adopted)
        reject(adopt_args,'slot not enrolled',directory=migration)
        with sqlite3.connect(adopted) as conn:conn.execute("DROP TABLE native_raft_identity")
        if experimental:
            reject(adopt_args,'security floor cannot be adopted',mode='adopt',directory=migration)
        else:
            p=subprocess.run(adopt_args,input='',capture_output=True,text=True,timeout=30,env=env('adopt',migration))
            assert p.returncode==0 and json.loads(p.stdout.splitlines()[0])=={'ready':0},(p.returncode,p.stdout,p.stderr)
            p=subprocess.run(adopt_args,input='',capture_output=True,text=True,timeout=30,env=env('resume',migration))
            assert p.returncode==0,(p.returncode,p.stdout,p.stderr)
        print('PASS: independent identity registry, exclusive lease, missing database and token checks, experimental adoption restriction')
        for i in range(5):start(i)
        until(leader);until(lambda:stable(31));until(lambda:receipt_all(104))
        for i in nodes:
            if experimental:assert call(i,'membership')['identityRegistry']['records']==registry['records']
            assert call(i,f'get membershipFacts A {first} 50')[0]['value']=={'v':1}
            assert call(i,'status')['transport']=='mtls13'
        if experimental:
            assert read_completion(stage_receipt['proposalIndex'])==stage_receipt
            print('PASS: authenticated identity completion survived follower snapshot installation and cluster restart')
            stale=root/'node0-before-cancel.sqlite'
            with sqlite3.connect(root/'node0.sqlite') as src, sqlite3.connect(stale) as dst:src.backup(dst)
            l=until(leader)
            cancel={'op':'identityCancelStage','slot':3,'expectedEpoch':'2','stagedFingerprint':fingerprint}
            denied_on_leader({**cancel,'expectedEpoch':'2x'},root_token,400)
            denied_on_leader(cancel,alice_token,403)
            denied_on_leader({**cancel,'expectedEpoch':'1'},root_token,409)
            previous_record=expected_records[3].copy()
            next_record={**previous_record,'epoch':'3','stagedFingerprint':'0'*64,
                         'stagedPublicKeyFingerprint':'0'*64}
            cancelled=propose_identity_transition(cancel,previous_record,next_record,31)
            expected_records[3]=next_record
            until(lambda:all(call(i,'membership')['identityRegistry']['records']==expected_records for i in nodes))
            applied_completion(cancelled,cancel)
            denied_on_leader(cancel,root_token,409)
            denied_on_leader({**request,'expectedEpoch':'3'},root_token,409)
            assert all(call(i,'membership')['identityRegistry']['fixedPinPolicyEnforced']==(not rotation) for i in nodes)
            print('PASS: authorized stage cancellation, historical credential retained, active transport unchanged')
            # The independent floor must reject a genuine earlier database
            # backup, even though its original identity token is intact.
            stop(0)
            original=root/'node0.sqlite';saved_files=[]
            for suffix in ('','-wal','-shm'):
                path=Path(str(original)+suffix)
                if path.exists():
                    saved_path=Path(str(path)+'.current');path.rename(saved_path);saved_files.append((path,saved_path))
            shutil.copy2(stale,original)
            reject(args(0),'hard-state floor rollback')
            for suffix in ('','-wal','-shm'):
                path=Path(str(original)+suffix)
                if path.exists():path.unlink()
            for path,saved_path in saved_files:saved_path.rename(path)
            floor=identity/'node0.security-floor';floor_saved=identity/'node0.security-floor.saved';floor.rename(floor_saved)
            reject(args(0),'security floor missing')
            floor_saved.rename(floor)
            hard=identity/'node0.hard-state';hard_saved=identity/'node0.hard-state.saved';hard.rename(hard_saved)
            reject(args(0),'hard-state floor missing')
            hard_saved.rename(hard)
            start(0)
            until(lambda:call(0,'membership')['identityRegistry']['records']==expected_records)
            # Keep security metadata constant while rolling back an ordinary
            # committed write. The hard-state floor must independently deny it.
            ordinary_backup=root/'node0-before-ordinary.sqlite'
            with sqlite3.connect(root/'node0.sqlite') as src, sqlite3.connect(ordinary_backup) as dst:src.backup(dst)
            commit(106,6)
            stop(0)
            original=root/'node0.sqlite';saved_files=[]
            for suffix in ('','-wal','-shm'):
                path=Path(str(original)+suffix)
                if path.exists():
                    saved_path=Path(str(path)+'.current');path.rename(saved_path);saved_files.append((path,saved_path))
            shutil.copy2(ordinary_backup,original)
            reject(args(0),'hard-state floor rollback')
            for suffix in ('','-wal','-shm'):
                path=Path(str(original)+suffix)
                if path.exists():path.unlink()
            for path,saved_path in saved_files:saved_path.rename(path)
            start(0)
            until(lambda:receipt_all(106))
            print('PASS: independent local security and hard-state floors deny stale backup, ordinary commit rollback and missing floor before transport')
            # Conservative recovery: permanently retire an excluded slot,
            # then add a separate pre-pinned learner with an unused key.
            l=until(leader);retired=next(i for i in (4,2,1) if i!=l)
            mask=31&~(1<<retired)
            retire={'op':'identityRetire','slot':retired,'expectedEpoch':expected_records[retired]['epoch'],
                    'activeFingerprint':expected_records[retired]['activeFingerprint']}
            denied_on_leader(retire,alice_token,403)
            denied_on_leader(retire,root_token,409) # still a voter
            stop(retired)
            # Simulate the loss of the database and independent registry.
            # Retain files only to exercise the stale-process case below.
            lost_records=root/'lost-slot-records'
            lost_records.mkdir(mode=0o700)
            saved=[]
            lost_paths=[*root.glob(f'node{retired}.sqlite*'),*identity.glob(f'node{retired}.*')]
            for path in lost_paths:
                if path.suffix=='.lock':continue
                saved_path=lost_records/path.name
                path.rename(saved_path)
                saved.append((path,saved_path))
            reject(args(retired),'slot not enrolled')
            change(mask) # remove an offline voter via the surviving quorum
            denied_on_leader({**retire,'expectedEpoch':'0'},root_token,409)
            previous_record=expected_records[retired].copy()
            next_record={**previous_record,'epoch':str(int(retire['expectedEpoch'])+1),'revoked':True,
                         'stagedFingerprint':'0'*64,'stagedPublicKeyFingerprint':'0'*64}
            retirement=propose_identity_transition(retire,previous_record,next_record,mask)
            expected_records[retired]=next_record
            allowed=127&~(1<<retired)
            def all_retired():
                for i in nodes:
                    state=call(i,'membership')['identityRegistry']
                    if state['records']!=expected_records or state['fixedAllowedMask']!=allowed:return False
                return True
            until(all_retired)
            applied_completion(retirement,retire)
            l=until(leader)
            current=call(l,'membership')
            promote={'op':'membershipPropose','targetMask':31,'expectedMask':mask,'expectedConfigIndex':current['committedConfigIndex']}
            denied_on_leader(promote,root_token,409)
            assert 'error' in call(l,'membership-propose 31')
            # Old process has not observed retirement. Up-to-date peers deny
            # its original pin; it must not receive fresh writes or rejoin.
            for path,saved_path in saved:
                saved_path.rename(path)
            start(retired)
            old_status=call(retired,'status')
            assert call(retired,'membership')['voting'] # stale old configuration, no current quorum
            # A local API must not serve a freshness-sensitive status result
            # from this isolated, retired identity. Its old voter bit is not a
            # quorum fence and must not authorize stale administrative reads.
            stale_code,stale_reply=api(retired,{'op':'membershipStatus'},root_token)
            assert stale_code==503,(stale_code,stale_reply)
            assert call(retired,'status')['commit']==old_status['commit']
            # Keep its stale process running while the current quorum commits.
            remaining=[i for i in nodes if i!=retired]
            l=until(lambda:next((i for i in remaining if call(i,'status')['role']==2),None))
            raw=command(5,1105)
            assert call(l,'submit 105 '+raw)=={'accepted':105}
            until(lambda:all(call(i,'receipt 105') is not None for i in remaining))
            assert call(retired,'receipt 105') is None
            assert call(retired,'status')['commit']==old_status['commit']
            assert call(retired,'status')['role']!=2
            stop(retired)
            # A different preauthorized slot can catch up from a snapshot.
            for i in nodes:call(i,'compact')
            start(5);change(mask|(1<<5),5)
            until(lambda:receipt_all(105))
            until(all_retired)
            print('PASS: full local record loss, removed-slot retirement, stale process isolation and replacement through a distinct pre-pinned learner')
            if rotation:
                l=until(leader)
                rotating=next(i for i in (3,5,2,4,1,0) if i in nodes and i!=l)
                full=mask|(1<<5);without=full&~(1<<rotating)
                assert call(l,'membership')['committedVoters']==full
                ssl('req','-newkey','rsa:2048','-nodes','-subj','/CN=Rotated node','-keyout',certs/'rotated.key','-out',certs/'rotated.csr')
                ssl('x509','-req','-in',certs/'rotated.csr','-CA',certs/'ca.pem','-CAkey',certs/'ca.key','-CAcreateserial','-days','2','-out',certs/'rotated.pem')
                new_der=subprocess.run(['openssl','x509','-in',str(certs/'rotated.pem'),'-outform','DER'],capture_output=True,check=True).stdout
                new_fp=hashlib.sha256(new_der).hexdigest()
                previous_record=expected_records[rotating]
                epoch=previous_record['epoch']
                challenge_request={'op':'identityChallenge','slot':rotating,'expectedEpoch':epoch,'action':'stage','certificateFingerprint':new_fp}
                _,_,_,p=verify_identity(challenge_request,new_der,'rotated.key')
                new_key=p['publicKeyFingerprint']
                staged_epoch=str(int(epoch)+1)
                staged_record={**previous_record,'epoch':staged_epoch,'stagedFingerprint':new_fp,
                               'stagedPublicKeyFingerprint':new_key}
                def stage_rotation():
                    reply_lost=False
                    def attempt():
                        nonlocal reply_lost
                        current=leader()
                        if current is None:return None
                        status=call(current,'membership')
                        if status['last']!=status['commit'] or status['jointVoters'] or status['committedJoint']:return None
                        assert status['committedVoters']==full,status
                        actual=status['identityRegistry']['records'][rotating]
                        # A lost response can race with a committed stage. Only
                        # accept the exact expected credential and epoch in that case.
                        if reply_lost and actual==staged_record:return True
                        assert actual==previous_record,actual
                        signed=signed_identity_proof(current,challenge_request,new_der,'rotated.key','identityStage')
                        if signed is None:return None
                        _,proof=signed
                        stage={**proof,'slot':rotating,'expectedEpoch':epoch,'certificateFingerprint':new_fp,
                               'publicKeyFingerprint':new_key}
                        code,reply=api(current,stage,root_token)
                        if transient_proof_response(code,reply):
                            reply_lost=True
                            return None
                        assert code==202,(code,reply)
                        return True
                    until(attempt)
                stage_rotation()
                expected_records[rotating]=staged_record
                until(lambda:all(call(i,'membership')['identityRegistry']['records']==expected_records for i in nodes))
                activate={'op':'identityActivate','slot':rotating,'expectedEpoch':staged_epoch,'stagedFingerprint':new_fp}
                denied_on_leader(activate,alice_token,403)
                denied_on_leader(activate,root_token,409) # cannot activate a voting slot
                change(without)
                assert not call(rotating,'membership')['voting']
                stop(rotating);l=until(leader)
                denied_on_leader({**activate,'expectedEpoch':epoch},root_token,409)
                staged_record=expected_records[rotating].copy()
                activated_record={**staged_record,'epoch':str(int(staged_epoch)+1),'activeFingerprint':new_fp,
                                  'activePublicKeyFingerprint':new_key,'stagedFingerprint':'0'*64,
                                  'stagedPublicKeyFingerprint':'0'*64}
                p=propose_identity_transition(activate,staged_record,activated_record,without)
                expected_records[rotating]=activated_record
                until(lambda:all(call(i,'membership')['identityRegistry']['records']==expected_records for i in nodes))
                l=until(leader)
                assert call(l,'membership')['identityRegistry']['activeAllowedMask']==allowed
                assert call(l,'membership')['identityRegistry']['fixedAllowedMask']==allowed&~(1<<rotating)
                applied_completion(p,activate)
                denied_on_leader(activate,root_token,409)
                def matching_exports():
                    exports=[call(i,'recovery-checkpoint') for i in nodes]
                    if any('error' in e for e in exports):return None
                    if len({(e['currentTerm'],e['snapshot']) for e in exports})!=1:return None
                    return exports
                checkpoints=until(matching_exports)
                for e in checkpoints:
                    assert e['format']=='raftdb-recovery-checkpoint-v1'
                    assert set(e)=={'format','sourceSlot','currentTerm','snapshot'}
                    snap=json.loads(e['snapshot'])
                    assert snap['membership'][0]==without and snap['membership'][1]==0
                    assert not (snap['membership'][0]&(1<<rotating))
                    assert len(snap['identityRegistry'])==16933
                    assert snap['index']>=snap['membership'][2]
                assert {e['sourceSlot'] for e in checkpoints}==set(nodes)
                print('PASS: independently exported identical committed recovery checkpoints from stable voters')
                start(rotating) # old certificate still sees a stale learner journal
                old=call(rotating,'status')['commit']
                remaining=[i for i in nodes if i!=rotating]
                l=until(lambda:next((i for i in remaining if call(i,'status')['role']==2),None))
                assert call(l,'submit 107 '+command(7,1107))=={'accepted':107}
                until(lambda:all(call(i,'receipt 107') is not None for i in remaining))
                assert call(rotating,'receipt 107') is None and call(rotating,'status')['commit']==old
                stop(rotating)
                # The replacement has the intact excluded journal and the
                # staged key. An unrelated certificate must not start.
                peer_certificates[rotating]='candidate'
                reject(args(rotating),'neither active nor an eligible staged learner')
                peer_certificates[rotating]='rotated'
                for i in nodes:call(i,'compact')
                start(rotating)
                until(lambda:call(rotating,'membership')['identityRegistry']['records']==expected_records)
                assert not call(rotating,'membership')['voting']
                assert not call(rotating,'membership')['identityRegistry']['catchupOnly']
                until(lambda:receipt_all(107))
                l=until(leader)
                assert 'error' in call(l,'membership-propose '+str(full))
                current=call(l,'membership')
                promote_recovery(rotating,without,full,current['committedConfigIndex'])
                commit(108,8)
                stop(rotating);start(rotating)
                until(lambda:receipt_all(108))
                assert call(rotating,'membership')['identityRegistry']['localCredentialEnabled']
                # Once the new active credential has been persisted locally,
                # restarting with the old certificate cannot participate.
                stop(rotating);peer_certificates.pop(rotating)
                start(rotating)
                assert not call(rotating,'membership')['identityRegistry']['localCredentialEnabled']
                assert api(rotating,status_request,root_token)[0]==503
                stop(rotating);peer_certificates[rotating]='rotated';start(rotating)
                until(lambda:stable(full));until(lambda:receipt_all(108))
                print('PASS: controlled same-slot certificate activation, stale old credential isolation, retained-journal learner catch-up and explicit re-promotion')
                importer=os.getenv('RAFTDB_RECOVERY_IMPORTER')
                if importer:
                    import struct
                    l=until(leader)
                    lost=next(i for i in nodes if i!=l and expected_records[i]['epoch']=='1')
                    floor_mirror.mkdir(mode=0o700)
                    stop(lost)
                    mirrored.add(lost)
                    start(lost)
                    floor_names=[f'node{lost}.{suffix}' for suffix in ('hard-state','security-floor')]
                    stop(lost)
                    # Check normal startup can repair a missing record from
                    # the mirror when the database survives intact.
                    (identity/floor_names[0]).unlink()
                    start(lost)
                    assert all((identity/name).is_file() for name in floor_names)
                    recovery_time=None
                    def offline_env(now=None):
                        settings=env(slot=lost)
                        clock=recovery_time if now is None else now
                        if clock is not None:settings['RAFTDB_TEST_RECOVERY_TIME']=str(clock)
                        return settings
                    for cycle in range(2):
                        previous_epoch=expected_records[lost]['epoch']
                        previous_cert=expected_records[lost]['activeFingerprint']
                        previous_key=expected_records[lost]['activePublicKeyFingerprint']
                        previous_name=peer_certificates.get(lost,f'node{lost}')
                        replacement=f'recovered-{cycle}'
                        lost_mask=full&~(1<<lost)
                        # Lose the database and one complete set of slot
                        # records. Keep an old DB to test rollback.
                        stop(lost)
                        lost_registry_dir=identity if cycle==0 else floor_mirror
                        binding_name=f'node{lost}.identity'
                        for name in [binding_name,*floor_names]:
                            assert (identity/name).read_bytes()==(floor_mirror/name).read_bytes()
                            (lost_registry_dir/name).unlink()
                        lost_db=root/f'node{lost}.sqlite'
                        lost_backup=root/f'lost-{lost}.backup'
                        with sqlite3.connect(lost_db) as src, sqlite3.connect(lost_backup) as dst:src.backup(dst)
                        for suffix in ('','-wal','-shm','-journal'):
                            path=Path(str(lost_db)+suffix)
                            if path.exists():path.unlink()
                        reject(args(lost),'enrolled database missing')
                        runtime=os.getenv('RAFTDB_RECOVERY_RUNTIME','native')
                        recovery_args=[str(lost_db),str(lost),'3',str(port),runtime,str(certs)]
                        def offline(op,extra=(),ok=True,now=None,clock_step=None):
                            settings=offline_env(now)
                            if clock_step:settings['RAFTDB_TEST_RECOVERY_CLOCK_STEP']=clock_step
                            p=subprocess.run([importer,op,*recovery_args,*map(str,extra)],env=settings,capture_output=True,text=True,timeout=30)
                            if ok:
                                assert p.returncode==0,(p.returncode,p.stdout,p.stderr)
                                return json.loads(p.stdout)
                            assert p.returncode!=0,(p.stdout,p.stderr)
                            return p.stderr
                        change(lost_mask)
                        l=until(leader)
                        ssl('req','-newkey','rsa:2048','-nodes','-subj','/CN=Recovered node','-keyout',certs/(replacement+'.key'),'-out',certs/(replacement+'.csr'))
                        ssl('x509','-req','-in',certs/(replacement+'.csr'),'-CA',certs/'ca.pem','-CAkey',certs/'ca.key','-CAcreateserial','-days','2','-out',certs/(replacement+'.pem'))
                        def der_file(name):
                            return subprocess.run(['openssl','x509','-in',str(certs/(name+'.pem')),'-outform','DER'],capture_output=True,check=True).stdout
                        def sign_bytes(name,message):
                            return subprocess.run(['openssl','dgst','-sha256','-sign',str(certs/(name+'.key')),'-sigopt','rsa_padding_mode:pss','-sigopt','rsa_pss_saltlen:digest'],input=message,capture_output=True,check=True).stdout.hex()
                        recover_der=der_file(replacement)
                        recover_fp=hashlib.sha256(recover_der).hexdigest()
                        recover_req={'op':'identityChallenge','slot':lost,'expectedEpoch':previous_epoch,'action':'stage','certificateFingerprint':recover_fp}
                        proof_leader,challenge,verify,verified=verify_identity(
                            recover_req,recover_der,replacement+'.key')
                        recover_key=verified['publicKeyFingerprint']
                        previous_record=expected_records[lost].copy()
                        staged_record={**previous_record,'epoch':str(int(previous_epoch)+1),
                                       'stagedFingerprint':recover_fp,
                                       'stagedPublicKeyFingerprint':recover_key}
                        stage={'op':'identityStage','slot':lost,'expectedEpoch':previous_epoch,
                               'certificateFingerprint':recover_fp,'publicKeyFingerprint':recover_key}
                        p=propose_identity_transition(stage,previous_record,staged_record,lost_mask,
                                                     proof_request=recover_req,der=recover_der,
                                                     key=replacement+'.key')
                        expected_records[lost]=staged_record
                        until(lambda:all(call(i,'membership')['identityRegistry']['records']==expected_records for i in nodes))
                        staged=expected_records[lost]
                        operation={'op':'identityActivate','slot':lost,'expectedEpoch':staged['epoch'],'stagedFingerprint':recover_fp}
                        activated={**staged,'epoch':str(int(previous_epoch)+2),'activeFingerprint':recover_fp,
                                   'activePublicKeyFingerprint':recover_key,'stagedFingerprint':'0'*64,
                                   'stagedPublicKeyFingerprint':'0'*64}
                        activate_recovery(operation,staged,activated,lost_mask)
                        expected_records[lost]=activated
                        until(lambda:all(call(i,'membership')['identityRegistry']['records']==expected_records for i in nodes))
                        challenge=offline('--recovery-challenge')
                        assert challenge['slot']==lost and challenge['floors']['security']['epochs'][lost]==previous_epoch
                        assert challenge['floors']['security']['activeCertificates'][lost]==previous_cert
                        assert challenge['floors']['security']['activeKeys'][lost]==previous_key
                        exports=until(matching_exports)
                        checkpoint=exports[0];snap=json.loads(checkpoint['snapshot'])
                        assert snap['membership'][0]==lost_mask and not snap['membership'][1]
                        manifest=(b'RIR\x01'+bytes([lost,lost_mask])+bytes.fromhex(cluster_id)+bytes.fromhex(challenge['nonce'])+
                                  hashlib.sha256(checkpoint['snapshot'].encode()).digest()+hashlib.sha256(bytes(snap['identityRegistry'])).digest()+
                                  bytes.fromhex(recover_fp)+bytes.fromhex(recover_key)+struct.pack('>QQQIIII',int(previous_epoch)+2,challenge['issued'],challenge['expires'],snap['membership'][2],snap['index'],snap['term'],checkpoint['currentTerm']))
                        assert len(manifest)==238
                        def offline_tool(*args,now=None):
                            p=subprocess.run([importer,*map(str,args)],env=offline_env(now),capture_output=True,text=True,timeout=30)
                            assert p.returncode==0,(p.returncode,p.stdout,p.stderr)
                            return json.loads(p.stdout)
                        def private_checkpoint(e):
                            path=root/f"recovery-checkpoint-{e['sourceSlot']}.json"
                            path.write_text(json.dumps(e));path.chmod(0o600)
                            return path
                        generated=offline_tool('--recovery-manifest',private_checkpoint(checkpoint),lost,challenge['nonce'],challenge['issued'],challenge['expires'])
                        assert generated['manifest']==manifest.hex()
                        if cycle==0:
                            ssl('genpkey','-algorithm','RSA','-pkeyopt','rsa_keygen_bits:2048','-out',certs/'recovery-authority.key')
                            ssl('pkey','-in',certs/'recovery-authority.key','-pubout','-out',certs/'recovery-authority.pem')
                        votes=[]
                        for e in exports:
                            signer=e['sourceSlot'];name=peer_certificates.get(signer,f'node{signer}')
                            endorsement=offline_tool('--recovery-endorse',private_checkpoint(e),manifest.hex(),certs/(name+'.pem'),certs/(name+'.key'))
                            assert endorsement['slot']==signer and endorsement['certificateDer']==der_file(name).hex()
                            votes.append(endorsement)
                        bundle={'checkpoint':checkpoint,'manifest':manifest.hex(),'authoritySignature':sign_bytes('recovery-authority',manifest),'endorsements':votes}
                        bundle_path=root/'recovery-bundle.json'
                        def write_bundle(value):
                            bundle_path.write_text(json.dumps(value));bundle_path.chmod(0o600)
                        extra=[certs/'ca.pem',certs/(replacement+'.pem'),certs/(replacement+'.key'),certs/'recovery-authority.pem',bundle_path]
                        write_bundle({**bundle,'endorsements':votes[:1]})
                        assert 'authorization rejected' in offline('--recovery-import',extra,False)
                        assert not lost_db.exists()
                        write_bundle(bundle)
                        wrong_key=extra.copy();wrong_key[2]=certs/(previous_name+'.key')
                        assert 'authorization rejected' in offline('--recovery-import',wrong_key,False)
                        assert not lost_db.exists()
                        boundary='after-marker' if cycle==0 else 'after-rename'
                        interrupted_env=dict(offline_env(),RAFTDB_TEST_RECOVERY_INTERRUPT=boundary)
                        interrupted=subprocess.run([importer,'--recovery-import',*recovery_args,*map(str,extra)],env=interrupted_env,capture_output=True,text=True,timeout=30)
                        assert interrupted.returncode==86,(boundary,interrupted.returncode,interrupted.stdout,interrupted.stderr)
                        assert lost_db.exists()==(cycle==1)
                        if cycle==1:(identity/binding_name).unlink()
                        reject(args(lost),'pending recovery publication')
                        if cycle==0:
                            # The marker is durable but the authorization has
                            # not yet been consumed. Resume until the next
                            # interruption boundary, after floor fsync.
                            assert not read_mirrored_registry(lost)['challenge']['consumed']
                            interrupted=subprocess.run([importer,'--recovery-resume',*recovery_args],env=dict(offline_env(),RAFTDB_TEST_RECOVERY_INTERRUPT='after-floors'),capture_output=True,text=True,timeout=30)
                            assert interrupted.returncode==86,(interrupted.returncode,interrupted.stdout,interrupted.stderr)
                            assert read_mirrored_registry(lost)['challenge']['consumed']
                            assert not lost_db.exists()
                            reject(args(lost),'pending recovery publication')
                        pending=read_mirrored_registry(lost)['pending']
                        prepared=lost_db if lost_db.exists() else Path(pending['scratch'])
                        rebuild_time=challenge['expires']
                        saved_publication=prepared.read_bytes() if cycle==1 else None
                        # Alter one byte and confirm continuation rejects the
                        # changed file without removing the startup fence.
                        with prepared.open('r+b') as f:
                            f.seek(100);original_byte=f.read(1);f.seek(100);f.write(bytes([original_byte[0]^1]))
                        assert 'changed' in offline('--recovery-resume',ok=False)
                        if cycle==1:
                            damaged=lost_db.read_bytes()
                            assert 'cannot move an ambiguous or changed destination' in offline('--recovery-rebuild-challenge',ok=False,now=rebuild_time)
                            assert lost_db.read_bytes()==damaged and not Path(pending['scratch']).exists()
                        with prepared.open('r+b') as f:
                            f.seek(100);f.write(original_byte)
                        if cycle==0:
                            prepared.unlink()
                        else:
                            assert 'authorization expired' in offline('--recovery-resume',ok=False,now=rebuild_time-1,
                                                                       clock_step=f'after-directory-sync:{rebuild_time}')
                            assert lost_db.read_bytes()==saved_publication
                            assert read_mirrored_registry(lost)['pending']==pending
                            reject(args(lost),'pending recovery publication')
                            print('PASS: expiry after destination sync keeps the installed database fenced')
                        replacement_challenge=offline('--recovery-rebuild-challenge',now=rebuild_time)
                        assert not replacement_challenge['firstEnrollment']
                        fresh=offline_tool('--recovery-manifest',private_checkpoint(checkpoint),lost,
                                           replacement_challenge['nonce'],replacement_challenge['issued'],
                                           replacement_challenge['expires'],now=rebuild_time)['manifest']
                        fresh_votes=[]
                        for e in exports:
                            signer=e['sourceSlot'];name=peer_certificates.get(signer,f'node{signer}')
                            fresh_votes.append(offline_tool('--recovery-endorse',private_checkpoint(e),fresh,
                                                             certs/(name+'.pem'),certs/(name+'.key'),now=rebuild_time))
                        write_bundle({**bundle,'manifest':fresh,'endorsements':fresh_votes,
                                      'authoritySignature':sign_bytes('recovery-authority',bytes.fromhex(fresh))})
                        if cycle==1:
                            retained=Path(pending['scratch'])
                            assert replacement_challenge['retainedPath']==str(retained)
                            retained.touch(mode=0o600)
                            retained.write_bytes(saved_publication)
                            # A new conflicting scratch path must stop even a
                            # correctly signed rebuild without consuming it.
                            assert 'cannot move an ambiguous or changed destination' in offline('--recovery-rebuild',extra,False,now=rebuild_time)
                            assert retained.read_bytes()==lost_db.read_bytes()==saved_publication
                            assert not read_mirrored_registry(lost)['challenge']['consumed']
                            retained.unlink()
                            interrupted=subprocess.run([importer,'--recovery-rebuild',*recovery_args,*map(str,extra)],
                                                       env=dict(offline_env(rebuild_time),RAFTDB_TEST_RECOVERY_INTERRUPT='after-retain'),
                                                       capture_output=True,text=True,timeout=30)
                            assert interrupted.returncode==86,(interrupted.returncode,interrupted.stdout,interrupted.stderr)
                            assert not lost_db.exists() and retained.read_bytes()==saved_publication
                            assert read_mirrored_registry(lost)['pending']==pending
                            assert not read_mirrored_registry(lost)['challenge']['consumed']
                            reject(args(lost),'pending recovery publication')
                        result=offline('--recovery-rebuild',extra,now=rebuild_time)
                        recovery_time=rebuild_time
                        if cycle==1:
                            assert retained.read_bytes()==saved_publication
                            print('PASS: retained an exact previously published file across an interrupted rebuild')
                        else:
                            assert 'retainedPath' not in replacement_challenge
                            print('PASS: rebuilt an enrolled slot after its prepared database was lost')
                        assert read_mirrored_registry(lost)['pending'] is None
                        assert read_mirrored_registry(lost)==read_mirrored_registry(lost,floor_mirror)
                        assert all((identity/name).read_bytes()==(floor_mirror/name).read_bytes() for name in floor_names)
                        assert result=={'published':True,'slot':lost,'checkpointIndex':snap['index'],'voting':False,'networkStarted':False},result
                        assert lost_db.exists() and not (lost_db.stat().st_mode&0o077)
                        assert 'absent database' in offline('--recovery-import',extra,False)
                        # Prove the old backup now fails the independently
                        # advanced floors, even before the recovered node starts.
                        recovered_db=root/'recovered.saved'
                        lost_db.rename(recovered_db)
                        # A second publication with the consumed challenge must
                        # fail even if the destination has disappeared again.
                        assert 'challenge already consumed' in offline('--recovery-import',extra,False)
                        assert not lost_db.exists()
                        shutil.copy2(lost_backup,lost_db)
                        reject(args(lost),'hard-state floor rollback')
                        lost_db.unlink();recovered_db.rename(lost_db)
                        peer_certificates[lost]=replacement;start(lost)
                        assert not call(lost,'membership')['voting']
                        assert call(lost,'membership')['identityRegistry']['records']==expected_records
                        commit(109+2*cycle,9+2*cycle)
                        l=until(leader);current=call(l,'membership')
                        promote_recovery(lost,lost_mask,full,current['committedConfigIndex'])
                        commit(110+2*cycle,10+2*cycle)
                        stop(lost);start(lost);until(lambda:receipt_all(110+2*cycle))
                        print(f'PASS: missing database and all {lost_registry_dir.name} records, signed import and authenticated promotion')



        print('PASS: authenticated dynamic Raft processes, learner snapshot, 3→4→5 voters, minority rejection, failover, removal/rejoin, persisted membership, bootstrap mismatch and historical recovery')
    finally:
        for i in list(nodes):stop(i)

