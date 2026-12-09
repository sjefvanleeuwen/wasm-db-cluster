from pathlib import Path
import base64
import os

frontend = Path(__file__).resolve().parent
root = frontend.parent
s = (frontend / 'template.html').read_text()
for marker, file in [
    ('DURABILITY_RUNTIME', 'durability.js'),
    ('CLOCK_RUNTIME', 'clock.js'),
    ('RAFT_RUNTIME', 'runtime.js'),
    ('DB_PROVIDERS', 'providers.js'),
    ('STATE_MACHINE_RUNTIME', 'state-machine.js'),
    ('TEMPORAL_RUNTIME', 'temporal.js'),
    ('SQL_RUNTIME', 'temporal-sql.js'),
    ('SECURITY_RUNTIME', 'security.js'),
    ('SPILL_RUNTIME', 'spill-operators.js'),
    ('QUERY_KERNEL_RUNTIME', 'query-kernel.js'),
    ('ALGEBRA_RUNTIME', 'algebra.js'),
    ('INTEGRITY_RUNTIME', 'integrity.js'),
    ('SECURE_SQL_RUNTIME', 'secure-sql.js'),
    ('DB_RUNTIME', 'database.js'),
    ('PROVIDER_TESTS', 'provider-tests.js'),
    ('RAFT_TESTS', 'tests.js'),
    ('DB_TESTS', 'db-tests.js'),
    ('TEMPORAL_TESTS', 'temporal-tests.js'),
    ('RECOVERY_TESTS', 'recovery-tests.js'),
    ('SQL_TESTS', 'sql-tests.js'),
    ('SECURITY_TESTS', 'security-tests.js'),
    ('ALGEBRA_TESTS', 'algebra-tests.js'),
    ('PHASE23_TESTS', 'phase23-tests.js'),
    ('INCREMENT_TESTS', 'increment-tests.js'),
    ('QUERY_COMPILER', 'query-compiler.js'),
    ('GATEWAY_INCREMENT_TESTS', 'gateway-increment-tests.js'),
    ('PLANNING_INCREMENT_TESTS', 'planning-increment-tests.js'),
    ('OPTIMIZER_TESTS', 'optimizer-tests.js'),
    ('SPILL_TESTS', 'spill-tests.js'),
    ('PHASE3_FINAL_TESTS', 'phase3-final-tests.js'),
    ('SCALE_TESTS', 'scale-tests.js'),
    ('QUERY_KERNEL_TESTS', 'query-kernel-tests.js'),
]:
    key = '/* ' + marker + ' */'
    assert s.count(key) == 1, key
    source = root / 'reference' / file
    s = s.replace(key, (source if source.is_file() else root / file).read_text())
assert s.count('STATE_MACHINE_BASE64') == 1
s = s.replace('STATE_MACHINE_BASE64', base64.b64encode((root / 'core-dist/state-machine.wasm').read_bytes()).decode())
assert s.count('QUERY_KERNEL_BASE64') == 1
s = s.replace('QUERY_KERNEL_BASE64', base64.b64encode((root / 'core-dist/query-kernel.wasm').read_bytes()).decode())
assert s.count('RAFT_BASE64') == 1
s = s.replace('RAFT_BASE64', base64.b64encode((root / 'core-dist/raft-node.wasm').read_bytes()).decode())
(root / 'dist').mkdir(exist_ok=True)
(root / 'dist/reference.html').write_text(s)
if os.environ.get('RAFTDB_REFERENCE_AS_DEFAULT') == '1':
    (root / 'dist/index.html').write_text(s) # explicit legacy-only packaging
