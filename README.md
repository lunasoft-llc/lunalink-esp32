# LunaLink for ESP32

A [LunaLink](https://github.com/lunasoft-llc/lunalink) node written in C11 for ESP-IDF. It connects an ESP32 to a LunaLink master over Wi-Fi, publishes tag values with durable sequence numbers and answers write commands, using the same protocol as the .NET library.

The repository holds two things:

- `components/lunalink`: the node library, published to the [ESP Component Registry](https://components.espressif.com/components/lunasoft/lunalink). The protocol core in `src/` is portable C with no heap allocation; `port/esp/` adapts it to lwIP sockets, NVS and `esp_timer`.
- `components/lunalink/examples/demo`: a demo firmware that publishes three simulated tags (temperature, pressure and a writable setpoint) every second. Tag IDs match the [LunaLink examples](https://github.com/lunasoft-llc/lunalink-examples), so the Windows Master example shows the board without changes.

## What the node does

- Frames, CRC-16 and MessagePack messages as defined in the [protocol specification](https://github.com/lunasoft-llc/lunalink/blob/main/docs/PROTOCOL.md) (revision 1.1).
- Announces `no-compression` and `max-payload=1024` during the handshake, so the master never sends compressed or oversized frames.
- Keeps a monotonic NodeSequence across reboots with an NVS high-water mark (one flash write per 1000 batches). After a reboot the first batch is a full-state baseline.
- Delivers batches stop-and-wait from a RAM outbox of 32 batches. When the outbox overflows during a long outage, the oldest batches are dropped and the next delivery is a full-state baseline.
- Executes write commands once per CommandId, even when the master retries after a reconnect, and honours command expiry.
- Sends heartbeats and drops a link that stays silent for three heartbeat intervals.

Values produced while the board is powered off are not kept; the master receives a baseline instead. That is the trade-off the specification allows for constrained nodes (section 14.3).

## Requirements

- ESP-IDF 5.4 (tested with v5.4.1)
- An ESP32 board with 4 MB flash
- A LunaLink master, version 1.1 or later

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
idf.py add-dependency "lunasoft/lunalink^0.1.0"
```

Or copy `components/lunalink` into your project's `components/` folder. Then create a session and drive it from one task:

```c
#include "ll_esp_port.h"
#include "lunalink/ll_session.h"

static ll_session_t session;   /* about 17 KB; keep it off the task stack */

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

To run the core on another platform, implement the four interfaces in `ll_port.h`: transport, clock, sequence store and command store.

## Tests

The protocol core is tested on a PC, in Docker, with no hardware:

```shell
powershell -File host/test.ps1       # unit tests (Unity, gcc)
powershell -File interop/run-interop.ps1
```

The unit tests include the byte-exact test vectors from Appendix A of the specification. The interop run starts a .NET master built on the LunaLink NuGet package and the C node (`host/demo_host.c`) in two containers, then checks registration, delivery, writes, idempotency and recovery after a node restart. It needs Docker and the .NET 10 SDK.

## Not included

TLS. The auth token travels in plain text, so run the demo on a trusted network.

## License

MIT, see [LICENSE](LICENSE). Bundled third-party code keeps its own license: [MPack](components/lunalink/third_party/mpack/LICENSE) (MIT) and [Unity](third_party/unity/LICENSE.txt) (MIT, tests only).
