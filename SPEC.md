# The extension-process Specification

Documents cited: the Silica language specification ("Silica §N.M", `silica spec`) and its FFI wrapper specification ("FFI §N.M", `silica_ffi_wrapper_specification.md` in `silica spec --path`).

Code that calls a function not listed in §4 is wrong. Check generated code against §9.

---

## 1. Introduction

### 1.1 Overview

`extension-process` gives Silica programs the state of their own process: environment variables, the umask, user and group ids, the current folder, the process id and the path of the program's file. Since 0.2.0 it also starts other programs and waits for them, and makes the descriptors that connect them: pipes, files opened by path, and temporary files (§3.5). That is what a shell needs. For reading and writing through a descriptor use `extension-io`; for a file's metadata, `extension-path`.

### 1.2 Design Principles

- **Small foreign surface**: two C symbols, `silica_process_op` and `silica_process_take`. Nothing is decided in C: no search of `$PATH`, no default environment, no shell.
- **One recreate per reply**: every reply is one string.
- **Binary safe**: values and paths are carried as their exact bytes.
- **Fail soft**: an error is a reply with `ok: false`, errno's portable name and its text.

### 1.3 Supported Compilers and Targets

Compiler release 999888 or later, on `macos-applesilicon`, `linux-aarch64` and `linux-x86_64`. No dependencies.

### 1.4 Installation

```bash
silica install process            # the latest release, into ./ext/process/
silica install process -v v0.1.0  # a given release
```

The `silica` CLI finds the C wrapper in `ext/process/dangerous_exposure_source/`, builds `libsilica_process.a` and links it. A CLI from before it looked in `ext/` fails with `E4030`: run `silica update`. A project must not have its own modules named `process` or `dangerous_process`.

---

## 2. Modules

| Module | Kind | Purpose |
|--------|------|---------|
| `process` | pure, plus `request`'s `concurrency` | Send requests, decode replies |
| `dangerous_process` | FFI | The worker behaviour, `worker/2` |

---

## 3. The Worker Protocol

### 3.1 Installing the Worker

Spawn the worker once, under the name `:dangerous_process_worker`:

```silica
_w: dangerous_actor_ref <- spawn_dangerous_registered(0, dangerous_process@worker, :dangerous_process_worker, stack_policy(0, :release_on_return), state_policy(:keep_state_area));
```

The spawn site declares `concurrency` and not `external_danger` (FFI §4.4). Register a failure reporter first (Silica §15.4.13.4).

### 3.2 Requests

```silica
process@request(op, reply_to, id, arg)   // sends (:process_request, op, reply_to, id, arg)
```

`id` is yours and comes back in the reply. `arg` is `""` where it is unused.

| `op` | `arg` | `value` on success | `body` | Decode with |
|------|-------|--------------------|--------|-------------|
| `:env` | one variable's name, or several (`names_arg/1`) | the number of names | per name, whether it is set and its value | `var/2` |
| `:umask` | unused | the umask the program started with | empty | `value` |
| `:ids` | unused | the effective user id | real and effective user and group ids | `ids/1` |
| `:cwd` | unused | 1 | the current folder, absolute, with no symbolic links in it (`getcwd`) | `text/1` |
| `:chdir` | a folder | 1 | empty | `ok` |
| `:pid` | unused | the process id | empty | `value` |
| `:environ` | unused | the number of variables | one field per variable, `NAME=value`, in the system's order | `fields/1` |
| `:exe` | unused | 1 | the path of the running program's file | `text/1` |
| `:spawn` | `pack/1` of: the program's path; flags; the descriptors; the number of arguments; each argument (the first is the program's name for itself); then each variable of its environment, `NAME=value` (§3.5) | the new process id | empty | `value` |
| `:wait` | `"<pid>"`, or `"<pid> nohang"`; pid `-1` is any child | the process id; 0 when `nohang` found none that has ended | `exited` and the exit status, or `signaled` and the signal's number | `fields/1` |
| `:signal` | `"<NAME> ignore"` or `"<NAME> default"`; `NAME` is `INT QUIT TERM TSTP TTIN TTOU PIPE HUP` or `CHLD` | 1 | empty | `ok` |
| `:pipe` | unused | the descriptor to read from | the descriptor to read from, then the one to write to | `fields/1` |
| `:open` | `pack/1` of: letters, the permissions in octal, the path. Letters: `r` read, `w` write, `+` both, `c` create, `t` truncate, `a` append, `x` fail if it exists | the new descriptor | empty | `value` |
| `:dup` | a descriptor | a new descriptor for the same open file | empty | `value` |
| `:close` | a descriptor | 1 | empty | `ok` |
| `:temp` | a folder | a descriptor to write to a new file there | that descriptor, then one that reads the file from its start. The file has no name any more: it is gone when both are closed | `fields/1` |
| `:read_until` | `"<fd> <byte> <max>"`: read one byte at a time until the byte `<byte>` (0 to 255; -1 for none) has been read, or `<max>` bytes, or the end | the number of bytes, **0 at the end** | the bytes | `fields/1` (the first) |

Any other atom is answered with `ok: false`, `op: :unknown`.

**`:env`** distinguishes a variable that is set to `""` (`found: true`) from one that is not set.

**`:umask`** is read once, before `main`. The system can only read it by setting it, which would for a moment give files being made elsewhere in the program the wrong modes. A umask that other foreign code sets later is not seen.

**`:chdir`** changes the current folder of the whole process, so it changes what relative paths mean to every worker of every extension. Requests to *different* workers are not answered in any order between them: after `:chdir`, wait for its reply before casting a relative path to another worker. It cannot change the folder of the shell that started the program.

**`:wait`** keeps the worker until the program has ended: every request after it waits too. Wait for the program you just started, or ask with `nohang`.

**`:read_until`** leaves what follows the byte for the next reader, which may be a program started later: that is how a shell reads a script from a pipe a line at a time. It costs one system call for each byte; to read a whole file use `extension-io`.

### 3.3 Replies

The worker casts `(:process_reply, string)` to `reply_to`, one per request, in order. The string is external-danger-touched: re-create it in the handler that receives it, then decode it (§5.3).

```silica
rc: (:ok, string) | (:rejected, atom) <- recreate(raw, { max_bytes: 16777216 });
```

`process@decode` returns:

```silica
{ id: int64, op: atom, ok: boolean, error_code: int64, error_name: string, error_text: string, value: int64, body: string }
```

| Field | Meaning |
|-------|---------|
| `id` | the request's `id`; `-1` when the reply did not decode |
| `op` | the request's op, or `:unknown` |
| `ok` | `true` when the operation succeeded |
| `error_code` | `0`, an errno value (numbers differ between systems), or a wrapper code (§7) |
| `error_name` | `""` when `ok`, else errno's name, such as `"ENOENT"`, the same on every system; `"OTHER"` when it has no name here |
| `error_text` | `""` when `ok`, else the error's text (`strerror`) |
| `value` | per op (§3.2) |
| `body` | the payload, for the decoder named in §3.2 |

The names are `E2BIG EACCES EAGAIN EBADF EBUSY ECHILD EEXIST EINTR EINVAL EIO EISDIR ELOOP EMFILE ENAMETOOLONG ENFILE ENOENT ENOEXEC ENOMEM ENOSPC ENOTDIR ENXIO EPERM ERANGE EROFS ESTALE ETIMEDOUT ETXTBSY`.

### 3.4 Wire Format

A reply is a run of fields, each `<decimal length>:<bytes>`: `id`, op number, tag (0 ok, 1 error), `value`, `error_code`, `error_name`, `error_text`, then the payload. `:env` has two fields per name (`1` or `0`, and the value); `:ids` four (user, effective user, group, effective group); `:cwd` and `:exe` one; `:environ` one per variable; `:wait`, `:pipe` and `:temp` two; `:read_until` one. Use §4's functions rather than reading it yourself. The arguments of `:spawn` and `:open` are runs of fields too (`pack/1`).

### 3.5 Starting Programs

```silica
argv: List[string, mem(normal)] <- ["/bin/ls", "i", "1=12", "2", "ls", "-l", "PATH=/usr/bin:/bin"];
_: boolean <- process@request(:spawn, me, 1, process@pack(argv));
```

- **The path** is the file to run. Nothing is looked up in `$PATH`: a program that looks there asks `extension-path` whether each candidate exists.
- **The environment** is exactly the variables listed, and none of this program's.
- **The descriptors** are words `<n>=<fd>`: the new program's descriptor `n` is a copy of this program's `fd`. `<n>=-1` closes `n`. Descriptors 0, 1 and 2 that are not named are passed on as they are; **in a program that uses `extension-io`, 0 is then `/dev/null`** (io §1.5), so name 0 with what `io`'s `:stdin` gives.
- Every descriptor that `:pipe`, `:open`, `:dup` and `:temp` give is numbered 10 or more and is closed in the programs that `:spawn` starts, so a program gets only what its `:spawn` names. Close this program's ends of a pipe once the programs that use it have been started, or a reader never sees the end.
- **The flags** are letters: `g` starts the program in a process group of its own, so that the terminal's interrupt does not reach it; `i` gives it the default action for `SIGINT` and `SIGQUIT`, and `q` for `SIGTSTP`, `SIGTTIN` and `SIGTTOU`, whatever `:signal` has set here. It starts with no signal blocked.
- A program that cannot be started is an error of `:spawn` itself: `ENOENT`, `EACCES`, or `ENOEXEC` for a script with no `#!` line.
- Each program started is to be waited for, with `:wait`, or it stays in the system's process table until this program ends.

---

## 4. Functions

### 4.1 `process`

```silica
fn request(op: atom, reply_to: actor_ref, id: int64, arg: string) -> boolean
```

Casts a request to `:dangerous_process_worker` (§3.1). `true` when it was queued. Raises `actor_not_found` when no worker has the name (Silica §20.3.1). Effects: `concurrency`, declared inside.

```silica
fn names_arg(names: List[string, mem(normal)]) -> string
```

The `arg` of an `:env` request for several variables. `["HOME", "PWD"]` → `"HOME=PWD"`.

```silica
fn decode(raw: string) -> { id: int64, op: atom, ok: boolean, error_code: int64, error_name: string, error_text: string, value: int64, body: string }
```

Decodes a **re-created** reply (§3.3). A malformed one gives `id: -1`, `ok: false`, `error_code: -1`, `error_name: "OTHER"`. Cannot crash.

```silica
fn var(body: string, index: int64) -> { found: boolean, value: string }
```

The variable at `index`, from 0 in the order asked, of an `:env` body. `found` is false, and `value` `""`, when it is not set or there is no such index.

```silica
fn text(body: string) -> string
```

The path of a `:cwd` body; `""` for an empty body.

```silica
fn ids(body: string) -> { uid: int64, euid: int64, gid: int64, egid: int64 }
```

The ids of an `:ids` body. All are `-1` for a body that is not one, never 0, which would mean root.

```silica
fn pack(parts: List[string, mem(normal)]) -> string
```

The strings as a run of fields: the `arg` of `:spawn` and `:open`. Binary safe, but a `NUL` byte in a part makes the request fail (§7).

```silica
fn fields(body: string) -> List[string, mem(normal)]
```

Every field of a body, in order. It stops at a malformed field, so a body that is not fields gives the empty list.

```silica
fn decimal(n: int64) -> string
```

`n` in decimal: for a process id or a descriptor in an `arg`.

### 4.2 `dangerous_process`

```silica
fn worker(msg: (:process_request, atom, actor_ref, int64, string), state: int64) -> (:no_reply, int64)
```

The worker behaviour. Spawn it (§3.1); never call it. Effects: `external_danger`, `concurrency`.

---

## 5. Effects and Capabilities

### 5.1 Foreign Code

The compiler prints warning `W4001` for each of the two bindings. This is expected.

### 5.2 Module Names

A module that `use`s `dangerous_process` must itself be named `dangerous_*`, and so must every module that uses that one, up to the program's root (FFI §3.1). `process` is not dangerous.

### 5.3 Taint and `recreate`

A reply must not be printed, stored or sent on until it is re-created, and `recreate` may be called only in the handler that receives it (FFI §7.6, §7.7).

---

## 6. Actors and Messages

| Actor | Behaviour | Registered as | Receives | Sends |
|-------|-----------|---------------|----------|-------|
| process worker | `dangerous_process@worker` | `:dangerous_process_worker` | `(:process_request, atom, actor_ref, int64, string)` | `(:process_reply, string)` to `reply_to` |

A handler that also uses `extension-path` receives `(:path_reply, string) | (:process_reply, string)`.

---

## 7. Error Handling

| Condition | Reply |
|-----------|-------|
| `:chdir` to a missing folder, to a file, or without permission | `ok: false`, `ENOENT`, `ENOTDIR`, `EACCES` |
| `:cwd` when the current folder was removed | `ok: false`, `ENOENT` |
| `arg` contains a NUL byte | `ok: false`, `OTHER`, `error_code` 100002 |
| Unknown op | `ok: false`, `OTHER`, `error_code` 100001 |
| `arg` is not what the op takes (a `:spawn` with too few fields, a descriptor that is not a number) | `ok: false`, `OTHER`, `error_code` 100003 |
| `:spawn` of a missing file, one that may not be run, or a script with no `#!` | `ok: false`, `ENOENT`, `EACCES`, `ENOEXEC` |
| `:wait` for a process that is not a child, or was waited for already | `ok: false`, `ECHILD` |
| `:close`, `:dup` or `:read_until` of a descriptor that is not open | `ok: false`, `EBADF` |
| Re-created string is not a reply | `decode` gives `id: -1`, `ok: false` |

A fault inside the C code ends the worker, and its failure goes to the registered failure reporter.

---

## 8. Example

`examples/showenv/` is a complete program. Its handler:

```silica
fn asker(msg: (:process_reply, string), names: List[string, mem(normal)]) -> (:no_reply, List[string, mem(normal)]) {
    case msg of {
        (:process_reply, raw: string) -> {
            sequence proc[transport]
                rc: (:ok, string) | (:rejected, atom) <- recreate(raw, { max_bytes: 16777216 });
                _: boolean <- case rc of {
                    (:ok, text: string) -> on_reply(process@decode(text), names);
                    (:rejected, _why: atom) -> finish(1)
                }
            produces
                pure (:no_reply, names)
            end
        }
    }
}
```

---

## 9. Anti-Patterns (Must Not)

| Must not | Instead |
|----------|---------|
| Print, store or forward the `raw` string of a `(:process_reply, raw)` | `recreate` it first, in that handler (§5.3) |
| Compare `error_code` with a fixed errno number | Compare `error_name` |
| Read `body` or `value` without checking `ok` | Branch on `ok` |
| Treat an empty `value` from `var` as "not set" | Read `found` |
| Cast a relative path to another worker right after `:chdir` | Wait for the `:chdir` reply (§3.2) |
| Call `dangerous_process@worker`, or register it under another name | Spawn it as `:dangerous_process_worker` (§3.1) |
| Build the `arg` of `:spawn` or `:open` by hand | `pack/1` |
| Expect `:spawn` to search `$PATH`, or to pass this program's environment | Give the path and every variable (§3.5) |
| Keep the write end of a pipe open after starting its writer | `:close` it, or the reader waits for ever |
| Send other requests while a `:wait` without `nohang` is out, and expect them answered first | The worker answers in order (§3.2) |
| Read a whole file with `:read_until` | `extension-io` |

---

## 10. Versioning

Releases are tagged `vMAJOR.MINOR.PATCH`. Removing or changing an export, an op or a reply shape raises MAJOR; adding one raises MINOR.

| Version | Change |
|---------|--------|
| 0.1.0 | First release: `process` and the worker `dangerous_process`, with ops `:env :umask :ids :cwd :chdir :pid` |
| 0.2.0 | Starting programs: ops `:environ :exe :spawn :wait :signal :pipe :open :dup :close :temp :read_until`, and `pack/1`, `fields/1`, `decimal/1` |
