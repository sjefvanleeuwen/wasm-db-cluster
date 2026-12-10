# RaftDB vault design

The vault stores secret versions and key references for a tenant. It relies on the authenticated Raft gateway, the committed identity and policy registries, and a key provider administered outside the database. A database operator can back up replicated ciphertext. Access to plaintext requires a current authorization decision and access to the configured key provider.

| Surface | Required behavior |
|---|---|
| Client and gateway | Keep request and response bodies out of diagnostics. Authenticate with the gateway's verified issuer and audience. Reject a tenant that differs from the caller's current identity. Require a live quorum before returning plaintext or dispatching a key operation. |
| Native host and Wasmer sidecar | Decrypt inside the trusted host only. Limit unmanaged copies of plaintext and dispose of transient buffers after use. The WASI guest receives the encrypted record, the provider key version and safe metadata. |
| Raft log, snapshots and backups | Persist ciphertext, wrapped data keys, immutable resource IDs, version metadata and audit records. Confirm writes after the encrypted record commits. Preserve durable receipts and audit history through leader changes. |
| Browser | Use synthetic fixtures for the demo. Browser clients that need real secrets use a trusted backend endpoint under their own identity. |
| Key provider | Keep wrapping keys outside the replicated database. Return the immutable key version used for wrapping. Reject unknown or revoked key versions and report an explicit service failure when a required key is unavailable. |

This design protects against disclosure from a stolen disk or backup when the provider keys are unavailable to the reader. A compromised trusted gateway or provider can expose plaintext that it is able to retrieve. An authorized caller can retain plaintext already returned. Revocation constrains later use. Restore assumes a trusted quorum and operator-provided cluster identity. Reconcile restored lifecycle metadata with the current provider key state before restoring decryption service.

## Resources and revisions

Use the immutable tuple `(cluster, tenant, resource, version)` as the secret's identity. A label can change independently. A replicated version records its creation revision, lifecycle state, ciphertext format, nonce, authentication tag, wrapped data key and provider key version. Lifecycle decisions have business validity and recording history. Each state change supplies the expected current resource version and an idempotency key.

Expose separate authorization decisions for metadata, create, retrieve, disable, revoke, rewrap and each cryptographic operation. A historical metadata read uses current policy and the history grant. Plaintext retrieval checks present-day policy, present-day lifecycle state, and the requested version's current eligibility. A version recorded as revoked remains unavailable to plaintext reads that select an older recording revision. Logs and receipts contain resource IDs, operation, outcome, verified actor, recording revision and provider key reference. They omit plaintext and provider credentials.

## Encryption and provider boundary

The first envelope profile uses AES-256-GCM with a new randomly generated data key for each secret version. It authenticates an unambiguous length-delimited representation of the cluster, tenant, resource and immutable version. The provider wraps the data key and returns the key version that was used. A rewrap changes only the wrapped key and the wrapping key version, and keeps the original ciphertext identity. [NIST SP 800-38D](https://csrc.nist.gov/pubs/sp/800/38/d/final) · [RFC 5116](https://www.rfc-editor.org/rfc/rfc5116)

The provider interface accepts key references and bounded byte strings. It supports generating a non-exportable signing key, wrapping and unwrapping a data key, signing and verifying, and reporting the immutable key version and availability. Production deployments bootstrap from an external key service or host protection. A local development provider uses a separately injected key. The Raft state machine applies deterministic ciphertext, metadata and audit records.

An audited read or signing operation first commits its authorization intent. The trusted host reconciles the provider operation and commits the completion. A lost response remains unresolved until reconciliation establishes its outcome. The leader checks current authorization and term before returning the result. Provider revocation, provider outage or loss of quorum produce a status distinct from a successful read.

## Recovery acceptance

- Restore a replica from a compacted snapshot and verify that plaintext retrieval depends on the configured provider and current policy.
- Reject ciphertext or wrapped keys copied across clusters, tenants, resources and secret versions.
- Verify that a revoked version is unavailable at older recording revisions and that audit and permitted metadata remain queryable.
- Retry an operation through leader loss using the original idempotency key. Verify one logical result and an explicit unresolved status when the provider result is unknown.
- Inspect the persisted log, replica database, snapshots and diagnostic output for fixture plaintext and provider credentials.

The host envelope primitive and its provider boundary are in `vault-envelope.h`. The development provider accepts externally supplied wrapping keys and uses AES Key Wrap with Padding. It retains key versions in memory for testing rotation and earlier reads. Run the standalone check with `clang++ -std=c++17 vault-envelope-test.cpp -lcrypto -pthread -o vault-envelope-test && ./vault-envelope-test`. [RFC 5649](https://www.rfc-editor.org/rfc/rfc5649)

The version 1 ciphertext record in `vault-record.h` has a format marker, length-prefixed identity strings, a big-endian unsigned version number, provider key version, 12-byte nonce, 16-byte tag, and length-prefixed wrapped key and ciphertext. The decoder rejects truncation, trailing bytes and fields beyond their declared bounds. Native and WASI can decode the same record without loading a provider.

The signing interface in `vault-signing.h` separates Ed25519 key generation, signing and verification. A provider identifies the key by its cluster, tenant, resource and immutable version. The development implementation keeps the private key in its OpenSSL key object and returns only the public key for independent verification.

The host-only `vault-pkcs11-provider.h` uses a configured PKCS#11 module and an explicitly selected token serial. It stores versioned AES-256 wrapping keys as non-exportable token objects and creates data-key objects only for the current session. Provider versions are allow-listed by the trusted host configuration. Its SoftHSM integration test verifies persistent token keys, protected attributes, concurrent authenticated sessions, reopening, rewrapping, retired-key rejection and tamper rejection. It also restores a pre-encryption copy of the test token in an isolated SoftHSM configuration and opens both the original and rewrapped records. This is a software regression for key-state restoration, not a production token-backup method; hardware backups must follow the selected HSM vendor's supported process. PKCS#11 token login is shared across sessions; a second provider accepts `CKR_USER_ALREADY_LOGGED_IN` while still rejecting other authentication failures. Run the integration with `bash vault-pkcs11-test.sh <compiled-test-driver>` after compiling `vault-pkcs11-test.cpp` with the PKCS#11 headers, `-lcrypto` and `-ldl`. Core CI installs SoftHSM and runs this test. SoftHSM proves the PKCS#11 integration and persistence behavior, while deployment to a hardware security module, token backup procedures, PIN delivery, availability and recovery still require validation with the selected service and hardware.

## Replicated ciphertext

The trusted operator interface supports `vaultDraft`, `vaultPart` and `vaultPublish`. Seal the value at the provider before staging it. A draft pins the owner, tenant, cluster, resource, exact version and record size. Its parts contain at most 80 ciphertext-record bytes each, encoded in lowercase hexadecimal. They can arrive out of order. An identical retry is safe. Publication validates the record identity and requires the next resource version before committing version metadata and the head together.

The authenticated gateway supports `vaultMetadata` through a quorum-fenced read. It accepts a cluster, tenant, resource, version and optional valid time and recording revision. The `VaultCiphertext` policy governs writes, metadata and history. Ciphertext parts stay in private replicated relations and survive snapshot catch-up.

The trusted operator command `vaultSetState` takes the resource coordinates, new state, expected lifecycle revision and an idempotency key. A `VaultLifecycle` write grant authorizes the command. Disable and re-enable are recorded at their effective time. Revocation is terminal. A draft can also declare an immutable expiry in UTC milliseconds. Metadata reflects expiry at the requested effective time.

The authenticated `vaultAccess` command records a retrieval authorization intent through Raft. It checks `VaultRetrieval` write policy, the expected lifecycle revision and current eligibility. A repeated key returns the original access revision. The intent records the verified actor, purpose, lifecycle revision and policy revision. `vaultAccessGet` applies the current `VaultAudit` read and history grants. An authorization intent has no plaintext or key material. The production provider bridge must recheck current eligibility before returning any material.

### Wrapping-key rotation

The trusted host unwraps the existing data key and wraps it with the active provider key. The host clears the transient data key after use. This leaves the secret's ciphertext, nonce, authentication tag and immutable identity intact. The replacement record carries a wrapping-key version, wrapped key bytes, the full secret identity and the expected envelope revision.

An operator stages that record with `vaultDraft`, supplying the expected envelope revision in `rewrap`, then uses the existing `vaultPart` and `vaultPublish` protocol. The separate `VaultRewrap` write policy applies at staging and publication. Publication checks the current envelope revision and excludes revoked and expired versions. Disabled versions can be rewrapped for maintenance. The lifecycle revision and original secret revision retain their existing values. A retry of the same published draft preserves the original replacement revision.

`vaultRewrapGet` returns the previous and replacement key references and the publication, policy and lifecycle revisions under current `VaultAudit` grants. New retrieval intents also pin the current envelope revision and wrapping-key version. Historical snapshots retain their encrypted records. Provider key retirement and backup retention govern when earlier wrapped keys cease to be usable. [RFC 5649](https://www.rfc-editor.org/rfc/rfc5649)

### Provider access to an authorized envelope

A trusted provider service uses `vaultEnvelopeGet` with the tenant, requester subject, access key and exact access revision. The leader rechecks the requester's current retrieval grant, the provider's scoped `VaultProvider` read grant, and the secret's current lifecycle and envelope revisions. The response carries the encrypted record, the committed fence revision and the leader term. Supplying `check: true` performs the same current authorization without returning the encrypted record.

The host records its outcome through `vaultAccessComplete` under a separate `VaultProviderCompletion` write grant. An outcome is bound to the requester, provider, access revision and envelope revision. Retries return the same completion receipt. `vaultAccessCompletionGet` exposes the audit under current policy. Before releasing plaintext, a trusted host requests a new `vaultEnvelopeGet` fence with `check: true` and the successful `completionRevision`, then compares the term with its original delivery. A superseded fence, term change or denied recheck leaves release pending.

The host-side `retrieve` client in [vault-provider-client.h](vault-provider-client.h) executes the envelope fetch, local provider operation, committed completion and final recheck. Supply the immutable secret identity and access coordinates obtained from the authenticated requester. Use a completion key that remains stable on retries. The result carries an owned, cleared-on-destruction plaintext buffer only after the current release check succeeds. A superseded fence or a different leader term yields a pending result. An unavailable provider records a terminal outcome for that intent, so a later attempt starts with a fresh access intent.

The [HTTPS adapter](vault-provider-https.h) uses libcurl, verifies the configured origin and CA, and requires TLS 1.3. The trusted application supplies its provider credential and a `KeyProvider` that can use the configured wrapping keys. The native and Wasmer fixtures exercise the real HTTPS adapter with local development keys, including denial between completion and release and a hostname mismatch. Production service deployment and external key-provider provisioning have their own integration work. [libcurl TLS peer verification](https://curl.se/libcurl/c/CURLOPT_SSL_VERIFYPEER.html) · [Hostname verification](https://curl.se/libcurl/c/CURLOPT_SSL_VERIFYHOST.html)
