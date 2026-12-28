/*
  +----------------------------------------------------------------------+
  | OpenSwoole                                                          |
  +----------------------------------------------------------------------+
  | This source file is subject to version 2.0 of the Apache license,    |
  | that is bundled with this package in the file LICENSE, and is        |
  | available through the world-wide-web at the following url:           |
  | http://www.apache.org/licenses/LICENSE-2.0.html                      |
  | If you did not receive a copy of the Apache2.0 license and are unable|
  | to obtain it through the world-wide-web, please send a note to       |
  | hello@swoole.co.uk so we can mail you a copy immediately.            |
  +----------------------------------------------------------------------+
  | Author: Tianfeng Han  <mikan.tenny@gmail.com>                        |
  +----------------------------------------------------------------------+
*/

#include "php_openswoole_http_server.h"

#include "openswoole_util.h"

#ifdef OSW_HAVE_ZLIB
#include <zlib.h>
#endif

#ifdef OSW_HAVE_BROTLI
#include <brotli/encode.h>
#endif

#include "openswoole_http_response_arginfo.h"

using openswoole::Connection;
using openswoole::Server;
using openswoole::String;
using openswoole::substr_len;
using openswoole::coroutine::Socket;

using HttpResponse = openswoole::http::Response;
using HttpContext = openswoole::http::Context;

namespace WebSocket = openswoole::websocket;
namespace HttpServer = openswoole::http_server;

zend_class_entry *openswoole_http_response_ce;
static zend_object_handlers openswoole_http_response_handlers;

static void http_build_header(HttpContext *ctx, String *response, size_t body_length);
static ssize_t http_build_trailer(HttpContext *ctx, String *response);

static inline void http_header_key_format(char *key, int length) {
    int i, state = 0;
    for (i = 0; i < length; i++) {
        if (state == 0) {
            if (key[i] >= 97 && key[i] <= 122) {
                key[i] -= 32;
            }
            state = 1;
        } else if (key[i] == '-') {
            state = 0;
        } else {
            if (key[i] >= 65 && key[i] <= 90) {
                key[i] += 32;
            }
        }
    }
}

String *HttpContext::get_write_buffer() {
    if (co_socket) {
        String *buffer = ((Socket *) private_data)->get_write_buffer();
        if (buffer != nullptr) {
            return buffer;
        }
    }
    return openswoole_http_buffer;
}

typedef struct {
    HttpContext *ctx;
    zend_object std;
} http_response_t;

static osw_inline http_response_t *php_openswoole_http_response_fetch_object(zend_object *obj) {
    return (http_response_t *) ((char *) obj - openswoole_http_response_handlers.offset);
}

HttpContext *php_openswoole_http_response_get_context(zval *zobject) {
    return php_openswoole_http_response_fetch_object(Z_OBJ_P(zobject))->ctx;
}

void php_openswoole_http_response_set_context(zval *zobject, HttpContext *ctx) {
    php_openswoole_http_response_fetch_object(Z_OBJ_P(zobject))->ctx = ctx;
}

static void php_openswoole_http_response_free_object(zend_object *object) {
    http_response_t *response = php_openswoole_http_response_fetch_object(object);
    HttpContext *ctx = response->ctx;
    zval ztmp; /* bool, not required to release it */

    if (ctx) {
        if (!ctx->end_ && !ctx->detached && osw_reactor()) {
            if (ctx->response.status == 0) {
                ctx->response.status = OSW_HTTP_INTERNAL_SERVER_ERROR;
            }

#ifdef OSW_USE_HTTP2
            if (ctx->http2) {
                if (ctx->stream) {
                    ctx->http2_end(nullptr, &ztmp);
                }
            } else
#endif
            {
                if (ctx->co_socket) {
                    ctx->end(nullptr, &ztmp);
                } else {
                    Server *serv = (Server *) ctx->private_data;
                    Connection *conn = serv->get_connection_by_session_id(ctx->fd);
                    if (conn && !conn->closed && !conn->peer_closed) {
                        ctx->end(nullptr, &ztmp);
                    }
                }
            }
        }
        ctx->response.zobject = nullptr;
        ctx->end_ = 1;
        ctx->free();
    }

    zend_object_std_dtor(&response->std);
}

static zend_object *php_openswoole_http_response_create_object(zend_class_entry *ce) {
    http_response_t *response = (http_response_t *) zend_object_alloc(sizeof(http_response_t), ce);
    zend_object_std_init(&response->std, ce);
    object_properties_init(&response->std, ce);
    response->std.handlers = &openswoole_http_response_handlers;
    return &response->std;
}

OSW_EXTERN_C_BEGIN
static PHP_METHOD(openswoole_http_response, write);
static PHP_METHOD(openswoole_http_response, end);
static PHP_METHOD(openswoole_http_response, sendfile);
static PHP_METHOD(openswoole_http_response, redirect);
static PHP_METHOD(openswoole_http_response, cookie);
static PHP_METHOD(openswoole_http_response, rawcookie);
static PHP_METHOD(openswoole_http_response, header);
static PHP_METHOD(openswoole_http_response, initHeader);
static PHP_METHOD(openswoole_http_response, isWritable);
static PHP_METHOD(openswoole_http_response, detach);
static PHP_METHOD(openswoole_http_response, create);
/**
 * for WebSocket Client
 */
static PHP_METHOD(openswoole_http_response, upgrade);
static PHP_METHOD(openswoole_http_response, push);
static PHP_METHOD(openswoole_http_response, recv);
static PHP_METHOD(openswoole_http_response, close);
#ifdef OSW_USE_HTTP2
static PHP_METHOD(openswoole_http_response, trailer);
static PHP_METHOD(openswoole_http_response, ping);
static PHP_METHOD(openswoole_http_response, goaway);
#endif
static PHP_METHOD(openswoole_http_response, status);
static PHP_METHOD(openswoole_http_response, __destruct);
OSW_EXTERN_C_END

// clang-format off

const zend_function_entry openswoole_http_response_methods[] =
{
    PHP_ME(openswoole_http_response, initHeader, arginfo_class_OpenSwoole_Http_Response_initHeader, ZEND_ACC_PUBLIC)
    PHP_ME(openswoole_http_response, isWritable, arginfo_class_OpenSwoole_Http_Response_isWritable, ZEND_ACC_PUBLIC)
    PHP_ME(openswoole_http_response, cookie, arginfo_class_OpenSwoole_Http_Response_cookie, ZEND_ACC_PUBLIC)
    PHP_MALIAS(openswoole_http_response, setCookie, cookie, arginfo_class_OpenSwoole_Http_Response_cookie, ZEND_ACC_PUBLIC)
    PHP_ME(openswoole_http_response, rawcookie, arginfo_class_OpenSwoole_Http_Response_cookie, ZEND_ACC_PUBLIC)
    PHP_ME(openswoole_http_response, status, arginfo_class_OpenSwoole_Http_Response_status, ZEND_ACC_PUBLIC)
    PHP_MALIAS(openswoole_http_response, setStatusCode, status, arginfo_class_OpenSwoole_Http_Response_status, ZEND_ACC_PUBLIC)
    PHP_ME(openswoole_http_response, header, arginfo_class_OpenSwoole_Http_Response_header, ZEND_ACC_PUBLIC)
    PHP_MALIAS(openswoole_http_response, setHeader, header, arginfo_class_OpenSwoole_Http_Response_header, ZEND_ACC_PUBLIC)
    PHP_ME(openswoole_http_response, write, arginfo_class_OpenSwoole_Http_Response_write, ZEND_ACC_PUBLIC)
    PHP_ME(openswoole_http_response, end, arginfo_class_OpenSwoole_Http_Response_end, ZEND_ACC_PUBLIC)
    PHP_ME(openswoole_http_response, sendfile, arginfo_class_OpenSwoole_Http_Response_sendfile, ZEND_ACC_PUBLIC)
    PHP_ME(openswoole_http_response, redirect, arginfo_class_OpenSwoole_Http_Response_redirect, ZEND_ACC_PUBLIC)
    PHP_ME(openswoole_http_response, detach, arginfo_class_OpenSwoole_Http_Response_detach, ZEND_ACC_PUBLIC)
    PHP_ME(openswoole_http_response, create, arginfo_class_OpenSwoole_Http_Response_create, ZEND_ACC_PUBLIC | ZEND_ACC_STATIC)
    /**
     * HTTP2
     */
#ifdef OSW_USE_HTTP2
    PHP_ME(openswoole_http_response, trailer, arginfo_class_OpenSwoole_Http_Response_trailer, ZEND_ACC_PUBLIC)
    PHP_ME(openswoole_http_response, ping, arginfo_class_OpenSwoole_Http_Response_ping, ZEND_ACC_PUBLIC)
    PHP_ME(openswoole_http_response, goaway, arginfo_class_OpenSwoole_Http_Response_goaway, ZEND_ACC_PUBLIC)
#endif
    /**
     * WebSocket
     */
    PHP_ME(openswoole_http_response, upgrade, arginfo_class_OpenSwoole_Http_Response_upgrade, ZEND_ACC_PUBLIC)
    PHP_ME(openswoole_http_response, push, arginfo_class_OpenSwoole_Http_Response_push, ZEND_ACC_PUBLIC)
    PHP_ME(openswoole_http_response, recv, arginfo_class_OpenSwoole_Http_Response_recv, ZEND_ACC_PUBLIC)
    PHP_ME(openswoole_http_response, close, arginfo_class_OpenSwoole_Http_Response_close, ZEND_ACC_PUBLIC)
    PHP_ME(openswoole_http_response, __destruct, arginfo_class_OpenSwoole_Http_Response___destruct, ZEND_ACC_PUBLIC)
    PHP_FE_END
};
// clang-format on

void php_openswoole_http_response_minit(int module_number) {
    OSW_INIT_CLASS_ENTRY(
        openswoole_http_response, "OpenSwoole\\Http\\Response", "openswoole_http_response", nullptr, openswoole_http_response_methods);
    OSW_SET_CLASS_NOT_SERIALIZABLE(openswoole_http_response);
    OSW_SET_CLASS_CLONEABLE(openswoole_http_response, osw_zend_class_clone_deny);
    OSW_SET_CLASS_UNSET_PROPERTY_HANDLER(openswoole_http_response, osw_zend_class_unset_property_deny);
    OSW_SET_CLASS_CUSTOM_OBJECT(openswoole_http_response,
                               php_openswoole_http_response_create_object,
                               php_openswoole_http_response_free_object,
                               http_response_t,
                               std);

    zend_declare_property_long(openswoole_http_response_ce, ZEND_STRL("fd"), 0, ZEND_ACC_PUBLIC);
    zend_declare_property_null(openswoole_http_response_ce, ZEND_STRL("socket"), ZEND_ACC_PUBLIC);
    zend_declare_property_null(openswoole_http_response_ce, ZEND_STRL("header"), ZEND_ACC_PUBLIC);
    zend_declare_property_null(openswoole_http_response_ce, ZEND_STRL("cookie"), ZEND_ACC_PUBLIC);
    zend_declare_property_null(openswoole_http_response_ce, ZEND_STRL("trailer"), ZEND_ACC_PUBLIC);
}

static PHP_METHOD(openswoole_http_response, write) {
    zval *zdata;
    if (zend_parse_parameters(ZEND_NUM_ARGS(), "z", &zdata) == FAILURE) {
        RETURN_FALSE;
    }

    HttpContext *ctx = php_openswoole_http_response_get_and_check_context(ZEND_THIS);
    if (UNEXPECTED(!ctx)) {
        RETURN_FALSE;
    }

#ifdef OSW_USE_HTTP2
    if (ctx->http2) {
        ctx->send_chunked = 0;
        return ctx->http2_send(zdata, return_value);
    }
#endif

#ifdef OSW_HAVE_COMPRESSION
    ctx->accept_compression = 0;
#endif

    String *http_buffer = ctx->get_write_buffer();

    if (!ctx->send_header_) {
        ctx->send_chunked = 1;
        http_buffer->clear();
        http_build_header(ctx, http_buffer, 0);
        if (!ctx->send(ctx, http_buffer->str, http_buffer->length)) {
            ctx->send_chunked = 0;
            ctx->send_header_ = 0;
            RETURN_FALSE;
        }
    }

    struct {
        char *str;
        size_t length;
    } http_body;
    size_t length = php_openswoole_get_send_data(zdata, &http_body.str);

    if (length == 0) {
        php_openswoole_error(E_WARNING, "data to send is empty");
        RETURN_FALSE;
    } else {
        http_body.length = length;
    }

    // Why not enable compression?
    // If both compression and chunked encoding are enabled,
    // then the content stream is first compressed, then chunked;
    // so the chunk encoding itself is not compressed,
    // **and the data in each chunk is not compressed individually.**
    // The remote endpoint then decodes the stream by concatenating the chunks and decompressing the result.
    http_buffer->clear();
    char *hex_string = openswoole_dec2hex(http_body.length, 16);
    int hex_len = strlen(hex_string);
    //"%.*s\r\n%.*s\r\n", hex_len, hex_string, body.length, body.str
    http_buffer->append(hex_string, hex_len);
    http_buffer->append(ZEND_STRL("\r\n"));
    http_buffer->append(http_body.str, http_body.length);
    http_buffer->append(ZEND_STRL("\r\n"));
    osw_free(hex_string);

    RETURN_BOOL(ctx->send(ctx, http_buffer->str, http_buffer->length));
}

static bool parse_header_flags(HttpContext *ctx, const char *key, size_t keylen, uint32_t &header_flags) {
    if (OSW_STRCASEEQ(key, keylen, "Server")) {
        header_flags |= HTTP_HEADER_SERVER;
    } else if (OSW_STRCASEEQ(key, keylen, "Connection")) {
        header_flags |= HTTP_HEADER_CONNECTION;
    } else if (OSW_STRCASEEQ(key, keylen, "Date")) {
        header_flags |= HTTP_HEADER_DATE;
    } else if (OSW_STRCASEEQ(key, keylen, "Content-Length")) {
#ifdef OSW_HAVE_COMPRESSION
    if(ctx->send_chunked || ctx->accept_compression) {
        return false;
    }
#else
    if(ctx->send_chunked) {
        return false;
    }
#endif
        header_flags |= HTTP_HEADER_CONTENT_LENGTH;
    } else if (OSW_STRCASEEQ(key, keylen, "Content-Type")) {
        header_flags |= HTTP_HEADER_CONTENT_TYPE;
    } else if (OSW_STRCASEEQ(key, keylen, "Transfer-Encoding")) {
        header_flags |= HTTP_HEADER_TRANSFER_ENCODING;
    }
    return true;
}

static void http_build_header(HttpContext *ctx, String *response, size_t body_length) {
    char *buf = osw_tg_buffer()->str;
    size_t l_buf = osw_tg_buffer()->size;
    int n;
    char *date_str;

    assert(ctx->send_header_ == 0);

    /**
     * http status line
     */
    if (!ctx->response.reason) {
        n = osw_snprintf(buf, l_buf, "HTTP/1.1 %s\r\n", HttpServer::get_status_message(ctx->response.status));
    } else {
        n = osw_snprintf(buf, l_buf, "HTTP/1.1 %d %s\r\n", ctx->response.status, ctx->response.reason);
    }
    response->append(buf, n);

    uint32_t header_flags = 0x0;

    /**
     * http header
     */
    zval *zheader =
        osw_zend_read_property_ex(openswoole_http_response_ce, ctx->response.zobject, OSW_ZSTR_KNOWN(OSW_ZEND_STR_HEADER), 0);
    if (ZVAL_IS_ARRAY(zheader)) {
        const char *key;
        uint32_t keylen;
        int type;
        zval *zvalue;

        auto add_header = [](openswoole::String *response, const char *key, size_t l_key, zval *value) {
            if (Z_ISNULL_P(value)) {
                return;
            }
            // keys written to $response->header directly skip set_header()
            if (openswoole_http_has_crlf(key, l_key)) {
                return;
            }
            zend::String str_value(value);
            str_value.rtrim();
            if (openswoole_http_has_crlf(str_value.val(), str_value.len())) {
                return;
            }
            response->append(key, l_key);
            response->append(OSW_STRL(": "));
            response->append(str_value.val(), str_value.len());
            response->append(OSW_STRL("\r\n"));
        };

        OSW_HASHTABLE_FOREACH_START2(Z_ARRVAL_P(zheader), key, keylen, type, zvalue) {
            // TODO: numeric key name neccessary?
            if (UNEXPECTED(!key || Z_ISNULL_P(zvalue))) {
                continue;
            }
            if (!parse_header_flags(ctx, key, keylen, header_flags)) {
                continue;
            }
            if (ZVAL_IS_ARRAY(zvalue)) {
                zval *zvalue_2;
                OSW_HASHTABLE_FOREACH_START(Z_ARRVAL_P(zvalue), zvalue_2) {
                    add_header(response, key, keylen, zvalue_2);
                }
                OSW_HASHTABLE_FOREACH_END();
            } else {
                add_header(response, key, keylen, zvalue);
            }
        }
        OSW_HASHTABLE_FOREACH_END();
        (void) type;
    }

    // http cookies
    zval *zcookie =
        osw_zend_read_property_ex(openswoole_http_response_ce, ctx->response.zobject, OSW_ZSTR_KNOWN(OSW_ZEND_STR_COOKIE), 0);
    if (ZVAL_IS_ARRAY(zcookie)) {
        zval *zvalue;
        OSW_HASHTABLE_FOREACH_START(Z_ARRVAL_P(zcookie), zvalue) {
            if (Z_TYPE_P(zvalue) != IS_STRING) {
                continue;
            }
            response->append(ZEND_STRL("Set-Cookie: "));
            response->append(Z_STRVAL_P(zvalue), Z_STRLEN_P(zvalue));
            response->append(ZEND_STRL("\r\n"));
        }
        OSW_HASHTABLE_FOREACH_END();
    }

    if (!(header_flags & HTTP_HEADER_SERVER) && OpenSwooleG.enable_server_token) {
        response->append(ZEND_STRL("Server: " OSW_HTTP_SERVER_SOFTWARE "\r\n"));
    }

    // websocket protocol (subsequent header info is unnecessary)
    if (ctx->upgrade == 1) {
        response->append(ZEND_STRL("\r\n"));
        ctx->send_header_ = 1;
        return;
    }

    if (!(header_flags & HTTP_HEADER_CONNECTION)) {
        if (ctx->keepalive) {
            response->append(ZEND_STRL("Connection: keep-alive\r\n"));
        } else {
            response->append(ZEND_STRL("Connection: close\r\n"));
        }
    }
    if (!(header_flags & HTTP_HEADER_CONTENT_TYPE)) {
        response->append(ZEND_STRL("Content-Type: text/html\r\n"));
    }
    if (!(header_flags & HTTP_HEADER_DATE)) {
        date_str = php_openswoole_format_date((char *) ZEND_STRL(OSW_HTTP_DATE_FORMAT), time(nullptr), 0);
        n = osw_snprintf(buf, l_buf, "Date: %s\r\n", date_str);
        response->append(buf, n);
        efree(date_str);
    }

    if (ctx->send_chunked) {
        OSW_ASSERT(body_length == 0);
        if (!(header_flags & HTTP_HEADER_TRANSFER_ENCODING)) {
            response->append(ZEND_STRL("Transfer-Encoding: chunked\r\n"));
        }
    }
    // Content-Length
    else if (body_length > 0 || ctx->parser.method != HTTP_HEAD) {
#ifdef OSW_HAVE_COMPRESSION
        if (ctx->accept_compression) {
            body_length = openswoole_zlib_buffer->length;
        }
#endif
        if (!(header_flags & HTTP_HEADER_CONTENT_LENGTH)) {
            n = osw_snprintf(buf, l_buf, "Content-Length: %zu\r\n", body_length);
            response->append(buf, n);
        }
    }
#ifdef OSW_HAVE_COMPRESSION
    // http compress
    if (ctx->accept_compression) {
        const char *content_encoding = ctx->get_content_encoding();
        response->append(ZEND_STRL("Content-Encoding: "));
        response->append((char *) content_encoding, strlen(content_encoding));
        response->append(ZEND_STRL("\r\n"));
    }
#endif
    response->append(ZEND_STRL("\r\n"));
    ctx->send_header_ = 1;
}

static ssize_t http_build_trailer(HttpContext *ctx, String *response) {
    char *buf = osw_tg_buffer()->str;
    size_t l_buf = osw_tg_buffer()->size;
    int n;
    ssize_t ret = 0;

    zval *ztrailer =
        osw_zend_read_property_ex(openswoole_http_response_ce, ctx->response.zobject, OSW_ZSTR_KNOWN(OSW_ZEND_STR_TRAILER), 0);
    uint32_t size = php_openswoole_array_length_safe(ztrailer);

    if (size > 0) {
        const char *key;
        uint32_t keylen;
        int type;
        zval *zvalue;

        OSW_HASHTABLE_FOREACH_START2(Z_ARRVAL_P(ztrailer), key, keylen, type, zvalue) {
            if (UNEXPECTED(!key || Z_ISNULL_P(zvalue))) {
                continue;
            }

            if (!Z_ISNULL_P(zvalue)) {
                zend::String str_value(zvalue);
                if (openswoole_http_has_crlf(key, keylen) ||
                    openswoole_http_has_crlf(str_value.val(), str_value.len())) {
                    continue;
                }
                n = osw_snprintf(
                    buf, l_buf, "%.*s: %.*s\r\n", (int) keylen, key, (int) str_value.len(), str_value.val());
                response->append(buf, n);
                ret += n;
            }
        }
        OSW_HASHTABLE_FOREACH_END();
        (void) type;
        response->append(ZEND_STRL("\r\n"));
    }

    return ret;
}

#ifdef OSW_HAVE_ZLIB
voidpf php_zlib_alloc(voidpf opaque, uInt items, uInt size) {
    return (voidpf) safe_emalloc(items, size, 0);
}

void php_zlib_free(voidpf opaque, voidpf address) {
    efree((void *) address);
}
#endif

#ifdef OSW_HAVE_BROTLI
void *php_brotli_alloc(void *opaque, size_t size) {
    return emalloc(size);
}

void php_brotli_free(void *opaque, void *address) {
    efree(address);
}
#endif

#ifdef OSW_HAVE_COMPRESSION
int openswoole_http_response_compress(const char *data, size_t length, int method, int level) {
#ifdef OSW_HAVE_ZLIB
    int encoding;
#endif

    if (0) {
    }
#ifdef OSW_HAVE_ZLIB
    // gzip: 0x1f
    else if (method == HTTP_COMPRESS_GZIP) {
        encoding = 0x1f;
    }
    // deflate: -0xf
    else if (method == HTTP_COMPRESS_DEFLATE) {
        encoding = -0xf;
    }
#endif
#ifdef OSW_HAVE_BROTLI
    else if (method == HTTP_COMPRESS_BR) {
        if (level < BROTLI_MIN_QUALITY) {
            level = BROTLI_MIN_QUALITY;
        } else if (level > BROTLI_MAX_QUALITY) {
            level = BROTLI_MAX_QUALITY;
        }

        size_t memory_size = BrotliEncoderMaxCompressedSize(length);
        if (memory_size > openswoole_zlib_buffer->size) {
            if (!openswoole_zlib_buffer->extend(memory_size)) {
                return OSW_ERR;
            }
        }

        size_t input_size = length;
        const uint8_t *input_buffer = (const uint8_t *) data;
        size_t encoded_size = openswoole_zlib_buffer->size;
        uint8_t *encoded_buffer = (uint8_t *) openswoole_zlib_buffer->str;

        if (BROTLI_TRUE != BrotliEncoderCompress(level,
                                                 BROTLI_DEFAULT_WINDOW,
                                                 BROTLI_DEFAULT_MODE,
                                                 input_size,
                                                 input_buffer,
                                                 &encoded_size,
                                                 encoded_buffer)) {
            openswoole_warning("BrotliEncoderCompress() failed");
            return OSW_ERR;
        } else {
            openswoole_zlib_buffer->length = encoded_size;
            return OSW_OK;
        }
    }
#endif
    else {
        openswoole_warning("Unknown compression method");
        return OSW_ERR;
    }
#ifdef OSW_HAVE_ZLIB
    if (level < Z_NO_COMPRESSION) {
        level = Z_DEFAULT_COMPRESSION;
    } else if (level == Z_NO_COMPRESSION) {
        level = Z_BEST_SPEED;
    } else if (level > Z_BEST_COMPRESSION) {
        level = Z_BEST_COMPRESSION;
    }

    size_t memory_size = ((size_t) ((double) length * (double) 1.015)) + 10 + 8 + 4 + 1;
    if (memory_size > openswoole_zlib_buffer->size) {
        if (!openswoole_zlib_buffer->extend(memory_size)) {
            return OSW_ERR;
        }
    }

    z_stream zstream = {};
    int status;

    zstream.zalloc = php_zlib_alloc;
    zstream.zfree = php_zlib_free;

    status = deflateInit2(&zstream, level, Z_DEFLATED, encoding, MAX_MEM_LEVEL, Z_DEFAULT_STRATEGY);
    if (status != Z_OK) {
        openswoole_warning("deflateInit2() failed, Error: [%d]", status);
        return OSW_ERR;
    }

    zstream.next_in = (Bytef *) data;
    zstream.avail_in = length;
    zstream.next_out = (Bytef *) openswoole_zlib_buffer->str;
    zstream.avail_out = openswoole_zlib_buffer->size;

    status = deflate(&zstream, Z_FINISH);
    deflateEnd(&zstream);
    if (status != Z_STREAM_END) {
        openswoole_warning("deflate() failed, Error: [%d]", status);
        return OSW_ERR;
    }

    openswoole_zlib_buffer->length = zstream.total_out;
    openswoole_zlib_buffer->offset = 0;
    return OSW_OK;
#endif
}
#endif

static PHP_METHOD(openswoole_http_response, initHeader) {
    HttpContext *ctx = php_openswoole_http_response_get_and_check_context(ZEND_THIS);
    if (UNEXPECTED(!ctx)) {
        RETURN_FALSE;
    }
    zval *zresponse_object = ctx->response.zobject;
    openswoole_http_init_and_read_property(
        openswoole_http_response_ce, zresponse_object, &ctx->response.zheader, ZEND_STRL("header"));
    openswoole_http_init_and_read_property(
        openswoole_http_response_ce, zresponse_object, &ctx->response.zcookie, ZEND_STRL("cookie"));
    openswoole_http_init_and_read_property(
        openswoole_http_response_ce, zresponse_object, &ctx->response.ztrailer, ZEND_STRL("trailer"));
    RETURN_TRUE;
}

static PHP_METHOD(openswoole_http_response, isWritable) {
    HttpContext *ctx = php_openswoole_http_response_get_context(ZEND_THIS);
    if (!ctx || (ctx->end_ || ctx->detached)) {
        RETURN_FALSE;
    }
    RETURN_TRUE;
}

static PHP_METHOD(openswoole_http_response, end) {
    HttpContext *ctx = php_openswoole_http_response_get_and_check_context(ZEND_THIS);
    if (UNEXPECTED(!ctx)) {
        RETURN_FALSE;
    }

    zval *zdata = nullptr;

    ZEND_PARSE_PARAMETERS_START(0, 1)
    Z_PARAM_OPTIONAL
    Z_PARAM_ZVAL_EX(zdata, 1, 0)
    ZEND_PARSE_PARAMETERS_END_EX(RETURN_FALSE);

#ifdef OSW_USE_HTTP2
    if (ctx->http2) {
        ctx->http2_end(zdata, return_value);
    } else
#endif
    {
        ctx->end(zdata, return_value);
    }
}

void HttpContext::send_trailer(zval *return_value) {
    String *http_buffer = get_write_buffer();

    http_buffer->clear();
    if (http_build_trailer(this, http_buffer) == 0) {
        return;
    }
    if (!send(this, http_buffer->str, http_buffer->length)) {
        end_ = 1;
        close(this);
        RETURN_FALSE;
    }
}

void HttpContext::end(zval *zdata, zval *return_value) {
    struct {
        char *str;
        size_t length;
    } http_body;
    if (zdata) {
        http_body.length = php_openswoole_get_send_data(zdata, &http_body.str);
    } else {
        http_body.length = 0;
        http_body.str = nullptr;
    }

    if (send_chunked) {
        if (send_trailer_) {
            if (!send(this, ZEND_STRL("0\r\n"))) {
                RETURN_FALSE;
            }
            send_trailer(return_value);
            send_trailer_ = 0;
        } else {
            if (!send(this, ZEND_STRL("0\r\n\r\n"))) {
                RETURN_FALSE;
            }
        }
        send_chunked = 0;
    }
    // no http chunk
    else {
        String *http_buffer = get_write_buffer();

        http_buffer->clear();
#ifdef OSW_HAVE_COMPRESSION
        if (accept_compression) {
            if (http_body.length == 0 || http_body.length < compression_min_length ||
                openswoole_http_response_compress(http_body.str, http_body.length, compression_method, compression_level) !=
                    OSW_OK) {
                accept_compression = 0;
            }
        }
#endif
        http_build_header(this, http_buffer, http_body.length);

        char *send_body_str;
        size_t send_body_len;

        if (http_body.length > 0) {
#ifdef OSW_HAVE_COMPRESSION
            if (accept_compression) {
                send_body_str = openswoole_zlib_buffer->str;
                send_body_len = openswoole_zlib_buffer->length;
            } else
#endif
            {
                send_body_str = http_body.str;
                send_body_len = http_body.length;
            }
            /**
             *
             */
#ifdef OSW_HTTP_SEND_TWICE
            if (send_body_len < OpenSwooleG.pagesize)
#endif
            {
                if (http_buffer->append(send_body_str, send_body_len) < 0) {
                    send_header_ = 0;
                    RETURN_FALSE;
                }
            }
#ifdef OSW_HTTP_SEND_TWICE
            else {
                if (!send(this, http_buffer->str, http_buffer->length)) {
                    send_header_ = 0;
                    RETURN_FALSE;
                }
                if (!send(this, send_body_str, send_body_len)) {
                    end_ = 1;
                    close(this);
                    RETURN_FALSE;
                }
                goto _skip_copy;
            }
#endif
        }

        if (!send(this, http_buffer->str, http_buffer->length)) {
            end_ = 1;
            close(this);
            RETURN_FALSE;
        }
    }

#ifdef OSW_HTTP_SEND_TWICE
_skip_copy:
#endif
    if (upgrade && !co_socket) {
        Server *serv = (Server *) private_data;
        Connection *conn = serv->get_connection_verify(fd);
        if (conn && conn->websocket_status == websocket::STATUS_HANDSHAKE) {
            if (response.status == 101) {
                conn->websocket_status = websocket::STATUS_ACTIVE;
            } else {
                /* connection should be closed when handshake failed */
                conn->websocket_status = websocket::STATUS_NONE;
                keepalive = 0;
            }
        }
    }
    if (!keepalive) {
        close(this);
    }
    end_ = 1;
    RETURN_TRUE;
}

bool HttpContext::set_header(const char *k, size_t klen, const char *v, size_t vlen, bool format) {
    zval ztmp;
    ZVAL_STRINGL(&ztmp, v, vlen);
    Z_ADDREF(ztmp);
    return set_header(k, klen, &ztmp, format);
}

bool HttpContext::set_header(const char *k, size_t klen, zval *zvalue, bool format) {
    if (UNEXPECTED(klen > OSW_HTTP_HEADER_KEY_SIZE - 1)) {
        php_openswoole_error(E_WARNING, "header key is too long");
        Z_TRY_DELREF_P(zvalue);
        return false;
    }

    if (openswoole_http_has_crlf(k, klen)) {
        Z_TRY_DELREF_P(zvalue);
        return false;
    }

    zval *zheader = openswoole_http_init_and_read_property(
        openswoole_http_response_ce, response.zobject, &response.zheader, ZEND_STRL("header"));
    if (format) {
        openswoole_strlcpy(osw_tg_buffer()->str, k, OSW_HTTP_HEADER_KEY_SIZE);
#ifdef OSW_USE_HTTP2
        if (http2) {
            openswoole_strtolower(osw_tg_buffer()->str, klen);
        } else
#endif
        {
            http_header_key_format(osw_tg_buffer()->str, klen);
        }
        k = osw_tg_buffer()->str;
    }
    add_assoc_zval_ex(zheader, k, klen, zvalue);
    return true;
}

static PHP_METHOD(openswoole_http_response, sendfile) {
    HttpContext *ctx = php_openswoole_http_response_get_and_check_context(ZEND_THIS);
    if (UNEXPECTED(!ctx)) {
        RETURN_FALSE;
    }

    if (ctx->send_chunked) {
        php_openswoole_fatal_error(E_WARNING, "can't use sendfile when HTTP chunk is enabled");
        RETURN_FALSE;
    }

    char *file;
    size_t l_file;
    zend_long offset = 0;
    zend_long length = 0;

    if (zend_parse_parameters(ZEND_NUM_ARGS(), "s|ll", &file, &l_file, &offset, &length) == FAILURE) {
        RETURN_FALSE;
    }

    if (l_file == 0) {
        php_openswoole_error(E_WARNING, "file name is empty");
        RETURN_FALSE;
    }

    struct stat file_stat;
    if (stat(file, &file_stat) < 0) {
        php_openswoole_sys_error(E_WARNING, "stat(%s) failed", file);
        RETURN_FALSE;
    }
    if (file_stat.st_size < offset) {
        php_openswoole_error(E_WARNING, "parameter $offset[" ZEND_LONG_FMT "] exceeds the file size", offset);
        RETURN_FALSE;
    }
    if (length > file_stat.st_size - offset) {
        php_openswoole_error(E_WARNING, "parameter $length[" ZEND_LONG_FMT "] exceeds the file size", length);
        RETURN_FALSE;
    }
    if (length == 0) {
        length = file_stat.st_size - offset;
    }

#ifdef OSW_USE_HTTP2
    if (!ctx->http2)
#endif
        if (!ctx->send_header_) {
#ifdef OSW_HAVE_COMPRESSION
            ctx->accept_compression = 0;
#endif
            String *http_buffer = ctx->get_write_buffer();

            http_buffer->clear();

            zval *zheader = osw_zend_read_and_convert_property_array(
                openswoole_http_response_ce, ctx->response.zobject, ZEND_STRL("header"), 0);
            if (!zend_hash_str_exists(Z_ARRVAL_P(zheader), ZEND_STRL("Content-Type"))) {
                add_assoc_string(zheader, "Content-Type", (char *) openswoole::mime_type::get(file).c_str());
            }

            http_build_header(ctx, http_buffer, length);

            if (!ctx->send(ctx, http_buffer->str, http_buffer->length)) {
                ctx->send_header_ = 0;
                RETURN_FALSE;
            }
        }

    if (length != 0) {
        if (!ctx->sendfile(ctx, file, l_file, offset, length)) {
            ctx->close(ctx);
            RETURN_FALSE;
        }
    }

    ctx->end_ = 1;

    if (!ctx->keepalive) {
        ctx->close(ctx);
    }

    RETURN_TRUE;
}

static void php_openswoole_http_response_cookie(INTERNAL_FUNCTION_PARAMETERS, const bool url_encode) {
    char *name = nullptr, *value = nullptr, *path = nullptr, *domain = nullptr, *samesite = nullptr,
         *priority = nullptr;
    zend_long expires = 0;
    size_t name_len, value_len = 0, path_len = 0, domain_len = 0, samesite_len = 0, priority_len = 0;
    zend_bool secure = 0, httponly = 0, partitioned = 0;

    ZEND_PARSE_PARAMETERS_START(1, 10)
    Z_PARAM_STRING(name, name_len)
    Z_PARAM_OPTIONAL
    Z_PARAM_STRING(value, value_len)
    Z_PARAM_LONG(expires)
    Z_PARAM_STRING(path, path_len)
    Z_PARAM_STRING(domain, domain_len)
    Z_PARAM_BOOL(secure)
    Z_PARAM_BOOL(httponly)
    Z_PARAM_STRING(samesite, samesite_len)
    Z_PARAM_STRING(priority, priority_len)
    Z_PARAM_BOOL(partitioned)
    ZEND_PARSE_PARAMETERS_END_EX(RETURN_FALSE);

    HttpContext *ctx = php_openswoole_http_response_get_and_check_context(ZEND_THIS);
    if (UNEXPECTED(!ctx)) {
        RETURN_FALSE;
    }

    size_t cookie_size = name_len /* + value_len */ + path_len + domain_len + samesite_len + priority_len + 160;
    char *cookie = nullptr, *date = nullptr;

    if (name_len > 0 && strpbrk(name, "=,; \t\r\n\013\014") != nullptr) {
        php_openswoole_error(E_WARNING, "Cookie names can't contain any of the following '=,; \\t\\r\\n\\013\\014'");
        RETURN_FALSE;
    }

    if (!url_encode && openswoole_http_has_crlf(value, value_len)) {
        RETURN_FALSE;
    }

    if (openswoole_http_has_crlf(path, path_len) || openswoole_http_has_crlf(domain, domain_len) ||
        openswoole_http_has_crlf(samesite, samesite_len) || openswoole_http_has_crlf(priority, priority_len)) {
        RETURN_FALSE;
    }

    if (value_len == 0) {
        cookie = (char *) emalloc(cookie_size);
        date = php_openswoole_format_date((char *) ZEND_STRL("D, d-M-Y H:i:s T"), 1, 0);
        snprintf(cookie, cookie_size, "%s=deleted; expires=%s; Max-Age=0", name, date);
        efree(date);
    } else {
        if (url_encode) {
            char *encoded_value;
            int encoded_value_len;
            encoded_value = php_openswoole_cookie_value_encode(value, value_len, &encoded_value_len);
            cookie_size += encoded_value_len;
            cookie = (char *) emalloc(cookie_size);
            osw_snprintf(cookie, cookie_size, "%s=%s", name, encoded_value);
            efree(encoded_value);
        } else {
            cookie_size += value_len;
            cookie = (char *) emalloc(cookie_size);
            osw_snprintf(cookie, cookie_size, "%s=%s", name, value);
        }
        if (expires > 0) {
            strlcat(cookie, "; expires=", cookie_size);
            date = php_openswoole_format_date((char *) ZEND_STRL("D, d-M-Y H:i:s T"), expires, 0);
            const char *p = (const char *) zend_memrchr(date, '-', strlen(date));
            if (!p || *(p + 5) != ' ') {
                php_openswoole_error(E_WARNING, "Expiry date can't be a year greater than 9999");
                efree(date);
                efree(cookie);
                RETURN_FALSE;
            }
            strlcat(cookie, date, cookie_size);
            efree(date);
            // like PHP's setcookie(): the seconds left, for clients that prefer Max-Age to expires
            zend_long max_age = expires - (zend_long) time(nullptr);
            char max_age_buf[48];
            snprintf(max_age_buf, sizeof(max_age_buf), "; Max-Age=" ZEND_LONG_FMT, max_age > 0 ? max_age : 0);
            strlcat(cookie, max_age_buf, cookie_size);
        }
    }
    if (path_len > 0) {
        strlcat(cookie, "; path=", cookie_size);
        strlcat(cookie, path, cookie_size);
    }
    if (domain_len > 0) {
        strlcat(cookie, "; domain=", cookie_size);
        strlcat(cookie, domain, cookie_size);
    }
    if (secure) {
        strlcat(cookie, "; secure", cookie_size);
    }
    if (httponly) {
        strlcat(cookie, "; httponly", cookie_size);
    }
    if (samesite_len > 0) {
        strlcat(cookie, "; samesite=", cookie_size);
        strlcat(cookie, samesite, cookie_size);
    }
    if (priority_len > 0) {
        strlcat(cookie, "; priority=", cookie_size);
        strlcat(cookie, priority, cookie_size);
    }
    if (partitioned) {
        strlcat(cookie, "; partitioned", cookie_size);
    }
    add_next_index_stringl(
        openswoole_http_init_and_read_property(
            openswoole_http_response_ce, ctx->response.zobject, &ctx->response.zcookie, ZEND_STRL("cookie")),
        cookie,
        strlen(cookie));
    efree(cookie);
    RETURN_TRUE;
}

static PHP_METHOD(openswoole_http_response, cookie) {
    php_openswoole_http_response_cookie(INTERNAL_FUNCTION_PARAM_PASSTHRU, true);
}

static PHP_METHOD(openswoole_http_response, rawcookie) {
    php_openswoole_http_response_cookie(INTERNAL_FUNCTION_PARAM_PASSTHRU, false);
}

static PHP_METHOD(openswoole_http_response, status) {
    zend_long http_status;
    char *reason = nullptr;
    size_t reason_len = 0;

    ZEND_PARSE_PARAMETERS_START(1, 2)
    Z_PARAM_LONG(http_status)
    Z_PARAM_OPTIONAL
    Z_PARAM_STRING(reason, reason_len)
    ZEND_PARSE_PARAMETERS_END_EX(RETURN_FALSE);

    HttpContext *ctx = php_openswoole_http_response_get_and_check_context(ZEND_THIS);
    if (UNEXPECTED(!ctx)) {
        RETURN_FALSE;
    }

    if (openswoole_http_has_crlf(reason, reason_len)) {
        RETURN_FALSE;
    }

    ctx->response.status = http_status;
    if (ctx->response.reason) {
        efree(ctx->response.reason);
    }
    ctx->response.reason = reason_len > 0 ? estrndup(reason, reason_len) : nullptr;
    RETURN_TRUE;
}

static PHP_METHOD(openswoole_http_response, header) {
    char *k;
    size_t klen;
    zval *zvalue;
    zend_bool format = 1;

    ZEND_PARSE_PARAMETERS_START(2, 3)
    Z_PARAM_STRING(k, klen)
    Z_PARAM_ZVAL(zvalue)
    Z_PARAM_OPTIONAL
    Z_PARAM_BOOL(format)
    ZEND_PARSE_PARAMETERS_END_EX(RETURN_FALSE);

    HttpContext *ctx = php_openswoole_http_response_get_and_check_context(ZEND_THIS);
    if (UNEXPECTED(!ctx)) {
        RETURN_FALSE;
    }
    Z_TRY_ADDREF_P(zvalue);
    RETURN_BOOL(ctx->set_header(k, klen, zvalue, format));
}

#ifdef OSW_USE_HTTP2
static PHP_METHOD(openswoole_http_response, trailer) {
    char *k, *v;
    size_t klen, vlen;
    char key_buf[OSW_HTTP_HEADER_KEY_SIZE];

    ZEND_PARSE_PARAMETERS_START(2, 2)
    Z_PARAM_STRING(k, klen)
    Z_PARAM_STRING_EX(v, vlen, 1, 0)
    ZEND_PARSE_PARAMETERS_END_EX(RETURN_FALSE);

    HttpContext *ctx = php_openswoole_http_response_get_and_check_context(ZEND_THIS);
    if (!ctx) {
        RETURN_FALSE;
    }
    if (UNEXPECTED(klen > OSW_HTTP_HEADER_KEY_SIZE - 1)) {
        php_openswoole_error(E_WARNING, "trailer key is too long");
        RETURN_FALSE;
    }
    if (openswoole_http_has_crlf(k, klen) || (v && openswoole_http_has_crlf(v, vlen))) {
        RETURN_FALSE;
    }
    zval *ztrailer = openswoole_http_init_and_read_property(
        openswoole_http_response_ce, ctx->response.zobject, &ctx->response.ztrailer, ZEND_STRL("trailer"));
    openswoole_strlcpy(key_buf, k, sizeof(key_buf));
    openswoole_strtolower(key_buf, klen);
    if (UNEXPECTED(!v)) {
        add_assoc_null_ex(ztrailer, key_buf, klen);
    } else {
        add_assoc_stringl_ex(ztrailer, key_buf, klen, v, vlen);
    }
    ctx->send_trailer_ = 1;
    RETURN_TRUE;
}

static PHP_METHOD(openswoole_http_response, ping) {
    HttpContext *ctx = php_openswoole_http_response_get_and_check_context(ZEND_THIS);
    if (UNEXPECTED(!ctx)) {
        RETURN_FALSE;
    }
    if (UNEXPECTED(!ctx->http2)) {
        php_openswoole_fatal_error(E_WARNING, "fd[%ld] is not a HTTP2 conncetion", ctx->fd);
        RETURN_FALSE;
    }
    OSW_CHECK_RETURN(openswoole_http2_server_ping(ctx));
}

static PHP_METHOD(openswoole_http_response, goaway) {
    HttpContext *ctx = php_openswoole_http_response_get_and_check_context(ZEND_THIS);
    if (UNEXPECTED(!ctx)) {
        RETURN_FALSE;
    }
    if (UNEXPECTED(!ctx->http2)) {
        php_openswoole_fatal_error(E_WARNING, "fd[%ld] is not a HTTP2 conncetion", ctx->fd);
        RETURN_FALSE;
    }
    zend_long error_code = OSW_HTTP2_ERROR_NO_ERROR;
    char *debug_data = nullptr;
    size_t debug_data_len = 0;

    if (zend_parse_parameters(ZEND_NUM_ARGS(), "|ls", &error_code, &debug_data, &debug_data_len) == FAILURE) {
        RETURN_FALSE;
    }

    OSW_CHECK_RETURN(openswoole_http2_server_goaway(ctx, error_code, debug_data, debug_data_len));
}
#endif

static PHP_METHOD(openswoole_http_response, upgrade) {
    HttpContext *ctx = php_openswoole_http_response_get_and_check_context(ZEND_THIS);
    if (UNEXPECTED(!ctx)) {
        RETURN_FALSE;
    }
    if (UNEXPECTED(!ctx->co_socket)) {
        php_openswoole_fatal_error(E_WARNING, "async server dose not support protocol upgrade");
        RETURN_FALSE;
    }
    RETVAL_BOOL(openswoole_websocket_handshake(ctx));
}

static PHP_METHOD(openswoole_http_response, push) {
    HttpContext *ctx = php_openswoole_http_response_get_context(ZEND_THIS);
    if (UNEXPECTED(!ctx)) {
        openswoole_set_last_error(OSW_ERROR_SESSION_CLOSED);
        RETURN_FALSE;
    }
    if (UNEXPECTED(!ctx->co_socket || !ctx->upgrade)) {
        php_openswoole_fatal_error(E_WARNING, "fd[%ld] is not a websocket conncetion", ctx->fd);
        RETURN_FALSE;
    }

    zval *zdata;
    zend_long opcode = WebSocket::OPCODE_TEXT;
    zval *zflags = nullptr;
    zend_long flags = WebSocket::FLAG_FIN;

    ZEND_PARSE_PARAMETERS_START(1, 3)
    Z_PARAM_ZVAL(zdata)
    Z_PARAM_OPTIONAL
    Z_PARAM_LONG(opcode)
    Z_PARAM_ZVAL_EX(zflags, 1, 0)
    ZEND_PARSE_PARAMETERS_END_EX(RETURN_FALSE);

    if (zflags != nullptr) {
        flags = zval_get_long(zflags);
    }

    String *http_buffer = ctx->get_write_buffer();
    http_buffer->clear();
    if (php_openswoole_websocket_frame_is_object(zdata)) {
        if (php_openswoole_websocket_frame_object_pack(http_buffer, zdata, 0, ctx->websocket_compression) < 0) {
            RETURN_FALSE;
        }
    } else {
        if (php_openswoole_websocket_frame_pack(
                http_buffer, zdata, opcode, flags & WebSocket::FLAGS_ALL, 0, ctx->websocket_compression) < 0) {
            RETURN_FALSE;
        }
    }
    RETURN_BOOL(ctx->send(ctx, http_buffer->str, http_buffer->length));
}

static PHP_METHOD(openswoole_http_response, close) {
    HttpContext *ctx = php_openswoole_http_response_get_context(ZEND_THIS);
    if (UNEXPECTED(!ctx)) {
        openswoole_set_last_error(OSW_ERROR_SESSION_CLOSED);
        RETURN_FALSE;
    }
    RETURN_BOOL(ctx->close(ctx));
}

static PHP_METHOD(openswoole_http_response, recv) {
    HttpContext *ctx = php_openswoole_http_response_get_context(ZEND_THIS);
    if (UNEXPECTED(!ctx)) {
        openswoole_set_last_error(OSW_ERROR_SESSION_CLOSED);
        RETURN_FALSE;
    }
    if (UNEXPECTED(!ctx->co_socket || !ctx->upgrade)) {
        php_openswoole_fatal_error(E_WARNING, "fd[%ld] is not a websocket conncetion", ctx->fd);
        RETURN_FALSE;
    }

    double timeout = 0;

    ZEND_PARSE_PARAMETERS_START(0, 1)
    Z_PARAM_OPTIONAL
    Z_PARAM_DOUBLE(timeout)
    ZEND_PARSE_PARAMETERS_END_EX(RETURN_FALSE);

    Socket *sock = (Socket *) ctx->private_data;
    ssize_t retval = sock->recv_packet(timeout);
    String _tmp;

    if (retval < 0) {
        openswoole_set_last_error(sock->errCode);
        RETURN_FALSE;
    } else if (retval == 0) {
        RETURN_EMPTY_STRING();
    } else {
        _tmp.str = sock->get_read_buffer()->str;
        _tmp.length = retval;

#ifdef OSW_HAVE_ZLIB
        php_openswoole_websocket_frame_unpack_ex(
            &_tmp, return_value, ctx->websocket_compression, sock->protocol.package_max_length);
#else
        php_openswoole_websocket_frame_unpack(&_tmp, return_value);
#endif
        zend_update_property_long(
            openswoole_websocket_frame_ce, OSW_Z8_OBJ_P(return_value), ZEND_STRL("fd"), sock->get_fd());
    }
}

static PHP_METHOD(openswoole_http_response, detach) {
    HttpContext *ctx = php_openswoole_http_response_get_and_check_context(ZEND_THIS);
    if (!ctx) {
        RETURN_FALSE;
    }
    ctx->detached = 1;
    RETURN_TRUE;
}

static PHP_METHOD(openswoole_http_response, create) {
    zval *zobject = nullptr;
    zval *zrequest = nullptr;
    zend_long fd = -1;
    Server *serv = nullptr;
    Socket *sock = nullptr;
    HttpContext *ctx = nullptr;

    ZEND_PARSE_PARAMETERS_START(1, 2)
    Z_PARAM_ZVAL(zobject)
    Z_PARAM_OPTIONAL
    Z_PARAM_LONG(fd)
    ZEND_PARSE_PARAMETERS_END_EX(RETURN_FALSE);

    if (ZVAL_IS_OBJECT(zobject)) {
    _type_detect:
        if (instanceof_function(Z_OBJCE_P(zobject), openswoole_server_ce)) {
            serv = php_openswoole_server_get_and_check_server(zobject);
            if (serv->get_connection_verify(fd) == nullptr) {
                php_openswoole_fatal_error(E_WARNING, "parameter $2 must be valid connection session id");
                RETURN_FALSE;
            }
        } else if (instanceof_function(Z_OBJCE_P(zobject), openswoole_socket_coro_ce)) {
            sock = php_openswoole_get_socket(zobject);
            fd = sock->get_fd();
        } else {
        _bad_type:
            php_openswoole_fatal_error(E_WARNING, "parameter $1 must be instanceof Server or Coroutine\\Socket");
            RETURN_FALSE;
        }
    } else if (ZVAL_IS_ARRAY(zobject)) {
        zrequest = zend_hash_index_find(Z_ARR_P(zobject), 1);
        if (!ZVAL_IS_OBJECT(zrequest) || !instanceof_function(Z_OBJCE_P(zrequest), openswoole_http_request_ce)) {
            php_openswoole_fatal_error(E_WARNING, "parameter $1.second must be instanceof Http\\Request");
            RETURN_FALSE;
        }
        zobject = zend_hash_index_find(Z_ARR_P(zobject), 0);
        if (!ZVAL_IS_OBJECT(zobject)) {
            goto _bad_type;
        } else {
            ctx = php_openswoole_http_request_get_context(zrequest);
            goto _type_detect;
        }
    } else {
        fd = zval_get_long(zobject);
        serv = osw_server();
    }

    if (serv && !serv->is_started()) {
        php_openswoole_fatal_error(E_WARNING, "server is not running");
        RETURN_FALSE;
    }

    if (!ctx) {
        ctx = new HttpContext();
        ctx->keepalive = 1;

        if (serv) {
            ctx->init(serv);
        } else if (sock) {
            ctx->init(sock);
            llhttp_init(&ctx->parser, HTTP_REQUEST, openswoole_http_server_get_parser_settings());
            ctx->parser.data = ctx;
        } else {
            assert(0);
            RETURN_FALSE;
        }
    } else {
        if (serv) {
            ctx->bind(serv);
        } else if (sock) {
            ctx->bind(sock);
        } else {
            assert(0);
            RETURN_FALSE;
        }
    }

    if (osw_unlikely(openswoole_http_buffer == nullptr)) {
        php_openswoole_http_server_init_global_variant();
    }

    object_init_ex(return_value, openswoole_http_response_ce);
    php_openswoole_http_response_set_context(return_value, ctx);
    ctx->fd = fd;
    ctx->response.zobject = return_value;
    osw_copy_to_stack(ctx->response.zobject, ctx->response._zobject);
    zend_update_property_long(openswoole_http_response_ce, OSW_Z8_OBJ_P(return_value), ZEND_STRL("fd"), fd);
    if (ctx->co_socket) {
        zend_update_property(openswoole_http_response_ce, OSW_Z8_OBJ_P(ctx->response.zobject), ZEND_STRL("socket"), zobject);
    }
    if (zrequest) {
        zend_update_property_long(openswoole_http_request_ce, OSW_Z8_OBJ_P(ctx->request.zobject), ZEND_STRL("fd"), fd);
    }
}

static PHP_METHOD(openswoole_http_response, redirect) {
    zval *zurl;
    zval *zhttp_code = nullptr;

    ZEND_PARSE_PARAMETERS_START(1, 2)
    Z_PARAM_ZVAL(zurl)
    Z_PARAM_OPTIONAL
    Z_PARAM_ZVAL_EX(zhttp_code, 1, 0)
    ZEND_PARSE_PARAMETERS_END_EX(RETURN_FALSE);

    HttpContext *ctx = php_openswoole_http_response_get_and_check_context(ZEND_THIS);
    if (UNEXPECTED(!ctx)) {
        RETURN_FALSE;
    }

    // status
    if (zhttp_code) {
        ctx->response.status = zval_get_long(zhttp_code);
    } else {
        ctx->response.status = 302;
    }

    zval zkey;
    ZVAL_STRINGL(&zkey, "Location", 8);
    osw_zend_call_method_with_2_params(ZEND_THIS, nullptr, nullptr, "header", return_value, &zkey, zurl);
    zval_ptr_dtor(&zkey);
    if (!Z_BVAL_P(return_value)) {
        return;
    }
    ctx->end(nullptr, return_value);
}

static PHP_METHOD(openswoole_http_response, __destruct) {}
