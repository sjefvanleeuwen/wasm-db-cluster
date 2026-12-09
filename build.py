from pathlib import Path
import base64
p=Path(__file__).parent
s=(p/'template.html').read_text()
for marker,file in [('RAFT_RUNTIME','runtime.js'),('DB_PROVIDERS','providers.js'),('DB_RUNTIME','database.js'),('PROVIDER_TESTS','provider-tests.js'),('RAFT_TESTS','tests.js'),('DB_TESTS','db-tests.js')]:
    key='/* '+marker+' */'
    assert s.count(key)==1, key
    s=s.replace(key,(p/file).read_text())
s=s.replace('RAFT_BASE64',base64.b64encode((p/'raft-node.wasm').read_bytes()).decode())
(p/'index.html').write_text(s)
