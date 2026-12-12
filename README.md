# extension-process

> [!IMPORTANT]
> **Cryptography: what this extension uses, and where**
>
> - **[Cryptography](contract/cryptography.md)**: every algorithm, protocol, key and certificate.
> - **[Cryptographic bill of materials (CBOM)](contract/cbom.cdx.json)**: the same facts in machine-readable form (CycloneDX 1.6).

The state of the running program for Silica, as an extension a project adds with
`silica install process`: environment variables, the umask, user and group ids, the current
folder (read it or change it) and the process id; and what a program needs to start other
programs: spawn and wait, with pipes, files and temporary files to connect them.

- **`process`**: the client side, pure Silica: send a request, decode the reply.
- **`dangerous_process`**: the FFI worker that answers, through a small C wrapper
  (`src/dangerous_exposure_source/process/silica_process.c`).

[`SPEC.md`](SPEC.md) is the full specification: the worker
protocol, every function, the taint rules and the anti-patterns.

## Use it

```bash
silica install process                  # into ./ext/process/, C wrapper included
```

Spawn the worker once, ask with `process@request`, and re-create each `(:process_reply, raw)` in
the handler that receives it before decoding it with `process@decode` (SPEC.md §3, §5.3).
[`examples/showenv`](examples/showenv) is a complete program built this way.

## What is in this repository

| Path | What it is |
|------|------------|
| [`silica.bom`](silica.bom) | The bill of materials: name, version, compilers and targets, exported modules, and what goes into the release |
| [`SPEC.md`](SPEC.md) | The specification. It ships in the release, so users and their AI agents can read how to use every export |
| [`contract/`](contract) | What cryptography the extension uses: the CBOM (`cbom.cdx.json`) and its readable view (`cryptography.md`). Both ship in the release |
| [`src/`](src) | The modules, the C wrapper and its sidecar under `dangerous_exposure_source/process/`, and the tests (`*_test.silica`, kept out of the release) |
| [`examples/showenv`](examples/showenv) | Prints environment variables and the umask, using the extension through `ext/`, the way its users will |
| [`tools/package.sh`](tools/package.sh) | Builds the release zip from `silica.bom` |
| [`tools/check_cbom.py`](tools/check_cbom.py) | Checks that the CBOM is well formed and agrees with the source |
| [`.github/workflows/release.yml`](.github/workflows/release.yml) | Tests each pull request on every platform, and releases each merge into `main` |

## Develop

```bash
silica test src                  # process_test (pure), dangerous_process_test (real worker)
tools/package.sh                 # dist/process.zip, as the release builds it
python3 -I tools/check_cbom.py   # the CBOM is well formed and agrees with the source

cd examples/showenv              # try the zip the way a user would
silica install ../../dist/process.zip
silica run . -- HOME TERM        # exits 2 (:ok)
```

The compiler prints warning W4001 for each FFI binding; that is expected.

## Release

Every merge into `main` is released by the [Build and release](.github/workflows/release.yml)
workflow, as `vX.Y.Z`, with `process.zip` and `SPEC.md`. Each release bumps the patch number of
the newest tag; to start a new minor or major version, raise `version` in `silica.bom`.

## License

Apache License 2.0. See [LICENSE](LICENSE).
