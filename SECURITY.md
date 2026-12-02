# Security

## Supported versions

Fixes go into the `main` branch. Update to the latest commit before reporting a problem.

## Reporting a vulnerability

Please do not open a public issue for a security problem. Report it privately through **Security → Report a vulnerability** on this repository, or through the contact channel at [lunasoft.az](https://lunasoft.az).

Include the commit, the ESP-IDF version and the steps or frames needed to reproduce it. Problems in the frame and message parsers, which handle untrusted input from the network, are especially welcome.

Never attach Wi-Fi credentials, authentication tokens or unsanitized logs.

## Scope

This node does not implement TLS yet. The authentication token and all traffic travel in plain text, so run it on a trusted network only. Reports about that documented limitation are not needed.
