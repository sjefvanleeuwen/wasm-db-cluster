# Automatic temporal SQL over managed SQLite tables

Every managed table is temporal by default. Ordinary SQL is executed once on an isolated SQLite snapshot at a chosen valid time and revision. The leader submits deterministic row changes and an expected revision to Raft; replicas apply the same changes atomically or reject a stale revision. No arbitrary SQL or random/time functions are executed independently on replicas. Table definitions are versioned in the reserved SqlSchema relation. SQLite validates regular table constraints, including across current validity boundaries when a patch is applied.

```javascript
const s = cluster.sql(cluster.leaders()[0]);
s.execute('CREATE TABLE products(id INTEGER PRIMARY KEY, name TEXT, price INTEGER)');
cluster.step(3500);
s.execute('INSERT INTO products VALUES(?,?,?)',[1,'Widget',100],{validFrom:'2025-01-01T00:00:00Z'});
cluster.step(3500);
const first = cluster.databases[0].temporal.latest().tx;
s.execute('UPDATE products SET price=85 WHERE id=1',[],{validFrom:'2025-02-01T00:00:00Z',validTo:'2025-03-01T00:00:00Z'});
cluster.step(3500);
s.query('SELECT * FROM products',[],{validAt:'2025-02-15T00:00:00Z',asOf:first}); // old knowledge
s.query('SELECT * FROM products',[],{validAt:'2025-02-15T00:00:00Z'}); // corrected knowledge
s.query('SELECT COUNT(*) AS n FROM products'); // now / latest applied
```

SELECT and read-only WITH support ordinary SQLite joins, aggregates, sorting, subqueries and parameters on a materialized point-in-time database. INSERT, UPDATE, DELETE, REPLACE and CREATE TABLE use the managed write API. Explicit primary keys (including composite keys), regular scalar values and BLOBs are supported. Schema creation is versioned by transaction time. Historical reads may see an earlier schema. Generic relation writes cannot bypass managed table constraints. Existing inventory writes keep their own API; inventory is included as a read-only temporal SQL relation.

## Limits

This is not a transparent adapter for every possible SQLite statement or existing arbitrary database file. Single statements only; no arbitrary schema import, ALTER/DROP, views, triggers, virtual tables, AUTOINCREMENT, generated columns, foreign keys, user-defined functions or multi-statement transactions through SQL. DDL identifiers are simple names and nondeterministic DDL constraints are disallowed. SQLite values must fit the safe JS numeric range. The existing Raft command budget is 511 serialized bytes and up to eight changed entities; oversized writes are rejected rather than split into non-atomic commands. Constraint validation materializes snapshots at up to 512 boundaries. SQL is for trusted local application users; this is not an untrusted SQL sandbox. Query execution uses scratch databases and is not an optimized storage-native planner. Reads are local and may lag.

Snapshots and log compaction retain schema, versions, audit, and request deduplication. No temporal history is discarded. See RECOVERY.md. Hybrid logical timestamps supplement exact Raft index ordering; knownHlc can resolve exact physical/logical time labels. Production clocks still require synchronization/monitoring and authenticated hosts.

## Tests

Eleven new SQL tests per provider cover ordinary CRUD, historical joins/aggregates, corrections and future facts, constraints, deterministic replication of random expressions, stale revisions, generic bypass prevention, schema history, composite keys, BLOBs, compaction, and statement restrictions. Browser CI runs the SQL time travel demo, compaction and localStorage persistence across reload; native CI runs file persistence across processes.
