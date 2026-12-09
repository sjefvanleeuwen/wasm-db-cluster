from pathlib import Path
root = Path(__file__).resolve().parent.parent
s = (root / 'frontend/template.html').read_text()
# Reuse original page structure and CSS, but none of its database JS.
s = s.split('</main><script>',1)[0] + '</main>\n<script src="raftdb-unified.js"></script>\n<script src="unified-host.js"></script>\n<script src="dashboard.js"></script>\n</body></html>\n'
s = s.replace('Three replicas · C++ Raft WASM · SQLite WASM','Three replicas · Unified C++ Raft / SQLite WASM')
s = s.replace('<option value="sqljs" selected>SQL.js WASM</option><option value="official">Official SQLite WASM</option>','<option value="unified" selected>Unified C++ / SQLite WASM</option>')
s = s.replace('<p><a href="unified.html">Open default unified C++ / SQLite WASM engine</a> · This dashboard remains the reference implementation.</p>','<p class="small"><a href="unified.html">Compact unified console</a> · <a href="reference.html">Legacy reference dashboard / 186 tests</a></p>')
s = s.replace('Loading SQL.js WebAssembly…','Loading unified C++ WebAssembly…')
s = s.replace('Opening a named local cluster replaces the current ephemeral session. A previously saved namespace is resumed; a new name creates fresh storage. Browser quota and storage clearing can cause data loss.','Opening a named local cluster replaces the current ephemeral session. Committed changes are periodically checkpointed to IndexedDB; restart flushes a checkpoint. This is not per-commit crash durability. Browser quota and storage clearing can cause data loss. Legacy namespaces are separate.')
s = s.replace('Run all 186 tests','Run unified engine checks').replace('Runs the original Raft tests and database tests against fresh instances. Does not change the live cluster.','Runs live C++ WASM integration checks against fresh replicas; does not change the current cluster. The 186 legacy regression tests remain available on the reference dashboard.')
# Add a native algebra/SELECT console without moving existing panels.
s = s.replace('<div class="cols"><section class="panel"><h2>Protocol traffic', '''<section class="panel"><h2>Temporal SELECT / C++ query compiler</h2><p>Execute a parameterized SELECT against the selected local replica and temporal revision above.</p><textarea id="select" rows="2" style="width:100%;background:#0d1622;color:var(--text);border:1px solid var(--line);border-radius:8px;padding:10px;font:14px monospace">SELECT sku, quantity FROM inventory ORDER BY quantity DESC</textarea><div class="row"><label>Parameters<input id="params" value="[]"></label><button id="execute">Execute SELECT</button><button id="compile">Show compiled plan</button></div><pre id="output"></pre></section><div class="cols"><section class="panel"><h2>Protocol traffic''')
s = s.replace('<strong>2 / 3</strong>', '<strong id="quorum-count">2 / 3</strong>')
s = s.replace('<button id="compact">Compact applied logs</button>', '<button id="compact">Compact applied logs</button><button id="add-node">+ Add node</button><label>Remove follower<select id="remove-target"></select></label><button id="remove-node">Remove node</button><button id="resume-membership" disabled>Resume membership change</button><span id="membership-status" class="small muted"></span>')
s = s.replace('Three replicas · Unified C++ Raft / SQLite WASM','Dynamic replicas · Unified C++ Raft / SQLite WASM')
s = s.replace('grid-template-columns:repeat(3,minmax(0,1fr))','grid-template-columns:repeat(auto-fit,minmax(250px,1fr))')
assert 'id="network"' in s and 'id="nodes"' in s and 'id="tests"' in s and 'dashboard.js' in s
assert 'DURABILITY_RUNTIME' not in s and 'installStateMachine' not in s
(root / 'dist/index.html').write_text(s)
