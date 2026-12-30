/*
 * txiki.js
 *
 * Copyright (c) 2019-present Saúl Ibarra Corretgé <s@saghul.net>
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL
 * THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 */

#ifndef TJS_PRIVATE_H
#define TJS_PRIVATE_H

#include "list.h"
#include "tbuf.h"
#include "tjs.h"

#include <libwebsockets.h>
#include <mbedtls/x509_crt.h>
#include <quickjs.h>
#ifdef TJS_HAVE_SQLITE
#include <sqlite3.h>
#endif
#include <stdatomic.h>
#include <stdbool.h>
#ifndef _WIN32
#include <unistd.h>
#endif
#include <uv.h>
#ifdef TJS_HAVE_WASM
#include <wasm_export.h>
#endif

#ifndef STDIN_FILENO
#define STDIN_FILENO 0
#endif
#ifndef STDOUT_FILENO
#define STDOUT_FILENO 1
#endif
#ifndef STDERR_FILENO
#define STDERR_FILENO 2
#endif

#ifdef _MSC_VER
#define strncasecmp _strnicmp
#define strcasecmp  _stricmp
#endif

typedef struct TJSTimer TJSTimer;
typedef struct TJSBufPin TJSBufPin;

typedef struct {
    struct list_head link;
    JSValue promise;
    JSValue reason;
} TJSPendingRejection;

/* A native handle's GC-invisible self-pin, embedded in a struct to keep its JS
 * wrapper alive while a libuv operation is in flight. `obj` is a duplicated
 * reference to the wrapper that is deliberately NOT reported to the GC (so the
 * cycle collector can't free the wrapper mid-operation); `link` registers the
 * pin on TJSRuntime.handle_pins so teardown can drop it. `obj` is JS_UNDEFINED
 * (and the pin unlinked) when idle.
 *
 * `detach` quiesces the handle at the start of teardown so it stops running JS
 * during shutdown without a global flag. It must not touch the pin itself. Its
 * job depends on who owns the handle's close: lws-backed handles clear their JS
 * callbacks (lws closes them later, via lws_context_destroy), while libuv-backed
 * handles begin closing (maybe_close), so their close does not depend on the GC
 * collecting the wrapper. See tjs__detach_handles in vm.c. */
typedef struct TJSHandlePin {
    struct list_head link;
    JSValue obj;
    void (*detach)(struct TJSHandlePin *pin);
} TJSHandlePin;

/* Counted self-pin held while libuv requests (write, shutdown, send) are in
 * flight on a handle. Separate from the handle's read/listen/connect pin. */
typedef struct {
    TJSHandlePin pin;
    unsigned int count;
} TJSReqPin;

/* Native classes. Their JSClassIDs are allocated per runtime (TJSRuntime.class_ids),
 * since each runtime numbers its classes independently. */
typedef enum {
    TJS_CLASS_HTTPCLIENT,
    TJS_CLASS_HTTPSERVER,
    TJS_CLASS_WSCONN,
    TJS_CLASS_PORT,
    TJS_CLASS_BROADCAST,
    TJS_CLASS_FFI_POINTER,
    TJS_CLASS_FFI_EXTERNAL_AB,
    TJS_CLASS_FFI_TYPE,
    TJS_CLASS_UV_DLSYM,
    TJS_CLASS_FFI_CIF,
    TJS_CLASS_UV_LIB,
    TJS_CLASS_FFI_CLOSURE,
    TJS_CLASS_FILE,
    TJS_CLASS_DIR,
    TJS_CLASS_DIRENT,
    TJS_CLASS_STAT,
    TJS_CLASS_FSWATCH,
    TJS_CLASS_HASH,
    TJS_CLASS_COMPRESSOR,
    TJS_CLASS_DECOMPRESSOR,
    TJS_CLASS_SOCK,
    TJS_CLASS_PROCESS,
    TJS_CLASS_SQLITE3,
    TJS_CLASS_SQLITE3_STMT,
    TJS_CLASS_TCP,
    TJS_CLASS_TTY,
    TJS_CLASS_PIPE,
    TJS_CLASS_TLS,
    TJS_CLASS_UDP,
    TJS_CLASS_SIGNAL_HANDLER,
    TJS_CLASS_UTF8_DECODER,
    TJS_CLASS_URLSEARCHPARAMS,
    TJS_CLASS_URL,
    TJS_CLASS_WASM_MODULE,
    TJS_CLASS_WASM_INSTANCE,
    TJS_CLASS_WORKER,
    TJS_CLASS_WS,
    TJS_CLASS__COUNT
} TJSClass;

struct TJSRuntime {
    TJSRunOptions options;
    JSRuntime *rt;
    JSContext *ctx;
    uv_loop_t loop;
    struct {
        uv_check_t check;
        uv_idle_t idle;
        uv_prepare_t prepare;
    } jobs;
    uv_async_t stop;
    bool is_worker;
    /* Set by the parent thread when it reaps the worker; read by the worker's
     * interrupt handler to abort JS that never yields to the loop. */
    atomic_bool terminating;
    bool draining_microtasks;
    bool microtasks_stopped;
#ifdef TJS_HAVE_WASM
    struct {
        bool initialized;
        uint32_t stack_size;
    } wasm_ctx;
#endif
    struct {
        struct lws_context *ctx;
        struct lws_vhost *vh_direct;
        struct lws_vhost *vh_http_proxy;
        struct lws_vhost *vh_https_proxy;
        char **no_proxy_entries;
        int no_proxy_count;
        bool no_proxy_wildcard;
        char *cookie_jar_path;
        char *ca_bundle_path;
        uint8_t *ca_bundle_data;
        unsigned int ca_bundle_len;
        uv_async_t keepalive;
        int active_conns;
        /* Every lws context, vhost and wsi of this runtime binds to it. lws
         * refcounts its log context without a lock (LWS_MAX_SMP == 1), so
         * runtimes on different threads must not share lws's global one. It
         * must outlive all of them: see the assert in TJS_FreeRuntime. */
        lws_log_cx_t log_cx;
    } lws;
    struct {
        TJSTimer *timers;
        int64_t next_timer;
    } timers;
    struct {
        bool initialized;
        mbedtls_x509_crt cacert;
        char *ca_bundle_path;
    } tls;
    struct {
        JSValue promise_event_ctor;
        JSValue dispatch_event_func;
        JSValue import_map_resolver;
        JSValue cookie_jar_path_resolver;
        JSValue internal_core;
        JSValue internal_message_pipe;
        JSValue error_event_ctor;
    } builtins;
    /* Absolute paths of the --preload modules, NULL-terminated. Inherited by Workers. */
    char **preloads;
    struct list_head pending_rejections;
    /* Self-pins of all active native handles (TJSHandlePin), so teardown can
     * drop them and let the final GC collect and close the handles. */
    struct list_head handle_pins;
    /* Pin counts of the ArrayBuffers native requests are using (TJSBufferRef). */
    TJSBufPin *buf_pins;
    JSClassID class_ids[TJS_CLASS__COUNT];
};

static inline JSClassID tjs__class_id(JSContext *ctx, TJSClass c) {
    return ((TJSRuntime *) JS_GetContextOpaque(ctx))->class_ids[c];
}

static inline JSClassID tjs__class_id_rt(JSRuntime *rt, TJSClass c) {
    return ((TJSRuntime *) JS_GetRuntimeOpaque(rt))->class_ids[c];
}

/* Allocate (in this runtime) and register a native class. Idempotent per runtime.
 * Returns -1 with an exception pending on failure. */
int tjs__class_register(JSContext *ctx, TJSClass c, const JSClassDef *def);

/* Pin/unpin a native handle's JS wrapper for the duration of an async op, and
 * register/deregister the pin so teardown can release it. Idempotent: pinning an
 * already-pinned handle or unpinning an idle one is a no-op. */
void tjs__handle_pin(JSContext *ctx, TJSHandlePin *pin, JSValue obj);
void tjs__handle_unpin(JSContext *ctx, TJSHandlePin *pin);
/* Count one in-flight request; the first one pins `obj` (borrowed). Call only
 * once libuv has accepted the request. An undefined `obj` only counts. */
void tjs__req_pin_acquire(JSContext *ctx, TJSReqPin *rp, JSValue obj);
/* Release one request; the last one unpins, which may finalize the wrapper, so
 * it must be the last thing the request's callback does. */
void tjs__req_pin_release(JSContext *ctx, TJSReqPin *rp);
/* Teardown, before the lws context is destroyed: run each registered pin's
 * `detach` hook (no-op for pins without one) so lws-backed wrappers stop
 * dispatching to JS before their close callbacks fire. */
void tjs__detach_handles(TJSRuntime *qrt);
/* Teardown: drop every registered self-pin so the objects become collectable. */
void tjs__release_pins(TJSRuntime *qrt);
void tjs__free_buf_pins(TJSRuntime *qrt);

void tjs__mod_channel_init(JSContext *ctx, JSValue ns);

/* Worker main-channel bridge (mod_channel.c): a MessageChannel whose two sides
 * are owned by different threads' loops. The parent creates the two mailboxes
 * (each with one reserved ref), wraps a side on each loop with a port, and drops
 * both reserved refs once the ports exist. */
typedef struct TJSMailbox TJSMailbox;
bool tjs__channel_mailbox_pair(TJSMailbox **a, TJSMailbox **b);
JSValue tjs__channel_port_new(JSContext *ctx, TJSMailbox *rx, TJSMailbox *tx);
void tjs__channel_mailbox_unref(TJSMailbox *mb);
void tjs__channel_port_close(JSRuntime *rt, JSValue port_handle);
void tjs__channel_port_flush(JSRuntime *rt, JSValue port_handle);
void tjs__channel_port_unref(JSRuntime *rt, JSValue port_handle);
void tjs__channel_port_post_error(JSContext *ctx, JSValue port_handle, JSValueConst error_obj);

void tjs__mod_dns_init(JSContext *ctx, JSValue ns);
void tjs__mod_engine_init(JSContext *ctx, JSValue ns);
void tjs__mod_error_init(JSContext *ctx, JSValue ns);
void tjs__mod_ffi_init(JSContext *ctx, JSValue ns);
void tjs__mod_fs_init(JSContext *ctx, JSValue ns);
void tjs__mod_fswatch_init(JSContext *ctx, JSValue ns);
void tjs__mod_hashing_init(JSContext *ctx, JSValue ns);
void tjs__mod_httpclient_init(JSContext *ctx, JSValue ns);
void tjs__mod_miniz_init(JSContext *ctx, JSValue ns);
typedef struct TJSDecompressor TJSDecompressor;
TJSDecompressor *tjs__decompressor_create(JSContext *ctx, const char *format);
int tjs__decompressor_decompress(TJSDecompressor *d, const uint8_t *in, size_t in_len, TBuf *out);
void tjs__decompressor_destroy(TJSDecompressor *d, JSRuntime *rt);
void tjs__mod_os_init(JSContext *ctx, JSValue ns);
void tjs__mod_process_init(JSContext *ctx, JSValue ns);
void tjs__mod_signals_init(JSContext *ctx, JSValue ns);
#ifdef TJS_HAVE_SQLITE
void tjs__mod_sqlite3_init(JSContext *ctx, JSValue ns);
#endif
void tjs__mod_streams_init(JSContext *ctx, JSValue ns);
void tjs__mod_tls_init(JSContext *ctx, JSValue ns);
void tjs__mod_tls_cleanup(TJSRuntime *qrt);
void tjs__mod_sys_init(JSContext *ctx, JSValue ns);
void tjs__mod_text_coding_init(JSContext *ctx, JSValue ns);
void tjs__mod_timers_init(JSContext *ctx, JSValue ns);
void tjs__mod_udp_init(JSContext *ctx, JSValue ns);
#ifdef TJS_HAVE_WASM
void tjs__mod_wasm_init(JSContext *ctx, JSValue ns);
void tjs__wasm_global_init(void);
#endif
void tjs__mod_worker_init(JSContext *ctx, JSValue ns);
void tjs__webcrypto_init(JSContext *ctx, JSValue ns);
void tjs__mod_ws_init(JSContext *ctx, JSValue ns);
void tjs__mod_httpserver_init(JSContext *ctx, JSValue ns);
void tjs__mod_url_init(JSContext *ctx, JSValue ns);
#ifndef _WIN32
void tjs__mod_posix_socket_init(JSContext *ctx, JSValue ns);
#endif

JSValue tjs_new_error(JSContext *ctx, int err);
JSValue tjs_throw_errno(JSContext *ctx, int err);

JSValue tjs_new_pipe(JSContext *ctx);
uv_stream_t *tjs_pipe_get_stream(JSContext *ctx, JSValue obj);

void tjs__drain_microtasks(JSContext *ctx);
void tjs__execute_jobs(JSContext *ctx);

/* Forward an uncaught error from a worker to its parent so the parent's Worker
 * 'error' handler fires. No-op on the main runtime or if the worker has no pipe. */
void tjs__worker_post_error(JSContext *ctx, JSValueConst error);
/* Dispatch a cancelable 'error' event at the worker global scope (so self.onerror
 * fires) and, unless the event was canceled, forward it to the parent. No-op on
 * the main runtime. */
void tjs__worker_handle_uncaught(JSContext *ctx, JSValueConst exc);
JSModuleDef *tjs__load_builtin(JSContext *ctx, const char *name);
int tjs__load_file(JSContext *ctx, TBuf *dbuf, const char *filename);
int tjs_module_attr_checker(JSContext *ctx, void *opaque, JSValueConst attributes);
JSModuleDef *tjs_module_loader(JSContext *ctx, const char *module_name, void *opaque, JSValueConst attributes);
char *tjs_module_normalizer(JSContext *ctx, const char *base_name, const char *name, void *opaque);
bool tjs__is_file_url(const char *s);
/* Convert a file:// URL into a native path. Returns a js_malloc'd string, or
 * NULL with a pending TypeError if the URL can't be mapped to a local path. */
char *tjs__file_url_to_path(JSContext *ctx, const char *url);

int js_module_set_import_meta(JSContext *ctx, JSValue func_val, bool use_realpath, bool is_main);

JSValue tjs__get_args(JSContext *ctx);

int tjs__eval_bytecode(JSContext *ctx, const uint8_t *buf, size_t buf_len, bool check_promise);

void tjs__destroy_timers(TJSRuntime *qrt);

void tjs__sab_free(void *opaque, void *ptr);
void tjs__sab_dup(void *opaque, void *ptr);

extern const lws_plugin_evlib_t tjs_lws_evlib;

struct lws_context *tjs__lws_get_context(JSContext *ctx);
int tjs__lws_resolve_cookie_jar_path(TJSRuntime *qrt);
void tjs__lws_setup(void);
void tjs__lws_init_log_cx(TJSRuntime *qrt);
void tjs__lws_keepalive_init(TJSRuntime *qrt);
#ifdef _WIN32
void tjs__mbedtls_threading_init(void);
#endif
void tjs__lws_conn_ref(JSContext *ctx);
void tjs__lws_conn_unref(JSContext *ctx);
struct lws_vhost *tjs__lws_select_vhost(JSContext *ctx, const char *scheme, const char *hostname, int port);
int tjs__lws_load_http(TJSRuntime *qrt, TBuf *dbuf, const char *url);
void tjs__lws_format_host(char *buf, size_t buflen, const char *scheme, const char *host, int port);
void tjs__lws_request_path(const char *url, char *buf, size_t buflen);

uv_loop_t *TJS_GetLoop(TJSRuntime *qrt);
/* Stop a worker runtime from another thread, aborting any JS it is running
 * (unlike TJS_Stop, which waits for the running JS to return to the loop). */
void tjs__runtime_terminate(TJSRuntime *qrt);
TJSRuntime *TJS_NewRuntimeWorker(void);
TJSRuntime *TJS_NewRuntimeInternal(bool is_worker, TJSRunOptions *options);
JSValue TJS_EvalScript(JSContext *ctx, const char *filename);
JSValue TJS_EvalModule(JSContext *ctx, const char *filename, bool is_main);
JSValue TJS_EvalModuleContent(JSContext *ctx,
                              const char *filename,
                              bool is_main,
                              bool use_realpath,
                              const char *content,
                              size_t len);

#endif
