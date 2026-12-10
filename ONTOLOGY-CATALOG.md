# Versioned ontology catalog

The authenticated `POST /v1/execute` endpoint accepts catalog commands on native Raft and the WASI guest. Supply your tenant with each operation. RaftDB checks that it matches your current replicated identity. The authenticated principal supplies the author, validator, reviewer and publisher. Each write requires an idempotency key `ik`. A successful write response means the command committed and applied.

Tenant security administrators can perform catalog operations for their own tenant. Grant `ontology-author` to create, upload and validate drafts, `ontology-reviewer` to approve them, and `ontology-publisher` to publish them. These roles can read drafts and publications within their tenant. `ontology-reader` grants access to publications. Reads use a current quorum fence and the current identity even when requesting an older revision.

Enable catalog writes after all replicas have upgraded to a build that supports the new replicated commands.

## Publishing

1. Call `ontologyDraft` with `tenant`, `draft`, `catalog`, `version`, `source` and `parts`. The source is an opaque reference to the original publication artifact. Each draft ID identifies one candidate for an immutable version.
2. Encode the JSON document as UTF-8 bytes and divide it into 1–512 chunks of at most 96 bytes. Send each chunk with `ontologyPart` and the fields `tenant`, `draft`, zero-based `index`, and lowercase `hex`. Chunks can arrive out of order. An identical chunk can be sent again. Use a fresh draft ID when changing a chunk's content.
3. Call `ontologyValidate` with `tenant` and `draft`. It validates the complete definition, reference targets and stable term IDs. After validation, `ontologyDraftStatus` returns the complete document for review. Before validation, it returns metadata and the number of parts received.
4. Approve with `ontologyReview` and publish with `ontologyPublish`, each with `tenant` and `draft`. Publication adds the whole definition and term identity records in one replicated transaction. A matching repeat returns the original `publicationRevision`. A different definition or source for the same catalog version returns a conflict.
5. Call `ontologyGet` with `tenant`, `catalog`, and `version`. Optionally supply the recorded Raft `revision` to see whether that version had already been published. A tenant can keep querying an older version after publishing a new one.

The command envelope must fit the existing 511-byte Raft limit after the gateway adds the authenticated actor and timestamp. Use a new idempotency key to retry a request that was rejected and that you have since corrected.

## Definition

```json
{
  "classes": [
    {"id": "order", "name": "Purchase order"},
    {"id": "supplier", "name": "Supplier"}
  ],
  "properties": [
    {"id": "delivery-date", "name": "Delivery date", "class": "order", "type": "date"}
  ],
  "relationships": [
    {"id": "supplied-by", "name": "Supplied by", "source": "order", "target": "supplier"}
  ],
  "rules": []
}
```

Term IDs are unique across the four lists within a tenant's catalog. The catalog preserves an ID's kind and binding across publications, including the owner and type of a property, the endpoints of a relationship, or the children and parents of a rule. Labels can change under the same ID. A rule has `id`, `kind`, `child` and `parent`. The supported declarations are `subclass` between classes and `subproperty` between relationships. Property declarations support `string`, `integer`, `boolean`, `number`, `bigint`, `decimal`, `bytes`, `date`, `time`, `instant` and `zone`.
