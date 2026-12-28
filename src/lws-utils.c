/*
 * txiki.js
 *
 * Copyright (c) 2026-present Saúl Ibarra Corretgé <s@saghul.net>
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

#include "cacert.h"
#include "mem.h"
#include "private.h"
#include "version.h"

#include <string.h>

#ifdef _MSC_VER
#define strtok_r strtok_s
#endif

#define TJS__UA_STRING                                                                                                 \
    "txiki.js/" STRINGIFY(TJS_VERSION_MAJOR) "." STRINGIFY(TJS_VERSION_MINOR) "." STRINGIFY(TJS_VERSION_PATCH)         \
        TJS_VERSION_SUFFIX

extern const struct lws_protocols tjs_ws_protocol;
extern const struct lws_protocols tjs_http_protocol;

/* Format the value of the HTTP "Host" header for a client connection into buf.
 * lws emits lws_client_connect_info.host verbatim, so a non-default port must
 * be appended and IPv6 literals bracketed (RFC 7230 §5.4 / RFC 3986 §3.2.2).
 * lws_parse_uri_create() stores IPv6 hosts without their brackets and defaults
 * the port to 80 (http/ws) or 443 (https/wss). */
void tjs__lws_format_host(char *buf, size_t buflen, const char *scheme, const char *host, int port) {
    int default_port = (!strcmp(scheme, "https") || !strcmp(scheme, "wss")) ? 443 : 80;
    bool is_ipv6 = strchr(host, ':') != NULL;
    const char *lb = is_ipv6 ? "[" : "";
    const char *rb = is_ipv6 ? "]" : "";

    if (port == default_port) {
        lws_snprintf(buf, buflen, "%s%s%s", lb, host, rb);
    } else {
        lws_snprintf(buf, buflen, "%s%s%s:%d", lb, host, rb, port);
    }
}

/* Format the origin-form request path of url into buf. It is derived from the
 * original string because lws_parse_uri_create() strips one leading '/' from
 * the path except when nothing would remain, so its path is ambiguous: "/" can
 * come from "", "/" or "//". The authority ends at the first '/' or '?', the
 * same place lws's host/port scan stops. */
void tjs__lws_request_path(const char *url, char *buf, size_t buflen) {
    const char *p = strstr(url, "://");
    p = p ? p + 3 : url;
    p += strcspn(p, "/?");

    lws_snprintf(buf, buflen, "%s%s", *p == '/' ? "" : "/", p);
}

#define TJS_LWS_HTTP_LOAD_PROTOCOL_NAME "tjs-http-load"

typedef struct {
    TBuf *dbuf;
    int status;
    bool done;
    char redirect_url[2048];
} TJSHttpLoadCtx;

static int tjs_lws_http_load_callback(struct lws *wsi,
                                      enum lws_callback_reasons reason,
                                      void *user,
                                      void *in,
                                      size_t len) {
    TJSHttpLoadCtx *ctx = (TJSHttpLoadCtx *) user;

    if (!ctx) {
        return 0;
    }

    switch (reason) {
        case LWS_CALLBACK_ESTABLISHED_CLIENT_HTTP:
            ctx->status = (int) lws_http_client_http_response(wsi);
            break;

        case LWS_CALLBACK_RECEIVE_CLIENT_HTTP: {
            char buffer[4096 + LWS_PRE];
            char *px = buffer + LWS_PRE;
            int lenx = sizeof(buffer) - LWS_PRE;

            if (lws_http_client_read(wsi, &px, &lenx) < 0) {
                return -1;
            }
            break;
        }

        case LWS_CALLBACK_RECEIVE_CLIENT_HTTP_READ:
            if (tbuf_put(ctx->dbuf, (const uint8_t *) in, len)) {
                return -1;
            }
            break;

        case LWS_CALLBACK_COMPLETED_CLIENT_HTTP:
            ctx->done = true;
            break;

        case LWS_CALLBACK_CLOSED_CLIENT_HTTP:
            if (!ctx->done) {
                ctx->status = -1;
                ctx->done = true;
            }
            break;

        case LWS_CALLBACK_CLIENT_CONNECTION_ERROR:
            ctx->status = -1;
            ctx->done = true;
            break;

        case LWS_CALLBACK_TIMER:
            ctx->status = -2;
            ctx->done = true;
            return -1;

        case LWS_CALLBACK_CLIENT_HTTP_REDIRECT:
            /* Capture the redirect target so we can retry on cross-host
             * failures.  Return 0 to let lws try the built-in redirect. */
            if (in) {
                lws_strncpy(ctx->redirect_url, (const char *) in, sizeof(ctx->redirect_url));
            }
            return 0;

        case LWS_CALLBACK_CLIENT_APPEND_HANDSHAKE_HEADER: {
            unsigned char **p = (unsigned char **) in, *end = (*p) + len;

            if (lws_add_http_header_by_name(wsi,
                                            (const unsigned char *) "user-agent:",
                                            (const unsigned char *) TJS__UA_STRING,
                                            (int) strlen(TJS__UA_STRING),
                                            p,
                                            end)) {
                return -1;
            }
            break;
        }

        default:
            break;
    }

    return 0;
}

static const struct lws_protocols tjs_http_load_protocol = {
    .name = TJS_LWS_HTTP_LOAD_PROTOCOL_NAME,
    .callback = tjs_lws_http_load_callback,
    .per_session_data_size = 0,
    .rx_buffer_size = 0,
};

static void tjs__lws_keepalive_cb(uv_async_t *handle) {
    /* No-op; the handle just keeps the loop alive when referenced. */
    (void) handle;
}

static void *tjs__lws_realloc(void *ptr, size_t size, const char *reason) {
    (void) reason;
    if (size == 0) {
        tjs__free(ptr);
        return NULL;
    }
    if (ptr == NULL) {
        return tjs__malloc(size);
    }
    return tjs__realloc(ptr, size);
}

void tjs__lws_setup(void) {
    /* Must run before any lws call that allocates (e.g. lws_parse_uri_create)
     * so every lws allocation is paired with the same allocator. Setting it
     * later would free early allocations with the wrong free function. */
    lws_set_allocator(tjs__lws_realloc);
    lws_set_log_level(0, NULL);
}

/* Called at runtime creation rather than from tjs__lws_init: module loading
 * over http (tjs__lws_load_http) creates a one-shot lws context that may come
 * before the runtime's main lws context exists. Mirrors lws's global log
 * context after lws_set_log_level(0, NULL) above, so logs stay off. */
void tjs__lws_init_log_cx(TJSRuntime *qrt) {
    memset(&qrt->lws.log_cx, 0, sizeof(qrt->lws.log_cx));
    qrt->lws.log_cx.u.emit = lwsl_emit_stderr;
    qrt->lws.log_cx.lll_flags = 0;
}

static void tjs__load_ca_bundle(TJSRuntime *qrt) {
    if (qrt->lws.ca_bundle_data || !qrt->lws.ca_bundle_path) {
        return;
    }

    TBuf dbuf;
    tbuf_init(qrt->ctx, &dbuf);

    if (tjs__load_file(qrt->ctx, &dbuf, qrt->lws.ca_bundle_path) == 0 && dbuf.size > 0) {
        /* lws's mbedtls backend parses a mem CA bundle as PEM only when the
         * buffer is NUL-terminated and the length passed to mbedtls includes
         * that NUL; otherwise it misdetects DER and fails. Keep ca_bundle_len
         * as the content length and append a NUL so tjs__set_ca_info can pass
         * len + 1. */
        size_t content_len = dbuf.size;
        if (tbuf_putc(&dbuf, 0) == 0) {
            qrt->lws.ca_bundle_data = dbuf.buf;
            qrt->lws.ca_bundle_len = (unsigned int) content_len;
        } else {
            tbuf_free(&dbuf);
        }
    } else {
        tbuf_free(&dbuf);
    }
}

static void tjs__set_ca_info(TJSRuntime *qrt, struct lws_context_creation_info *info) {
    tjs__load_ca_bundle(qrt);

    /* lws's mbedtls backend feeds client_ssl_ca_mem straight to
     * mbedtls_x509_crt_parse(), which only treats the buffer as PEM when the
     * length includes the trailing NUL (otherwise it parses as DER and fails
     * with -0x2180). Both buffers here are NUL-terminated, so pass len + 1. */
    if (qrt->lws.ca_bundle_data) {
        info->client_ssl_ca_mem = qrt->lws.ca_bundle_data;
        info->client_ssl_ca_mem_len = qrt->lws.ca_bundle_len + 1;
    } else {
        info->client_ssl_ca_mem = tjs_cacert_pem;
        info->client_ssl_ca_mem_len = (unsigned int) tjs_cacert_pem_len + 1;
    }
}

/*
 * Per-scheme proxy configuration.
 *
 * We parse the proxy env vars ourselves and pass the host and port to lws as
 * separate fields (http_proxy_address + http_proxy_port) via
 * lws_context_creation_info, rather than letting lws read the env var itself.
 * Two lws limitations make this necessary:
 *
 *   1. lws_set_proxy() does not truncate the address at the ':' before the
 *      port (the historical "*p = '\0'" was dropped upstream), so handing it a
 *      "host:port" string leaves the ":port" suffix in http_proxy_address,
 *      which is then used verbatim as the DNS peer address and breaks
 *      resolution.  Passing the port separately keeps the address clean.
 *
 *   2. lws_parse_uri_create() does not understand userinfo: its host scan
 *      stops at the first ':', so "user:pass@host" would parse as host="user".
 *      We therefore split any "userinfo@" prefix off ourselves before parsing,
 *      and hand it back to lws_set_proxy() (which base64-encodes it for the
 *      Proxy-Authorization header) as part of http_proxy_address.
 *
 * Setting http_proxy_address in the info struct also makes lws skip its own
 * getenv("http_proxy") code path.
 */
typedef struct {
    char auth_address[512]; /* "userinfo@host" or "host", never a port (for lws_set_proxy / lws_set_socks) */
    char hostname[256];     /* just host, no userinfo/port (for no_proxy matching) */
    unsigned int port;
    bool is_socks5; /* proxy URL used a socks5/socks5h/socks scheme */
} TJSProxyConfig;

static bool tjs__try_proxy_env(const char *name, char *buf, size_t bufsize) {
    size_t size = bufsize;

    return uv_os_getenv(name, buf, &size) == 0 && size > 0;
}

static bool tjs__parse_proxy_url(const char *env_name1, const char *env_name2, TJSProxyConfig *out) {
    memset(out, 0, sizeof(*out));

    char buf[512];

    if (!tjs__try_proxy_env(env_name1, buf, sizeof(buf)) &&
        (!env_name2 || !tjs__try_proxy_env(env_name2, buf, sizeof(buf)))) {
        return false;
    }

    /*
     * Split off any "userinfo@" prefix before handing the URL to
     * lws_parse_uri_create() (see the note above on why it can't parse
     * userinfo itself).  userinfo ends at the last '@' within the authority.
     */
    const char *authority = buf;
    const char *scheme_sep = strstr(buf, "://");
    if (scheme_sep) {
        authority = scheme_sep + 3;
    }

    const char *path = authority + strcspn(authority, "/?");
    const char *userinfo_end = NULL;
    for (const char *p = authority; p < path; p++) {
        if (*p == '@') {
            userinfo_end = p;
        }
    }

    char userinfo[256] = { 0 };
    char clean[512];

    if (userinfo_end) {
        size_t ulen = (size_t) (userinfo_end - authority);
        lws_strncpy(userinfo, authority, ulen + 1 < sizeof(userinfo) ? ulen + 1 : sizeof(userinfo));

        /* Rebuild the URL without the userinfo: scheme + host[:port][/...]. */
        size_t prefix = (size_t) (authority - buf);
        if (prefix >= sizeof(clean)) {
            return false;
        }
        memcpy(clean, buf, prefix);
        lws_strncpy(clean + prefix, userinfo_end + 1, sizeof(clean) - prefix);
    } else {
        lws_strncpy(clean, buf, sizeof(clean));
    }

    lws_parse_uri_t *uri = lws_parse_uri_create(clean);
    if (!uri) {
        return false;
    }

    /* Detect SOCKS5 scheme (socks5, socks5h, or bare socks). */
    out->is_socks5 = !strcmp(uri->scheme, "socks5") || !strcmp(uri->scheme, "socks5h") || !strcmp(uri->scheme, "socks");

    /* hostname (no userinfo, no port) is used for no_proxy matching. */
    lws_strncpy(out->hostname, uri->host, sizeof(out->hostname));
    out->port = uri->port;

    /*
     * auth_address is handed to lws_set_proxy() via http_proxy_address: the
     * host plus any userinfo (for Proxy-Authorization), but never the port.
     */
    if (userinfo[0]) {
        lws_snprintf(out->auth_address, sizeof(out->auth_address), "%s@%s", userinfo, uri->host);
    } else {
        lws_strncpy(out->auth_address, uri->host, sizeof(out->auth_address));
    }

    lws_parse_uri_destroy(&uri);

    return out->port > 0 && out->hostname[0];
}

static void tjs__parse_no_proxy(TJSRuntime *qrt) {
    char buf[2048];

    if (!tjs__try_proxy_env("no_proxy", buf, sizeof(buf)) && !tjs__try_proxy_env("NO_PROXY", buf, sizeof(buf))) {
        return;
    }

    /* Count entries (comma-separated). */
    int count = 1;
    for (const char *p = buf; *p; p++) {
        if (*p == ',') {
            count++;
        }
    }

    qrt->lws.no_proxy_entries = js_mallocz(qrt->ctx, count * sizeof(char *));
    if (!qrt->lws.no_proxy_entries) {
        return;
    }

    int idx = 0;
    char *saveptr = NULL;
    char *token = strtok_r(buf, ",", &saveptr);

    while (token && idx < count) {
        /* Trim leading whitespace. */
        while (*token == ' ') {
            token++;
        }

        /* Trim trailing whitespace. */
        size_t len = strlen(token);
        while (len > 0 && token[len - 1] == ' ') {
            len--;
        }

        if (len == 0) {
            token = strtok_r(NULL, ",", &saveptr);
            continue;
        }

        if (len == 1 && token[0] == '*') {
            qrt->lws.no_proxy_wildcard = true;
            token = strtok_r(NULL, ",", &saveptr);
            continue;
        }

        qrt->lws.no_proxy_entries[idx] = js_strndup(qrt->ctx, token, len);
        idx++;
        token = strtok_r(NULL, ",", &saveptr);
    }

    qrt->lws.no_proxy_count = idx;
}

static bool tjs__proxy_configs_equal(const TJSProxyConfig *a, const TJSProxyConfig *b) {
    return a->port == b->port && a->is_socks5 == b->is_socks5 && !strcmp(a->auth_address, b->auth_address);
}

static struct lws_vhost *tjs__create_client_vhost(TJSRuntime *qrt, const char *name, const TJSProxyConfig *proxy) {
    const struct lws_protocols protocols[] = {
        tjs_http_protocol,
        tjs_ws_protocol,
        LWS_PROTOCOL_LIST_TERM,
    };

    struct lws_context_creation_info vinfo;
    memset(&vinfo, 0, sizeof(vinfo));

    vinfo.port = CONTEXT_PORT_NO_LISTEN;
    vinfo.protocols = protocols;
    /*
     * H2_JUST_FIX_WINDOW_UPDATE_OVERFLOW: some h2 servers (e.g. Cloudflare)
     * send a connection-level WINDOW_UPDATE that pushes the tx-credit window
     * to exactly 2^31, one over the spec max; without this lws treats it as a
     * fatal flow-control error and drops the connection. The option makes lws
     * clamp the window instead. lws's own minimal-http-client sets it too.
     */
    vinfo.options = LWS_SERVER_OPTION_DO_SSL_GLOBAL_INIT | LWS_SERVER_OPTION_H2_JUST_FIX_WINDOW_UPDATE_OVERFLOW;
    vinfo.vhost_name = name;
    vinfo.log_cx = &qrt->lws.log_cx;
    /*
     * ALPN list offered on TLS-over-TCP client handshakes.  lws derives its
     * default from the enabled roles, which on an HTTP/3-capable build means
     * "h2,h3,h3,wt,http/1.1" — it offers h3 (and WebTransport) over TCP, where
     * neither can exist.  Most servers ignore the bogus entries, but Fastly
     * selects h3, and lws then takes its QUIC-negotiated-h3 path on a TCP
     * socket: the connection migrates to a new wsi, the request is left queued
     * on the txn queue, and fetch() never settles.  The h3 path sets ALPN "h3"
     * per connection (httpclient.c), which overrides this.
     */
    vinfo.alpn = "h2,http/1.1";
    vinfo.pt_serv_buf_size = 16384;
    vinfo.max_http_header_data2 = 16384;

    tjs__set_ca_info(qrt, &vinfo);

    /*
     * Configure exactly one proxy kind per vhost and pin the other to ""
     * so lws does not silently fall back to its own getenv() of http_proxy /
     * socks_proxy (lws reads those when the corresponding info field is NULL).
     */
    if (proxy && proxy->is_socks5) {
        vinfo.socks_proxy_address = proxy->auth_address;
        vinfo.socks_proxy_port = proxy->port;
        vinfo.http_proxy_address = "";
        vinfo.http_proxy_port = 0;
    } else if (proxy) {
        vinfo.http_proxy_address = proxy->auth_address;
        vinfo.http_proxy_port = proxy->port;
        vinfo.socks_proxy_address = "";
    } else {
        /* Force no proxy: empty addresses make lws_set_proxy / lws_set_socks
         * fail silently and the vhost talks directly. */
        vinfo.http_proxy_address = "";
        vinfo.http_proxy_port = 0;
        vinfo.socks_proxy_address = "";
    }

    return lws_create_vhost(qrt->lws.ctx, &vinfo);
}

/* Once resolved the path is fixed, so that every context of this runtime, and the
 * workers which inherit it, use the same jar. */
int tjs__lws_resolve_cookie_jar_path(TJSRuntime *qrt) {
    JSContext *ctx = qrt->ctx;

    if (qrt->lws.cookie_jar_path || JS_IsUndefined(qrt->builtins.cookie_jar_path_resolver)) {
        return 0;
    }

    JSValue ret = JS_Call(ctx, qrt->builtins.cookie_jar_path_resolver, JS_UNDEFINED, 0, NULL);
    if (JS_IsException(ret)) {
        return -1;
    }

    const char *path = JS_ToCString(ctx, ret);
    JS_FreeValue(ctx, ret);
    if (!path) {
        return -1;
    }

    qrt->lws.cookie_jar_path = js_strdup(ctx, path);
    JS_FreeCString(ctx, path);

    return qrt->lws.cookie_jar_path ? 0 : -1;
}

static void tjs__lws_init(TJSRuntime *qrt) {
    struct lws_context_creation_info info;
    memset(&info, 0, sizeof(info));

    info.port = CONTEXT_PORT_NO_LISTEN;
    info.options = LWS_SERVER_OPTION_DO_SSL_GLOBAL_INIT | LWS_SERVER_OPTION_EXPLICIT_VHOSTS;
    /* Match Node.js / Deno default max header size (16 KiB). */
    info.pt_serv_buf_size = 16384;
    info.max_http_header_data2 = 16384;

    /* Use the existing libuv event loop via our own event lib. */
    info.event_lib_custom = &tjs_lws_evlib;
    void *foreign_loops[1] = { &qrt->loop };
    info.foreign_loops = foreign_loops;

    /* Cookie jar is context-level in lws, must be set here. It may be NULL for
     * runtimes not created through run-main (embedders): lws then doesn't persist cookies. */
    info.http_nsc_filepath = qrt->lws.cookie_jar_path;
    info.log_cx = &qrt->lws.log_cx;

    qrt->lws.ctx = lws_create_context(&info);

    /* Parse per-scheme proxy settings. */
    TJSProxyConfig http_proxy, https_proxy;
    bool have_http = tjs__parse_proxy_url("http_proxy", "HTTP_PROXY", &http_proxy);
    bool have_https = tjs__parse_proxy_url("https_proxy", "HTTPS_PROXY", &https_proxy);

    /* Fall back to all_proxy / ALL_PROXY. */
    if (!have_http) {
        have_http = tjs__parse_proxy_url("all_proxy", "ALL_PROXY", &http_proxy);
    }

    if (!have_https) {
        have_https = tjs__parse_proxy_url("all_proxy", "ALL_PROXY", &https_proxy);
    }

    /* Parse no_proxy. */
    tjs__parse_no_proxy(qrt);

    /* Create client vhosts. */
    qrt->lws.vh_direct = tjs__create_client_vhost(qrt, "tjs-direct", NULL);

    if (have_http) {
        qrt->lws.vh_http_proxy = tjs__create_client_vhost(qrt, "tjs-http-proxy", &http_proxy);
    }

    if (have_https) {
        /* Reuse the http-proxy vhost if configs are identical. */
        if (have_http && tjs__proxy_configs_equal(&http_proxy, &https_proxy)) {
            qrt->lws.vh_https_proxy = qrt->lws.vh_http_proxy;
        } else {
            qrt->lws.vh_https_proxy = tjs__create_client_vhost(qrt, "tjs-https-proxy", &https_proxy);
        }
    }
}

void tjs__lws_keepalive_init(TJSRuntime *qrt) {
    /* Stays unrefed when idle so the loop can exit, gets refed while client
     * connections are in flight to prevent the loop from exiting during async
     * DNS resolution. Owned by the runtime rather than the lazily (re)created
     * lws context: JS running during the teardown drain can re-create the
     * context while a previous close of this handle is still pending, and
     * re-initializing a closing handle corrupts the loop's handle queue. */
    CHECK_EQ(uv_async_init(&qrt->loop, &qrt->lws.keepalive, tjs__lws_keepalive_cb), 0);
    uv_unref((uv_handle_t *) &qrt->lws.keepalive);
    qrt->lws.active_conns = 0;
}

void tjs__lws_conn_ref(JSContext *ctx) {
    TJSRuntime *qrt = TJS_GetRuntime(ctx);
    CHECK_NOT_NULL(qrt);
    if (qrt->lws.active_conns++ == 0) {
        uv_ref((uv_handle_t *) &qrt->lws.keepalive);
    }
}

void tjs__lws_conn_unref(JSContext *ctx) {
    TJSRuntime *qrt = TJS_GetRuntime(ctx);
    CHECK_NOT_NULL(qrt);
    if (--qrt->lws.active_conns == 0) {
        uv_unref((uv_handle_t *) &qrt->lws.keepalive);
    }
}

struct lws_context *tjs__lws_get_context(JSContext *ctx) {
    TJSRuntime *qrt = TJS_GetRuntime(ctx);
    CHECK_NOT_NULL(qrt);

    if (!qrt->lws.ctx) {
        if (tjs__lws_resolve_cookie_jar_path(qrt) != 0) {
            return NULL;
        }
        tjs__lws_init(qrt);
    }

    return qrt->lws.ctx;
}

static bool tjs__hostname_matches_no_proxy(const char *hostname, int port, const char *entry) {
    /* Check for port-specific entry: "host:port". */
    const char *colon = strrchr(entry, ':');
    int entry_port = 0;
    size_t entry_host_len;

    if (colon && colon != entry) {
        entry_port = atoi(colon + 1);
        entry_host_len = (size_t) (colon - entry);
    } else {
        entry_host_len = strlen(entry);
    }

    /* If the entry specifies a port, it must match. */
    if (entry_port > 0 && entry_port != port) {
        return false;
    }

    size_t hlen = strlen(hostname);

    if (entry[0] == '.') {
        /* Suffix match: ".example.com" matches "foo.example.com" and "example.com". */
        if (hlen >= entry_host_len && !strncasecmp(hostname + hlen - entry_host_len, entry, entry_host_len)) {
            return true;
        }

        /* Also match bare domain: ".example.com" matches "example.com". */
        if (hlen == entry_host_len - 1 && !strncasecmp(hostname, entry + 1, hlen)) {
            return true;
        }

        return false;
    }

    /* Exact case-insensitive match on the hostname part. */
    return hlen == entry_host_len && !strncasecmp(hostname, entry, entry_host_len);
}

struct lws_vhost *tjs__lws_select_vhost(JSContext *ctx, const char *scheme, const char *hostname, int port) {
    TJSRuntime *qrt = TJS_GetRuntime(ctx);
    CHECK_NOT_NULL(qrt);

    /* Check no_proxy list. */
    if (qrt->lws.no_proxy_wildcard) {
        return qrt->lws.vh_direct;
    }

    for (int i = 0; i < qrt->lws.no_proxy_count; i++) {
        if (tjs__hostname_matches_no_proxy(hostname, port, qrt->lws.no_proxy_entries[i])) {
            return qrt->lws.vh_direct;
        }
    }

    /* Select proxy vhost based on scheme. */
    if (!strcmp(scheme, "http") || !strcmp(scheme, "ws")) {
        return qrt->lws.vh_http_proxy ? qrt->lws.vh_http_proxy : qrt->lws.vh_direct;
    }

    if (!strcmp(scheme, "https") || !strcmp(scheme, "wss")) {
        return qrt->lws.vh_https_proxy ? qrt->lws.vh_https_proxy : qrt->lws.vh_direct;
    }

    return qrt->lws.vh_direct;
}

static int tjs__lws_load_http_once(TJSRuntime *qrt, TJSHttpLoadCtx *load_ctx, const char *url) {
    load_ctx->status = -1;
    load_ctx->done = false;
    load_ctx->redirect_url[0] = '\0';

    /* Parse URL. */
    lws_parse_uri_t *uri = lws_parse_uri_create(url);
    if (!uri) {
        return -1;
    }

    bool use_ssl = !strcmp(uri->scheme, "https");

    char full_path[TJS_PATH_MAX];
    tjs__lws_request_path(url, full_path, sizeof(full_path));

    /* Resolve DNS synchronously.  The lws async DNS resolver is
     * unreliable in a temporary poll-based context. */
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    uv_getaddrinfo_t dns_req;
    if (uv_getaddrinfo(&qrt->loop, &dns_req, NULL, uri->host, NULL, &hints)) {
        lws_parse_uri_destroy(&uri);
        return -1;
    }

    char ip_str[INET6_ADDRSTRLEN];
    if (dns_req.addrinfo->ai_family == AF_INET6) {
        struct sockaddr_in6 *sa6 = (struct sockaddr_in6 *) dns_req.addrinfo->ai_addr;
        uv_inet_ntop(AF_INET6, &sa6->sin6_addr, ip_str, sizeof(ip_str));
    } else {
        struct sockaddr_in *sa = (struct sockaddr_in *) dns_req.addrinfo->ai_addr;
        uv_inet_ntop(AF_INET, &sa->sin_addr, ip_str, sizeof(ip_str));
    }
    uv_freeaddrinfo(dns_req.addrinfo);

    const struct lws_protocols protocols[] = {
        tjs_http_load_protocol,
        LWS_PROTOCOL_LIST_TERM,
    };

    struct lws_context_creation_info info;
    memset(&info, 0, sizeof(info));

    info.port = CONTEXT_PORT_NO_LISTEN;
    info.protocols = protocols;
    /* See tjs__create_client_vhost: tolerate h2 servers that overflow the
     * connection-level window (e.g. Cloudflare) instead of dropping them. */
    info.options = LWS_SERVER_OPTION_DO_SSL_GLOBAL_INIT | LWS_SERVER_OPTION_H2_JUST_FIX_WINDOW_UPDATE_OVERFLOW;
    info.log_cx = &qrt->lws.log_cx;

    tjs__set_ca_info(qrt, &info);

    /* Parse per-scheme proxy for this one-shot context. */
    TJSProxyConfig proxy_cfg;
    bool have_proxy = false;

    if (use_ssl) {
        have_proxy = tjs__parse_proxy_url("https_proxy", "HTTPS_PROXY", &proxy_cfg);
    } else {
        have_proxy = tjs__parse_proxy_url("http_proxy", "HTTP_PROXY", &proxy_cfg);
    }

    if (!have_proxy) {
        have_proxy = tjs__parse_proxy_url("all_proxy", "ALL_PROXY", &proxy_cfg);
    }

    /* Check no_proxy. */
    if (have_proxy) {
        char no_proxy_buf[2048];
        if (tjs__try_proxy_env("no_proxy", no_proxy_buf, sizeof(no_proxy_buf)) ||
            tjs__try_proxy_env("NO_PROXY", no_proxy_buf, sizeof(no_proxy_buf))) {
            char *saveptr = NULL;
            char *token = strtok_r(no_proxy_buf, ",", &saveptr);

            while (token) {
                while (*token == ' ') {
                    token++;
                }

                size_t tlen = strlen(token);
                while (tlen > 0 && token[tlen - 1] == ' ') {
                    tlen--;
                }

                if (tlen == 1 && token[0] == '*') {
                    have_proxy = false;
                    break;
                }

                char entry[256];
                if (tlen < sizeof(entry)) {
                    memcpy(entry, token, tlen);
                    entry[tlen] = '\0';
                    if (tjs__hostname_matches_no_proxy(uri->host, uri->port, entry)) {
                        have_proxy = false;
                        break;
                    }
                }

                token = strtok_r(NULL, ",", &saveptr);
            }
        }
    }

    if (have_proxy && proxy_cfg.is_socks5) {
        info.socks_proxy_address = proxy_cfg.auth_address;
        info.socks_proxy_port = proxy_cfg.port;
        info.http_proxy_address = "";
    } else if (have_proxy) {
        info.http_proxy_address = proxy_cfg.auth_address;
        info.http_proxy_port = proxy_cfg.port;
        info.socks_proxy_address = "";
    } else {
        /* No proxy: pin both so lws does not read http_proxy/socks_proxy env. */
        info.http_proxy_address = "";
        info.socks_proxy_address = "";
    }

    struct lws_context *lws_ctx = lws_create_context(&info);
    if (!lws_ctx) {
        lws_parse_uri_destroy(&uri);
        return -1;
    }

    struct lws_client_connect_info cci;
    memset(&cci, 0, sizeof(cci));

    /* lws emits cci.host verbatim as the Host header; include a non-default
     * port so the server sees the correct authority (RFC 7230 §5.4). */
    char host_hdr[512];
    tjs__lws_format_host(host_hdr, sizeof(host_hdr), uri->scheme, uri->host, uri->port);

    cci.context = lws_ctx;
    cci.address = ip_str;
    cci.port = uri->port;
    cci.path = full_path;
    cci.host = host_hdr;
    cci.origin = uri->host;
    cci.ssl_connection =
        (use_ssl ? LCCSCF_USE_SSL : 0) | LCCSCF_H2_QUIRK_OVERFLOWS_TXCR | LCCSCF_H2_QUIRK_NGHTTP2_END_STREAM;
    cci.method = "GET";
    /* No QUIC on this path, so never offer h3 (lws's default list would). */
    cci.alpn = "h2,http/1.1";
    cci.local_protocol_name = TJS_LWS_HTTP_LOAD_PROTOCOL_NAME;
    cci.userdata = load_ctx;

    struct lws *wsi = lws_client_connect_via_info(&cci);

    if (!wsi) {
        lws_context_destroy(lws_ctx);
        lws_parse_uri_destroy(&uri);
        return -1;
    }

    uint64_t deadline = uv_hrtime() + (uint64_t) 10 * 1000000000;

    while (!load_ctx->done) {
        lws_service(lws_ctx, 250);
        if (uv_hrtime() >= deadline) {
            load_ctx->status = -2;
            load_ctx->done = true;
        }
    }

    lws_context_destroy(lws_ctx);

    /* Free after the context is destroyed. lws may reference the parsed
     * URI strings during the connection handshake. */
    lws_parse_uri_destroy(&uri);

    return load_ctx->status;
}

#define TJS__MAX_REDIRECTS 20

int tjs__lws_load_http(TJSRuntime *qrt, TBuf *dbuf, const char *url) {
    TJSHttpLoadCtx load_ctx = {
        .dbuf = dbuf,
    };

    const char *current_url = url;
    char retry_url[2048];

    for (int i = 0; i <= TJS__MAX_REDIRECTS; i++) {
        int status = tjs__lws_load_http_once(qrt, &load_ctx, current_url);

        /* Success or no redirect captured — we're done. */
        if (status == 200 || load_ctx.redirect_url[0] == '\0') {
            return status;
        }

        /* lws's built-in redirect failed (cross-host). Retry with
         * the captured redirect URL and a fresh lws context. */
        lws_strncpy(retry_url, load_ctx.redirect_url, sizeof(retry_url));
        current_url = retry_url;
        dbuf->size = 0;
    }

    return -1;
}
