# Security

## Supported versions

Fixes go into the `main` branch. Update to the latest commit before reporting a problem.

## Reporting a vulnerability

Please do not open a public issue for a security problem. Report it privately through **Security → Report a vulnerability** on this repository, or through the contact channel at [lunasoft.az](https://lunasoft.az).

Include the commit, the ESP-IDF version and the steps or frames needed to reproduce it. Problems in the frame and message parsers, which handle untrusted input from the network, are especially welcome.

Never attach Wi-Fi credentials, authentication tokens or unsanitized logs.

## Scope

The node supports TLS 1.3 (ESP32 and, compile-tested only, STM32). The plaintext transport remains for trusted networks: the authentication token and all traffic then travel in clear text, and reports about that documented limitation are not needed. The STM32 port has never run on hardware, so weaknesses in it are in scope but expected. Memory-safety problems in the parsers, the decompressor and the outbox recovery are the most valuable reports; the code is fuzzed (`host/fuzz`).
