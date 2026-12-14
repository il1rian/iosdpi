/*
 * pac.c - Proxy Auto-Config listener.
 */
#include "internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern uint16_t dpi_listener_local_port(const dpi_listener_t *l);

#define PAC_MAX_REQUEST 8192u
#define PAC_MAX_BODY 8192u
#define PAC_IO_TIMEOUT 65535u

struct pac_conn {
    struct dpicore *core;
    dpi_active_t registry;
    int fd;
    dpi_buf_t in;
    dpi_buf_t out;
    size_t out_off;
    dpi_timer_t *timer;
    int head_only;
};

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

static size_t find_crlf(const uint8_t *p, size_t len) {
    size_t i;

    for (i = 0; i + 1 < len; i++) {
        if (p[i] == '\r' && p[i + 1] == '\n') {
            return i;
        }
    }
    return SIZE_MAX;
}

static int pac_append(char *body, size_t cap, size_t *used, const char *fmt, ...)
    __attribute__((format(printf, 4, 5)));

static int pac_append(char *body, size_t cap, size_t *used, const char *fmt, ...) {
    va_list ap;
    int n;

    if (*used >= cap) {
        return -1;
    }
    va_start(ap, fmt);
    n = vsnprintf(body + *used, cap - *used, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= cap - *used) {
        return -1;
    }
    *used += (size_t)n;
    return 0;
}

static int pac_escape_domain(const char *in, char *out, size_t cap) {
    size_t o = 0;

    while (*in != '\0') {
        unsigned char c = (unsigned char)*in;

        if (c < 0x20 || c == 0x7f) {
            return -1;
        }
        if (c == '\\' || c == '"') {
            if (o + 2 >= cap) {
                return -1;
            }
            out[o++] = '\\';
        } else if (o + 1 >= cap) {
            return -1;
        }
        out[o++] = (char)c;
        in++;
    }
    out[o] = '\0';
    return 0;
}

static size_t pac_build_body(const dpi_config_t *cfg, char *body, size_t cap) {
    size_t used = 0;
    const char *p;

    /* isInNet(host, ...) resolves names before the proxy can use its
     * configured DNS. Match only literal LAN addresses here. */
    if (pac_append(body, cap, &used,
                   "function FindProxyForURL(url, host) {\n"
                   "  if (isPlainHostName(host) || shExpMatch(host, \"127.*\") "
                   "|| host == \"localhost\"\n"
                   "      || shExpMatch(host, \"*.local\")) return \"DIRECT\";\n"
                   "  if (/^(10\\.|192\\.168\\.)/.test(host)) {\n"
                   "    var ip = host.split(\".\");\n"
                   "    if (ip.length == 4) {\n"
                   "      var i = 0;\n"
                   "      while (i < 4 && /^\\d{1,3}$/.test(ip[i]) && +ip[i] <= 255) i++;\n"
                   "      if (i == 4) return \"DIRECT\";\n"
                   "    }\n"
                   "  }\n") != 0) {
        body[0] = '\0';
        return 0;
    }

    p = cfg->pac_bypass;
    while (*p != '\0') {
        const char *comma = strchr(p, ',');
        size_t len = comma != NULL ? (size_t)(comma - p) : strlen(p);
        char entry[DPI_MAX_HOST_LEN];
        char escaped[(DPI_MAX_HOST_LEN * 2) + 1];

        while (len > 0 && (*p == ' ' || *p == '\t')) {
            p++;
            len--;
        }
        while (len > 0 && (p[len - 1] == ' ' || p[len - 1] == '\t')) {
            len--;
        }
        if (len > 0 && len < sizeof(entry)) {
            if (p[0] == '.') {
                p++;
                len--;
            }
            if (len > 0) {
                memcpy(entry, p, len);
                entry[len] = '\0';
                if (pac_escape_domain(entry, escaped, sizeof(escaped)) == 0) {
                    size_t before = used;

                    if (cap - used < 256) {
                        /* Reserve room for the final PROXY return. */
                        break;
                    }

                    if (pac_append(body, cap, &used,
                                   "  if (dnsDomainIs(host, \".%s\") || host == "
                                   "\"%s\") return \"DIRECT\";\n",
                                   escaped, escaped) != 0) {
                        /* Entry does not fit: roll back the partial line
                         * and stop, so the final PROXY return still fits
                         * and the response stays a complete, valid PAC
                         * with the rules that did fit. (Invalid/over-long
                         * single entries are likewise skipped above.) */
                        used = before;
                        body[used] = '\0';
                        break;
                    }
                }
            }
        }
        if (comma == NULL) {
            break;
        }
        p = comma + 1;
    }

    if (pac_append(body, cap, &used,
                   "  return \"PROXY 127.0.0.1:%u; DIRECT\";\n}\n",
                   (unsigned)cfg->http_port) != 0) {
        body[0] = '\0';
        return 0;
    }
    return used;
}

static void pac_free_conn(struct pac_conn *c) {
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
    free(c);
}

static void pac_close_conn(struct pac_conn *c) {
    if (c == NULL) {
        return;
    }
    if (c->fd >= 0) {
        if (c->core != NULL && c->core->loop != NULL) {
            (void)dpi_loop_del(c->core->loop, c->fd);
        }
        /* Lingering drain: closing a socket with unread received data
         * sends RST, which can make the client discard the PAC response
         * just flushed (Safari fetches PAC on its own connection, often
         * half-closed/pipelined). Half-close our side, then discard
         * whatever is already queued so the close is a clean FIN. */
        (void)shutdown(c->fd, SHUT_WR);
        {
            int i;

            for (i = 0; i < 16; i++) {
                uint8_t tmp[2048];
                ssize_t n = recv(c->fd, tmp, sizeof(tmp), 0);
                if (n <= 0) {
                    break;
                }
            }
        }
        dpi_close(c->fd);
        c->fd = -1;
    }
    pac_free_conn(c);
}

static void pac_force_close(void *object) {
    pac_close_conn((struct pac_conn *)object);
}

static void pac_timer_cb(void *user) {
    struct pac_conn *c = (struct pac_conn *)user;

    c->timer = NULL;
    pac_close_conn(c);
}

static int pac_flush(struct pac_conn *c) {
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

static void pac_respond(struct pac_conn *c, int status, const char *reason,
                        const char *ctype, const char *body, size_t body_len,
                        int head_only) {
    char header[512];
    int n;
    int rc;

    n = snprintf(header, sizeof(header),
                 "HTTP/1.1 %d %s\r\n"
                 "Content-Type: %s\r\n"
                 "Content-Length: %zu\r\n"
                 "Connection: close\r\n"
                 "Cache-Control: no-cache\r\n\r\n",
                 status, reason, ctype, body_len);
    if (n < 0 || (size_t)n >= sizeof(header)) {
        pac_close_conn(c);
        return;
    }
    rc = dpi_buf_append(&c->out, header, (size_t)n);
    if (rc == 0 && !head_only && body_len != 0) {
        rc = dpi_buf_append(&c->out, body, body_len);
    }
    if (rc != 0) {
        pac_close_conn(c);
        return;
    }
    (void)dpi_loop_mod(c->core->loop, c->fd, DPI_EV_WRITE);
    {
        int fr = pac_flush(c);
        if (fr == 1) {
            pac_close_conn(c);
        } else if (fr < 0) {
            pac_close_conn(c);
        }
    }
}

static void pac_handle_request(struct pac_conn *c) {
    size_t le = find_crlf(c->in.p, c->in.len);
    size_t line_len;
    size_t sp1;
    size_t sp2;
    size_t tlen;
    char target[256];
    int is_get;
    int is_head;
    int want_pac = 0;

    if (le == SIZE_MAX || le == 0) {
        pac_respond(c, 400, "Bad Request", "text/plain", "Bad Request\n", 12, 0);
        return;
    }
    line_len = le;
    sp1 = 0;
    while (sp1 < line_len && c->in.p[sp1] != ' ') {
        sp1++;
    }
    if (sp1 == 0 || sp1 >= line_len) {
        pac_respond(c, 400, "Bad Request", "text/plain", "Bad Request\n", 12, 0);
        return;
    }
    is_get = sp1 == 3 && memcmp(c->in.p, "GET", 3) == 0;
    is_head = sp1 == 4 && memcmp(c->in.p, "HEAD", 4) == 0;
    sp2 = sp1 + 1;
    while (sp2 < line_len && c->in.p[sp2] != ' ') {
        sp2++;
    }
    if (sp2 >= line_len) {
        pac_respond(c, 400, "Bad Request", "text/plain", "Bad Request\n", 12, 0);
        return;
    }
    tlen = sp2 - (sp1 + 1);
    if (tlen == 0 || tlen >= sizeof(target)) {
        pac_respond(c, 404, "Not Found", "text/plain", "Not Found\n", 10, 0);
        return;
    }
    memcpy(target, c->in.p + sp1 + 1, tlen);
    target[tlen] = '\0';
    {
        char *q = strchr(target, '?');
        if (q != NULL) {
            *q = '\0';
        }
    }
    if (strcmp(target, "/") == 0 || strcmp(target, "/proxy.pac") == 0) {
        want_pac = 1;
    }

    if (!is_get && !is_head) {
        pac_respond(c, 405, "Method Not Allowed", "text/plain", "", 0, 0);
        return;
    }
    if (!want_pac) {
        pac_respond(c, 404, "Not Found", "text/plain", "Not Found\n", 10,
                    is_head);
        return;
    }

    {
        char body[PAC_MAX_BODY];
        size_t blen = pac_build_body(&c->core->cfg, body, sizeof(body));
        if (blen == 0) {
            pac_respond(c, 500, "Internal Server Error", "text/plain",
                        "Internal Server Error\n", 22, is_head);
            return;
        }
        pac_respond(c, 200, "OK", "application/x-ns-proxy-autoconfig", body,
                    blen, is_head);
    }
}

static void pac_on_io(dpi_loop_t *loop, int fd, uint32_t events, void *user) {
    struct pac_conn *c = (struct pac_conn *)user;

    (void)loop;

    if (events & DPI_EV_WRITE) {
        int fr = pac_flush(c);
        if (fr == 1) {
            pac_close_conn(c);
        } else if (fr < 0) {
            pac_close_conn(c);
        }
        return;
    }

    if ((events & DPI_EV_READ) == 0) {
        return;
    }

    for (;;) {
        uint8_t tmp[2048];
        size_t space;
        ssize_t n;

        if (c->in.len >= PAC_MAX_REQUEST) {
            pac_respond(c, 400, "Bad Request", "text/plain", "Bad Request\n",
                        12, 0);
            return;
        }
        space = PAC_MAX_REQUEST - c->in.len;
        if (space > sizeof(tmp)) {
            space = sizeof(tmp);
        }
        n = recv(fd, tmp, space, 0);
        if (n > 0) {
            if (dpi_buf_append(&c->in, tmp, (size_t)n) != 0) {
                pac_close_conn(c);
                return;
            }
            if (find_header_end(c->in.p, c->in.len) != SIZE_MAX) {
                break;
            }
            continue;
        }
        if (n == 0) {
            /* Peer half-closed: a complete request already buffered must
             * still be answered (the client can still receive). */
            if (find_header_end(c->in.p, c->in.len) != SIZE_MAX) {
                pac_handle_request(c);
            } else {
                pac_close_conn(c);
            }
            return;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            break;
        }
        pac_close_conn(c);
        return;
    }

    if (find_header_end(c->in.p, c->in.len) == SIZE_MAX) {
        return;
    }
    pac_handle_request(c);
}

static void pac_on_accept(struct dpicore *core, int fd, void *user) {
    struct pac_conn *c;
    uint32_t timeout;

    (void)user;

    c = (struct pac_conn *)calloc(1, sizeof(*c));
    if (c == NULL) {
        dpi_close(fd);
        return;
    }
    c->core = core;
    c->fd = fd;
    dpi_core_track_active(core, &c->registry, c, pac_force_close);
    dpi_buf_init(&c->in);
    dpi_buf_init(&c->out);

    if (dpi_loop_add(core->loop, fd, DPI_EV_READ, pac_on_io, c) != 0) {
        pac_close_conn(c);
        return;
    }
    timeout = core->cfg.io_timeout_ms != 0 ? core->cfg.io_timeout_ms
                                           : PAC_IO_TIMEOUT;
    c->timer = dpi_timer_add(core->loop, timeout, pac_timer_cb, c);
    if (c->timer == NULL) {
        pac_close_conn(c);
    }
}

int dpi_pac_start(struct dpicore *core) {
    dpi_listener_t *l = NULL;
    int rc;

    if (core == NULL) {
        return -EINVAL;
    }
    if (core->pac_listener != NULL) {
        return 0;
    }
    rc = dpi_listener_open(core, core->cfg.bind_addr, core->cfg.pac_port, 32,
                           pac_on_accept, NULL, &l);
    if (rc != 0) {
        return rc;
    }
    core->pac_listener = l;
    core->cfg.pac_port = dpi_listener_local_port(l);
    return 0;
}

void dpi_pac_stop(struct dpicore *core) {
    if (core == NULL || core->pac_listener == NULL) {
        return;
    }
    dpi_listener_close((dpi_listener_t *)core->pac_listener);
    core->pac_listener = NULL;
}
