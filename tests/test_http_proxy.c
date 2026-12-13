/* test_http_proxy.c - request parsing and rewriting. */
#include "test_util.h"

#include "internal.h"

#include <arpa/inet.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

static int parse_str(const char *s, dpi_http_request_t *req) {
    return dpi_http_parse_request((const uint8_t *)s, strlen(s), req);
}

static void test_connect(void) {
    dpi_http_request_t req;
    const char *s = "CONNECT example.com:443 HTTP/1.1\r\n"
                    "Host: example.com:443\r\n\r\n";

    T_CHECK_EQ(parse_str(s, &req), 1);
    T_CHECK(req.is_connect);
    T_CHECK(!req.absolute_uri);
    T_CHECK(strcmp(req.method, "CONNECT") == 0);
    T_CHECK(strcmp(req.host, "example.com") == 0);
    T_CHECK_EQ(req.port, 443);
    T_CHECK_EQ(req.header_len, strlen(s));

    s = "CONNECT example.com HTTP/1.1\r\n\r\n";
    T_CHECK_EQ(parse_str(s, &req), 1);
    T_CHECK(req.is_connect);
    T_CHECK_EQ(req.port, 443);

    s = "CONNECT [::1]:8443 HTTP/1.1\r\n\r\n";
    T_CHECK_EQ(parse_str(s, &req), 1);
    T_CHECK(strcmp(req.host, "::1") == 0);
    T_CHECK_EQ(req.port, 8443);

    T_CHECK(parse_str("CONNECT :443 HTTP/1.1\r\n\r\n", &req) < 0);
    T_CHECK(parse_str("CONNECT http://x/ HTTP/1.1\r\n\r\n", &req) < 0);
    /* Userinfo / path / query smuggled into a CONNECT authority. */
    T_CHECK(parse_str("CONNECT user@example.com:443 HTTP/1.1\r\n\r\n", &req) <
            0);
    T_CHECK(parse_str("CONNECT example.com:443/x HTTP/1.1\r\n\r\n", &req) < 0);
}

static void test_absolute(void) {
    dpi_http_request_t req;
    const char *s = "GET http://example.com:8080/a/b?x=1 HTTP/1.1\r\n"
                    "Host: example.com\r\n\r\n";

    T_CHECK_EQ(parse_str(s, &req), 1);
    T_CHECK(req.absolute_uri);
    T_CHECK(!req.is_connect);
    T_CHECK(strcmp(req.method, "GET") == 0);
    T_CHECK(strcmp(req.host, "example.com") == 0);
    T_CHECK_EQ(req.port, 8080);
    T_CHECK(strcmp(req.path, "/a/b?x=1") == 0);
    T_CHECK_EQ(req.header_len, strlen(s));

    s = "GET http://example.com/ HTTP/1.1\r\n\r\n";
    T_CHECK_EQ(parse_str(s, &req), 1);
    T_CHECK_EQ(req.port, 80);
    T_CHECK(strcmp(req.path, "/") == 0);

    s = "GET http://example.com?x=1 HTTP/1.1\r\n\r\n";
    T_CHECK_EQ(parse_str(s, &req), 1);
    T_CHECK(strcmp(req.path, "/?x=1") == 0);

    s = "GET http://example.com HTTP/1.1\r\n\r\n";
    T_CHECK_EQ(parse_str(s, &req), 1);
    T_CHECK(strcmp(req.path, "/") == 0);

    s = "GET http://[::1]:8080/p HTTP/1.1\r\n\r\n";
    T_CHECK_EQ(parse_str(s, &req), 1);
    T_CHECK(strcmp(req.host, "::1") == 0);
    T_CHECK_EQ(req.port, 8080);

    T_CHECK(parse_str("GET http:///p HTTP/1.1\r\n\r\n", &req) < 0);
    T_CHECK(parse_str("GET https://example.com/ HTTP/1.1\r\n\r\n", &req) < 0);
}

static void test_origin(void) {
    dpi_http_request_t req;
    const char *s = "GET /x?y=1 HTTP/1.1\r\nHost: example.com:81\r\n\r\n";

    T_CHECK_EQ(parse_str(s, &req), 1);
    T_CHECK(!req.absolute_uri);
    T_CHECK(!req.is_connect);
    T_CHECK(strcmp(req.host, "example.com") == 0);
    T_CHECK_EQ(req.port, 81);
    T_CHECK(strcmp(req.path, "/x?y=1") == 0);

    s = "POST /submit HTTP/1.0\r\nHost: example.com\r\nContent-Length: 0\r\n\r\n";
    T_CHECK_EQ(parse_str(s, &req), 1);
    T_CHECK(strcmp(req.method, "POST") == 0);
    T_CHECK_EQ(req.port, 80);

    T_CHECK(parse_str("GET /x HTTP/1.1\r\n\r\n", &req) < 0);
    T_CHECK(parse_str("GET /x HTTP/1.1\r\nHost: \r\n\r\n", &req) < 0);
}

static void test_malformed(void) {
    dpi_http_request_t req;
    char big[128];

    T_CHECK_EQ(parse_str("GET / HTTP/1.1\r\nHost: x\r\n", &req), 0);
    T_CHECK(parse_str("GET / HTTP/2.0\r\nHost: x\r\n\r\n", &req) < 0);
    T_CHECK(parse_str("GET / HTTP/1.1 extra\r\nHost: x\r\n\r\n", &req) < 0);
    T_CHECK(parse_str("GET /x\r\n\r\n", &req) < 0);
    T_CHECK(parse_str("GET /x HTTP/1.1\r\nBad: a\x01" "b\r\n\r\n", &req) < 0);
    /* Malformed field lines: no colon, whitespace before the colon. */
    T_CHECK(parse_str("GET /x HTTP/1.1\r\nBadLine\r\nHost: x\r\n\r\n", &req) <
            0);
    T_CHECK(parse_str("GET /x HTTP/1.1\r\nHost : x\r\n\r\n", &req) < 0);
    T_CHECK(parse_str("GET /x HTTP/1.1\r\nHo st: x\r\n\r\n", &req) < 0);
    T_CHECK_EQ(parse_str("GET /x HTTP/1.1\nHost: a\n\n", &req), 0);
    T_CHECK(parse_str("GET /x HTTP/1.1\r\nHost: a\rX\r\n\r\n", &req) < 0);

    memset(big, 'A', sizeof(big));
    big[20] = ' ';
    memcpy(big + 21, "/ HTTP/1.1\r\nHost: x\r\n\r\n", 23);
    big[21 + 23] = '\0';
    T_CHECK(parse_str(big, &req) < 0);
}

static void test_partial(void) {
    dpi_http_request_t req;
    const char *s = "GET http://example.com/ HTTP/1.1\r\nHost: x\r\n\r\n";

    T_CHECK_EQ(dpi_http_parse_request((const uint8_t *)s, 10, &req), 0);
    T_CHECK_EQ(dpi_http_parse_request((const uint8_t *)s, strlen(s) - 1, &req),
               0);
}

static size_t count_occurrences(const char *s, const char *needle) {
    size_t n = 0;
    size_t len = strlen(needle);
    const char *p = s;

    while ((p = strstr(p, needle)) != NULL) {
        n++;
        p += len;
    }
    return n;
}

static void test_rewrite(void) {
    const char *s = "GET http://example.com:8080/a/b?x=1 HTTP/1.1\r\n"
                    "Host: example.com:8080\r\n"
                    "Proxy-Connection: keep-alive\r\n"
                    "User-Agent: test\r\n\r\n";
    dpi_http_request_t req;
    uint8_t *out = NULL;
    size_t out_len = 0;
    char *text;

    T_CHECK_EQ(parse_str(s, &req), 1);
    T_CHECK_EQ(dpi_http_rewrite_request((const uint8_t *)s, strlen(s), &req,
                                        &out, &out_len),
               0);
    T_CHECK(out != NULL);
    text = (char *)out;
    T_CHECK_EQ(out_len, strlen(text));
    T_CHECK(strncmp(text, "GET /a/b?x=1 HTTP/1.1\r\n", 23) == 0);
    T_CHECK(strstr(text, "Proxy-Connection") == NULL);
    T_CHECK(strstr(text, "Host: example.com:8080\r\n") != NULL);
    T_CHECK(strstr(text, "User-Agent: test\r\n") != NULL);
    T_CHECK_EQ(count_occurrences(text, "Host:"), 1);
    T_CHECK(strcmp(text + out_len - 4, "\r\n\r\n") == 0);
    free(out);

    /* Missing Host header: the rewriter adds exactly one. */
    s = "GET http://example.com/ HTTP/1.1\r\nUser-Agent: t\r\n\r\n";
    T_CHECK_EQ(parse_str(s, &req), 1);
    T_CHECK_EQ(dpi_http_rewrite_request((const uint8_t *)s, strlen(s), &req,
                                        &out, &out_len),
               0);
    text = (char *)out;
    T_CHECK_EQ(count_occurrences(text, "Host:"), 1);
    T_CHECK(strstr(text, "Host: example.com\r\n") != NULL);
    free(out);

    /* Absolute-form authority overrides conflicting/duplicate Host fields. */
    s = "GET http://example.com:81/ HTTP/1.1\r\n"
        "Host: attacker.invalid\r\nHost: second.invalid\r\n\r\n";
    T_CHECK_EQ(parse_str(s, &req), 1);
    T_CHECK_EQ(dpi_http_rewrite_request((const uint8_t *)s, strlen(s), &req,
                                        &out, &out_len),
               0);
    text = (char *)out;
    T_CHECK_EQ(count_occurrences(text, "Host:"), 1);
    T_CHECK(strstr(text, "Host: example.com:81\r\n") != NULL);
    T_CHECK(strstr(text, "attacker.invalid") == NULL);
    T_CHECK(strstr(text, "second.invalid") == NULL);
    free(out);

    /* Case-insensitive Proxy-Connection drop. */
    s = "GET http://example.com/ HTTP/1.1\r\n"
        "pRoXy-CoNnEcTiOn: x\r\nHost: h\r\n\r\n";
    T_CHECK_EQ(parse_str(s, &req), 1);
    T_CHECK_EQ(dpi_http_rewrite_request((const uint8_t *)s, strlen(s), &req,
                                        &out, &out_len),
               0);
    text = (char *)out;
    T_CHECK(strstr(text, "pRoXy-CoNnEcTiOn") == NULL);
    free(out);

    /* Proxy-Authorization (and its folded continuation) is dropped;
     * end-to-end Authorization is preserved. */
    s = "GET http://example.com/ HTTP/1.1\r\n"
        "Proxy-Authorization: Basic secret\r\n\tfolded-secret\r\n"
        "Authorization: Bearer tok\r\nHost: h\r\n\r\n";
    T_CHECK_EQ(parse_str(s, &req), 1);
    T_CHECK_EQ(dpi_http_rewrite_request((const uint8_t *)s, strlen(s), &req,
                                        &out, &out_len),
               0);
    text = (char *)out;
    T_CHECK(strstr(text, "secret") == NULL);
    T_CHECK(strstr(text, "Authorization: Bearer tok\r\n") != NULL);
    free(out);
    out = NULL;

    /* Duplicate Content-Length fields: first wins, rest are dropped. */
    s = "POST http://example.com/ HTTP/1.1\r\n"
        "Content-Length: 5\r\nContent-Length: 999\r\nHost: h\r\n\r\n";
    T_CHECK_EQ(parse_str(s, &req), 1);
    T_CHECK_EQ(dpi_http_rewrite_request((const uint8_t *)s, strlen(s), &req,
                                        &out, &out_len),
               0);
    text = (char *)out;
    T_CHECK(strstr(text, "Content-Length: 5\r\n") != NULL);
    T_CHECK(strstr(text, "999") == NULL);
    T_CHECK_EQ(count_occurrences(text, "Content-Length:"), 1);
    free(out);
    out = NULL;

    /* "Host :" (space before colon) bypasses exact-name Host handling when
     * the rewriter is called directly; it must still be dropped in
     * absolute-form so only the canonical Host reaches the origin. */
    {
        static const char raw[] = "GET http://example.com/ HTTP/1.1\r\n"
                                  "Host : evil.example\r\n"
                                  "User-Agent: t\r\n\r\n";
        dpi_http_request_t mreq;

        memset(&mreq, 0, sizeof(mreq));
        memcpy(mreq.method, "GET", 4);
        memcpy(mreq.host, "example.com", 12);
        mreq.port = 80;
        mreq.path[0] = '/';
        mreq.path[1] = '\0';
        mreq.header_len = sizeof(raw) - 1;
        mreq.absolute_uri = true;
        T_CHECK_EQ(dpi_http_rewrite_request((const uint8_t *)raw,
                                            sizeof(raw) - 1, &mreq, &out,
                                            &out_len),
                   0);
        text = (char *)out;
        T_CHECK(strstr(text, "evil.example") == NULL);
        T_CHECK_EQ(count_occurrences(text, "Host:"), 1);
        T_CHECK(strstr(text, "Host: example.com\r\n") != NULL);
        free(out);
        out = NULL;
    }

    /* Invalid arguments. */
    T_CHECK(dpi_http_rewrite_request(NULL, 0, &req, &out, &out_len) < 0);
}

/* ---------- listener-level tests with a raw loopback upstream ---------- */

static int t_connect_port(uint16_t port) {
    int fd;
    struct sockaddr_in sin;
    struct timeval tv;

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_port = htons(port);
    sin.sin_addr.s_addr = htonl(0x7f000001u);
    if (connect(fd, (struct sockaddr *)&sin, sizeof(sin)) != 0) {
        close(fd);
        return -1;
    }
    memset(&tv, 0, sizeof(tv));
    tv.tv_sec = 8;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    return fd;
}

static int t_send_all(int fd, const void *buf, size_t len) {
    const uint8_t *p = (const uint8_t *)buf;

    while (len > 0) {
        ssize_t n = send(fd, p, len, 0);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            return -1;
        }
        p += (size_t)n;
        len -= (size_t)n;
    }
    return 0;
}

/* Read until needle appears in buf, EOF, or timeout. Returns byte count. */
static size_t t_read_until(int fd, char *buf, size_t cap, const char *needle) {
    size_t used = 0;
    uint64_t deadline = dpi_now_ms() + 8000;

    buf[0] = '\0';
    while (dpi_now_ms() < deadline && used + 1 < cap) {
        struct pollfd pfd;
        ssize_t n;

        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (poll(&pfd, 1, 200) <= 0) {
            continue;
        }
        n = recv(fd, buf + used, cap - used - 1, 0);
        if (n == 0) {
            break;
        }
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        used += (size_t)n;
        buf[used] = '\0';
        if (needle != NULL && strstr(buf, needle) != NULL) {
            break;
        }
    }
    return used;
}

static size_t t_find_headers_end(const char *buf, size_t len) {
    size_t i;

    for (i = 0; i + 3 < len; i++) {
        if (buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' &&
            buf[i + 3] == '\n') {
            return i + 4;
        }
    }
    return 0;
}

#define T_UP_BUF 70000
struct t_upstream {
    int lfd;
    uint16_t port;
    int mode; /* 0 = read-then-reply, 1 = two requests, 2 = banner+FIN */
    char buf[T_UP_BUF];
    size_t len;
};

static void *t_upstream_main(void *arg) {
    struct t_upstream *up = (struct t_upstream *)arg;
    struct pollfd pfd;
    int fd;
    struct timeval tv;

    pfd.fd = up->lfd;
    pfd.events = POLLIN;
    pfd.revents = 0;
    if (poll(&pfd, 1, 8000) <= 0) {
        return NULL;
    }
    fd = accept(up->lfd, NULL, NULL);
    if (fd < 0) {
        return NULL;
    }
    memset(&tv, 0, sizeof(tv));
    tv.tv_sec = 3;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    if (up->mode == 2 || up->mode == 4) {
        static const char banner[] = "BANNER hello\r\n";
        (void)t_send_all(fd, banner, sizeof(banner) - 1);
        if (up->mode == 4) {
            close(fd);
            return NULL;
        }
        (void)shutdown(fd, SHUT_WR);
        for (;;) {
            ssize_t n = recv(fd, up->buf + up->len, 1024, 0);
            if (n <= 0) {
                break;
            }
            up->len += (size_t)n;
        }
        close(fd);
        return NULL;
    }

    if (up->mode == 3) {
        /* Read one Content-Length framed request, then reply. */
        size_t need = 0;

        for (;;) {
            size_t he = t_find_headers_end(up->buf, up->len);
            ssize_t n;

            if (he > 0) {
                const char *cl = strstr(up->buf, "Content-Length: ");
                if (cl != NULL) {
                    need = he + (size_t)atoi(cl + 16);
                }
                if (need > 0 && up->len >= need) {
                    break;
                }
            }
            if (up->len >= sizeof(up->buf) - 1) {
                break;
            }
            n = recv(fd, up->buf + up->len, sizeof(up->buf) - 1 - up->len, 0);
            if (n <= 0) {
                break;
            }
            up->len += (size_t)n;
            up->buf[up->len] = '\0';
        }
        {
            static const char resp[] =
                "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nOK";
            up->buf[up->len] = '\0';
            (void)t_send_all(fd, resp, sizeof(resp) - 1);
        }
        close(fd);
        return NULL;
    }

    {
        int sent_first = 0;

    for (;;) {
        ssize_t n;
        size_t he = t_find_headers_end(up->buf, up->len);

        if (up->mode == 0 && he > 0 && up->len >= he + 40000u) {
            break;
        }
        if (up->mode == 1 && he > 0) {
            size_t he2 = t_find_headers_end(up->buf + he, up->len - he);
            if (he2 > 0) {
                break;
            }
        }
        if (up->len >= sizeof(up->buf) - 1) {
            break;
        }
        n = recv(fd, up->buf + up->len, sizeof(up->buf) - 1 - up->len, 0);
        if (n <= 0) {
            break;
        }
        up->len += (size_t)n;
        up->buf[up->len] = '\0';
        if (up->mode == 1 && t_find_headers_end(up->buf, up->len) > 0) {
            static const char resp[] =
                "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nOK";
            size_t he1 = t_find_headers_end(up->buf, up->len);
            size_t he2 = t_find_headers_end(up->buf + he1, up->len - he1);

            if (he2 == 0 && !sent_first) {
                sent_first = 1;
                (void)t_send_all(fd, resp, sizeof(resp) - 1);
            }
        }
    }
    }
    {
        static const char resp[] = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nOK";
        up->buf[up->len] = '\0';
        (void)t_send_all(fd, resp, sizeof(resp) - 1);
    }
    close(fd);
    return NULL;
}

static int t_start_upstream(struct t_upstream *up, int mode,
                            pthread_t *thread) {
    struct sockaddr_in sin;
    socklen_t slen = sizeof(sin);

    memset(up, 0, sizeof(*up));
    up->mode = mode;
    up->lfd = socket(AF_INET, SOCK_STREAM, 0);
    if (up->lfd < 0) {
        return -1;
    }
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = htonl(0x7f000001u);
    sin.sin_port = 0;
    if (bind(up->lfd, (struct sockaddr *)&sin, sizeof(sin)) != 0 ||
        listen(up->lfd, 4) != 0 ||
        getsockname(up->lfd, (struct sockaddr *)&sin, &slen) != 0) {
        close(up->lfd);
        return -1;
    }
    up->port = ntohs(sin.sin_port);
    if (pthread_create(thread, NULL, t_upstream_main, up) != 0) {
        close(up->lfd);
        return -1;
    }
    return 0;
}

static void test_http_listener(void) {
    dpi_config_t cfg;
    dpicore_t *core;
    uint16_t http_port;

    dpi_config_default(&cfg);
    cfg.enable_http = true;
    cfg.enable_socks = false;
    cfg.enable_pac = false;
    cfg.http_port = 0;
    cfg.socks_port = 0;
    cfg.pac_port = 0;

    core = dpicore_create(&cfg, NULL, NULL);
    T_CHECK(core != NULL);
    if (core == NULL) {
        return;
    }
    T_CHECK_EQ(dpicore_start(core), 0);
    http_port = dpicore_http_port(core);
    T_CHECK(http_port != 0);

    /* Large in-flight body in one flight must not trip the header cap. */
    {
        struct t_upstream up;
        pthread_t th;
        int fd;
        char head[256];
        int hn;
        uint8_t *body;
        size_t i;
        char resp[4096];

        int up_rc = t_start_upstream(&up, 0, &th);
        T_CHECK_EQ(up_rc, 0);
        fd = t_connect_port(http_port);
        T_CHECK(fd >= 0);
        hn = snprintf(head, sizeof(head),
                      "POST http://127.0.0.1:%u/up HTTP/1.1\r\n"
                      "Host: 127.0.0.1\r\nContent-Length: 40000\r\n\r\n",
                      (unsigned)up.port);
        T_CHECK(hn > 0);
        body = (uint8_t *)malloc((size_t)hn + 40000u);
        T_CHECK(body != NULL);
        if (fd >= 0 && body != NULL && hn > 0) {
            memcpy(body, head, (size_t)hn);
            for (i = 0; i < 40000u; i++) {
                body[(size_t)hn + i] = 'B';
            }
            T_CHECK_EQ(t_send_all(fd, body, (size_t)hn + 40000u), 0);
            T_CHECK(t_read_until(fd, resp, sizeof(resp), "OK") > 0);
            T_CHECK(strstr(resp, "200 OK") != NULL);
            T_CHECK(strstr(resp, "400") == NULL);
        }
        free(body);
        if (fd >= 0) {
            close(fd);
        }
        if (up_rc == 0) {
            pthread_join(th, NULL);
            close(up.lfd);
        }
        T_CHECK(up.len >= 40000u);
        T_CHECK(strstr(up.buf, "POST /up HTTP/1.1\r\n") != NULL);
    }

    /* Second absolute-URI request on the same tunnel is rewritten to
     * origin-form with a well-formed request line. */
    {
        struct t_upstream up;
        pthread_t th;
        int fd;
        char req[512];
        int rn;
        char resp[8192];
        size_t used;

        int up_rc = t_start_upstream(&up, 1, &th);
        T_CHECK_EQ(up_rc, 0);
        fd = t_connect_port(http_port);
        T_CHECK(fd >= 0);
        rn = snprintf(req, sizeof(req),
                      "GET http://127.0.0.1:%u/first HTTP/1.1\r\n"
                      "Host: 127.0.0.1\r\n\r\n",
                      (unsigned)up.port);
        T_CHECK(rn > 0);
        if (fd >= 0 && rn > 0) {
            T_CHECK_EQ(t_send_all(fd, req, (size_t)rn), 0);
            used = t_read_until(fd, resp, sizeof(resp), "OK");
            T_CHECK(used > 0);
            rn = snprintf(req, sizeof(req),
                          "GET http://127.0.0.1:%u/second HTTP/1.1\r\n"
                          "Host: 127.0.0.1\r\n\r\n",
                          (unsigned)up.port);
            T_CHECK(rn > 0);
            T_CHECK_EQ(t_send_all(fd, req, (size_t)rn), 0);
            /* Second response: read until we have two OK bodies. */
            {
                size_t total = used;
                uint64_t deadline = dpi_now_ms() + 8000;

                while (dpi_now_ms() < deadline && total + 1 < sizeof(resp)) {
                    struct pollfd pfd;
                    ssize_t n;

                    pfd.fd = fd;
                    pfd.events = POLLIN;
                    pfd.revents = 0;
                    if (poll(&pfd, 1, 200) <= 0) {
                        continue;
                    }
                    n = recv(fd, resp + total, sizeof(resp) - total - 1, 0);
                    if (n <= 0) {
                        break;
                    }
                    total += (size_t)n;
                    resp[total] = '\0';
                    if (count_occurrences(resp, "\r\n\r\nOK") >= 2) {
                        break;
                    }
                }
                used = total;
            }
            T_CHECK_EQ(count_occurrences(resp, "\r\n\r\nOK"), 2);
        }
        if (fd >= 0) {
            close(fd);
        }
        if (up_rc == 0) {
            pthread_join(th, NULL);
            close(up.lfd);
        }
        T_CHECK(strstr(up.buf, "GET /first HTTP/1.1\r\n") != NULL);
        T_CHECK(strstr(up.buf, "GET /second HTTP/1.1\r\n") != NULL);
        T_CHECK(strstr(up.buf, "http://127.0.0.1") == NULL);
    }

    /* Server speaks first (banner + FIN) before any client payload. */
    {
        struct t_upstream up;
        pthread_t th;
        int fd;
        char req[512];
        int rn;
        char resp[8192];
        size_t used;

        int up_rc = t_start_upstream(&up, 2, &th);
        T_CHECK_EQ(up_rc, 0);
        fd = t_connect_port(http_port);
        T_CHECK(fd >= 0);
        rn = snprintf(req, sizeof(req),
                      "CONNECT 127.0.0.1:%u HTTP/1.1\r\n"
                      "Host: 127.0.0.1:%u\r\n\r\n",
                      (unsigned)up.port, (unsigned)up.port);
        T_CHECK(rn > 0);
        if (fd >= 0 && rn > 0) {
            T_CHECK_EQ(t_send_all(fd, req, (size_t)rn), 0);
            used = t_read_until(fd, resp, sizeof(resp), "BANNER");
            T_CHECK(strstr(resp, "200 Connection Established") != NULL);
            T_CHECK_MSG(strstr(resp, "BANNER hello") != NULL,
                        "banner lost (used=%zu)", used);
        }
        if (fd >= 0) {
            close(fd);
        }
        if (up_rc == 0) {
            pthread_join(th, NULL);
            close(up.lfd);
        }
    }

    /* Banner + full close, with client payload already in flight: the
     * buffered banner must still reach the client. */
    {
        struct t_upstream up;
        pthread_t th;
        int fd;
        char req[512];
        int rn;
        char resp[8192];

        int up_rc = t_start_upstream(&up, 4, &th);
        T_CHECK_EQ(up_rc, 0);
        fd = t_connect_port(http_port);
        T_CHECK(fd >= 0);
        rn = snprintf(req, sizeof(req),
                      "CONNECT 127.0.0.1:%u HTTP/1.1\r\n"
                      "Host: 127.0.0.1:%u\r\n\r\nHELLO",
                      (unsigned)up.port, (unsigned)up.port);
        T_CHECK(rn > 0);
        if (fd >= 0 && rn > 0) {
            T_CHECK_EQ(t_send_all(fd, req, (size_t)rn), 0);
            (void)t_read_until(fd, resp, sizeof(resp), "BANNER");
            T_CHECK(strstr(resp, "BANNER hello") != NULL);
        }
        if (fd >= 0) {
            close(fd);
        }
        if (up_rc == 0) {
            pthread_join(th, NULL);
            close(up.lfd);
        }
    }

    /* Body gate: a fake request line inside a POST body in the initial
     * flight must be forwarded byte-identical, never rewritten. */
    {
        struct t_upstream up;
        pthread_t th;
        int fd;
        char head[256];
        char bodytxt[512];
        int hn;
        int bn;
        char resp[4096];

        int up_rc = t_start_upstream(&up, 3, &th);
        T_CHECK_EQ(up_rc, 0);
        fd = t_connect_port(http_port);
        T_CHECK(fd >= 0);
        bn = snprintf(bodytxt, sizeof(bodytxt),
                      "PAYLOAD\r\n\r\nGET http://127.0.0.1:%u/evil HTTP/1.1\r\n"
                      "Host: z\r\n\r\nEND",
                      (unsigned)up.port);
        hn = snprintf(head, sizeof(head),
                      "POST http://127.0.0.1:%u/up HTTP/1.1\r\n"
                      "Host: 127.0.0.1\r\nContent-Length: %d\r\n\r\n",
                      (unsigned)up.port, bn);
        T_CHECK(hn > 0 && bn > 0);
        if (fd >= 0 && hn > 0 && bn > 0) {
            T_CHECK_EQ(t_send_all(fd, head, (size_t)hn), 0);
            T_CHECK_EQ(t_send_all(fd, bodytxt, (size_t)bn), 0);
            T_CHECK(t_read_until(fd, resp, sizeof(resp), "\r\n\r\nOK") > 0);
        }
        if (fd >= 0) {
            close(fd);
        }
        if (up_rc == 0) {
            pthread_join(th, NULL);
            close(up.lfd);
        }
        T_CHECK(strstr(up.buf, "GET http://127.0.0.1") != NULL);
        T_CHECK(strstr(up.buf, "GET /evil") == NULL);
        T_CHECK(strstr(up.buf, "PAYLOAD\r\n\r\nGET http://") != NULL);
    }

    /* Authority mismatch: a second request for a different origin on the
     * same tunnel must not be rewritten into this origin's connection. */
    {
        struct t_upstream up;
        pthread_t th;
        int fd;
        char req[512];
        int rn;
        char resp[8192];
        size_t used;
        char expect[128];

        int up_rc = t_start_upstream(&up, 1, &th);
        T_CHECK_EQ(up_rc, 0);
        fd = t_connect_port(http_port);
        T_CHECK(fd >= 0);
        rn = snprintf(req, sizeof(req),
                      "GET http://127.0.0.1:%u/first HTTP/1.1\r\n"
                      "Host: 127.0.0.1\r\n\r\n",
                      (unsigned)up.port);
        T_CHECK(rn > 0);
        if (fd >= 0 && rn > 0) {
            T_CHECK_EQ(t_send_all(fd, req, (size_t)rn), 0);
            used = t_read_until(fd, resp, sizeof(resp), "\r\n\r\nOK");
            T_CHECK(used > 0);
            rn = snprintf(req, sizeof(req),
                          "GET http://127.0.0.1:%u/second HTTP/1.1\r\n"
                          "Host: 127.0.0.1\r\n\r\n",
                          (unsigned)(up.port + 1));
            T_CHECK(rn > 0);
            T_CHECK_EQ(t_send_all(fd, req, (size_t)rn), 0);
            {
                size_t total = used;
                uint64_t deadline = dpi_now_ms() + 8000;

                while (dpi_now_ms() < deadline && total + 1 < sizeof(resp)) {
                    struct pollfd pfd;
                    ssize_t n;

                    pfd.fd = fd;
                    pfd.events = POLLIN;
                    pfd.revents = 0;
                    if (poll(&pfd, 1, 200) <= 0) {
                        continue;
                    }
                    n = recv(fd, resp + total, sizeof(resp) - total - 1, 0);
                    if (n <= 0) {
                        break;
                    }
                    total += (size_t)n;
                    resp[total] = '\0';
                    if (count_occurrences(resp, "\r\n\r\nOK") >= 2) {
                        break;
                    }
                }
            }
        }
        if (fd >= 0) {
            close(fd);
        }
        if (up_rc == 0) {
            pthread_join(th, NULL);
            close(up.lfd);
        }
        snprintf(expect, sizeof(expect), "GET http://127.0.0.1:%u/second",
                 (unsigned)(up.port + 1));
        T_CHECK(strstr(up.buf, expect) != NULL);
        T_CHECK(strstr(up.buf, "GET /second") == NULL);
    }

    dpicore_stop(core);
    dpicore_destroy(core);
}

int test_http_proxy_suite(void) {
    T_SUITE_BEGIN("http_proxy");
    test_connect();
    test_absolute();
    test_origin();
    test_malformed();
    test_partial();
    test_rewrite();
    test_http_listener();
    return g_failures;
}
