# RaftDB bitemporal data model

TemporalStore is a provider-neutral logical data layer. Every fact has a relation, entity key, JSON value, valid-time interval [valid_from,valid_to), and transaction-time interval [tx_from,tx_to). Ends are exclusive; NULL means infinity. Valid time is signed UTC epoch milliseconds or ISO 8601 with explicit timezone. Transaction time is the committed Raft log index. A replicated, host-proposed timestamp is clamped monotonically during application; it is a recorded UTC label, not a physical commit timestamp. No clock is read while applying. Ties are ordered by log index.

Default reads mean valid now and latest locally applied data transaction. asOf is an exact log index, 0 means initial empty state, and indexes beyond local latest data transaction are rejected. knownAt maps UTC to the latest local recorded transaction at or before it; same-timestamp commits are included together. Raft no-ops may leave gaps. Reads are local, not linearizable.

A correction closes overlapping previous beliefs in system time, preserves their unaffected valid-time fragments, and inserts the correction. Deletion performs the same surgery without inserting a replacement. Prior beliefs remain queryable. Deletions are recorded in the existing command audit. SQLite writes and deduplication are atomic; minority writes never create temporal versions.

## Example

```javascript
const leader = cluster.leaders()[0];
cluster.submitTemporal(leader, [{
  op:'set', table:'prices', key:'SKU-01',
  from:'2025-01-01T00:00:00Z', value:{price:100,currency:'EUR'}
}]);
cluster.step(3500);
const t = cluster.databases[0].temporal;
const first = t.latest().tx;
cluster.submitTemporal(leader, [{
  op:'set', table:'prices', key:'SKU-01',
  from:'2025-02-01T00:00:00Z',to:'2025-03-01T00:00:00Z',
  value:{price:85,currency:'EUR'}
}]);
cluster.step(3500);
t.query({table:'prices'}); // valid now, latest knowledge
t.query({table:'prices',validAt:'2025-02-15T00:00:00Z',asOf:first}); // 100
t.query({table:'prices',validAt:'2025-02-15T00:00:00Z'}); // 85
t.query({table:'prices',validAt:'2025-02-15T00:00:00Z',knownAt:'2026-12-09T00:00:00Z'});
t.during({table:'prices',from:'2025-01-01T00:00:00Z',to:'2025-04-01T00:00:00Z'});
t.history('prices','SKU-01');
t.timeline();
t.relations();
t.diff({table:'prices',validAt:0,asOf:0},{table:'prices',validAt:0});
```

Use op delete to remove a fact over an interval. Missing from defaults to recorded time; missing to means unbounded. Finite to requires explicit from. Up to eight distinct entities per transaction, within 511-byte serialized command limit. Inventory put/adjust/delete/transfer automatically populate temporal inventory history; generic writes cannot bypass that legacy projection. Retroactive inventory correction is not exposed through the legacy API.

The structured query interface is independent of future temporal SQL/SPARQL adapters. Point-in-time selection, interval overlap, historical versions and snapshot diffs are supported. Interval results return full stored intervals, not clipped intervals. Snapshot results hide future system-time closure metadata; history shows actual closures. Managed typed relational tables and SQL joins/aggregates over bitemporal snapshots are now available through TemporalSQL (see TEMPORAL-SQL.md). Interval-valued relational algebra and temporal foreign-key constraints remain outstanding. This does not transparently version arbitrary SQLite tables or SQL statements. Internal SQL writes must not bypass replication.

Original 37 tests plus 14 temporal tests run per provider. See RECOVERY.md for optional durable recovery and log compaction; the retained suffix is bounded to 256 entries and snapshots to 16 MiB. No persisted database migration is supplied. Exported SQLite files contain temporal tables, but restoring full Raft history from them is not implemented. A production host should supply trusted time or hybrid logical clocks. Official SQLite WASM adapter remains unverified.
