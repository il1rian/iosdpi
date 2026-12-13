/*
 * http_proxy.c - HTTP proxy listener, request parser and rewriter.
 */
#include "internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Defined in engine.c; not part of the locked header. */
extern uint16_t dpi_listener_local_port(const dpi_listener_t *l);

#define HTTP_MAX_HEADER 32768u
#define HTTP_IO_TIMEOUT 65535u

/* ================================================================== */
/* Parser helpers                                                     */
/* ================================================================== */

static size_t find_crlf(const uint8_t *p, size_t len, size_t from) {
    size_t i;

    for (i = from; i + 1 < len; i++) {
        if (p[i] == '\r' && p[i + 1] == '\n') {
            return i;
        }
    }
    return SIZE_MAX;
}

static size_t find_header_end(const uint8_t *p, size_t len) {
    size_t i;

    for (i = 0; i + 3 < len; i++) {
        if (p[i] == '\r' && p[i + 1] == '\n' && p[i + 2] == '\r' &&
            p[i + 3] == '\n') {
            return i + 4;
        }
    }
    return SIZE_MAX;
}

static int ci_equal(const uint8_t *a, const char *b, size_t n) {
    size_t i;

    for (i = 0; i < n; i++) {
        int ca = a[i];
        int cb = (unsigned char)b[i];
        if (ca >= 'A' && ca <= 'Z') {
            ca += 32;
        }
        if (cb >= 'A' && cb <= 'Z') {
            cb += 32;
        }
        if (ca != cb) {
            return 0;
        }
    }
    return 1;
}

/* Returns 1 and copies the Host value, 0 when absent, -EPROTO on overflow. */
static int find_host_header(const uint8_t *buf, size_t start, size_t hdr_end,
                            char *out, size_t cap) {
    size_t pos = start;

    while (pos < hdr_end) {
        size_t le = find_crlf(buf, hdr_end, pos);
        size_t colon;
        size_t vstart;
        size_t vend;
        size_t n;

        if (le == SIZE_MAX || le >= hdr_end) {
            break;
        }
        if (buf[pos] == ' ' || buf[pos] == '\t') {
            pos = le + 2;
            continue;
        }
        colon = pos;
        while (colon < le && buf[colon] != ':') {
            colon++;
        }
        if (colon == le) {
            pos = le + 2;
            continue;
        }
        if (colon - pos != 4 || !ci_equal(buf + pos, "host", 4)) {
            pos = le + 2;
            continue;
        }
        vstart = colon + 1;
        while (vstart < le && (buf[vstart] == ' ' || buf[vstart] == '\t')) {
            vstart++;
        }
        vend = le;
        while (vend > vstart &&
               (buf[vend - 1] == ' ' || buf[vend - 1] == '\t')) {
            vend--;
        }
        n = vend - vstart;
        if (n == 0 || n >= cap) {
            return -EPROTO;
        }
        memcpy(out, buf + vstart, n);
        out[n] = '\0';
        return 1;
    }
    return 0;
}

static int parse_absolute_uri(const char *target, dpi_http_request_t *out) {
    const char *p = target + 7;
    const char *aend = p;
    char authority[DPI_MAX_HOST_LEN];
    size_t alen;
    const char *q;
    size_t plen;

    while (*aend != '\0' && *aend != '/' && *aend != '?') {
        aend++;
    }
    alen = (size_t)(aend - p);
    if (alen == 0 || alen >= sizeof(authority)) {
        return -EPROTO;
    }
    memcpy(authority, p, alen);
    authority[alen] = '\0';
    if (strchr(authority, '@') != NULL) {
        return -EPROTO;
    }
    if (dpi_parse_hostport(authority, out->host, sizeof(out->host), &out->port,
                           80) != 0) {
        return -EPROTO;
    }

    q = aend;
    if (*q == '/') {
        plen = strlen(q);
        if (plen >= sizeof(out->path)) {
            return -EPROTO;
        }
        memcpy(out->path, q, plen + 1);
    } else if (*q == '?') {
        plen = strlen(q);
        if (plen + 1 >= sizeof(out->path)) {
            return -EPROTO;
        }
        out->path[0] = '/';
        memcpy(out->path + 1, q, plen + 1);
    } else {
        out->path[0] = '/';
        out->path[1] = '\0';
    }
    return 0;
}

int dpi_http_parse_request(const uint8_t *buf, size_t len,
                           dpi_http_request_t *out) {
    size_t hdr_end;
    size_t line_end;
    size_t sp1;
    size_t sp2;
    size_t mlen;
    size_t tlen;
    size_t vstart;
    size_t vlen;
    size_t i;
    char target[DPI_MAX_PATH_LEN];
    int rc;

    if (buf == NULL || out == NULL) {
        return -EPROTO;
    }
    memset(out, 0, sizeof(*out));

    hdr_end = find_header_end(buf, len);
    if (hdr_end == SIZE_MAX) {
        return 0;
    }

    /* Reject bare CR/LF and other control bytes. */
    for (i = 0; i < hdr_end; i++) {
        uint8_t c = buf[i];

        if (c == '\r') {
            if (i + 1 >= hdr_end || buf[i + 1] != '\n') {
                return -EPROTO;
            }
        } else if (c == '\n') {
            if (i == 0 || buf[i - 1] != '\r') {
                return -EPROTO;
            }
        } else if (c == '\t') {
            /* allowed inside header values */
        } else if (c < 0x20 || c == 0x7f) {
            return -EPROTO;
        }
    }

    line_end = find_crlf(buf, hdr_end, 0);
    if (line_end == SIZE_MAX) {
        return -EPROTO;
    }

    sp1 = 0;
    while (sp1 < line_end && buf[sp1] != ' ') {
        if (buf[sp1] < 0x21 || buf[sp1] > 0x7e) {
            return -EPROTO;
        }
        sp1++;
    }
    mlen = sp1;
    if (mlen == 0 || mlen >= sizeof(out->method)) {
        return -EPROTO;
    }
    memcpy(out->method, buf, mlen);
    out->method[mlen] = '\0';

    if (sp1 >= line_end) {
        return -EPROTO;
    }
    sp2 = sp1 + 1;
    while (sp2 < line_end && buf[sp2] != ' ') {
        sp2++;
    }
    if (sp2 >= line_end) {
        return -EPROTO;
    }
    tlen = sp2 - (sp1 + 1);
    if (tlen == 0 || tlen >= sizeof(target)) {
        return -EPROTO;
    }
    memcpy(target, buf + sp1 + 1, tlen);
    target[tlen] = '\0';

    vstart = sp2 + 1;
    vlen = line_end - vstart;
    if (vlen != 8 || memcmp(buf + vstart, "HTTP/1.", 7) != 0 ||
        buf[vstart + 7] < '0' || buf[vstart + 7] > '9') {
        return -EPROTO;
    }

    out->header_len = hdr_end;
    out->is_connect = false;
    out->absolute_uri = false;

    /* Validate header field syntax: every non-continuation line must be
     * `name:value` with no whitespace in the field name. Malformed lines
     * that slip past here would be forwarded alongside a synthesized Host
     * and parsed differently by tolerant origins. (Duplicate Host /
     * Content-Length fields are neutralized by the rewriter instead.) */
    {
        size_t pos = line_end + 2;
        size_t limit = hdr_end - 2;

        while (pos < limit) {
            size_t le = find_crlf(buf, limit, pos);
            size_t colon;
            size_t k;

            if (le == SIZE_MAX || le > limit) {
                return -EPROTO;
            }
            if (le == pos) {
                break;
            }
            if (buf[pos] == ' ' || buf[pos] == '\t') {
                pos = le + 2;
                continue;
            }
            colon = pos;
            while (colon < le && buf[colon] != ':') {
                colon++;
            }
            if (colon == le || colon == pos) {
                return -EPROTO;
            }
            for (k = pos; k < colon; k++) {
                if (buf[k] <= 0x20 || buf[k] == 0x7f) {
                    return -EPROTO;
                }
            }
            pos = le + 2;
        }
    }

    if (strcmp(out->method, "CONNECT") == 0) {
        if (target[0] == '/' || strstr(target, "://") != NULL ||
            strpbrk(target, "@?#") != NULL) {
            return -EPROTO;
        }
        if (dpi_parse_hostport(target, out->host, sizeof(out->host), &out->port,
                               443) != 0) {
            return -EPROTO;
        }
        out->is_connect = true;
        out->path[0] = '\0';
        return 1;
    }

    if (tlen >= 7 && ci_equal((const uint8_t *)target, "http://", 7)) {
        rc = parse_absolute_uri(target, out);
        if (rc != 0) {
            return rc;
        }
        out->absolute_uri = true;
        return 1;
    }

    if (target[0] == '/') {
        char hostval[DPI_MAX_HOST_LEN];
        int have_host;

        memcpy(out->path, target, tlen + 1);
        have_host = find_host_header(buf, line_end + 2, hdr_end - 2, hostval,
                                     sizeof(hostval));
        if (have_host < 0) {
            return -EPROTO;
        }
        if (have_host == 0) {
            return -EPROTO;
        }
        if (dpi_parse_hostport(hostval, out->host, sizeof(out->host),
                               &out->port, 80) != 0) {
            return -EPROTO;
        }
        return 1;
    }

    return -EPROTO;
}

/* ================================================================== */
/* Rewriter                                                           */
/* ================================================================== */

static uint16_t rewrite_default_port(const dpi_http_request_t *req) {
    return req->is_connect ? 443 : 80;
}

static int format_host(char *dst, size_t cap, const char *host, uint16_t port,
                       uint16_t defport) {
    int n;

    if (strchr(host, ':') != NULL) {
        n = snprintf(dst, cap, "[%s]", host);
    } else {
        n = snprintf(dst, cap, "%s", host);
    }
    if (n < 0 || (size_t)n >= cap) {
        return -1;
    }
    if (port != defport) {
        int m = snprintf(dst + n, cap - (size_t)n, ":%u", (unsigned)port);
        if (m < 0 || (size_t)m >= cap - (size_t)n) {
            return -1;
        }
    }
    return 0;
}

int dpi_http_rewrite_request(const uint8_t *buf, size_t len,
                             const dpi_http_request_t *req, uint8_t **out,
                             size_t *out_len) {
    dpi_buf_t b;
    char line[DPI_MAX_PATH_LEN + 96];
    char hostline[DPI_MAX_HOST_LEN + 32];
    size_t hdr_end;
    size_t pos;
    size_t le;
    int host_seen = 0;
    int cl_seen = 0;
    int drop_cont = 0;
    int rc = 0;

    if (buf == NULL || req == NULL || out == NULL || out_len == NULL) {
        return -EINVAL;
    }
    if (req->header_len == 0 || req->header_len > len || req->header_len < 2) {
        return -EINVAL;
    }
    *out = NULL;
    *out_len = 0;

    dpi_buf_init(&b);

    {
        int n = snprintf(line, sizeof(line), "%s %s HTTP/1.1\r\n", req->method,
                         req->path[0] != '\0' ? req->path : "/");
        if (n < 0 || (size_t)n >= sizeof(line)) {
            return -EINVAL;
        }
        rc = dpi_buf_append(&b, line, (size_t)n);
        if (rc != 0) {
            goto done;
        }
    }

    hdr_end = req->header_len - 2; /* points at the CR of the blank line */
    le = find_crlf(buf, hdr_end, 0);
    if (le == SIZE_MAX) {
        rc = -EINVAL;
        goto done;
    }
    pos = le + 2;

    while (pos < hdr_end) {
        size_t colon;

        le = find_crlf(buf, hdr_end, pos);
        if (le == SIZE_MAX || le >= hdr_end) {
            break;
        }

        if (buf[pos] == ' ' || buf[pos] == '\t') {
            if (!drop_cont) {
                rc = dpi_buf_append(&b, buf + pos, le + 2 - pos);
                if (rc != 0) {
                    goto done;
                }
            }
            pos = le + 2;
            continue;
        }

        colon = pos;
        while (colon < le && buf[colon] != ':') {
            colon++;
        }
        if (colon == le) {
            /* Malformed field line (no colon): drop it instead of forwarding
             * a line tolerant origins may parse differently. */
            drop_cont = 1;
        } else {
            size_t name_end = colon;

            while (name_end > pos &&
                   (buf[name_end - 1] == ' ' || buf[name_end - 1] == '\t')) {
                name_end--;
            }
            if (name_end - pos == 16 &&
                ci_equal(buf + pos, "proxy-connection", 16)) {
                drop_cont = 1;
            } else if (name_end - pos == 19 &&
                       ci_equal(buf + pos, "proxy-authorization", 19)) {
                /* Credentials meant for the proxy must not leak to origins. */
                drop_cont = 1;
            } else if (name_end - pos == 14 &&
                       ci_equal(buf + pos, "content-length", 14)) {
                if (cl_seen) {
                    drop_cont = 1;
                } else {
                    cl_seen = 1;
                    drop_cont = 0;
                    rc = dpi_buf_append(&b, buf + pos, le + 2 - pos);
                    if (rc != 0) {
                        goto done;
                    }
                }
            } else if (name_end - pos == 4 && ci_equal(buf + pos, "host", 4)) {
            if (req->absolute_uri) {
                /* Absolute-form authority is authoritative. Drop every
                 * client Host field and its obsolete folded continuations. */
                host_seen = 1;
                drop_cont = 1;
            } else if (host_seen) {
                drop_cont = 1;
            } else {
                host_seen = 1;
                drop_cont = 0;
                rc = dpi_buf_append(&b, buf + pos, le + 2 - pos);
                if (rc != 0) {
                    goto done;
                }
            }
            } else {
                drop_cont = 0;
                rc = dpi_buf_append(&b, buf + pos, le + 2 - pos);
                if (rc != 0) {
                    goto done;
                }
            }
        }
        pos = le + 2;
    }

    if (!host_seen || req->absolute_uri) {
        char hostport[DPI_MAX_HOST_LEN + 32];
        int n;

        if (format_host(hostport, sizeof(hostport), req->host, req->port,
                        rewrite_default_port(req)) != 0) {
            rc = -EINVAL;
            goto done;
        }
        n = snprintf(hostline, sizeof(hostline), "Host: %s\r\n", hostport);
        if (n < 0 || (size_t)n >= sizeof(hostline)) {
            rc = -EINVAL;
            goto done;
        }
        rc = dpi_buf_append(&b, hostline, (size_t)n);
        if (rc != 0) {
            goto done;
        }
    }

    rc = dpi_buf_append(&b, "\r\n", 2);
    if (rc != 0) {
        goto done;
    }

    *out = b.p;
    *out_len = b.len;
    b.p = NULL;
    b.len = 0;
    b.cap = 0;

done:
    dpi_buf_free(&b);
    return rc;
}

/* ================================================================== */
/* Listener                                                           */
/* ================================================================== */

struct http_conn {
    struct dpicore *core;
    dpi_active_t registry;
    int fd;
    dpi_buf_t in;
    dpi_buf_t out;
    size_t out_off;
    dpi_timer_t *timer;
    int have_req;
    int close_after_out;
    int plain_http;
    dpi_http_request_t req;
    uint8_t *prebuf;
    size_t prebuf_len;
};

static void http_free_conn(struct http_conn *c) {
    if (c == NULL) {
        return;
    }
    dpi_core_untrack_active(c->core, &c->registry);
    if (c->timer != NULL) {
        dpi_timer_cancel(c->timer);
        c->timer = NULL;
    }
    dpi_buf_free(&c->in);
    dpi_buf_free(&c->out);
    free(c->prebuf);
    free(c);
}

static void http_close_conn(struct http_conn *c) {
    if (c == NULL) {
        return;
    }
    if (c->fd >= 0) {
        if (c->core != NULL && c->core->loop != NULL) {
            (void)dpi_loop_del(c->core->loop, c->fd);
        }
        dpi_close(c->fd);
        c->fd = -1;
    }
    http_free_conn(c);
}

static void http_force_close(void *object) {
    http_close_conn((struct http_conn *)object);
}

static void http_timer_cb(void *user) {
    struct http_conn *c = (struct http_conn *)user;

    c->timer = NULL;
    http_close_conn(c);
}

static void http_fail(struct http_conn *c, int status, const char *reason) {
    int fd = c->fd;

    if (c->core != NULL && c->core->loop != NULL) {
        (void)dpi_loop_del(c->core->loop, fd);
    }
    c->fd = -1;
    if (c->timer != NULL) {
        dpi_timer_cancel(c->timer);
        c->timer = NULL;
    }
    dpi_tunnel_http_error(c->core, fd, status, reason);
    http_free_conn(c);
}

static int http_flush_out(struct http_conn *c) {
    int sflags = 0;
#ifdef MSG_NOSIGNAL
    sflags |= MSG_NOSIGNAL;
#endif

    while (c->out_off < c->out.len) {
        ssize_t n = send(c->fd, c->out.p + c->out_off, c->out.len - c->out_off,
                         sflags);
        if (n > 0) {
            c->out_off += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            (void)dpi_loop_mod(c->core->loop, c->fd, DPI_EV_WRITE);
            return 0;
        }
        return -1;
    }
    dpi_buf_consume(&c->out, c->out.len);
    c->out_off = 0;
    return 1;
}

static void http_start_tunnel(struct http_conn *c) {
    int rc;

    /* Remove the fd from the loop BEFORE handing it to the tunnel. The tunnel
     * will re-register it with its own callbacks once the upstream connect
     * completes. If we don't del it here, any stray event (client wrote more
     * data, EOF, error) will dispatch http_on_io on the freed connection. */
    if (c->core->loop != NULL && c->fd >= 0) {
        (void)dpi_loop_del(c->core->loop, c->fd);
    }

    rc = dpi_tunnel_start(c->core, c->fd, c->req.host, c->req.port, c->prebuf,
                          c->prebuf_len, c->plain_http ? DPI_TUNNEL_PLAIN_HTTP : 0);
    if (rc == 0) {
        c->fd = -1;
        http_free_conn(c);
        return;
    }

    /* Tunnel start failed; send error and close. */
    dpi_tunnel_http_error(c->core, c->fd, 502, "Bad Gateway");
    c->fd = -1;
    http_free_conn(c);
}

static void http_after_out(struct http_conn *c) {
    if (c->close_after_out) {
        http_close_conn(c);
        return;
    }
    if (c->have_req) {
        http_start_tunnel(c);
        return;
    }
    http_close_conn(c);
}

static int http_capture_prebuf(struct http_conn *c, size_t skip) {
    size_t n;

    if (skip >= c->in.len) {
        return 0;
    }
    n = c->in.len - skip;
    c->prebuf = (uint8_t *)malloc(n);
    if (c->prebuf == NULL) {
        return -ENOMEM;
    }
    memcpy(c->prebuf, c->in.p + skip, n);
    c->prebuf_len = n;
    return 0;
}

static void http_handle_request(struct http_conn *c) {
    int rc = dpi_http_parse_request(c->in.p, c->in.len, &c->req);

    if (rc != 1) {
        http_fail(c, 400, "Bad Request");
        return;
    }

    if (c->req.is_connect) {
        static const char k_ok[] =
            "HTTP/1.1 200 Connection Established\r\n"
            "Proxy-Agent: iosdpi\r\n\r\n";

        rc = http_capture_prebuf(c, c->req.header_len);
        if (rc != 0) {
            http_fail(c, 500, "Internal Server Error");
            return;
        }
        rc = dpi_buf_append(&c->out, k_ok, sizeof(k_ok) - 1);
        if (rc != 0) {
            http_fail(c, 500, "Internal Server Error");
            return;
        }
        c->have_req = 1;
        c->plain_http = 0;
        (void)dpi_loop_mod(c->core->loop, c->fd, DPI_EV_WRITE);
        {
            int fr = http_flush_out(c);
            if (fr == 1) {
                http_after_out(c);
            } else if (fr < 0) {
                http_close_conn(c);
            }
        }
        return;
    }

    if (c->req.absolute_uri) {
        uint8_t *rewritten = NULL;
        size_t rewritten_len = 0;
        dpi_buf_t pre;
        int rc2;

        rc = dpi_http_rewrite_request(c->in.p, c->in.len, &c->req, &rewritten,
                                      &rewritten_len);
        if (rc != 0) {
            http_fail(c, 400, "Bad Request");
            return;
        }
        dpi_buf_init(&pre);
        rc = dpi_buf_append(&pre, rewritten, rewritten_len);
        free(rewritten);
        if (rc == 0 && c->in.len > c->req.header_len) {
            rc = dpi_buf_append(&pre, c->in.p + c->req.header_len,
                                c->in.len - c->req.header_len);
        }
        if (rc != 0) {
            dpi_buf_free(&pre);
            http_fail(c, 500, "Internal Server Error");
            return;
        }

        /* Same handoff invariant as http_start_tunnel: unregister the fd
         * BEFORE dpi_tunnel_start so no loop event can dispatch http_on_io
         * on the freed connection while the upstream connect is pending. */
        if (c->core->loop != NULL && c->fd >= 0) {
            (void)dpi_loop_del(c->core->loop, c->fd);
        }
        rc2 = dpi_tunnel_start(c->core, c->fd, c->req.host, c->req.port, pre.p,
                               pre.len, DPI_TUNNEL_PLAIN_HTTP);
        dpi_buf_free(&pre);
        if (rc2 == 0) {
            DPI_STAT_INC(c->core, http_rewritten);
            c->fd = -1;
            http_free_conn(c);
            return;
        }
        if (c->core->loop != NULL) {
            (void)dpi_loop_del(c->core->loop, c->fd);
        }
        dpi_tunnel_http_error(c->core, c->fd, 502, "Bad Gateway");
        c->fd = -1;
        http_free_conn(c);
        return;
    }

    /* Origin-form request without proxy semantics. */
    http_fail(c, 400, "Bad Request");
}

static void http_on_io(dpi_loop_t *loop, int fd, uint32_t events, void *user) {
    struct http_conn *c = (struct http_conn *)user;

    (void)loop;

    if (events & DPI_EV_WRITE) {
        int fr = http_flush_out(c);
        if (fr == 1) {
            http_after_out(c);
        } else if (fr < 0) {
            http_close_conn(c);
        }
        return;
    }

    if ((events & DPI_EV_READ) == 0) {
        return;
    }

    for (;;) {
        uint8_t tmp[8192];
        size_t space;
        ssize_t n;

        if (c->in.len >= HTTP_MAX_HEADER) {
            http_fail(c, 400, "Bad Request");
            return;
        }
        space = HTTP_MAX_HEADER - c->in.len;
        if (space > sizeof(tmp)) {
            space = sizeof(tmp);
        }
        n = recv(fd, tmp, space, 0);
        if (n > 0) {
            if (dpi_buf_append(&c->in, tmp, (size_t)n) != 0) {
                http_fail(c, 500, "Internal Server Error");
                return;
            }
            /* Stop reading once the header block is complete: an in-flight
             * body larger than the remaining cap must stay in the kernel
             * socket buffer for the tunnel instead of tripping the cap. */
            if (find_header_end(c->in.p, c->in.len) != SIZE_MAX) {
                break;
            }
            continue;
        }
        if (n == 0) {
            http_close_conn(c);
            return;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            break;
        }
        http_close_conn(c);
        return;
    }

    {
        size_t he = find_header_end(c->in.p, c->in.len);

        if (he == SIZE_MAX) {
            if (c->in.len >= HTTP_MAX_HEADER) {
                http_fail(c, 400, "Bad Request");
            }
            return;
        }
    }

    http_handle_request(c);
}

static void http_on_accept(struct dpicore *core, int fd, void *user) {
    struct http_conn *c;
    uint32_t timeout;

    (void)user;

    c = (struct http_conn *)calloc(1, sizeof(*c));
    if (c == NULL) {
        dpi_close(fd);
        return;
    }
    c->core = core;
    c->fd = fd;
    dpi_core_track_active(core, &c->registry, c, http_force_close);
    dpi_buf_init(&c->in);
    dpi_buf_init(&c->out);

    if (dpi_loop_add(core->loop, fd, DPI_EV_READ, http_on_io, c) != 0) {
        http_close_conn(c);
        return;
    }

    timeout = core->cfg.io_timeout_ms != 0 ? core->cfg.io_timeout_ms
                                           : HTTP_IO_TIMEOUT;
    c->timer = dpi_timer_add(core->loop, timeout, http_timer_cb, c);
    if (c->timer == NULL) {
        http_close_conn(c);
    }
}

int dpi_http_proxy_start(struct dpicore *core) {
    dpi_listener_t *l = NULL;
    int rc;

    if (core == NULL) {
        return -EINVAL;
    }
    if (core->http_listener != NULL) {
        return 0;
    }
    rc = dpi_listener_open(core, core->cfg.bind_addr, core->cfg.http_port, 128,
                           http_on_accept, NULL, &l);
    if (rc != 0) {
        return rc;
    }
    core->http_listener = l;
    core->cfg.http_port = dpi_listener_local_port(l);
    return 0;
}

void dpi_http_proxy_stop(struct dpicore *core) {
    if (core == NULL || core->http_listener == NULL) {
        return;
    }
    dpi_listener_close((dpi_listener_t *)core->http_listener);
    core->http_listener = NULL;
}
