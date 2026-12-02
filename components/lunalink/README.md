# LunaLink node for ESP-IDF

A [LunaLink](https://github.com/lunasoft-llc/lunalink) node written in C11. It connects an ESP32 to a LunaLink master over TCP, publishes tag values with durable sequence numbers and answers write commands, using the same protocol as the .NET library.

- Frames, CRC-16 and MessagePack messages as defined in the [protocol specification](https://github.com/lunasoft-llc/lunalink/blob/main/docs/PROTOCOL.md) (revision 1.1).
- Monotonic NodeSequence across reboots, kept in NVS (one flash write per 1000 batches).
- RAM outbox of 32 batches with stop-and-wait delivery; a full-state baseline after a reboot or an overflow.
- Write commands run once per CommandId, even when the master retries after a reconnect.
- The protocol core is portable C with no heap allocation; `port/esp/` adapts it to lwIP, NVS and `esp_timer`.

Requires ESP-IDF 5.4 or later and a LunaLink master, version 1.1 or later.

## Installation

```shell
idf.py add-dependency "lunasoft/lunalink^0.1.0"
```

To start from the demo firmware instead:

```shell
idf.py create-project-from-example "lunasoft/lunalink^0.1.0:demo"
```

## Usage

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

`nvs_flash_init()` must run before the session starts. `my_snapshot` returns the current value of every tag and `my_write` applies a write command. When the session is disconnected, `ll_session_poll` returns at once, so yield in your loop to let the idle task feed the watchdog.

The [repository](https://github.com/lunasoft-llc/lunalink-esp32) has the full documentation, host tests and an interop harness.

TLS is not included: the auth token travels in plain text, so use a trusted network.

## License

MIT. Bundled [MPack](third_party/mpack/LICENSE) is MIT licensed.
