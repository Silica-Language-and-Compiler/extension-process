/*
   Copyright 2026 extension-process contributors

   Licensed under the Apache License, Version 2.0 (the "License");
   you may not use this file except in compliance with the License.
   You may obtain a copy of the License at

       http://www.apache.org/licenses/LICENSE-2.0

   Unless required by applicable law or agreed to in writing, software
   distributed under the License is distributed on an "AS IS" BASIS,
   WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
   See the License for the specific language governing permissions and
   limitations under the License.
*/

/* The C wrapper of extension-process (the FFI wrapper specification's "Fifi" form): questions
   about the process itself, chdir, and what a program needs to start other programs: spawn
   and wait, and descriptors to connect them with. Two symbols:

     silica_process_op(op, arg_ptr, arg_len) -> { tag, value, error_code }
         runs one operation and keeps its reply in a buffer of the calling thread
     silica_process_take(id) -> string
         hands over the reply to the last operation on this thread, as a malloc'd span, which
         the Silica runtime copies, zeroes and frees

   Every FFI worker actor runs on its own operating-system thread, so the thread-local reply
   belongs to exactly one worker.

   THE REPLY is a run of fields, each written <decimal length>:<bytes>, binary safe. The header
   is seven: id (the number given to take), op, tag (0 ok, 1 error), value, error_code (errno,
   or a wrapper code below), error_name (errno's name, such as "ENOENT", the same on every
   system; "OTHER" for one not listed below or a wrapper code), error_text (strerror's). Both
   are empty when tag is 0. Then the payload, by op:

     1 env     arg is names joined with '='. Two fields per name: "1" when the variable is
               set, else "0"; and its value ("" when not set). value is the number of names
     2 umask   none. value is the umask the program was started with (see below)
     3 ids     four fields: real user, effective user, real group, effective group. value is
               the effective user
     4 cwd     one field: the current folder, with no symbolic links in it. value is 1
     5 chdir   none. Makes the folder arg the current one, for the whole process
     6 pid     none. value is the process id
     7 environ one field per variable, "NAME=value", in the system's order. value is their
               number
     8 exe     one field: the path of the running program's file. value is 1
     9 spawn   starts a program. arg is fields: the program's path; flags; the descriptors;
               the number of arguments; each argument (the first is the program's name for
               itself); then each variable of its environment, "NAME=value". value is the
               new process id. No payload. See below
    10 wait    arg is "<pid>" or "<pid> nohang"; pid -1 is any child. Two fields: "exited"
               and the exit status, or "signaled" and the signal's number. value is the
               process id, or 0 when nohang found none that has ended
    11 signal  arg is "<NAME> ignore" or "<NAME> default", NAME being INT, QUIT, TERM, TSTP,
               TTIN, TTOU, PIPE, HUP or CHLD. No payload
    12 pipe    two fields: the descriptor to read from, the one to write to. value is the
               first
    13 open    arg is fields: letters, the permissions in octal, the path. The letters: r
               read, w write, + both, c create, t truncate, a append, x fail if it exists.
               value is the new descriptor
    14 dup     arg is a descriptor. value is a new one for the same open file
    15 close   arg is a descriptor
    16 temp    arg is a folder. Makes a file there that has no name any more. Two fields: a
               descriptor to write to it, and one to read it from the start. value is the
               first
    17 read_until  arg is "<fd> <byte> <max>". Reads one byte at a time until the byte
               <byte> (0 to 255; -1 for none) has been read, or <max> bytes, or the end.
               One field: the bytes. value is their number, 0 at the end

   DESCRIPTORS that pipe, open, dup and temp give are numbered 10 or more and are closed in a
   program that spawn starts. So such a program gets only what spawn's descriptors field
   says: words "<n>=<fd>", each making the program's descriptor n a copy of fd, or "<n>=-1",
   which closes n. Descriptors 0, 1 and 2 that are not mentioned are passed as they are.

   SPAWN'S FLAGS are letters: g puts the program in a process group of its own; i gives it
   the default action for SIGINT and SIGQUIT, q the same for SIGTSTP, SIGTTIN and SIGTTOU,
   whatever this program does with them. It starts with no signal blocked. A program that
   cannot be started (no such file, no permission) is an error of spawn itself.

   THE UMASK can only be read by setting it, for the whole process, and for that moment files
   that other threads make would get wrong modes. So it is read once, before main, while there
   is one thread. Silica programs have no way to set it for good. */

#define _GNU_SOURCE 1
#define _DARWIN_C_SOURCE 1

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <errno.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <signal.h>
#include <limits.h>
#include <spawn.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif

extern char **environ;

enum { OP_ENV = 1, OP_UMASK = 2, OP_IDS = 3, OP_CWD = 4, OP_CHDIR = 5, OP_PID = 6,
       OP_ENVIRON = 7, OP_EXE = 8, OP_SPAWN = 9, OP_WAIT = 10, OP_SIGNAL = 11, OP_PIPE = 12,
       OP_OPEN = 13, OP_DUP = 14, OP_CLOSE = 15, OP_TEMP = 16, OP_READ_UNTIL = 17 };

/* The lowest number of a descriptor that this wrapper hands out. */
#define FIRST_FD 10

/* Wrapper-local error codes, beside errno values (which are all positive and small). */
#define SILICA_PROCESS_EBADOP 100001    /* an op number this wrapper does not know */
#define SILICA_PROCESS_ENUL 100002      /* the argument holds a NUL byte */
#define SILICA_PROCESS_EARG 100003      /* the argument is not what the op takes */

typedef struct silica_process_tagged {
    int64_t tag;
    int64_t value;
    int64_t error_code;
} silica_process_tagged;

typedef struct silica_process_bytes {
    int64_t tag;
    const uint8_t *text_ptr;
    uint64_t text_len;
    int64_t error_code;
} silica_process_bytes;

static mode_t start_umask = 0;

__attribute__((constructor)) static void read_umask(void) {
    start_umask = umask(0);
    umask(start_umask);
}

/* ---- buffers of fields ----------------------------------------------------------------- */

typedef struct buffer {
    char *bytes;
    size_t len, cap;
    int failed;                 /* out of memory */
} buffer;

static void put(buffer *b, const void *bytes, size_t n) {
    if (b->failed) return;
    if (n > b->cap - b->len) {
        size_t cap = (b->len + n) * 2 + 256;
        char *grown = (char *)realloc(b->bytes, cap);
        if (grown == 0) { b->failed = 1; return; }
        b->bytes = grown;
        b->cap = cap;
    }
    if (n > 0) memcpy(b->bytes + b->len, bytes, n);
    b->len += n;
}

static void put_field(buffer *b, const char *text) {
    char head[32];
    size_t n = strlen(text);
    int h = snprintf(head, sizeof head, "%zu:", n);
    put(b, head, (size_t)h);
    put(b, text, n);
}

static void put_number(buffer *b, int64_t v) {
    char text[32];
    snprintf(text, sizeof text, "%lld", (long long)v);
    put_field(b, text);
}

/* The payload and outcome of the last operation on this thread. */
static __thread buffer payload;
static __thread int64_t last_op, last_tag, last_value, last_error;

/* ---- the operations --------------------------------------------------------------------- */

/* Each gives 0 with *value set, or an error code. */

static int64_t do_env(char *names, int64_t *value) {
    char *name = names;
    int64_t count = 0;
    while (name) {
        char *next = strchr(name, '=');
        const char *v;
        if (next) *next++ = 0;
        v = getenv(name);
        put_field(&payload, v ? "1" : "0");
        put_field(&payload, v ? v : "");
        count++;
        name = next;
    }
    *value = count;
    return 0;
}

static int64_t do_ids(int64_t *value) {
    put_number(&payload, (int64_t)getuid());
    put_number(&payload, (int64_t)geteuid());
    put_number(&payload, (int64_t)getgid());
    put_number(&payload, (int64_t)getegid());
    *value = (int64_t)geteuid();
    return 0;
}

static int64_t do_cwd(int64_t *value) {
    /* getcwd(0, 0) makes room for the whole path, on macOS and Linux alike. */
    char *cwd = getcwd(0, 0);
    if (cwd == 0) return errno;
    put_field(&payload, cwd);
    free(cwd);
    *value = 1;
    return 0;
}

static int64_t do_environ(int64_t *value) {
    int64_t count = 0;
    char **e;
    for (e = environ; e && *e; e++) { put_field(&payload, *e); count++; }
    *value = count;
    return 0;
}

static int64_t do_exe(int64_t *value) {
    char path[PATH_MAX];
#ifdef __APPLE__
    char raw[PATH_MAX];
    uint32_t size = (uint32_t)sizeof raw;
    if (_NSGetExecutablePath(raw, &size) != 0) return ENAMETOOLONG;
    if (realpath(raw, path) == 0) return errno;
#else
    ssize_t n = readlink("/proc/self/exe", path, sizeof path - 1);
    if (n < 0) return errno;
    path[n] = 0;
#endif
    put_field(&payload, path);
    *value = 1;
    return 0;
}

/* The field at *at, as a new string, and *at moved past it; 0 when there is none. */
static char *take_field(char **at) {
    char *p = *at, *out;
    size_t n = 0;
    if (*p < '0' || *p > '9') return 0;
    while (*p >= '0' && *p <= '9') {
        if (n > (size_t)1 << 40) return 0;
        n = n * 10 + (size_t)(*p++ - '0');
    }
    if (*p != ':' || strlen(p + 1) < n) return 0;
    out = (char *)malloc(n + 1);
    if (out == 0) return 0;
    memcpy(out, p + 1, n);
    out[n] = 0;
    *at = p + 1 + n;
    return out;
}

static void free_strings(char **v) {
    char **p;
    if (v == 0) return;
    for (p = v; *p; p++) free(*p);
    free(v);
}

/* The rest of the fields from *at, up to count of them (-1: all), as a vector that ends in 0. */
static char **take_fields(char **at, long count) {
    size_t n = 0, cap = 16;
    char **v = (char **)malloc(cap * sizeof *v);
    if (v == 0) return 0;
    v[0] = 0;
    while (count < 0 ? **at != 0 : (long)n < count) {
        char *f = take_field(at);
        if (f == 0) { free_strings(v); return 0; }
        if (n + 2 > cap) {
            char **grown = (char **)realloc(v, cap * 2 * sizeof *v);
            if (grown == 0) { free(f); free_strings(v); return 0; }
            v = grown;
            cap *= 2;
        }
        v[n++] = f;
        v[n] = 0;
    }
    return v;
}

static int64_t do_spawn(char *arg, int64_t *value) {
    char *at = arg, *path = take_field(&at), *flags = take_field(&at), *fds = take_field(&at);
    char *count = take_field(&at), **argv = 0, **envp = 0, *p;
    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attr;
    sigset_t none, defaults;
    short spawn_flags = POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF;
    int64_t error = SILICA_PROCESS_EARG;
    pid_t pid = 0;
    if (path && flags && fds && count) {
        argv = take_fields(&at, strtol(count, 0, 10));
        if (argv) envp = take_fields(&at, -1);
    }
    if (argv == 0 || envp == 0 || argv[0] == 0) goto done;
    if ((error = posix_spawn_file_actions_init(&actions)) != 0) goto done;
    if ((error = posix_spawnattr_init(&attr)) != 0) { posix_spawn_file_actions_destroy(&actions); goto done; }
    for (p = fds; error == 0 && *p; ) {
        char *end;
        long n = strtol(p, &end, 10), from;
        if (end == p || *end != '=') { error = SILICA_PROCESS_EARG; break; }
        p = end + 1;
        from = strtol(p, &end, 10);
        if (end == p) { error = SILICA_PROCESS_EARG; break; }
        p = end;
        while (*p == ' ') p++;
        if (from < 0) error = posix_spawn_file_actions_addclose(&actions, (int)n);
        else if (from != n) error = posix_spawn_file_actions_adddup2(&actions, (int)from, (int)n);
    }
    sigemptyset(&none);
    sigemptyset(&defaults);
    if (strchr(flags, 'i')) { sigaddset(&defaults, SIGINT); sigaddset(&defaults, SIGQUIT); }
    if (strchr(flags, 'q')) { sigaddset(&defaults, SIGTSTP); sigaddset(&defaults, SIGTTIN); sigaddset(&defaults, SIGTTOU); }
    if (strchr(flags, 'g')) { spawn_flags |= POSIX_SPAWN_SETPGROUP; posix_spawnattr_setpgroup(&attr, 0); }
    posix_spawnattr_setsigmask(&attr, &none);
    posix_spawnattr_setsigdefault(&attr, &defaults);
    posix_spawnattr_setflags(&attr, spawn_flags);
    if (error == 0) error = posix_spawn(&pid, path, &actions, &attr, argv, envp);
    posix_spawn_file_actions_destroy(&actions);
    posix_spawnattr_destroy(&attr);
    *value = (int64_t)pid;
done:
    free(path); free(flags); free(fds); free(count);
    free_strings(argv); free_strings(envp);
    return error;
}

static int64_t do_wait(char *arg, int64_t *value) {
    char *end;
    long pid = strtol(arg, &end, 10);
    int status = 0, options = 0;
    pid_t got;
    if (end == arg) return SILICA_PROCESS_EARG;
    if (strcmp(end, " nohang") == 0) options = WNOHANG;
    else if (*end != 0) return SILICA_PROCESS_EARG;
    do got = waitpid((pid_t)pid, &status, options); while (got < 0 && errno == EINTR);
    if (got < 0) return errno;
    *value = (int64_t)got;
    if (got == 0) return 0;
    if (WIFSIGNALED(status)) {
        put_field(&payload, "signaled");
        put_number(&payload, (int64_t)WTERMSIG(status));
    } else {
        put_field(&payload, "exited");
        put_number(&payload, (int64_t)WEXITSTATUS(status));
    }
    return 0;
}

static int signal_number(const char *name, size_t n) {
    static const struct { const char *name; int number; } known[] = {
        { "INT", SIGINT }, { "QUIT", SIGQUIT }, { "TERM", SIGTERM }, { "TSTP", SIGTSTP },
        { "TTIN", SIGTTIN }, { "TTOU", SIGTTOU }, { "PIPE", SIGPIPE }, { "HUP", SIGHUP },
        { "CHLD", SIGCHLD } };
    size_t i;
    for (i = 0; i < sizeof known / sizeof known[0]; i++)
        if (strlen(known[i].name) == n && memcmp(known[i].name, name, n) == 0) return known[i].number;
    return 0;
}

static int64_t do_signal(char *arg, int64_t *value) {
    char *space = strchr(arg, ' ');
    int number;
    void (*action)(int);
    if (space == 0) return SILICA_PROCESS_EARG;
    number = signal_number(arg, (size_t)(space - arg));
    if (strcmp(space + 1, "ignore") == 0) action = SIG_IGN;
    else if (strcmp(space + 1, "default") == 0) action = SIG_DFL;
    else return SILICA_PROCESS_EARG;
    if (number == 0) return SILICA_PROCESS_EARG;
    if (signal(number, action) == SIG_ERR) return errno;
    *value = 1;
    return 0;
}

/* Moves fd to a number of FIRST_FD or more, closed in the programs that spawn starts. */
static int lift(int fd) {
    int high, saved;
    if (fd < 0) return fd;
    high = fcntl(fd, F_DUPFD_CLOEXEC, FIRST_FD);
    saved = errno;
    close(fd);
    errno = saved;
    return high;
}

static int64_t do_pipe(int64_t *value) {
    int ends[2], r, w;
    if (pipe(ends) != 0) return errno;
    r = lift(ends[0]);
    if (r < 0) { int e = errno; close(ends[1]); return e; }
    w = lift(ends[1]);
    if (w < 0) { int e = errno; close(r); return e; }
    put_number(&payload, (int64_t)r);
    put_number(&payload, (int64_t)w);
    *value = (int64_t)r;
    return 0;
}

static int64_t do_open(char *arg, int64_t *value) {
    char *at = arg, *letters = take_field(&at), *mode = take_field(&at), *path = take_field(&at);
    int64_t error = SILICA_PROCESS_EARG;
    if (letters && mode && path && *at == 0) {
        int flags = strchr(letters, '+') ? O_RDWR : strchr(letters, 'w') ? O_WRONLY : O_RDONLY;
        int fd;
        if (strchr(letters, 'c')) flags |= O_CREAT;
        if (strchr(letters, 't')) flags |= O_TRUNC;
        if (strchr(letters, 'a')) flags |= O_APPEND;
        if (strchr(letters, 'x')) flags |= O_EXCL;
        do fd = open(path, flags, (mode_t)strtol(mode, 0, 8)); while (fd < 0 && errno == EINTR);
        fd = lift(fd);
        if (fd < 0) error = errno;
        else { error = 0; *value = (int64_t)fd; }
    }
    free(letters); free(mode); free(path);
    return error;
}

static int64_t fd_of(const char *arg, int *fd) {
    char *end;
    long v = strtol(arg, &end, 10);
    if (end == arg || *end != 0 || v < 0 || v > INT_MAX) return SILICA_PROCESS_EARG;
    *fd = (int)v;
    return 0;
}

static int64_t do_dup(char *arg, int64_t *value) {
    int fd, high;
    if (fd_of(arg, &fd) != 0) return SILICA_PROCESS_EARG;
    high = fcntl(fd, F_DUPFD_CLOEXEC, FIRST_FD);
    if (high < 0) return errno;
    *value = (int64_t)high;
    return 0;
}

static int64_t do_close(char *arg, int64_t *value) {
    int fd;
    if (fd_of(arg, &fd) != 0) return SILICA_PROCESS_EARG;
    *value = 1;
    return close(fd) == 0 ? 0 : errno;
}

static int64_t do_temp(char *arg, uint64_t len, int64_t *value) {
    static const char name[] = "/silica-XXXXXX";
    char *path = (char *)malloc((size_t)len + sizeof name);
    int w, r, e;
    if (path == 0) return ENOMEM;
    memcpy(path, arg, (size_t)len);
    memcpy(path + len, name, sizeof name);
    w = mkstemp(path);
    if (w < 0) { e = errno; free(path); return e; }
    r = open(path, O_RDONLY);
    e = errno;
    unlink(path);
    free(path);
    if (r < 0) { close(w); return e; }
    w = lift(w);
    if (w < 0) { e = errno; close(r); return e; }
    r = lift(r);
    if (r < 0) { e = errno; close(w); return e; }
    put_number(&payload, (int64_t)w);
    put_number(&payload, (int64_t)r);
    *value = (int64_t)w;
    return 0;
}

static int64_t do_read_until(char *arg, int64_t *value) {
    long fd, stop, max;
    buffer got = { 0, 0, 0, 0 };
    char head[32];
    int h;
    if (sscanf(arg, "%ld %ld %ld", &fd, &stop, &max) != 3 || fd < 0 || max < 1) return SILICA_PROCESS_EARG;
    while ((long)got.len < max) {
        unsigned char c;
        ssize_t n = read((int)fd, &c, 1);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) { int e = errno; free(got.bytes); return e; }
        if (n == 0) break;
        put(&got, &c, 1);
        if (got.failed || (long)c == stop) break;
    }
    if (got.failed) { free(got.bytes); return ENOMEM; }
    h = snprintf(head, sizeof head, "%zu:", got.len);
    put(&payload, head, (size_t)h);
    put(&payload, got.bytes, got.len);
    *value = (int64_t)got.len;
    free(got.bytes);
    return 0;
}

static int64_t run(int64_t op, char *arg, uint64_t len, int64_t *value) {
    if (strlen(arg) != len) return SILICA_PROCESS_ENUL;
    switch (op) {
    case OP_ENV: return do_env(arg, value);
    case OP_UMASK: *value = (int64_t)start_umask; return 0;
    case OP_IDS: return do_ids(value);
    case OP_CWD: return do_cwd(value);
    case OP_CHDIR: *value = 1; return chdir(arg) == 0 ? 0 : errno;
    case OP_PID: *value = (int64_t)getpid(); return 0;
    case OP_ENVIRON: return do_environ(value);
    case OP_EXE: return do_exe(value);
    case OP_SPAWN: return do_spawn(arg, value);
    case OP_WAIT: return do_wait(arg, value);
    case OP_SIGNAL: return do_signal(arg, value);
    case OP_PIPE: return do_pipe(value);
    case OP_OPEN: return do_open(arg, value);
    case OP_DUP: return do_dup(arg, value);
    case OP_CLOSE: return do_close(arg, value);
    case OP_TEMP: return do_temp(arg, len, value);
    case OP_READ_UNTIL: return do_read_until(arg, value);
    default: return SILICA_PROCESS_EBADOP;
    }
}

silica_process_tagged silica_process_op(int64_t op, const uint8_t *arg_ptr, uint64_t arg_len) {
    silica_process_tagged r = { 0, 0, 0 };
    char *arg = (char *)malloc((size_t)arg_len + 1);
    payload.len = 0;
    payload.failed = 0;
    if (arg == 0) {
        r.error_code = ENOMEM;
    } else {
        /* The argument arrives as bytes with a length; the system calls want a trailing NUL. */
        if (arg_len > 0) memcpy(arg, arg_ptr, (size_t)arg_len);
        arg[arg_len] = 0;
        r.error_code = run(op, arg, arg_len, &r.value);
        free(arg);
    }
    if (payload.failed) r.error_code = ENOMEM;
    if (r.error_code != 0) { r.tag = 1; r.value = 0; payload.len = 0; }
    last_op = op;
    last_tag = r.tag;
    last_value = r.value;
    last_error = r.error_code;
    return r;
}

/* ---- the reply -------------------------------------------------------------------------- */

static const char *error_name(int64_t code) {
    switch (code) {
    case 0: return "";
#define NAME(e) case e: return #e
    NAME(E2BIG); NAME(EACCES); NAME(EAGAIN); NAME(EBADF); NAME(EBUSY); NAME(ECHILD); NAME(EEXIST);
    NAME(EINTR); NAME(EINVAL); NAME(EIO); NAME(EISDIR); NAME(ELOOP); NAME(EMFILE);
    NAME(ENAMETOOLONG); NAME(ENFILE); NAME(ENOENT); NAME(ENOEXEC); NAME(ENOMEM); NAME(ENOSPC);
    NAME(ENOTDIR); NAME(ENXIO); NAME(EPERM); NAME(ERANGE); NAME(EROFS); NAME(ESTALE);
    NAME(ETIMEDOUT); NAME(ETXTBSY);
#undef NAME
    default: return "OTHER";
    }
}

static const char *error_text(int64_t code) {
    switch (code) {
    case 0: return "";
    case SILICA_PROCESS_EBADOP: return "unknown process operation";
    case SILICA_PROCESS_ENUL: return "argument contains a NUL byte";
    case SILICA_PROCESS_EARG: return "malformed argument";
    default: return strerror((int)code);
    }
}

silica_process_bytes silica_process_take(int64_t id) {
    silica_process_bytes r = { 0, 0, 0, 0 };
    buffer out = { 0, 0, 0, 0 };
    put_number(&out, id);
    put_number(&out, last_op);
    put_number(&out, last_tag);
    put_number(&out, last_value);
    put_number(&out, last_error);
    put_field(&out, error_name(last_error));
    put_field(&out, error_text(last_error));
    put(&out, payload.bytes, payload.len);
    payload.len = 0;
    if (out.failed) { free(out.bytes); r.tag = 1; r.error_code = ENOMEM; return r; }
    r.text_ptr = (const uint8_t *)out.bytes;
    r.text_len = (uint64_t)out.len;
    return r;
}
