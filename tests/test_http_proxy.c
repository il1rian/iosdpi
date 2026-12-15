/* test_http_proxy.c - request parsing and rewriting. */
#include "test_util.h"

#include "internal.h"
#include "test_tls_build.h"

#include <arpa/inet.h>
#include <time.h>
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

    if (up->mode == 5) {
        /* Read one flight (short idle timeout), then reply OK. */
        memset(&tv, 0, sizeof(tv));
        tv.tv_sec = 1;
        (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        for (;;) {
            ssize_t n =
                recv(fd, up->buf + up->len, sizeof(up->buf) - 1 - up->len, 0);
            if (n <= 0) {
                break;
            }
            up->len += (size_t)n;
            up->buf[up->len] = '\0';
        }
        {
            static const char resp[] =
                "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nOK";
            (void)t_send_all(fd, resp, sizeof(resp) - 1);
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

/* ---------- Safari-shaped patterns (regression) ---------- */

static size_t strip_tls_records(const uint8_t *in, size_t len, uint8_t *out,
                                size_t cap, unsigned *nrec) {
    size_t off = 0;
    size_t used = 0;

    *nrec = 0;
    while (off + 5 <= len) {
        size_t blen = ((size_t)in[off + 3] << 8) | in[off + 4];
        if (in[off] != 0x16 || blen > len - off - 5 ||
            used + blen > cap) {
            break;
        }
        memcpy(out + used, in + off + 5, blen);
        used += blen;
        off += 5 + blen;
        (*nrec)++;
    }
    return used;
}

/* field: 0 = tls_rec_split_applied, 1 = tls_sni_parsed, 2 = connections_failed */
static int t_wait_stat_ge(dpicore_t *core, int field, uint64_t target,
                          uint32_t timeout_ms) {
    uint64_t deadline = dpi_now_ms() + timeout_ms;

    while (dpi_now_ms() < deadline) {
        dpi_stats_t st;
        uint64_t v = 0;
        struct timespec ts = {0, 10 * 1000 * 1000};

        if (dpicore_get_stats(core, &st) == 0) {
            v = field == 0 ? st.tls_rec_split_applied
                : field == 1 ? st.tls_sni_parsed
                             : st.connections_failed;
        }
        if (v >= target) {
            return 1;
        }
        nanosleep(&ts, NULL);
    }
    return 0;
}

struct gated_doh_http {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int open;
    int entered;
};

static int doh_gated_http(const char *hostname, char *ip_out, size_t ip_len,
                          void *user) {
    struct gated_doh_http *g = (struct gated_doh_http *)user;

    if (strncmp(hostname, "gate", 4) == 0) {
        pthread_mutex_lock(&g->mu);
        g->entered++;
        pthread_cond_broadcast(&g->cv);
        while (!g->open) {
            pthread_cond_wait(&g->cv, &g->mu);
        }
        pthread_mutex_unlock(&g->mu);
    }
    if (ip_len < 10) {
        return -1;
    }
    memcpy(ip_out, "127.0.0.1", 10);
    return 0;
}

struct t_echo {
    int lfd;
    uint16_t port;
    int stop;
};

static void *t_echo_main(void *arg) {
    struct t_echo *e = (struct t_echo *)arg;

    while (!__atomic_load_n(&e->stop, __ATOMIC_ACQUIRE)) {
        struct pollfd pfd;
        int fd;
        struct timeval tv;
        char buf[256];
        ssize_t n;

        pfd.fd = e->lfd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (poll(&pfd, 1, 50) <= 0) {
            continue;
        }
        fd = accept(e->lfd, NULL, NULL);
        if (fd < 0) {
            continue;
        }
        memset(&tv, 0, sizeof(tv));
        tv.tv_sec = 3;
        (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        n = recv(fd, buf, sizeof(buf), 0);
        if (n > 0) {
            char reply[300];
            int rn = snprintf(reply, sizeof(reply), "OK:%.*s", (int)n, buf);
            if (rn > 0) {
                (void)t_send_all(fd, reply, (size_t)rn);
            }
        }
        close(fd);
    }
    return NULL;
}

/* Mock UDP DNS returning [127.0.0.2, 127.0.0.1] for any A query: the first
 * candidate has no listener (fast refusal), the second is the echo server. */
struct mock_dns_fb {
    int fd;
    uint16_t port;
    int stop;
};

static void *mock_dns_fb_main(void *arg) {
    struct mock_dns_fb *m = (struct mock_dns_fb *)arg;

    while (!__atomic_load_n(&m->stop, __ATOMIC_ACQUIRE)) {
        struct pollfd pfd;
        uint8_t req[512];
        uint8_t resp[512];
        struct sockaddr_storage peer;
        socklen_t peerlen = sizeof(peer);
        ssize_t n;
        size_t off;
        size_t qend;
        int k;

        pfd.fd = m->fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (poll(&pfd, 1, 50) <= 0) {
            continue;
        }
        n = recvfrom(m->fd, req, sizeof(req), 0, (struct sockaddr *)&peer,
                     &peerlen);
        if (n < 17) {
            continue;
        }
        off = 12;
        while (off < (size_t)n && req[off] != 0) {
            off += 1u + req[off];
        }
        qend = off + 5; /* terminating zero + qtype/qclass */
        if (qend > (size_t)n || qend + 32 > sizeof(resp)) {
            continue;
        }
        memcpy(resp, req, qend);
        resp[2] = 0x81;
        resp[3] = 0x80;
        resp[6] = 0;
        resp[7] = 2; /* ANCOUNT */
        off = qend;
        for (k = 0; k < 2; k++) {
            static const uint8_t ips[2][4] = {{127, 0, 0, 2}, {127, 0, 0, 1}};
            resp[off++] = 0xC0;
            resp[off++] = 0x0C;
            resp[off++] = 0;
            resp[off++] = 1;
            resp[off++] = 0;
            resp[off++] = 1;
            resp[off++] = 0;
            resp[off++] = 0;
            resp[off++] = 0;
            resp[off++] = 120;
            resp[off++] = 0;
            resp[off++] = 4;
            memcpy(resp + off, ips[k], 4);
            off += 4;
        }
        (void)sendto(m->fd, resp, off, 0, (const struct sockaddr *)&peer,
                     peerlen);
    }
    return NULL;
}

struct gated_client {
    uint16_t proxy_port;
    uint16_t up_port;
    char host[64];
    char token[16];
    int ok;
};

static void *gated_client_main(void *arg) {
    struct gated_client *gc = (struct gated_client *)arg;
    char req[256];
    char resp[4096];
    int rn;
    int fd = t_connect_port(gc->proxy_port);

    if (fd < 0) {
        return NULL;
    }
    rn = snprintf(req, sizeof(req),
                  "CONNECT %s:%u HTTP/1.1\r\nHost: %s:%u\r\n\r\n", gc->host,
                  (unsigned)gc->up_port, gc->host, (unsigned)gc->up_port);
    if (rn <= 0 || t_send_all(fd, req, (size_t)rn) != 0) {
        close(fd);
        return NULL;
    }
    (void)t_read_until(fd, resp, sizeof(resp), "\r\n\r\n");
    if (strstr(resp, "200") == NULL) {
        close(fd);
        return NULL;
    }
    if (t_send_all(fd, gc->token, strlen(gc->token)) != 0) {
        close(fd);
        return NULL;
    }
    (void)t_read_until(fd, resp, sizeof(resp), gc->token);
    gc->ok = strstr(resp, gc->token) != NULL;
    close(fd);
    return NULL;
}

static void test_safari_patterns(void) {
    dpi_config_t cfg;
    dpicore_t *core;
    uint16_t http_port;
    uint8_t ch[8192];
    size_t ch_len = 0;

    dpi_config_default(&cfg);
    cfg.enable_http = true;
    cfg.enable_socks = false;
    cfg.enable_pac = false;
    cfg.http_port = 0;
    cfg.socks_port = 0;
    cfg.pac_port = 0;
    dpi_config_apply_preset(&cfg, DPI_PRESET_TLS_TCP_SPLIT);

    core = dpicore_create(&cfg, NULL, NULL);
    T_CHECK(core != NULL);
    if (core == NULL) {
        return;
    }
    T_CHECK_EQ(dpicore_start(core), 0);
    http_port = dpicore_http_port(core);
    T_CHECK(http_port != 0);

    T_CHECK_EQ(build_clienthello(ch, sizeof(ch), &ch_len, "safari.example",
                                 1, 1216, 0, 1, 0, 16),
               0);
    T_CHECK(ch_len > 1300);

    /* Cases: 0 = CONNECT+ClientHello pipelined in one send,
     *        1 = ClientHello fragmented across writes straddling the
     *            initial-wait deadline,
     *        2 = handshake fragmented across two TLS records. */
    {
        int tc;

        for (tc = 0; tc < 4; tc++) {
            struct t_upstream up;
            pthread_t th;
            int fd;
            char resp[4096];
            uint8_t stripped[8192];
            uint8_t expect[8192];
            size_t expect_len = 0;
            unsigned nrec = 0;
            size_t body_len;
            dpi_stats_t before;
            int up_rc;

            T_CHECK_EQ(dpicore_get_stats(core, &before), 0);

            up_rc = t_start_upstream(&up, 5, &th);
            T_CHECK_EQ(up_rc, 0);
            fd = t_connect_port(http_port);
            T_CHECK(fd >= 0);
            if (fd >= 0 && up_rc == 0 && ch_len > 0) {
                char head[256];
                int hn = snprintf(head, sizeof(head),
                                  "CONNECT 127.0.0.1:%u HTTP/1.1\r\n"
                                  "Host: 127.0.0.1:%u\r\n\r\n",
                                  (unsigned)up.port, (unsigned)up.port);
                T_CHECK(hn > 0);
                if (tc == 0) {
                    uint8_t *flight = (uint8_t *)malloc((size_t)hn + ch_len);
                    T_CHECK(flight != NULL);
                    if (flight != NULL) {
                        memcpy(flight, head, (size_t)hn);
                        memcpy(flight + hn, ch, ch_len);
                        T_CHECK_EQ(t_send_all(fd, flight,
                                              (size_t)hn + ch_len),
                                   0);
                        free(flight);
                    }
                } else {
                    T_CHECK_EQ(t_send_all(fd, head, (size_t)hn), 0);
                    T_CHECK(t_read_until(fd, resp, sizeof(resp),
                                         "\r\n\r\n") > 0);
                    T_CHECK(strstr(resp, "200") != NULL);
                    if (tc == 1) {
                        struct timespec ts = {0, 300 * 1000 * 1000};
                        T_CHECK_EQ(t_send_all(fd, ch, ch_len / 2), 0);
                        nanosleep(&ts, NULL);
                        T_CHECK_EQ(t_send_all(fd, ch + ch_len / 2,
                                              ch_len - ch_len / 2),
                                   0);
                    } else {
                        uint8_t recs[8192];
                        size_t blen = ch_len - 5;
                        size_t split = 100;
                        size_t pos = 0;

                        recs[pos++] = 0x16;
                        recs[pos++] = 0x03;
                        recs[pos++] = 0x01;
                        recs[pos++] = (uint8_t)(split >> 8);
                        recs[pos++] = (uint8_t)(split & 0xffu);
                        memcpy(recs + pos, ch + 5, split);
                        pos += split;
                        {
                            size_t rec2 = blen - split;
                            const char *extra = NULL;
                            size_t extra_len = 0;

                            if (tc == 3) {
                                /* Co-recorded bytes after the handshake
                                 * message: defrag must refuse and the
                                 * stream must stay byte-identical. */
                                extra = "EXTRA";
                                extra_len = 5;
                            }
                            recs[pos++] = 0x16;
                            recs[pos++] = 0x03;
                            recs[pos++] = 0x01;
                            recs[pos++] =
                                (uint8_t)((rec2 + extra_len) >> 8);
                            recs[pos++] =
                                (uint8_t)((rec2 + extra_len) & 0xffu);
                            memcpy(recs + pos, ch + 5 + split, rec2);
                            pos += rec2;
                            if (extra_len > 0) {
                                memcpy(recs + pos, extra, extra_len);
                                pos += extra_len;
                            }
                        }
                        memcpy(expect, recs, pos);
                        expect_len = pos;
                        T_CHECK_EQ(t_send_all(fd, recs, pos), 0);
                    }
                }
                T_CHECK(t_read_until(fd, resp, sizeof(resp), "OK") > 0);
            }
            if (fd >= 0) {
                close(fd);
            }
            if (up_rc == 0) {
                pthread_join(th, NULL);
                close(up.lfd);
            }
            if (tc == 3) {
                T_CHECK_EQ(up.len, expect_len);
                if (up.len == expect_len) {
                    T_CHECK_MEM_EQ(up.buf, expect, expect_len);
                }
            } else {
                body_len = strip_tls_records((const uint8_t *)up.buf, up.len,
                                             stripped, sizeof(stripped),
                                             &nrec);
                T_CHECK(nrec >= 2);
                T_CHECK_EQ(body_len, ch_len - 5);
                if (body_len == ch_len - 5) {
                    T_CHECK_MEM_EQ(stripped, ch + 5, body_len);
                }
                T_CHECK(t_wait_stat_ge(core, 0,
                                       before.tls_rec_split_applied + 1,
                                       5000));
                T_CHECK(t_wait_stat_ge(core, 1, before.tls_sni_parsed + 1,
                                       5000));
            }
        }
    }

    /* Connect deadline: a silently filtered upstream must fail the tunnel
     * at the connect deadline, not hang on kernel SYN retries. */
    {
        dpi_stats_t before;
        int fd;
        char req[256];
        char resp[4096];
        int rn;
        uint64_t start;
        int closed = 0;

        T_CHECK_EQ(dpicore_get_stats(core, &before), 0);
        fd = t_connect_port(http_port);
        T_CHECK(fd >= 0);
        if (fd >= 0) {
            rn = snprintf(req, sizeof(req),
                          "CONNECT 192.0.2.1:65001 HTTP/1.1\r\n"
                          "Host: 192.0.2.1:65001\r\n\r\n");
            T_CHECK(rn > 0);
            T_CHECK_EQ(t_send_all(fd, req, (size_t)rn), 0);
            (void)t_read_until(fd, resp, sizeof(resp), "\r\n\r\n");
            start = dpi_now_ms();
            while (dpi_now_ms() - start < 15000 && !closed) {
                struct pollfd pfd;
                int pr;

                pfd.fd = fd;
                pfd.events = POLLIN;
                pfd.revents = 0;
                pr = poll(&pfd, 1, 200);
                if (pr > 0 && (pfd.revents & (POLLHUP | POLLERR)) != 0) {
                    closed = 1;
                    break;
                }
                if (pr > 0 && (pfd.revents & POLLIN) != 0) {
                    char b;
                    ssize_t n = recv(fd, &b, 1, 0);
                    if (n == 0) {
                        closed = 1;
                    } else if (n < 0 && errno != EAGAIN &&
                               errno != EWOULDBLOCK && errno != EINTR) {
                        closed = 1;
                    }
                }
            }
            T_CHECK(closed);
            T_CHECK(dpi_now_ms() - start < 15000);
            T_CHECK(t_wait_stat_ge(core, 2, before.connections_failed + 1,
                                   5000));
            close(fd);
        }
    }

    dpicore_stop(core);
    dpicore_destroy(core);

    /* Gated DNS isolation: two lookups blocked in DoH must not starve a
     * third fast lookup behind only-2 workers. */
    {
        struct gated_doh_http g;
        struct t_echo echo;
        pthread_t eth;
        pthread_t t1;
        pthread_t t2;
        struct gated_client gc1;
        struct gated_client gc2;
        dpi_config_t cfg2;
        dpicore_t *core2;
        uint16_t proxy2;
        uint64_t deadline;
        int entered = 0;
        int fast_done = 0;

        memset(&g, 0, sizeof(g));
        pthread_mutex_init(&g.mu, NULL);
        pthread_cond_init(&g.cv, NULL);

        memset(&echo, 0, sizeof(echo));
        echo.lfd = socket(AF_INET, SOCK_STREAM, 0);
        T_CHECK(echo.lfd >= 0);
        if (echo.lfd >= 0) {
            struct sockaddr_in sin;
            socklen_t slen = sizeof(sin);
            int one = 1;

            memset(&sin, 0, sizeof(sin));
            sin.sin_family = AF_INET;
            sin.sin_addr.s_addr = htonl(0x7f000001u);
            (void)setsockopt(echo.lfd, SOL_SOCKET, SO_REUSEADDR, &one,
                              sizeof(one));
            T_CHECK_EQ(bind(echo.lfd, (struct sockaddr *)&sin, sizeof(sin)),
                       0);
            T_CHECK_EQ(listen(echo.lfd, 16), 0);
            T_CHECK_EQ(getsockname(echo.lfd, (struct sockaddr *)&sin,
                                   &slen),
                       0);
            echo.port = ntohs(sin.sin_port);
            T_CHECK_EQ(pthread_create(&eth, NULL, t_echo_main, &echo), 0);
        }

        dpi_config_default(&cfg2);
        cfg2.enable_http = true;
        cfg2.enable_socks = false;
        cfg2.enable_pac = false;
        cfg2.http_port = 0;
        cfg2.socks_port = 0;
        cfg2.pac_port = 0;
        cfg2.flags = 0;
        dpi_config_set_dns_server(&cfg2, "https://1.1.1.1/dns-query");
        core2 = dpicore_create(&cfg2, NULL, NULL);
        T_CHECK(core2 != NULL);
        if (core2 == NULL) {
            __atomic_store_n(&echo.stop, 1, __ATOMIC_RELEASE);
            pthread_join(eth, NULL);
            close(echo.lfd);
            pthread_mutex_destroy(&g.mu);
            pthread_cond_destroy(&g.cv);
            return;
        }
        dpicore_set_doh_callback(core2, doh_gated_http, &g);
        T_CHECK_EQ(dpicore_start(core2), 0);
        proxy2 = dpicore_http_port(core2);

        memset(&gc1, 0, sizeof(gc1));
        memset(&gc2, 0, sizeof(gc2));
        gc1.proxy_port = proxy2;
        gc1.up_port = echo.port;
        snprintf(gc1.host, sizeof(gc1.host), "gate1.test");
        snprintf(gc1.token, sizeof(gc1.token), "TOKG1");
        gc2.proxy_port = proxy2;
        gc2.up_port = echo.port;
        snprintf(gc2.host, sizeof(gc2.host), "gate2.test");
        snprintf(gc2.token, sizeof(gc2.token), "TOKG2");
        T_CHECK_EQ(pthread_create(&t1, NULL, gated_client_main, &gc1), 0);
        T_CHECK_EQ(pthread_create(&t2, NULL, gated_client_main, &gc2), 0);

        deadline = dpi_now_ms() + 5000;
        while (dpi_now_ms() < deadline) {
            pthread_mutex_lock(&g.mu);
            entered = g.entered;
            pthread_mutex_unlock(&g.mu);
            if (entered >= 2) {
                break;
            }
            {
                struct timespec ts = {0, 5 * 1000 * 1000};
                nanosleep(&ts, NULL);
            }
        }
        T_CHECK(entered >= 2);

        /* Fast lookup completes while both gated lookups still block. */
        {
            struct gated_client fast;

            memset(&fast, 0, sizeof(fast));
            fast.proxy_port = proxy2;
            fast.up_port = echo.port;
            snprintf(fast.host, sizeof(fast.host), "fast.test");
            snprintf(fast.token, sizeof(fast.token), "TOKFAST");
            gated_client_main(&fast);
            fast_done = fast.ok;
        }
        T_CHECK(fast_done);

        pthread_mutex_lock(&g.mu);
        g.open = 1;
        pthread_cond_broadcast(&g.cv);
        pthread_mutex_unlock(&g.mu);
        pthread_join(t1, NULL);
        pthread_join(t2, NULL);
        T_CHECK(gc1.ok);
        T_CHECK(gc2.ok);

        dpicore_stop(core2);
        dpicore_destroy(core2);
        __atomic_store_n(&echo.stop, 1, __ATOMIC_RELEASE);
        pthread_join(eth, NULL);
        close(echo.lfd);
        pthread_mutex_destroy(&g.mu);
        pthread_cond_destroy(&g.cv);
    }

    /* Multi-candidate fallback: first A record refuses, second wins. */
    {
        struct mock_dns_fb mock;
        pthread_t mth;
        struct t_echo echo2;
        pthread_t eth2;
        dpi_config_t cfg3;
        dpicore_t *core3;
        char server[64];
        uint64_t start;
        int echoed = 0;

        memset(&mock, 0, sizeof(mock));
        mock.fd = socket(AF_INET, SOCK_DGRAM, 0);
        T_CHECK(mock.fd >= 0);
        if (mock.fd >= 0) {
            struct sockaddr_in sin;
            socklen_t slen = sizeof(sin);

            memset(&sin, 0, sizeof(sin));
            sin.sin_family = AF_INET;
            sin.sin_addr.s_addr = htonl(0x7f000001u);
            T_CHECK_EQ(bind(mock.fd, (struct sockaddr *)&sin, sizeof(sin)),
                       0);
            T_CHECK_EQ(getsockname(mock.fd, (struct sockaddr *)&sin,
                                   &slen),
                       0);
            mock.port = ntohs(sin.sin_port);
            T_CHECK_EQ(pthread_create(&mth, NULL, mock_dns_fb_main, &mock),
                       0);
        }

        memset(&echo2, 0, sizeof(echo2));
        echo2.lfd = socket(AF_INET, SOCK_STREAM, 0);
        T_CHECK(echo2.lfd >= 0);
        if (echo2.lfd >= 0) {
            struct sockaddr_in sin;
            socklen_t slen = sizeof(sin);
            int one = 1;

            memset(&sin, 0, sizeof(sin));
            sin.sin_family = AF_INET;
            sin.sin_addr.s_addr = htonl(0x7f000001u);
            (void)setsockopt(echo2.lfd, SOL_SOCKET, SO_REUSEADDR, &one,
                              sizeof(one));
            T_CHECK_EQ(bind(echo2.lfd, (struct sockaddr *)&sin,
                            sizeof(sin)),
                       0);
            T_CHECK_EQ(listen(echo2.lfd, 16), 0);
            T_CHECK_EQ(getsockname(echo2.lfd, (struct sockaddr *)&sin,
                                   &slen),
                       0);
            echo2.port = ntohs(sin.sin_port);
            T_CHECK_EQ(pthread_create(&eth2, NULL, t_echo_main, &echo2), 0);
        }

        dpi_config_default(&cfg3);
        cfg3.enable_http = true;
        cfg3.enable_socks = false;
        cfg3.enable_pac = false;
        cfg3.http_port = 0;
        cfg3.socks_port = 0;
        cfg3.pac_port = 0;
        cfg3.flags = 0;
        snprintf(server, sizeof(server), "127.0.0.1:%u",
                 (unsigned)mock.port);
        dpi_config_set_dns_server(&cfg3, server);
        core3 = dpicore_create(&cfg3, NULL, NULL);
        T_CHECK(core3 != NULL);
        if (core3 != NULL) {
            char req[256];
            char resp[4096];
            int rn;
            int fd;

            T_CHECK_EQ(dpicore_start(core3), 0);
            start = dpi_now_ms();
            fd = t_connect_port(dpicore_http_port(core3));
            T_CHECK(fd >= 0);
            if (fd >= 0) {
                rn = snprintf(req, sizeof(req),
                              "CONNECT fallback.example:%u HTTP/1.1\r\n"
                              "Host: fallback.example:%u\r\n\r\n",
                              (unsigned)echo2.port, (unsigned)echo2.port);
                T_CHECK(rn > 0);
                T_CHECK_EQ(t_send_all(fd, req, (size_t)rn), 0);
                (void)t_read_until(fd, resp, sizeof(resp), "\r\n\r\n");
                T_CHECK_EQ(t_send_all(fd, "TOKFB", 5), 0);
                (void)t_read_until(fd, resp, sizeof(resp), "TOKFB");
                echoed = strstr(resp, "TOKFB") != NULL;
                close(fd);
            }
            T_CHECK(echoed);
            T_CHECK(dpi_now_ms() - start < 5000);
            dpicore_stop(core3);
            dpicore_destroy(core3);
        }
        __atomic_store_n(&echo2.stop, 1, __ATOMIC_RELEASE);
        if (echo2.lfd >= 0) {
            pthread_join(eth2, NULL);
            close(echo2.lfd);
        }
        __atomic_store_n(&mock.stop, 1, __ATOMIC_RELEASE);
        if (mock.fd >= 0) {
            pthread_join(mth, NULL);
            close(mock.fd);
        }
    }
}

static void count_opening_logs(dpi_log_level_t level, const char *msg, void *user) {
    atomic_int *count = user;
    if (level == DPI_LOG_DEBUG && strstr(msg, "opening 127.0.0.1:") &&
        strstr(msg, "first_reply dns=") && strstr(msg, " tcp=") &&
        strstr(msg, " after_connect=") && strstr(msg, " total=")) {
        atomic_fetch_add(count, 1);
    }
}

/* Traffic must keep the tunnel alive past the original idle deadline.
 * Once both peers go quiet the same timer must still close it. */
static void test_relay_idle_refresh(void) {
    dpi_config_t cfg;
    dpi_stats_t stats;
    dpicore_t *core;
    int listener = dpi_make_listener("127.0.0.1", 0, 4, NULL, 0);
    int client = -1, server = -1;
    char buf[256];
    struct pollfd ready = {listener, POLLIN, 0};
    const struct timespec pause = {0, 150 * 1000 * 1000};

    T_CHECK(listener >= 0);
    if (listener < 0) {
        return;
    }
    dpi_config_default(&cfg);
    cfg.enable_pac = cfg.enable_socks = false;
    cfg.http_port = 0;
    cfg.io_timeout_ms = 600;
    cfg.verbose = true;
    atomic_int openings = 0;
    core = dpicore_create(&cfg, count_opening_logs, &openings);
    T_CHECK(core != NULL);
    if (core == NULL) {
        close(listener);
        return;
    }
    T_CHECK_EQ(dpicore_start(core), 0);
    client = t_connect_port(dpicore_http_port(core));
    T_CHECK(client >= 0);
    if (client < 0) {
        goto done;
    }
    int len = snprintf(buf, sizeof(buf), "CONNECT 127.0.0.1:%u HTTP/1.1\r\n\r\n",
                       (unsigned)dpi_listener_port(listener));
    T_CHECK_EQ(t_send_all(client, buf, (size_t)len), 0);
    T_CHECK(t_read_until(client, buf, sizeof(buf), "\r\n\r\n") > 0);
    T_CHECK_EQ(poll(&ready, 1, 2000), 1);
    server = accept(listener, NULL, NULL);
    T_CHECK(server >= 0);
    if (server < 0) {
        goto done;
    }
    for (int i = 0; i < 6; i++) {
        int from = i % 2 ? server : client;
        ready.fd = i % 2 ? client : server;
        if (i != 0) {
            nanosleep(&pause, NULL);
        }
        T_CHECK_EQ(t_send_all(from, "x", 1), 0);
        T_CHECK_EQ(poll(&ready, 1, 1500), 1);
        if (!(ready.revents & POLLIN) || recv(ready.fd, buf, 1, 0) != 1) {
            T_CHECK_MSG(0, "idle timer closed an active tunnel");
            goto done;
        }
        T_CHECK_EQ(buf[0], 'x');
    }
    ready.fd = client;
    T_CHECK_EQ(poll(&ready, 1, 200), 0);
    T_CHECK_EQ(poll(&ready, 1, 2000), 1);
    T_CHECK_EQ(recv(client, buf, 1, 0), 0);
    T_CHECK_EQ(dpicore_get_stats(core, &stats), 0);
    T_CHECK_EQ(stats.timeouts, 1);
    T_CHECK_EQ(atomic_load(&openings), 1);
done:
    if (client >= 0) close(client);
    if (server >= 0) close(server);
    close(listener);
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
    test_relay_idle_refresh();
    test_safari_patterns();
    return g_failures;
}
