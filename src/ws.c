/*
 * txiki.js
 *
 * Copyright (c) 2022-present Saúl Ibarra Corretgé <s@saghul.net>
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

#include "list.h"
#include "private.h"

#include <string.h>

enum { WS_CALLBACK_CLOSE = 0, WS_CALLBACK_ERROR, WS_CALLBACK_MESSAGE, WS_CALLBACK_OPEN, WS_CALLBACK_MAX };

#define TJS_LWS_PROTOCOL_NAME "tjs-ws"

typedef struct {
    struct list_head link;
    uint8_t *data;
    size_t len;
    bool is_text;
} TJSWsPendingWrite;

typedef struct {
    TJSHandlePin pin;
    JSContext *ctx;
    JSValue callbacks[WS_CALLBACK_MAX];
    struct lws *wsi;
    bool established;
    bool closing;
    TBuf recv_buf;
    bool recv_is_binary;
    struct list_head pending_writes;
    char protocol[256];
    char extensions[256];
    /* Custom request headers (parallel arrays). */
    JSValue header_names;
    JSValue header_values;
    /* Close info (lws two-phase: stored in PEER_INITIATED_CLOSE, used in CLIENT_CLOSED) */
    uint16_t close_code;
    char close_reason[124]; /* RFC 6455: max 123 bytes + NUL */
} TJSWs;

static void tjs_ws_finalizer(JSRuntime *rt, JSValue val) {
    TJSWs *w = JS_GetOpaque(val, tjs__class_id_rt(rt, TJS_CLASS_WS));
    if (w) {
        /* A pinned socket holds a ref to itself, so it can't be finalized until
         * the pin is released (in the lws close/error callback). */
        CHECK(JS_IsUndefined(w->pin.obj));
        for (int i = 0; i < WS_CALLBACK_MAX; i++) {
            JS_FreeValueRT(rt, w->callbacks[i]);
        }
        struct list_head *el, *el1;
        list_for_each_safe(el, el1, &w->pending_writes) {
            TJSWsPendingWrite *pw = list_entry(el, TJSWsPendingWrite, link);
            list_del(&pw->link);
            js_free_rt(rt, pw->data);
            js_free_rt(rt, pw);
        }
        tbuf_free(&w->recv_buf);
        JS_FreeValueRT(rt, w->header_names);
        JS_FreeValueRT(rt, w->header_values);
        js_free_rt(rt, w);
    }
}

static void tjs_ws_mark(JSRuntime *rt, JSValue val, JS_MarkFunc *mark_func) {
    TJSWs *w = JS_GetOpaque(val, tjs__class_id_rt(rt, TJS_CLASS_WS));
    if (w) {
        for (int i = 0; i < WS_CALLBACK_MAX; i++) {
            JS_MarkValue(rt, w->callbacks[i], mark_func);
        }
        JS_MarkValue(rt, w->header_names, mark_func);
        JS_MarkValue(rt, w->header_values, mark_func);
    }
}

static JSClassDef tjs_ws_class = {
    "WebSocket",
    .finalizer = tjs_ws_finalizer,
    .gc_mark = tjs_ws_mark,
};

static TJSWs *tjs_ws_get(JSContext *ctx, JSValue obj) {
    return JS_GetOpaque2(ctx, obj, tjs__class_id(ctx, TJS_CLASS_WS));
}

/* Clear the JS callbacks at teardown (see TJSHandlePin.detach) so the lws
 * close/error callback dispatches nothing once the context is destroyed. */
static void tjs_ws_detach(TJSHandlePin *pin) {
    TJSWs *w = list_entry(pin, TJSWs, pin);
    for (int i = 0; i < WS_CALLBACK_MAX; i++) {
        JS_FreeValue(w->ctx, w->callbacks[i]);
        w->callbacks[i] = JS_UNDEFINED;
    }
}

static void maybe_call_callback(TJSWs *w, int event, int argc, JSValue *argv) {
    JSContext *ctx = w->ctx;

    JSValue cb = w->callbacks[event];
    if (!JS_IsFunction(ctx, cb)) {
        for (int i = 0; i < argc; i++) {
            JS_FreeValue(ctx, argv[i]);
        }
        return;
    }

    tjs_call_handler(ctx, cb, argc, argv);

    for (int i = 0; i < argc; i++) {
        JS_FreeValue(ctx, argv[i]);
    }
}

static int tjs_lws_callback(struct lws *wsi, enum lws_callback_reasons reason, void *user, void *in, size_t len) {
    TJSWs *w = (TJSWs *) user;

    /* Some callbacks (e.g. WSI_CREATE) fire before our user pointer is set. */
    if (!w) {
        return 0;
    }

    switch (reason) {
        case LWS_CALLBACK_CLIENT_APPEND_HANDSHAKE_HEADER: {
            if (!JS_IsArray(w->header_names)) {
                break;
            }

            unsigned char **p = (unsigned char **) in, *end = (*p) + len;
            JSContext *ctx = w->ctx;
            int64_t n_headers;
            JS_GetLength(ctx, w->header_names, &n_headers);

            for (int64_t i = 0; i < n_headers; i++) {
                JSValue js_name = JS_GetPropertyUint32(ctx, w->header_names, i);
                JSValue js_value = JS_GetPropertyUint32(ctx, w->header_values, i);

                const char *name = JS_ToCString(ctx, js_name);
                const char *value = JS_ToCString(ctx, js_value);
                JS_FreeValue(ctx, js_name);
                JS_FreeValue(ctx, js_value);

                if (!name || !value) {
                    JS_FreeCString(ctx, name);
                    JS_FreeCString(ctx, value);
                    return -1;
                }

                int r = lws_add_http_header_by_name(wsi,
                                                    (const unsigned char *) name,
                                                    (const unsigned char *) value,
                                                    (int) strlen(value),
                                                    p,
                                                    end);
                JS_FreeCString(ctx, name);
                JS_FreeCString(ctx, value);

                if (r) {
                    return -1;
                }
            }
            break;
        }

        case LWS_CALLBACK_CLIENT_FILTER_PRE_ESTABLISH: {
            if (w->closing) {
                return -1;
            }
            /* Capture negotiated protocol and extensions while headers are still available.
             * lws releases the header table before CLIENT_ESTABLISHED fires. */
            if (lws_hdr_copy(wsi, w->protocol, sizeof(w->protocol), WSI_TOKEN_PROTOCOL) <= 0) {
                w->protocol[0] = '\0';
            }
            if (lws_hdr_copy(wsi, w->extensions, sizeof(w->extensions), WSI_TOKEN_EXTENSIONS) <= 0) {
                w->extensions[0] = '\0';
            }
            break;
        }

        case LWS_CALLBACK_CLIENT_ESTABLISHED: {
            if (w->closing) {
                return -1;
            }
            w->established = true;
            JSValue v = JS_NewString(w->ctx, w->protocol);
            maybe_call_callback(w, WS_CALLBACK_OPEN, 1, &v);
            break;
        }

        case LWS_CALLBACK_CLIENT_RECEIVE: {
            bool is_binary = (bool) lws_frame_is_binary(wsi);
            bool is_first = (bool) lws_is_first_fragment(wsi);
            bool is_final = (bool) lws_is_final_fragment(wsi);

            if (is_first) {
                /* Start of a new message. */
                w->recv_buf.size = 0;
                w->recv_is_binary = is_binary;
            }

            tbuf_put(&w->recv_buf, in, len);

            if (is_final && lws_remaining_packet_payload(wsi) == 0) {
                /* Complete message received. */
                JSValue v;
                if (w->recv_is_binary) {
                    v = JS_NewArrayBufferCopy(w->ctx, w->recv_buf.buf, w->recv_buf.size);
                } else {
                    v = JS_NewStringLen(w->ctx, (const char *) w->recv_buf.buf, w->recv_buf.size);
                }
                maybe_call_callback(w, WS_CALLBACK_MESSAGE, 1, &v);
                w->recv_buf.size = 0;
            }
            break;
        }

        case LWS_CALLBACK_CLIENT_WRITEABLE: {
            if (list_empty(&w->pending_writes)) {
                break;
            }

            TJSWsPendingWrite *pw = list_entry(w->pending_writes.next, TJSWsPendingWrite, link);

            /* Allocate buffer with LWS_PRE padding. */
            uint8_t *buf = js_malloc(w->ctx, LWS_PRE + pw->len);
            if (!buf) {
                break;
            }
            memcpy(buf + LWS_PRE, pw->data, pw->len);

            enum lws_write_protocol wp = pw->is_text ? LWS_WRITE_TEXT : LWS_WRITE_BINARY;
            int n = lws_write(wsi, buf + LWS_PRE, pw->len, wp);
            js_free(w->ctx, buf);

            if (n < 0) {
                /* Connection failed. */
                return -1;
            }

            /* Remove the sent item from the queue. */
            list_del(&pw->link);
            js_free(w->ctx, pw->data);
            js_free(w->ctx, pw);

            /* If there are more pending writes, request another writable callback. */
            if (!list_empty(&w->pending_writes)) {
                lws_callback_on_writable(wsi);
            }
            break;
        }

        case LWS_CALLBACK_WS_PEER_INITIATED_CLOSE: {
            /* Store the close code and reason from the peer. */
            if (len >= 2) {
                const uint8_t *data = (const uint8_t *) in;
                w->close_code = (uint16_t) ((data[0] << 8) | data[1]);
                if (len > 2) {
                    size_t rlen = len - 2;
                    memcpy(w->close_reason, data + 2, rlen);
                    w->close_reason[rlen] = '\0';
                }
            }
            /* Return 0 to let lws echo the close and then close the connection. */
            return 0;
        }

        case LWS_CALLBACK_CLIENT_CLOSED: {
            w->wsi = NULL;
            w->established = false;

            JSContext *ctx = w->ctx;

            uint16_t code = w->close_code ? w->close_code : 1005;

            JSValue args[2] = {
                JS_NewInt32(ctx, code),
                JS_NewString(ctx, w->close_reason),
            };
            maybe_call_callback(w, WS_CALLBACK_CLOSE, 2, args);

            tjs__lws_conn_unref(ctx);

            /* Release the prevent-GC ref now that the connection is closed. */
            lws_set_wsi_user(wsi, NULL);
            tjs__handle_unpin(ctx, &w->pin);
            break;
        }

        case LWS_CALLBACK_CLIENT_CONNECTION_ERROR: {
            w->wsi = NULL;
            w->established = false;

            JSContext *ctx = w->ctx;

            /* Emit error callback with the error reason from lws. */
            JSValue err_reason = JS_NewString(ctx, in ? (const char *) in : "");
            maybe_call_callback(w, WS_CALLBACK_ERROR, 1, &err_reason);

            /* Emit close callback with abnormal closure code. */
            JSValue args[2] = {
                JS_NewInt32(ctx, 1006),
                JS_NewString(ctx, ""),
            };
            maybe_call_callback(w, WS_CALLBACK_CLOSE, 2, args);

            tjs__lws_conn_unref(ctx);

            /* Release the prevent-GC ref. */
            lws_set_wsi_user(wsi, NULL);
            tjs__handle_unpin(ctx, &w->pin);
            break;
        }

        default:
            break;
    }

    return 0;
}

const struct lws_protocols tjs_ws_protocol = {
    .name = TJS_LWS_PROTOCOL_NAME,
    .callback = tjs_lws_callback,
    .per_session_data_size = 0,
    .rx_buffer_size = 0,
};


static JSValue emit_abnormal_close(JSContext *ctx, int argc, JSValue *argv) {
    CHECK_EQ(argc, 1);

    TJSWs *w = JS_GetOpaque(argv[0], tjs__class_id(ctx, TJS_CLASS_WS));
    if (w) {
        JSContext *ctx = w->ctx;

        JSValue err_reason = JS_NewString(ctx, "");
        maybe_call_callback(w, WS_CALLBACK_ERROR, 1, &err_reason);

        JSValue args[2] = {
            JS_NewInt32(ctx, 1006),
            JS_NewString(ctx, ""),
        };
        maybe_call_callback(w, WS_CALLBACK_CLOSE, 2, args);
    }
    return JS_UNDEFINED;
}

static JSValue tjs_ws_constructor(JSContext *ctx, JSValue new_target, int argc, JSValue *argv) {
    JSValue obj = JS_NewObjectClass(ctx, tjs__class_id(ctx, TJS_CLASS_WS));
    if (JS_IsException(obj)) {
        return obj;
    }

    TJSWs *w = js_mallocz(ctx, sizeof(*w));
    if (!w) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }

    w->ctx = ctx;
    for (int i = 0; i < WS_CALLBACK_MAX; i++) {
        w->callbacks[i] = JS_UNDEFINED;
    }
    w->pin.obj = JS_UNDEFINED;
    w->pin.detach = tjs_ws_detach;
    tbuf_init(ctx, &w->recv_buf);
    w->header_names = JS_UNDEFINED;
    w->header_values = JS_UNDEFINED;
    init_list_head(&w->pending_writes);

    const char *url = JS_ToCString(ctx, argv[0]);
    if (!url) {
        js_free(ctx, w);
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }

    const char *protocols = NULL;
    if (!JS_IsNull(argv[1])) {
        protocols = JS_ToCString(ctx, argv[1]);
    }

    /* Optional third and fourth arguments: header names and values arrays. */
    if (argc > 3 && JS_IsArray(argv[2])) {
        w->header_names = JS_DupValue(ctx, argv[2]);
        w->header_values = JS_DupValue(ctx, argv[3]);
    }

    /* Parse the URL. */
    lws_parse_uri_t *uri = lws_parse_uri_create(url);
    if (!uri) {
        JS_FreeCString(ctx, url);
        JS_FreeCString(ctx, protocols);
        js_free(ctx, w);
        JS_FreeValue(ctx, obj);
        return JS_ThrowTypeError(ctx, "invalid WebSocket URL");
    }

    bool use_ssl = !strcmp(uri->scheme, "wss") || !strcmp(uri->scheme, "https");

    /* The request path is at most the URL's remainder plus a leading '/'. */
    size_t full_path_len = strlen(url) + 2;
    char *full_path = js_malloc(ctx, full_path_len);
    if (!full_path) {
        JS_FreeCString(ctx, url);
        JS_FreeCString(ctx, protocols);
        lws_parse_uri_destroy(&uri);
        js_free(ctx, w);
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    tjs__lws_request_path(url, full_path, full_path_len);
    JS_FreeCString(ctx, url);

    struct lws_context *lws_ctx = tjs__lws_get_context(ctx);
    if (!lws_ctx) {
        JS_FreeCString(ctx, protocols);
        lws_parse_uri_destroy(&uri);
        js_free(ctx, full_path);
        js_free(ctx, w);
        JS_FreeValue(ctx, obj);
        return JS_ThrowPlainError(ctx, "failed to create lws context");
    }

    struct lws_client_connect_info cci;
    memset(&cci, 0, sizeof(cci));

    cci.context = lws_ctx;
    cci.address = uri->host;
    cci.port = uri->port;
    cci.path = full_path;
    cci.host = uri->host;
    cci.origin = uri->host;
    /* The WebSocket standard fails the connection on a redirect. */
    cci.ssl_connection = (use_ssl ? LCCSCF_USE_SSL : 0) | LCCSCF_HTTP_NO_FOLLOW_REDIRECT;
    cci.protocol = protocols;
    /* Classic h1 Upgrade, never ws-over-h2 (RFC 8441): pin the ALPN rather
     * than depend on lws's ws default, which differs between lws versions. */
    cci.alpn = "http/1.1";
    cci.local_protocol_name = TJS_LWS_PROTOCOL_NAME;
    cci.userdata = w;
    cci.pwsi = &w->wsi;
    cci.vhost = tjs__lws_select_vhost(ctx, uri->scheme, uri->host, uri->port);

    struct lws *wsi = lws_client_connect_via_info(&cci);

    JS_FreeCString(ctx, protocols);
    lws_parse_uri_destroy(&uri);
    js_free(ctx, full_path);

    JS_SetOpaque(obj, w);

    /* lws_client_connect_via_info can return NULL if no route to IP address is found,
     * or even assert if no DNS server is found.
     * In the future lws should be patched, but for now we work around the bug */
    if (!wsi) {
        /* Connection failed immediately — fire error and close events asynchronously. */
        JSValue argv[1];
        argv[0] = JS_DupValue(ctx, obj);
        CHECK_EQ(JS_EnqueueJob(ctx, emit_abnormal_close, 1, argv), 0);
        JS_FreeValue(ctx, argv[0]);
        return obj;
    }

    /* Prevent GC while connected. */
    tjs__handle_pin(ctx, &w->pin, obj);

    tjs__lws_conn_ref(ctx);

    /* Kick the lws service loop. With a persistent context, the internal
     * idle/sultimer handles may have stopped. On Windows, lws uses SUL
     * callbacks for async connect checking, so the service loop must be
     * running. lws_cancel_service writes to the event_pipe, which triggers
     * lws_io_cb, restarting the idle and processing pending SUL entries. */
    lws_cancel_service(lws_ctx);

    return obj;
}

static JSValue tjs_ws_callback_get(JSContext *ctx, JSValue this_val, int magic) {
    TJSWs *w = tjs_ws_get(ctx, this_val);
    if (!w) {
        return JS_EXCEPTION;
    }
    return JS_DupValue(ctx, w->callbacks[magic]);
}

static JSValue tjs_ws_callback_set(JSContext *ctx, JSValue this_val, JSValue value, int magic) {
    TJSWs *w = tjs_ws_get(ctx, this_val);
    if (!w) {
        return JS_EXCEPTION;
    }
    if (JS_IsFunction(ctx, value) || JS_IsUndefined(value) || JS_IsNull(value)) {
        JS_FreeValue(ctx, w->callbacks[magic]);
        w->callbacks[magic] = JS_DupValue(ctx, value);
    }
    return JS_UNDEFINED;
}

static void ws_queue_write(TJSWs *w, const uint8_t *data, size_t len, bool is_text) {
    TJSWsPendingWrite *pw = js_malloc(w->ctx, sizeof(*pw));
    pw->data = js_malloc(w->ctx, len);
    memcpy(pw->data, data, len);
    pw->len = len;
    pw->is_text = is_text;
    list_add_tail(&pw->link, &w->pending_writes);

    if (w->wsi) {
        lws_callback_on_writable(w->wsi);
    }
}

static JSValue tjs_ws_close(JSContext *ctx, JSValue this_val, int argc, JSValue *argv) {
    TJSWs *w = tjs_ws_get(ctx, this_val);
    if (!w) {
        return JS_EXCEPTION;
    }

    int code;
    JS_ToInt32(ctx, &code, argv[0]);
    size_t len;
    const char *reason = JS_ToCStringLen(ctx, &len, argv[1]);
    if (!reason) {
        return JS_EXCEPTION;
    }

    w->closing = true;

    /* Schedule the wsi for closure. Established connections send a close frame
     * on the next writable callback; pending handshakes are aborted directly. */
    if (w->wsi) {
        if (w->established) {
            /* Store the close info for use in CLIENT_CLOSED callback. */
            w->close_code = (uint16_t) code;
            size_t copy_len = len < sizeof(w->close_reason) ? len : sizeof(w->close_reason) - 1;
            if (copy_len > 0) {
                memcpy(w->close_reason, reason, copy_len);
            }
            w->close_reason[copy_len] = '\0';

            /* A connection can be closed while the HTTP upgrade is still pending.
             * lws_close_reason only accepts established WebSocket sessions. */
            lws_close_reason(w->wsi, (enum lws_close_status) code, (unsigned char *) reason, len);
            lws_set_timeout(w->wsi, PENDING_TIMEOUT_USER_OK, 1);
            lws_callback_on_writable(w->wsi);
        } else {
            lws_set_timeout(w->wsi, PENDING_TIMEOUT_USER_OK, LWS_TO_KILL_ASYNC);
        }
    }

    JS_FreeCString(ctx, reason);

    return JS_UNDEFINED;
}

static JSValue tjs_ws_sendBinary(JSContext *ctx, JSValue this_val, int argc, JSValue *argv) {
    TJSWs *w = tjs_ws_get(ctx, this_val);
    if (!w) {
        return JS_EXCEPTION;
    }

    size_t size;
    uint8_t *buf = JS_GetArrayBuffer(ctx, &size, argv[0]);
    if (!buf) {
        return JS_EXCEPTION;
    }

    uint64_t off = 0;
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        if (JS_ToIndex(ctx, &off, argv[1])) {
            return JS_EXCEPTION;
        }
    }

    uint64_t blen = size - off;
    if (argc > 2 && !JS_IsUndefined(argv[2])) {
        if (JS_ToIndex(ctx, &blen, argv[2])) {
            return JS_EXCEPTION;
        }
    }

    ws_queue_write(w, buf + off, blen, false);

    return JS_UNDEFINED;
}

static JSValue tjs_ws_sendText(JSContext *ctx, JSValue this_val, int argc, JSValue *argv) {
    TJSWs *w = tjs_ws_get(ctx, this_val);
    if (!w) {
        return JS_EXCEPTION;
    }

    size_t len;
    const char *text = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!text) {
        return JS_EXCEPTION;
    }

    ws_queue_write(w, (const uint8_t *) text, len, true);

    JS_FreeCString(ctx, text);

    return JS_UNDEFINED;
}

static JSValue tjs_ws_bufferedamount_get(JSContext *ctx, JSValue this_val) {
    TJSWs *w = tjs_ws_get(ctx, this_val);
    if (!w) {
        return JS_EXCEPTION;
    }
    uint64_t amount = 0;
    struct list_head *el;
    list_for_each(el, &w->pending_writes) {
        TJSWsPendingWrite *pw = list_entry(el, TJSWsPendingWrite, link);
        amount += pw->len;
    }
    return JS_NewInt64(ctx, amount);
}

static JSValue tjs_ws_extensions_get(JSContext *ctx, JSValue this_val) {
    TJSWs *w = tjs_ws_get(ctx, this_val);
    if (!w) {
        return JS_EXCEPTION;
    }
    return JS_NewString(ctx, w->extensions);
}

static const JSCFunctionListEntry tjs_ws_proto_funcs[] = {
    JS_CGETSET_DEF("bufferedAmount", tjs_ws_bufferedamount_get, NULL),
    JS_CGETSET_DEF("extensions", tjs_ws_extensions_get, NULL),
    JS_CGETSET_MAGIC_DEF("onclose", tjs_ws_callback_get, tjs_ws_callback_set, WS_CALLBACK_CLOSE),
    JS_CGETSET_MAGIC_DEF("onerror", tjs_ws_callback_get, tjs_ws_callback_set, WS_CALLBACK_ERROR),
    JS_CGETSET_MAGIC_DEF("onmessage", tjs_ws_callback_get, tjs_ws_callback_set, WS_CALLBACK_MESSAGE),
    JS_CGETSET_MAGIC_DEF("onopen", tjs_ws_callback_get, tjs_ws_callback_set, WS_CALLBACK_OPEN),
    TJS_CFUNC_DEF("close", 2, tjs_ws_close),
    TJS_CFUNC_DEF("sendBinary", 1, tjs_ws_sendBinary),
    TJS_CFUNC_DEF("sendText", 1, tjs_ws_sendText),
};

void tjs__mod_ws_init(JSContext *ctx, JSValue ns) {
    JSValue proto, obj;

    /* WebSocket class */
    CHECK_EQ(tjs__class_register(ctx, TJS_CLASS_WS, &tjs_ws_class), 0);
    proto = JS_NewObject(ctx);
    JS_SetPropertyFunctionList(ctx, proto, tjs_ws_proto_funcs, countof(tjs_ws_proto_funcs));
    JS_SetClassProto(ctx, tjs__class_id(ctx, TJS_CLASS_WS), proto);

    /* WebSocket constructor */
    obj = JS_NewCFunction2(ctx, tjs_ws_constructor, "WebSocket", 4, JS_CFUNC_constructor, 0);
    JS_DefinePropertyValueStr(ctx, ns, "WebSocket", obj, JS_PROP_C_W_E);
}
