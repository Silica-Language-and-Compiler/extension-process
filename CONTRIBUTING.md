# Contributing to extension-process

Thank you for your interest in `extension-process`, a Silica extension for process state: environment
variables, umask, user ids and the current folder. This document describes how to participate and what to expect when you open
issues or pull requests.

## License

By contributing code, documentation, or other materials to this repository,
you agree that your contributions are licensed under the **Apache License,
Version 2.0**, the same license as the project. See the [`LICENSE`](LICENSE) file
for the full text. If you add a new file, you may use the standard Apache 2.0
header for that file type (see the appendix in `LICENSE`).

## AI use

Read the [AI policy](AI_POLICY.md) before you contribute. In short: you are responsible for every
change you submit, AI is not accepted as a co-contributor on commits, and issues, comments and
pull request descriptions must be in your own words.

## Before you start

- Read the [README](README.md) for what the extension does and how to build, test and release it.
- Read [`SPEC.md`](SPEC.md), the specification of every module, the worker protocol and the
  rules for its foreign (C) code. A change to behaviour starts as a change to `SPEC.md`.
- Silica itself is specified in the language specification (`silica spec`). Look things up there
  rather than guessing syntax from other languages.

## How to contribute

1. **Issues**: use GitHub issues for bug reports, feature ideas, and design
   discussion. Include enough context to reproduce bugs (platform, `silica version`, commands,
   expected vs. actual behavior).
2. **Pull requests**: keep changes focused on a single concern when possible.
   Reference related issues in the PR description. Update `SPEC.md`, the tests and the
   changelog (`SPEC.md` §10.3) when your change affects behavior that users rely on.
   A change to the cryptography the extension uses updates `contract/cbom.cdx.json` and
   `contract/cryptography.md` in the same commit.
3. **Commits**: write clear commit messages in plain language. Group related
   edits so reviewers can follow the history.
4. **Continuous Integration**: before a pull request is submitted, all of these must pass:
   - `silica test src`: every `*_test.silica` under `src/`.
   - `tools/package.sh`: packaging, which also checks that every exported module is described
     in `SPEC.md`.
   - `python3 -I tools/check_cbom.py`: the cryptography bill of materials (CBOM).
   - Every program under `examples/`, run against the packaged zip
     (`silica install ../../dist/process.zip`, then `silica run .`, which must exit 2).

   CI runs the same steps on macOS (Apple Silicon), Linux on AArch64 and Linux on x86-64. A
   change is not finished until it passes on all three.

## The C wrapper

`src/dangerous_exposure_source/process/silica_process.c` is the only foreign code in the extension, and
every line of it runs outside Silica's safety guarantees. Changes to it get extra scrutiny:

- Keep it to process state: it must not read, create, change or remove files (`chdir` is the
  one operation that changes anything).
- Keep its surface small: new operations go through `silica_process_op` as a new op number, not new
  exported symbols, unless there is a strong reason.
- It must build without warnings (`-Wall -Wextra`) on macOS and Linux, and must never retain a
  pointer it was given or return one it still uses (FFI wrapper specification §11).

## Code and documentation style

- Match the style of surrounding code and files in the same area of the tree.
- Prefer minimal, purposeful changes over large refactors unless coordinated
  through an issue or design discussion.

## Rules

* We have a zero tolerance policy for failure to abide by the Silica
  [code of conduct](https://github.com/Silica-Language-and-Compiler/silica/blob/main/CODE_OF_CONDUCT.md).
  It is very standard, but please make sure you have read it.
* Issues may be opened to propose new ideas, to ask questions, or to file bugs.
* Before working on a feature, please propose it in an issue first. Discussions are best centered
  on the *use case* for a feature rather than the proposed feature itself.
* Before starting work, please comment on the issue so others know it is being handled.

## Questions

If something in this document or the build is unclear, open an issue so the
project can improve these instructions.
