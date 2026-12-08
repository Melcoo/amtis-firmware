# AMTIS API Ingestion Contract v2 (Frozen)

**Status:** Frozen Phase 1 contract. Baseline: `docs/ERIS_v6.0.md`.
**Companion:** `contracts/telemetry_v2_vectors.json` (golden vectors). Integrity manifest: `contracts/CONTRACT_SHA256.txt`.
**Line endings:** Unix LF only. These files are copied verbatim to `amtis-cloud` and verified by SHA-256 in both repos.

## 1. Device Identity

- Raw factory base MAC, 6 bytes as stored in `FileHeaderV2.device_mac` (offsets 6..11): `90 DA 72 4A E3 10`.
- Canonical device ID (uppercase, colon-separated): `90:DA:72:4A:E3:10`.
- Validation regex: `^[0-9A-F]{2}(:[0-9A-F]{2}){5}$`.
- The canonical form is used in `X-Device-ID`, in the HMAC canonical string, and in JSON bodies. Lowercase or unseparated forms are rejected (`401`).

## 2. Endpoints

| Method | Path | Content type | Purpose |
| :--- | :--- | :--- | :--- |
| `POST` | `/api/v1/telemetry/upload` | `application/octet-stream` | Complete ride file (with `X-Ride-Filename`) or in-request 10 Hz telemetry batch |
| `POST` | `/api/v1/devices/health` | `application/json` | Tier 1/3 health snapshot |

## 3. Authentication Headers & Strict Grammar

Every ingestion request MUST carry a single `Content-Length` header (`^(0|[1-9][0-9]{0,10})$`) and MUST NOT use `Transfer-Encoding: chunked` (`400`/`411` if chunked or duplicate `Content-Length`). Every ingestion request carries these headers:

- `X-Device-ID` — canonical uppercase colon MAC (`90:DA:72:4A:E3:10`, regex `^[0-9A-F]{2}(:[0-9A-F]{2}){5}$`).
- `X-Timestamp` — Unix seconds, strict decimal integer matching `^(0|[1-9][0-9]{0,18})$` (no sign, no leading zeros except `"0"`). Allowed skew: 300 seconds (`|server_utc_s - ts| <= 300`).
- `X-Nonce` — 16 bytes (CSPRNG) encoded as 32 lowercase hex characters (`^[0-9a-f]{32}$`). Replay window: 600 seconds (`(device_id, nonce)` rejection cache). Firmware MUST generate a fresh CSPRNG `X-Nonce`, fresh `X-Timestamp`, and fresh `X-HMAC-Signature` on every HTTP attempt/retry (never reuse a persisted nonce across retries).
- `X-Content-SHA256` — SHA-256 of the raw request body, lowercase hex (`^[0-9a-f]{64}$`).
- `X-HMAC-Signature` — HMAC-SHA256 over the canonical string (§4), lowercase hex (`^[0-9a-f]{64}$`).
- `X-Ride-Filename` — required only for the ride-file mode of `/api/v1/telemetry/upload` (§6); not required for batches or health.

Per-device key: 32-byte HMAC-SHA256 key provisioned in encrypted NVS; the server stores revocable per-device keys. The test-only vector key published in `telemetry_v2_vectors.json` must never be used in production.

## 4. Canonical String, Signature & Mandatory Server Verification Order

Exactly 7 lines joined by LF (`\n`), with NO trailing newline:

```text
method + "\n" + path + "\n" + device_id + "\n" + timestamp + "\n" + nonce_hex + "\n" + str(content_length) + "\n" + sha256_hex
```

- `method`: exact ASCII uppercase HTTP method (`POST`; any other method rejected).
- `path`: exact literal request-target path without scheme, host, query string, trailing slash, percent-encoding, or dot-segment rewriting (`/api/v1/telemetry/upload` or `/api/v1/devices/health`).
- `device_id`: canonical `X-Device-ID`.
- `timestamp`: `X-Timestamp` decimal Unix seconds string (`^(0|[1-9][0-9]{0,18})$`).
- `nonce_hex`: `X-Nonce` (32 lowercase hex chars).
- `content_length`: exact decimal byte length from `Content-Length` (`str(content_length)`).
- `sha256_hex`: `X-Content-SHA256` (64 lowercase hex chars).

`X-HMAC-Signature` = lowercase hex of `HMAC-SHA256(key, canonical.encode("ascii"))`.
All content hashes and HMAC signatures are lowercase hex; the device ID is uppercase canonical.

### Mandatory Server Verification Order (Fail-Closed)

1. **Header & Cap Pre-Check:** Validate exact regex/syntax of all required headers (`Content-Length`, `X-Device-ID`, `X-Timestamp`, `X-Nonce`, `X-Content-SHA256`, `X-HMAC-Signature`, and `X-Ride-Filename` when present), reject `Transfer-Encoding: chunked` (`400`/`411`), reject `Content-Length` above the route cap (`413`), and look up active device key (`401`).
2. **Timestamp Skew:** Reject if `|server_utc_s - int(X-Timestamp)| > 300` (`401`).
3. **HMAC Verification:** Verify `X-HMAC-Signature` in constant time (`hmac.compare_digest`) against the canonical string (`401`).
4. **Nonce Replay Guard (Post-HMAC):** Atomically check-and-insert `(device_id, X-Nonce)` with 600 seconds TTL ONLY after step 3 passes (prevents unauthenticated cache pollution); reject reused nonces (`401`).
5. **Streamed Body Integrity Binding:** Stream the exact raw request body with a hard byte counter up to the route cap (`413` if exceeded), compute `actual_len` and `actual_sha256 = sha256(raw_body)` over the received bytes, and reject if `actual_len != int(Content-Length)` (`400`) or `!hmac.compare_digest(actual_sha256, X-Content-SHA256)` (`401`). The server MUST NEVER trust `X-Content-SHA256` or `Content-Length` without verifying both against the streamed raw body bytes.
6. **Idempotent Deduplication:** Key deduplication strictly on `(device_id, actual_sha256)` computed from the verified raw body bytes (NEVER on `X-Ride-Filename` or unverified headers).

## 5. Binary Layout Authority

The device is the source of truth for the binary layout. The API must parse the 32-byte records by offsets (little-endian), not by re-deriving them:

| Record | Python struct format | Discriminator (byte 28, bit 7) |
| :--- | :--- | :--- |
| `FileHeaderV2` | `<4sBB6sIQIbbH` | n/a (one per file, magic `AMTS`, `schema_ver` 2, `record_size` 32) |
| `TelemetryRecordV2` | `<QiiiHHHHBBH` | `0` = 10 Hz telemetry |
| `DiagRecordV2` | `<QbBHHHHHIb3sBBH` | `1` = 1-minute diagnostics |

- CRC-16/CCITT-FALSE (poly `0x1021`, init `0xFFFF`) over bytes 0..29, stored little-endian at bytes 30..31.
- Telemetry `fix_flags`: bit0 `gnssFixOK`, bit1 `diffSoln`, bit2 `headVehValid`, bits3..5 `fixType`, bit7 forced `0`.
- Diag `record_type`: bit7 set (`0x80`), bit0 `hot_boot_flag`.
- Records failing CRC are rejected/quarantined per cloud policy; firmware never rewrites sealed `.bin` files.

## 6. Ride Files and Upload Caps

- Filename: `RID_<boot>_<unixms>.bin`, decimal fields, regex `^RID_[0-9]+_[0-9]+\.bin$`, max 64 chars.
- `X-Ride-Filename` is metadata only; the server stores content under a server-generated UUID path and never trusts the filename as a filesystem path.
- Upload caps: `52428800` bytes (50 MB) per ride upload; `16384` bytes per in-request batch.
- Cadence: 10 Hz telemetry; 1-minute diagnostics interleaved into the same ride stream.

## 7. Status Codes and Response Bodies

| Code | Body anchor | Meaning |
| :--- | :--- | :--- |
| `201` | `ACCEPTED` | New content stored; response carries server-computed `file_sha256` receipt |
| `200` | `DUPLICATE` | Idempotent replay for `(device_id, actual_sha256)`; receipt returns verified `file_sha256` & counts of the stored object |
| `400` | `REJECTED` | Malformed body, `Content-Length` mismatch, headers, filename, or record CRC |
| `401` | `REJECTED` | Bad device ID, timestamp skew, nonce replay, body SHA-256 mismatch, or HMAC mismatch |
| `409` | `REJECTED` | Conflict (e.g. boot-counter regression for the same ride) |
| `413` | `REJECTED` | Body exceeds the applicable cap |
| `500` | `REJECTED` | Server error; device retains the file and retries with a fresh `X-Nonce` + `X-Timestamp` |

`201 ACCEPTED` and `200 DUPLICATE` JSON response schema:
```json
{
  "status": "ACCEPTED",
  "ride_uuid": "<server-uuid>",
  "file_sha256": "<64-char-lowercase-hex-actual-sha256>",
  "record_count": 100,
  "telemetry_count": 99,
  "diag_count": 1,
  "received_bytes": 3200
}
```
(where `"status"` is `"DUPLICATE"` for `200` and `"file_sha256"` / counts are derived from the stored object verified by `actual_sha256`).
Firmware deletes a local `.bin` only after `200`/`201` with `file_sha256` matching the local file's SHA-256 receipt (2-phase sync).

## 8. Transport Security

- TLS with pinned root CA only; `setInsecure()` is forbidden anywhere in firmware.
- TLS 1.3 at the edge (NGINX); the production CA and hostname are frozen by the cloud deployment.

## 9. Health Snapshot

`POST /api/v1/devices/health` takes `application/json`, capped at `16384` bytes, HMAC-signed and body-SHA256-verified identically to binary ingestion. Fields: `device_id`, `uptime_sec`, `reset_reason`, `fsm_state`, `free_sram_kb`, `ring_high_water`, `storage_max_write_ms`, `uart_rx_drops`, `storage_write_errors`, `rssi_dbm`, `mcu_temp_c`, `housing_temp_c`. Golden vector: `hmac_sha256_vectors[1]` in `telemetry_v2_vectors.json`. `200 OK` JSON response: `{ "status": "OK", "server_time_utc": 1767225600 }`.
