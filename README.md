# LunaLink for ESP32

[![Component Registry](https://components.espressif.com/components/lunasoft/lunalink/badge.svg)](https://components.espressif.com/components/lunasoft/lunalink)
[![CI](https://github.com/lunasoft-llc/lunalink-esp32/actions/workflows/ci.yml/badge.svg)](https://github.com/lunasoft-llc/lunalink-esp32/actions/workflows/ci.yml)
[![License: MIT](https://img.shields.io/badge/license-MIT-22c55e?style=flat-square)](LICENSE)

A [LunaLink](https://github.com/lunasoft-llc/lunalink) node written in C11 for ESP-IDF. It connects an ESP32 to a LunaLink master over Wi-Fi, publishes tag values with durable sequence numbers and answers write commands, using the same protocol as the .NET library.

The repository holds two things:

- `components/lunalink`: the node library, published to the [ESP Component Registry](https://components.espressif.com/components/lunasoft/lunalink). The protocol core in `src/` is portable C with no heap allocation; `port/esp/` adapts it to lwIP sockets, TLS 1.3, NVS, LittleFS and `esp_timer`, and `port/stm32/` to lwIP, mbedTLS and the STM32 HAL (compile-tested only).
- `components/lunalink/examples/demo`: a demo firmware that publishes three simulated tags (temperature, pressure and a writable setpoint) every second, with Kconfig options for the protocol 2.0 features, TLS 1.3 and the flash outbox. Tag IDs match the [LunaLink examples](https://github.com/lunasoft-llc/lunalink-examples), so the Windows Master example shows the board without changes.

## What the node does

Implements revision 2.0 of the [protocol specification](https://github.com/lunasoft-llc/lunalink/blob/main/docs/PROTOCOL.md), and still talks to a 1.1 master.

- Frames, CRC-16 and MessagePack messages, with the frame `Version` checked and `HelloAck` key 6 (supported versions) accepted.
- Announces `max-payload=1024` during the handshake, so the master never sends oversized frames.
- Keeps a monotonic NodeSequence across reboots with an NVS high-water mark (one flash write per 1000 batches). After a reboot the first batch is a full-state baseline.
- Delivers batches stop-and-wait. The outbox is in RAM (32 batches) or, with the flash outbox, in a bounded log in flash (see below). When it overflows during a long outage, the oldest batches are dropped and counted, and the next delivery is a full-state baseline.
- Executes write commands once per CommandId, even when the master retries after a reconnect, and honours command expiry.
- Sends heartbeats with the node clock (`TimestampMs`) and drops a link that stays silent for three heartbeat intervals. An `Error` message from the master is logged and the node reconnects after the master closes.
- Optional features, chosen with `ll_config_t.features` and negotiated per connection:

| Capability token | `LL_FEAT_` flag | What it does |
|---|---|---|
| `goodbye` | `LL_FEAT_GOODBYE` | `ll_session_stop` sends `Goodbye` before a planned restart, so the master does not count a crash |
| `lz4-block` | `LL_FEAT_LZ4` | Decompresses master frames (portable container and the older K4os one), about 1.7 KB of code. Without it the node sends `no-compression` |
| `no-crc` | `LL_FEAT_NO_CRC` | Skips the frame CRC, only offered when the transport is TLS |
| `master-delta` | `LL_FEAT_MASTER_DELTA` | Receives values of other nodes for the tags it subscribes to, in `on_remote` |
| `browse-v1` | `LL_FEAT_BROWSE` | Answers `BrowseReq` with unit, range, path and writable flag of each tag (`tag_info` callback) |
| `events-v1` | `LL_FEAT_EVENTS` | `ll_session_publish_event` sends discrete events; operator acknowledgements reach `on_event_ack`. Events wait in a queue of 16 until the master offers the feature |

A node that sets `features = 0` behaves exactly like version 0.1.0. A feature the master does not return is simply not used.

Without the flash outbox, values produced while the board is powered off are not kept; the master receives a baseline instead. That is the trade-off the specification allows for constrained nodes (section 14.3). The flash outbox removes it.

## TLS

Set `CONFIG_LL_USE_TLS` in the demo (menuconfig, "LunaLink demo") to connect over TLS 1.3. In your own firmware use `ll_esp_tls_transport`:

```c
extern const char ca_pem[] asm("_binary_ca_pem_start");   /* EMBED_TXTFILES in your CMakeLists */
extern const char client_pem[] asm("_binary_client_pem_start");
extern const char client_key[] asm("_binary_client_key_start");

static ll_esp_tls_config_t tls = {
    .ca_pem = ca_pem,                    /* the master certificate must chain to this CA and carry server_name */
    .server_name = "master.example.com", /* NULL: the master host */
    .client_cert_pem = client_pem,       /* optional: mutual TLS */
    .client_key_pem = client_key,
    .pin_kind = LL_TLS_PIN_SPKI,         /* optional pin, in addition to the CA check */
    .pin_sha256 = pin,                   /* 32 bytes: openssl x509 -in server.pem -pubkey -noout | openssl pkey -pubin -outform der | openssl dgst -sha256 */
};
ll_session_init(&session, &cfg, ll_esp_tls_transport(&tls), ...);
```

- Only TLS 1.3 is offered. It needs `CONFIG_MBEDTLS_SSL_PROTO_TLS1_3=y` (the demo selects it).
- The server is verified against the CA. Without a CA the connection is refused unless a pin is set and the build allows skipping chain verification (`CONFIG_ESP_TLS_INSECURE` and `CONFIG_ESP_TLS_SKIP_SERVER_CERT_VERIFY`); then the pin is the only proof of identity.
- With a client certificate the master can run in `Certificate` authentication mode. The certificate CN, or a SAN URI `urn:lunalink:node:<NodeId>`, must equal the node ID.
- On TLS the node offers `no-crc`, which saves the CRC on every frame.
- Certificates and keys are never committed. The demo reads `main/certs/ca.pem`, `client.pem` and `client.key` at build time (the folder is git-ignored). To try it against a test master, generate throwaway files with `openssl` as `interop/run-interop.ps1` does.
- The plaintext transport (`ll_esp_transport`) remains for trusted networks: the auth token then travels in clear text.

**What TLS costs on the ESP32** (demo built with and without TLS 1.3 and mutual TLS, ESP-IDF 5.4.1, `idf.py size`):

| | Plain | TLS 1.3 + mTLS | Difference |
|---|---:|---:|---:|
| Application binary | 810 976 B | 939 744 B | +128 768 B (about 126 KiB) |
| Flash code | 589 642 B | 704 634 B | +114 992 B |
| Flash data | 108 640 B | 121 864 B | +13 224 B |
| Static RAM (DRAM) | 62 280 B | 63 304 B | +1 024 B |

Heap during the handshake is separate (mbedTLS record buffers, 2 x 16 KiB with the ESP-IDF defaults) and was not measured. Details and a text for the specification are in [docs/tls-cost.md](docs/tls-cost.md).

## Flash outbox

With `CONFIG_LL_FLASH_OUTBOX` (demo) or `ll_esp_outbox_init` (your firmware) batches are written to a log in a LittleFS partition before they are sent and removed when the master acknowledges them, so values survive power loss and long outages.

```c
ll_outbox_store_t store;
if (ll_esp_outbox_init(NULL, &store)) ll_session_set_outbox_store(&session, store);
```

- Needs a data partition `lunalink` (type data, subtype spiffs); the partition table of the demo (`partitions.csv`) has one of 256 KB.
- The log is bounded: 16 segments of 8 KB (128 KB). **Drop policy:** when a new segment is needed and the limit is reached, the oldest segment is deleted and the batches in it that were not acknowledged are counted (reported in the log and available as `dropped_count`). The master sees a sequence gap and the node answers with a full-state baseline, the same recovery as for the RAM outbox.
- Records are `[length][type][body][CRC-32]`. After a power loss the recovery scan stops at the first damaged record of a segment and a new segment is started on every boot, so garbage is never appended to. Tests cut the power at every byte of a record.
- Flash wear: one append and one sync per batch; acknowledgements are recorded in a marker every 8 batches, after a resync and on `ll_dq_flush`. If power is lost between markers, some acknowledged batches are sent again and the master drops them as duplicates.
- Cost: about 62 KiB of flash and 1.4 KB of static RAM (LittleFS and the log), measured the same way as TLS.

The same log runs on the host over plain files (`port/vfs`), which is what the unit tests and `demo_host` use.

## STM32 port

`components/lunalink/port/stm32` adapts the core to STM32 with lwIP:

- `ll_stm32_transport`: TCP over lwIP sockets (an RTOS thread, `LWIP_SOCKET`).
- `ll_stm32_tls_transport` (build with `-DLL_STM32_TLS`): TLS 1.3 over mbedTLS 3.6 with CA verification, pinning and a client certificate, same semantics as the ESP port.
- `ll_stm32_clock`: `HAL_GetTick` for time, your RTC or SNTP function for the wall clock.
- `ll_flash_store`: sequence high-water mark and write command results in two flash sectors, with `ll_stm32_flash_io` glue for the HAL of STM32F4 and the L4 family (G0, G4, WB and WL are similar). For other families fill an `ll_flash_io_t` yourself.

**Status: compile-tested only.** The port has never run on hardware. `host/stm32-check` compiles the core and the port with `arm-none-eabi-gcc` (Cortex-M4 and M7) against minimal stub headers for lwIP and the HAL and the real mbedTLS headers, and fails on any warning:

```shell
powershell -File host/stm32-check/check.ps1
```

The only part with behaviour tests is `ll_flash_store`, which runs on the host against a RAM model of NOR flash with power loss injected at every erase and program call. Expect to debug the lwIP integration (timeouts, `select` limits) and the flash layout on a real board.

## Memory

A session (`ll_session_t`) is about 28 KB: the RAM outbox of 32 batches, the event queue and the receive and transmit buffers. Events cost about 11 KB of that (`LL_MAX_BATCH_EVENTS` slots per batch and a queue of 16); lower `LL_MAX_BATCH_EVENTS` if RAM is tight. Keep the session off the task stack.

## Requirements

- ESP-IDF 5.4 (tested with v5.4.1)
- An ESP32 board with 4 MB flash
- A LunaLink master, version 1.1 or later (2.0 for the optional features and the certificate binding of mutual TLS)

## Build and flash the demo

```shell
cd components/lunalink/examples/demo
idf.py menuconfig        # LunaLink demo: Wi-Fi, master address and port, auth token, node ID, LED GPIO
idf.py build flash monitor
```

To keep Wi-Fi credentials out of `sdkconfig`, put them in an untracked `sdkconfig.local` and pass it as an extra defaults file:

```shell
idf.py -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.local" build
```

A successful start looks like this:

```text
I (3907) lunalink: Wi-Fi connected, IP 192.168.1.197
I (4317) lunalink: LunaLink: registered with master
I (5277) lunalink: Clock set by SNTP, publishing
```

The node publishes only after SNTP has set the clock, so the master never stores 1970 timestamps. The setpoint is saved in NVS and the board LED lights while it is above 30 °C.

## Using the library in your own firmware

Add the component from the ESP Component Registry:

```shell
idf.py add-dependency "lunasoft/lunalink^0.2.1"
```

Or copy `components/lunalink` into your project's `components/` folder. Then create a session and drive it from one task:

```c
#include "ll_esp_port.h"
#include "lunalink/ll_session.h"

static ll_session_t session;   /* about 28 KB; keep it off the task stack */

ll_config_t cfg = {
    .host = "192.168.1.10", .port = 7788,
    .node_id = "pump-station-1", .node_name = "Pump station 1",
    .auth_token = "change-me", .version = "1.0.0",
};
ll_session_init(&session, &cfg, ll_esp_transport(), ll_esp_clock(),
                ll_esp_seq_store(), ll_esp_cmd_store(),
                (ll_callbacks_t){my_snapshot, my_write, my_log, NULL});

for (;;) {
    ll_session_poll(&session, 50);
    /* call ll_session_publish(&session, values, count) when you have new values */
}
```

`my_snapshot` returns the current value of every tag (used for baselines) and `my_write` applies a write command and returns `LL_WRITE_SUCCEEDED` or `LL_WRITE_FAILED`. A batch holds up to 8 values.

`ll_session_poll` blocks only while a socket is open. When the session is disconnected or backing off it returns at once, so yield in your loop (`app_main.c` sleeps 50 ms) to let the idle task feed the watchdog.

To run the core on another platform, implement the four interfaces in `ll_port.h`: transport, clock, sequence store and command store. `port/stm32` is an example, see "STM32 port".

## Tests

Everything below runs in Docker on a PC, with no board:

```shell
powershell -File host/test.ps1                       # unit tests (Unity, gcc, OpenSSL)
powershell -File interop/run-interop.ps1             # end-to-end against a real LunaLink master
powershell -File host/fuzz/fuzz.ps1 -Seconds 120     # libFuzzer, AddressSanitizer and UBSan
powershell -File host/stm32-check/check.ps1          # STM32 compile check (compile only)
```

- **Unit tests**: 13 test programs, 234 tests, including the byte-exact vectors from Appendix A of the specification, the protocol 2.0 messages, the durable outbox with simulated power loss, the flash store, the TLS transport against an in-process TLS 1.3 server and the demo tags.
- **Interop**: builds the master from the sibling `LunaLink` repository (`..\LunaLink\LunaLink.csproj`, so it needs the .NET 10 SDK and that checkout) and runs the C node (`host/demo_host.c`) in three scenarios, each in two containers: `legacy` (no 2.0 features: registration, delivery, writes, idempotency, recovery after a restart), `rev2` (goodbye, lz4-block, browse, events and an event acknowledgement, master-delta with a compressed batch, heartbeat clock, flash outbox) and `tls` (the same over TLS 1.3 with mutual TLS, certificate authentication, a pinned server key and `no-crc`; a node without a client certificate is refused). The certificates are generated for each run in the temporary directory and deleted afterwards.
- **Conformance**: CI runs the node suite of `lunalink-conformance` (from the LunaLink repository) against the host build, with and without the 2.0 features. Both runs pass (8 passed; 7 passed and 1 skipped without `browse-v1`).
- **Fuzzing**: `host/fuzz` has four libFuzzer harnesses (frame header and decompression, every message decoder, a whole session fed with an arbitrary master stream, recovery of the outbox from arbitrary segment contents). CI runs them for a minute on every pull request and for 15 minutes every night (`.github/workflows/fuzz.yml`).
- The ESP-IDF parts (`port/esp`, the demo) are only **built** in CI and in Docker, never run on a board by the test suite.

## License

MIT, see [LICENSE](LICENSE). Bundled third-party code keeps its own license: [MPack](components/lunalink/third_party/mpack/LICENSE) (MIT), [LZ4](components/lunalink/third_party/lz4/LICENSE) (BSD 2-Clause) and [Unity](third_party/unity/LICENSE.txt) (MIT, tests only).
