# Exact values in the shared query engine

RaftDB can carry exact scalar values in temporal facts using a versioned JSON representation. For example, an amount with two fractional digits is:

```json
{"$raftdb.scalar/v1":{"type":"decimal","value":"0.10"}}
```

Send these values as strings inside the wrapper. A conversion to a JSON number before sending can lose digits. To validate the wrappers in a new temporal write, set `"valueFormat":"raftdb-scalar/v1"` on the `temporal` or `secWrite` command. Ordinary JSON and older journals retain their representation. In an untyped write, an object that does not match the complete, valid wrapper remains ordinary JSON. An exact match opts the value into typed query comparisons.

| Type | Encoded value |
|---|---|
| `bigint` | Signed integer with up to 128 digits and no leading zeros |
| `decimal` | Signed base-10 number with up to 128 digits, including up to 64 fractional digits. Fractional trailing zeros preserve the supplied scale. Exponents are outside this format. |
| `bytes` | Canonical padded Base64 with up to 4,096 decoded bytes. Joins and ordering compare the byte values. |
| `date` | Gregorian `YYYY-MM-DD` from year 0001 through 9999 |
| `time` | Local `HH:MM:SS` with up to nine fractional digits |
| `instant` | UTC `YYYY-MM-DDTHH:MM:SSZ` with up to nine fractional digits before `Z`. The current profile excludes leap seconds. |
| `zone` | A name such as `Europe/Amsterdam`. The name alone establishes no offset or transition rules. |

Temporal snapshots preserve the wrapper and its original decimal scale or time precision. A missing property stays absent and an explicit `null` stays null. The validity coordinates of the query still use UTC milliseconds. A timestamp stored inside a row is a property with its own precision.

The shared query engine supports typed equality, filters, ordering and joins. Comparison uses the exact value within a type. For example, decimals `0.1` and `0.10` join as equal, while the two encodings remain distinct in stored history. A `bigint` is a distinct type from an ordinary JSON number. Existing row and columnar aggregation can group these values and count rows. Legacy numeric aggregates report an error when passed an exact typed operand.

Calendar dates compare in Gregorian date order and are not shifted by a zone. Local times compare as wall-clock values; fractional trailing zeros do not affect equality, so `01:02:03.1` and `01:02:03.100` compare as equal. A local time has no offset by itself. Use `resolveZone` with a pinned rule set to resolve it to an instant; UTC instants compare as absolute UTC values.

A `project` field can compute exact `add`, `subtract`, or `multiply`. Each operand selects an input field through `{"field":"amount"}` or provides a tagged value through `{"value":...}`. Both operands must be decimals or both must be bigints. A null operand returns null. Decimal addition and subtraction keep the larger input scale, and multiplication adds the scales. An operation that exceeds the precision, scale, or query work limit returns an error.

```json
{
  "op":"project",
  "input":{"op":"scan","table":"invoices"},
  "fields":[{"as":"total","compute":{"op":"add","left":{"field":"net"},"right":{"field":"tax"}}}]
}
```

The restricted SELECT compiler uses the same query engine. For instance, pass the wrapper for bigint `9007199254740993` as the parameter in `SELECT name FROM accounts WHERE externalId = ? ORDER BY name`. The separate managed SQLite scratch SQL path retains its existing SQL value types.

Existing command and result size limits still apply. In particular, a Raft command must fit into its replicated payload, even when a value fits the standalone typed value limit.

## Resolve a local schedule with pinned rules

Use the `resolveZone` projection function with typed date, time and zone operands. Supply the selected version of the named zone's transition rules. The query returns the original date, local time and zone, the rule version, the offset in seconds, and the resolved UTC instant at the supplied fractional precision.

```json
{
  "as":"occurrence",
  "compute":{
    "op":"resolveZone",
    "date":{"field":"startDate"},
    "time":{"field":"startTime"},
    "zone":{"field":"startZone"},
    "fold":"later",
    "rules":{
      "zone":"Europe/Amsterdam",
      "version":"2024a",
      "fromUtc":"2024-01-01T00:00:00Z",
      "toUtc":"2025-01-01T00:00:00Z",
      "initialOffsetSeconds":3600,
      "transitions":[
        {"at":"2024-03-31T01:00:00Z","offsetSeconds":7200},
        {"at":"2024-10-27T01:00:00Z","offsetSeconds":3600}
      ]
    }
  }
}
```

The rule payload accepts up to 512 ordered, whole-second UTC transitions within the stated half-open coverage interval. If a local time appears twice, choose `earlier` or `later`. The default `reject` reports ambiguity. A local time skipped by a forward transition produces an error. Conversion also requires enough rule coverage on both sides to account for every supported offset. A missing or mismatched rule payload produces an error. This makes conversion independent of the host time-zone database. The example uses the EU rules from the pinned [IANA 2024a data](https://data.iana.org/time-zones/tzdb-2024a/europe).

