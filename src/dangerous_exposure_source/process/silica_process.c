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
   about the process itself, and one change to it, chdir. Two symbols:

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

enum { OP_ENV = 1, OP_UMASK = 2, OP_IDS = 3, OP_CWD = 4, OP_CHDIR = 5, OP_PID = 6 };

/* Wrapper-local error codes, beside errno values (which are all positive and small). */
#define SILICA_PROCESS_EBADOP 100001    /* an op number this wrapper does not know */
#define SILICA_PROCESS_ENUL 100002      /* the argument holds a NUL byte */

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

static int64_t run(int64_t op, char *arg, uint64_t len, int64_t *value) {
    if (strlen(arg) != len) return SILICA_PROCESS_ENUL;
    switch (op) {
    case OP_ENV: return do_env(arg, value);
    case OP_UMASK: *value = (int64_t)start_umask; return 0;
    case OP_IDS: return do_ids(value);
    case OP_CWD: return do_cwd(value);
    case OP_CHDIR: *value = 1; return chdir(arg) == 0 ? 0 : errno;
    case OP_PID: *value = (int64_t)getpid(); return 0;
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
    NAME(EACCES); NAME(EBADF); NAME(EBUSY); NAME(EINTR); NAME(EINVAL); NAME(EIO);
    NAME(ELOOP); NAME(EMFILE); NAME(ENAMETOOLONG); NAME(ENFILE); NAME(ENOENT); NAME(ENOMEM);
    NAME(ENOTDIR); NAME(EPERM); NAME(ERANGE); NAME(ESTALE); NAME(ETIMEDOUT);
#undef NAME
    default: return "OTHER";
    }
}

static const char *error_text(int64_t code) {
    switch (code) {
    case 0: return "";
    case SILICA_PROCESS_EBADOP: return "unknown process operation";
    case SILICA_PROCESS_ENUL: return "argument contains a NUL byte";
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
