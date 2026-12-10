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

Point reads accept a key and optional valid time and revision. Entity roots in the same GraphQL operation share those coordinates and run with their nested relationships in one fenced Raft read. Current point reads use current read permissions. Supplying a historical coordinate applies history permission at each hop. The catalog's `shapes` field exposes imported SHACL metadata, including source graphs and declared cardinality.

Use `_history_order` to return effective-time segments at a selected recording revision. `from` is inclusive and `to` is exclusive. Leaving out `to` reads the open interval. Nested segments intersect the authorized parent's, relationship's and target's effective windows.

```graphql
query OrderHistory($key: ID!, $from: ValidTime!, $to: ValidTime, $after: String) {
  _history_order(key: $key, from: $from, to: $to, first: 20, after: $after) {
    nodes {
      _revision _validFrom _validTo total
      supplier_hlink(first: 20) { nodes { _validFrom _validTo label } hasNext nextCursor }
    }
    hasNext nextCursor
  }
}
```

Use `_page_supplier_hlink` inside a point result to page its authorized targets. A connection returns at most 64 items. Pass its `nextCursor` as the connection's `after` in the same selection, with the same principal, coordinates and page size. Each continuation keeps the original recording revision and reapplies current permissions at the parent, relationship and target. One operation accepts one continuation. An opaque cursor belongs to the gateway process that issued it. After a restart or if the gateway has evicted it, start from the first page.

Run `npm test` for scalar and schema tests. Run `python3 native-client-tests.py core-dist/raftdb-raft-local --ontology-graphql` from the repository root for the three-voter HTTPS test.

## Typed graph mutations

The generated `ontologyGraphWrite` mutation uses the published class and relationship IDs to define its inputs. Supply the active `schemaRevision`, the `dataRevision` you read, one effective interval, an idempotency key and up to eight edits. Each edit selects one generated field such as `create_order`, `correct_order`, `connect_supplier_hlink` or `disconnect_supplier_hlink`. Provide a source for edge edits.

Creation inputs enforce required properties and reuse the exact scalar codecs. Correction fields are optional, with explicit null clearing an optional property. The resolver submits one Raft command for the whole graph. The returned receipt identifies the committed revision and retains the same request ID and revision on retry. Inspect the ontology catalog documentation for the wire contract and effective-interval checks.

## Generated TypeScript client

Save the authenticated GraphQL schema response from `/v1/graphql/TENANT/CATALOG/VERSION/schema` and generate the SDK against that exact path. The generated module uses the platform Fetch API and requires no runtime GraphQL package.

```sh
node generate-sdk.mjs model.graphql /v1/graphql/A/trade/v1 trade-client.ts
```

```ts
const db = new RaftDBGraphQLClient({
  endpoint: "https://db.example.test/v1/graphql/A/trade/v1",
  token: getAccessToken,
});
const order = await db.find_order({
  key: "order-1",
  revision: "421",
  at: "2026-03-04T11:00:00.123Z",
  select: { total: true, supplier_hlink: { label: true } },
});
```

Use `include` to select the entity's scalar fields alongside nested relationships. Generated result types preserve nullable fields and the selected shape. Decimal, big integer, bytes, temporal and revision scalars retain their exact string encodings in requests and responses. The client exposes `write` with typed mutation inputs when the schema declares an atomic graph mutation.

`history_<class>` accepts an effective interval, optional recording revision and page size. Pass the returned `nextCursor` as `after` with the same scope, window, page size and selection. For a nested paginated field, use `{ $page: { first: 20, after }, select: { nodes: { _key: true }, nextCursor: true } }` in its selection. The server checks authorization on every continuation.

An SDK remains pinned to its generated tenant, catalog and version. Supply `reviewedConsumer` to opt into a compatible read migration. The adapter checks the consumer's current completed review against the stable IDs, physical bindings, field types, relationships and shapes of both published versions on each read. An explicitly pinned read before the migration still uses the original version. A reviewed compatibility client allows reads. Generate the new client for writes and for reviewed mappings that replace stable IDs.
