# RaftDB — pluggable SQLite providers

Three independent C++ Raft WASM instances communicate through the existing virtual WebSocket network. Each node has a separate logical SQLite database. SQL.js and official SQLite adapters implement the same contract; the replicated state machine has no dependency on either engine. A separate native Node.js SQLite provider is supplied for headless tests and future host integration.

## Browser
Open index.html in a browser with access to cdn.jsdelivr.net. SQL.js 1.13.0 is selected by default; if it fails to load, choose another provider and retry. Provider choice is at initialization, not a live state migration. The dashboard includes sample inventory, replicated insert/update/delete/transfer operations, local read-only query explorer, per-replica SQLite export, protocol trace, pause/step, crash/recovery and partition demo. A write is applied only once the Raft log is committed. A local replica read may be stale.

For offline use, install npm dependencies and copy the pinned SQL.js artifacts:

```
npm install
mkdir -p vendor/sqljs
cp node_modules/sql.js/dist/sql-wasm.js node_modules/sql.js/dist/sql-wasm.wasm vendor/sqljs/
python -m http.server 8000
```

Open http://localhost:8000. For the official adapter, obtain the official SQLite WASM distribution from https://www.sqlite.org/download.html and extract its jswasm directory into vendor/official (including sqlite3.js and sqlite3.wasm); the loader prefers those files when served over HTTP. The vendor binaries are NOT bundled because downloads were blocked. For a different official version ensure its API is compatible.

## Contract
`DatabaseProvider` has `name` and `create(nodeId)`, returning a synchronous `DatabaseConnection`: `exec(sql)`, `run(sql,...params)`, `all(sql,...params)`, `export(): Uint8Array`, `close()`. Initialization of WASM libraries happens outside the provider. See providers.js and native-provider.js. `database.js` owns the deterministic inventory transaction logic, audit/deduplication and Raft commit event handling. The adapters never see Raft RPCs. Existing network provider and WASM binary are unchanged.

## Tests
`npm run test:native` (Node.js 22.16+) runs 37 tests against native SQLite + real Raft WASM, without dependencies. Verified 37/37. `npm test` executes the same suite using SQL.js WASM after npm install. `npm run test:official` executes it using the optional official WASM dependency. Those two dependency-specific suites and live browser operation could not be verified in this environment because the WASM dependencies were unavailable. The HTML JavaScript syntax was checked with Node. The browser has a Run all 37 tests button. `test-results-native.txt` contains actual results; `test-results-sqljs.txt` records the missing dependency error, not a failed consensus test.

## Limits
Three logical databases share the loaded SQLite WASM engine instance in the browser, but not database contents. Each Raft node has its own WASM instance/memory. Native provider creates separate temporary SQLite files and removes them on close; crash/recovery in the lab preserves process memory. No durable Raft state, snapshots, arbitrary SQL writes, linearizable reads, live provider migration, or unlimited log (256 entries). A native production adapter requires persistence, error recovery and a real network host. SQL.js and official SQLite browser integration are implemented but unverified.

## GitHub Pages
The Actions workflow builds and tests the project and publishes the dashboard. In Settings → Pages select GitHub Actions as the source.

### CI and deployment
Run `npm install`, `npm run build`, `npm test` and `npm run test:native`. The generated `dist/` contains the dashboard and locally hosted SQL.js WASM artifacts. The CI browser test blocks all external requests, tests sample data, partition recovery, and the 37 in-browser tests. The official SQLite provider remains available; to test it locally install a compatible `@sqlite.org/sqlite-wasm` version separately. The Pages site is a public in-browser demo, not a hosted persistent database service.
