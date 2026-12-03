# Changelog

All notable changes to LunaLink for ESP32. The protocol itself is versioned separately, see the
[specification](https://github.com/lunasoft-llc/lunalink/blob/main/docs/PROTOCOL.md) (this release implements revision 2.0).

## 0.2.1

### Changed

- The component moved to the `lunasoft` namespace of the ESP Component Registry. Install it with
  `idf.py add-dependency "lunasoft/lunalink^0.2.1"`. The code is the same as 0.2.0; `siqurd/lunalink` receives no
  further releases.

## 0.2.0

Protocol revision 2.0 on the node, TLS, a durable outbox, an STM32 port and fuzzing. A 1.x master keeps working: every
new feature is negotiated with a capability token and a node that offers none behaves exactly as 0.1.0.

### Added

- **TLS 1.3** on the ESP32 (`ll_esp_tls_transport`, esp-tls and mbedTLS): server verification against a CA, optional
  pinning of the server key (SHA-256 of the SubjectPublicKeyInfo) or certificate, optional client certificate and key for
  mutual TLS (the master binds the certificate to the node through its CN or the SAN URI `urn:lunalink:node:<NodeId>`),
  and the plaintext transport stays available. The demo has Kconfig options for all of it. The cost of TLS is in
  [docs/tls-cost.md](docs/tls-cost.md): about 126 KiB of flash and 1 KB of static RAM.
- **Host TLS port** over OpenSSL (`host/port/ll_host_tls.c`), used by `demo_host` for interop and by the unit tests
  (an in-process TLS 1.3 server, mutual TLS, wrong CA, wrong name, pin match and mismatch).
- **Capability tokens** `goodbye`, `lz4-block`, `no-crc`, `master-delta`, `browse-v1` and `events-v1`, chosen with
  `ll_config_t.features`:
  - `Goodbye` before a planned stop (`ll_session_stop`), so the master tells a restart from a crash.
  - LZ4 block decompression of master frames with the portable container (stock LZ4 v1.10.0 `LZ4_decompress_safe`, about
    1.7 KB of code) and the K4os pickler of older masters. It replaces `no-compression`.
  - `no-crc`, only when the transport reports TLS (`is_secure`) and the master returned the token.
  - `master-delta`: the node subscribes to tags and receives values from other nodes in a callback.
  - `browse-v1`: the node answers `BrowseReq` with the metadata of its tags (unit, range, path, writable flag), in pages.
  - `events-v1`: `ll_session_publish_event` queues discrete events and sends them in `TagDelta`; `EventAck` from an
    operator reaches a callback. Events wait in a queue of 16 until the master offers the feature.
- Error handling: the `Error` message (0x0B) is logged and the node reconnects after the master closes; the frame
  `Version` is checked; `HelloAck` key 6 (supported versions) is accepted; the heartbeat carries `TimestampMs`.
- **Durable outbox** (`ll_dq`): a segmented append-only log with CRC-32 records, torn-write recovery, a bounded size
  (oldest segment dropped, with a counter, when full), sparse acknowledgement markers to limit flash wear and a durable
  NodeSequence. On ESP-IDF it runs on LittleFS (`ll_esp_outbox_init`, `CONFIG_LL_FLASH_OUTBOX` in the demo), on the host
  on plain files. Tests cut the power at every byte of a record.
- **STM32 port** (`components/lunalink/port/stm32`): lwIP sockets, optional mbedTLS 3.6 TLS 1.3, `HAL_GetTick` clock and
  `ll_flash_store`, a two sector flash store for the sequence high-water mark and the write command results with HAL glue
  for STM32F4 and L4. The flash store is unit tested on a RAM flash model with power loss at every call. **The rest of the
  port is compile-tested only** (arm-none-eabi-gcc against stub headers, `host/stm32-check`); it has never run on
  hardware.
- **Fuzzing**: libFuzzer harnesses for the frame parser and decompressor, every message decoder, a whole session fed with
  an arbitrary master stream, and the outbox recovery (`host/fuzz`), a GitHub Actions workflow (short run on every pull
  request, longer run every night).
- Interop harness scenarios `legacy`, `rev2` and `tls` against the master built from the sibling LunaLink repository.

### Changed

- The interop harness references the LunaLink project instead of the 1.1.3 NuGet package.
- `ll_transport_t` has a new last member `is_secure` (optional, NULL means not secure).
- One `ll_session_t` is about 28 KB instead of about 17 KB (event queue and event slots in batches). Set
  `LL_MAX_BATCH_EVENTS` to a smaller value to trade event capacity for RAM.
- The protocol core now needs `third_party/lz4` and `ll_crc32` (both included in the component).
- The ESP component depends on `joltwallet/littlefs` for the flash outbox.

### Fixed

- A `TagWriteCmd` with `ExpiresAtMs` 0 or an empty CommandId is refused with status Failed (0 means expired, PROTOCOL.md 9).
- Until `HelloAck` has accepted the session, every frame except `HelloAck` and `Error` is ignored.
- The host TLS handshake has one total deadline (15 s, `handshake_timeout_ms`), so a server that trickles bytes cannot hold the node task. The ESP esp-tls path was already bounded (`timeout_ms` covers the whole handshake).
- Host sockets treat `EINTR` as a timeout, so a signal no longer drops the connection before a `Goodbye` is sent.

## 0.1.0

First release: frames, CRC-16 and MessagePack for protocol revision 1.1, durable NodeSequence in NVS, RAM outbox,
idempotent write commands, heartbeats, ESP32 demo, host tests and an interop harness.
