# RaftDB GraphQL

The adapter generates a GraphQL API from one published and adopted ontology version. Start it with Node 20 or later from this directory. Set `RAFTDB_HTTPS_ORIGIN` to the RaftDB HTTPS gateway and `RAFTDB_HTTPS_CA` to its PEM certificate authority if the gateway uses a private CA.

```sh
npm ci
RAFTDB_HTTPS_ORIGIN=https://db.example.test:8443 RAFTDB_HTTPS_CA=cluster-ca.pem npm start
```

The adapter listens on loopback port 8081 by default. Change it with `RAFTDB_GRAPHQL_PORT`. It forwards the caller's bearer credential to RaftDB. Publish the ontology and adopt its schema before requesting `GET /v1/graphql/TENANT/CATALOG/VERSION/schema` or posting a JSON GraphQL request to `/v1/graphql/TENANT/CATALOG/VERSION`. Both require current access to the catalog.

```graphql
query Purchase($id: ID!, $known: Revision, $effective: ValidTime) {
  _catalog { id version publicationRevision schemaRevision }
  order(key: $id, revision: $known, at: $effective) {
    _key
    _revision
    total
    supplier_hlink { label }
  }
}
```

The sample uses class ID `order` and relationship ID `supplier-link`. Stable IDs provide API names. A hyphen escapes as `_h`, an underscore as `_u`, and an initial digit has prefix `_n`. The catalog exposes the readable labels. A required scalar or single-valued relationship remains nullable on reads because historical facts and the caller's permissions affect what the API can return.

`Revision` is a decimal string. `ValidTime` is a UTC timestamp with up to three fractional digits. Business properties use their own codecs, including nanosecond `Instant` and `LocalTime` and string-encoded `BigInt` and `Decimal`. The `_scheduledOccurrence` query resolves an authorized row's date, time and zone properties with explicit transition rules and an optional fold choice. It returns both the original named zone and the resolved instant with their original precision.

Point reads accept a key and optional valid time and revision. Entity roots in the same GraphQL operation share those coordinates and run with their nested relationships in one fenced Raft read. Current point reads use current read permissions. Supplying a historical coordinate applies history permission at each hop. The catalog's `shapes` field exposes imported SHACL metadata, including source graphs and declared cardinality. Interval queries, pagination and atomic nested mutations are tracked in the Phase 6 roadmap.

Run `npm test` for scalar and schema tests. Run `python3 native-client-tests.py core-dist/raftdb-raft-local --ontology-graphql` from the repository root for the three-voter HTTPS test.
