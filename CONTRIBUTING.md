# Contributing

Bug reports, fixes and new platform ports are welcome. For a larger change, open an issue first so the design can be agreed before you write code.

## Building and testing

```shell
powershell -File host/test.ps1            # unit tests in Docker, no hardware needed
powershell -File interop/run-interop.ps1  # end-to-end run against a .NET LunaLink master
cd components/lunalink/examples/demo && idf.py build   # demo firmware, ESP-IDF 5.4
```

Every change to the protocol core needs a host test that fails without it. All host tests must pass before a pull request is merged.

## Design rules

- `components/lunalink/src` stays portable C11: no heap allocation and no ESP-IDF headers. Platform code belongs in `port/` behind the interfaces in `ll_port.h`.
- Behaviour follows the [LunaLink protocol specification](https://github.com/lunasoft-llc/lunalink/blob/main/docs/PROTOCOL.md). The byte-exact vectors from its Appendix A must keep passing.
- Third-party code in `third_party/` is vendored unchanged.

## Pull requests

- Keep each pull request focused on one change.
- Write commit messages in the [Conventional Commits](https://www.conventionalcommits.org/) style, for example `fix: bound connect and send times in the ESP port`.
- Never include Wi-Fi credentials, tokens or `sdkconfig` files.

By contributing you agree that your contribution is licensed under the [MIT License](LICENSE).
