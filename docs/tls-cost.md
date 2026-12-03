# Cost of TLS 1.3 on an ESP32 node

This note is written to be pasted into section 14.4 (Memory sizing) of the LunaLink protocol specification. The numbers
come from building the demo of this repository for an ESP32 with ESP-IDF v5.4.1 (`espressif/idf:v5.4.1`), once without and
once with TLS, and reading `idf.py size`. Only the build was measured; no board was involved.

## What was built

| Build | Settings |
|---|---|
| Plain | Demo defaults: protocol 2.0 features on, TCP without TLS (`ll_esp_transport`) |
| TLS | The same with `CONFIG_LL_USE_TLS=y`: TLS 1.3 only (`CONFIG_MBEDTLS_SSL_PROTO_TLS1_3`), server verification against an embedded CA, a client certificate and key for mutual TLS, `esp-tls` and mbedTLS from ESP-IDF |

Everything else is identical, including the Wi-Fi stack, so the difference is the cost of TLS itself.

## Result

| | Plain | With TLS 1.3 and mTLS | Difference |
|---|---:|---:|---:|
| Application binary (`.bin`) | 810 976 B | 939 744 B | +128 768 B (about 126 KiB) |
| Flash code (`.text`) | 589 642 B | 704 634 B | +114 992 B |
| Flash data (`.rodata`) | 108 640 B | 121 864 B | +13 224 B |
| Static RAM, `.bss` | 46 136 B | 47 128 B | +992 B |
| Static RAM, `.data` | 16 144 B | 16 176 B | +32 B |
| Static RAM total (DRAM) | 62 280 B | 63 304 B | +1 024 B |
| IRAM | 96 151 B | 96 151 B | 0 |

On a 4 MB flash with a 1.5 MB application partition the TLS build still leaves 39 percent of the partition free.

## What the numbers do not include

- **Heap during the handshake and the session.** It is not part of the static figures and was not measured here. mbedTLS
  allocates its record buffers on the heap: with the ESP-IDF defaults (`CONFIG_MBEDTLS_SSL_IN_CONTENT_LEN` and
  `CONFIG_MBEDTLS_SSL_OUT_CONTENT_LEN` of 16 384 bytes each) the two buffers alone are 32 KiB, plus the certificate chain
  and handshake state. Budget accordingly, and lower the content lengths if the master and the node agree on small records.
  Measure `esp_get_free_heap_size()` and `esp_get_minimum_free_heap_size()` on the target before sizing a product.
- **Handshake time.** Not measured.
- **Certificates.** PEM files embedded in the firmware add their own size (a few hundred bytes to a few KiB each).

## Other optional features, same method

| Feature | Binary size | Static RAM |
|---|---:|---:|
| LZ4 block decompression (`lz4-block`) | about 1.7 KB of code (`LZ4_decompress_safe` and its wrapper, read from the linker map) | 0 |
| Flash outbox (`CONFIG_LL_FLASH_OUTBOX`, LittleFS and the log) | +63 744 B | +1 400 B |

## Text for section 14.4

> **TLS cost.** On ESP32 with ESP-IDF 5.4 (mbedTLS), TLS 1.3 with server verification and a client certificate added about
> 126 KiB to the application image (115 KB code, 13 KB read-only data) and about 1 KB of static RAM. Heap use during the
> handshake and the session is separate and dominated by the mbedTLS record buffers (two buffers of 16 KiB with the
> default configuration, which can be reduced). A node without TLS saves this flash and RAM but then must not use
> `no-crc`, and its tokens and values travel in clear text.
