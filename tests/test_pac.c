/* test_pac.c - PAC listener over a real loopback connection. */
#include "test_util.h"

#include "internal.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

static int tcp_connect(uint16_t port) {
    int fd;
    struct sockaddr_in sin;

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
    (void)dpi_set_nonblock(fd);
    return fd;
}

static int read_all(int fd, char *buf, size_t cap, size_t *out_len) {
    size_t used = 0;
    uint64_t deadline = dpi_now_ms() + 3000;

    for (;;) {
        struct pollfd pfd;
        uint64_t now = dpi_now_ms();
        int remain;
        int rc;
        ssize_t n;

        if (now >= deadline) {
            return -1;
        }
        remain = (int)(deadline - now);
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        rc = poll(&pfd, 1, remain);
        if (rc == 0) {
            return -1;
        }
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        n = recv(fd, buf + used, cap - used - 1, 0);
        if (n > 0) {
            used += (size_t)n;
            if (used >= cap - 1) {
                break;
            }
            continue;
        }
        if (n == 0) {
            break;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            continue;
        }
        return -1;
    }
    buf[used] = '\0';
    *out_len = used;
    return 0;
}

struct pac_reader {
    int fd;
    char buf[8192];
    size_t len;
};

static void *pac_reader_main(void *arg) {
    struct pac_reader *r = (struct pac_reader *)arg;

    while (r->len + 1 < sizeof(r->buf)) {
        ssize_t n = recv(r->fd, r->buf + r->len, sizeof(r->buf) - 1 - r->len, 0);
        if (n == 0) {
            break;
        }
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        r->len += (size_t)n;
        r->buf[r->len] = '\0';
    }
    r->buf[r->len] = '\0';
    return NULL;
}

static int pac_request(uint16_t port, const char *method, const char *target,
                       char *buf, size_t cap, size_t *len) {
    int fd;
    char req[256];
    int n;

    fd = tcp_connect(port);
    if (fd < 0) {
        return -1;
    }
    n = snprintf(req, sizeof(req),
                 "%s %s HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                 "Connection: close\r\n\r\n",
                 method, target);
    if (n <= 0 || send(fd, req, (size_t)n, 0) != n) {
        close(fd);
        return -1;
    }
    n = read_all(fd, buf, cap, len);
    close(fd);
    return n;
}

static void test_pac_listener(void) {
    dpi_config_t cfg;
    dpicore_t *core;
    char buf[16384];
    size_t len = 0;
    uint16_t port;
    int rc;

    dpi_config_default(&cfg);
    cfg.enable_http = false;
    cfg.enable_socks = false;
    cfg.enable_pac = true;
    cfg.http_port = 18080;
    cfg.pac_port = 0;
    dpi_config_set_pac_bypass(&cfg, "example.com,.internal, ");

    core = dpicore_create(&cfg, NULL, NULL);
    T_CHECK(core != NULL);
    if (core == NULL) {
        return;
    }
    rc = dpicore_start(core);
    T_CHECK_EQ(rc, 0);
    if (rc != 0) {
        dpicore_destroy(core);
        return;
    }

    port = dpicore_pac_port(core);
    T_CHECK(port != 0);

    T_CHECK_EQ(pac_request(port, "GET", "/proxy.pac", buf, sizeof(buf), &len),
               0);
    T_CHECK(strstr(buf, "HTTP/1.1 200") != NULL);
    T_CHECK(strstr(buf, "application/x-ns-proxy-autoconfig") != NULL);
    T_CHECK(strstr(buf, "function FindProxyForURL(url, host)") != NULL);
    /* Name resolution belongs to the proxy, including in DoH mode. */
    T_CHECK(strstr(buf, "isInNet") == NULL);
    T_CHECK(strstr(buf, "dnsResolve") == NULL);
    T_CHECK(strstr(buf, "isResolvable") == NULL);
    T_CHECK(strstr(buf, "10\\.|192\\.168\\.") != NULL);
    T_CHECK(strstr(buf, "ip.length == 4") != NULL);
    T_CHECK(strstr(buf, "PROXY 127.0.0.1:18080; DIRECT") != NULL);
    T_CHECK(strstr(buf, "dnsDomainIs(host, \".example.com\")") != NULL);
    T_CHECK(strstr(buf, "host == \"example.com\"") != NULL);
    T_CHECK(strstr(buf, "dnsDomainIs(host, \".internal\")") != NULL);

    /* Half-close after the request: the buffered complete request must
     * still be answered (Safari/CFNetwork PAC fetches may FIN their
     * write side immediately), not silently dropped. */
    {
        int fd = tcp_connect(port);
        const char *req = "GET /proxy.pac HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n";
        T_CHECK(fd >= 0);
        if (fd >= 0) {
            T_CHECK_EQ(send(fd, req, strlen(req), 0), (ssize_t)strlen(req));
            T_CHECK_EQ(shutdown(fd, SHUT_WR), 0);
            T_CHECK_EQ(read_all(fd, buf, sizeof(buf), &len), 0);
            T_CHECK(strstr(buf, "HTTP/1.1 200") != NULL);
            T_CHECK(strstr(buf, "PROXY 127.0.0.1:18080; DIRECT") != NULL);
            close(fd);
        }
    }

    T_CHECK_EQ(pac_request(port, "GET", "/", buf, sizeof(buf), &len), 0);
    T_CHECK(strstr(buf, "HTTP/1.1 200") != NULL);
    T_CHECK(strstr(buf, "PROXY 127.0.0.1:18080; DIRECT") != NULL);

    T_CHECK_EQ(pac_request(port, "GET", "/nope", buf, sizeof(buf), &len), 0);
    T_CHECK(strstr(buf, "HTTP/1.1 404") != NULL);

    /* Method and query handling. */
    T_CHECK_EQ(pac_request(port, "POST", "/proxy.pac", buf, sizeof(buf), &len),
               0);
    T_CHECK(strstr(buf, "HTTP/1.1 405") != NULL);

    T_CHECK_EQ(pac_request(port, "GET", "/proxy.pac?x=1", buf, sizeof(buf),
                           &len),
               0);
    T_CHECK(strstr(buf, "HTTP/1.1 200") != NULL);

    /* Pipelined junk after a complete request must not trip the cap. A
     * reader thread blocks in recv so the response is copied out as it
     * arrives (the server closes with unread junk -> RST, which would
     * discard a not-yet-read response). */
    {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in sin;

        T_CHECK(fd >= 0);
        if (fd >= 0) {
            static const char req[] = "GET /proxy.pac HTTP/1.1\r\nHost: a\r\n\r\n";
            char junk[9000];
            size_t sent = 0;
            struct pac_reader reader;
            pthread_t rth;
            struct timeval tv;

            memset(&sin, 0, sizeof(sin));
            sin.sin_family = AF_INET;
            sin.sin_port = htons(port);
            sin.sin_addr.s_addr = htonl(0x7f000001u);
            T_CHECK_EQ(connect(fd, (struct sockaddr *)&sin, sizeof(sin)), 0);
            memset(&tv, 0, sizeof(tv));
            tv.tv_sec = 5;
            (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            reader.fd = fd;
            reader.len = 0;
            reader.buf[0] = '\0';
            int rth_rc = pthread_create(&rth, NULL, pac_reader_main, &reader);
            T_CHECK_EQ(rth_rc, 0);
            memset(junk, 'A', sizeof(junk));
            memcpy(junk, req, sizeof(req) - 1);
            while (sent < sizeof(junk)) {
                ssize_t n = send(fd, junk + sent, sizeof(junk) - sent, 0);
                if (n > 0) {
                    sent += (size_t)n;
                } else if (n < 0 && errno == EINTR) {
                    continue;
                } else {
                    break;
                }
            }
            if (rth_rc == 0) {
                pthread_join(rth, NULL);
            }
            T_CHECK(strstr(reader.buf, "HTTP/1.1 200") != NULL);
            T_CHECK(strstr(reader.buf, "HTTP/1.1 400") == NULL);
            close(fd);
        }
    }

    T_CHECK_EQ(pac_request(port, "HEAD", "/proxy.pac", buf, sizeof(buf), &len),
               0);
    T_CHECK(strstr(buf, "HTTP/1.1 200") != NULL);
    {
        char *hend = strstr(buf, "\r\n\r\n");
        T_CHECK(hend != NULL);
        if (hend != NULL) {
            T_CHECK_EQ((size_t)(hend + 4 - buf), len);
        }
    }

    dpicore_stop(core);
    T_CHECK_EQ(dpicore_pac_port(core), port);
    dpicore_destroy(core);
}

static int count_occurrences_text(const char *s, const char *needle) {
    int n = 0;
    size_t len = strlen(needle);
    const char *p = s;

    while ((p = strstr(p, needle)) != NULL) {
        n++;
        p += len;
    }
    return n;
}

/* pac_bypass entries reach JavaScript string literals: quotes and
 * backslashes must be escaped, control bytes must never break out. */
static void test_pac_bypass_injection(void) {
    dpi_config_t cfg;
    dpicore_t *core;
    char buf[16384];
    size_t len = 0;
    uint16_t port;

    dpi_config_default(&cfg);
    cfg.enable_http = false;
    cfg.enable_socks = false;
    cfg.enable_pac = true;
    cfg.http_port = 18081;
    cfg.pac_port = 0;
    dpi_config_set_pac_bypass(
        &cfg, "evil\"quote.example,back\\slash.example,tab\tinside.example");

    core = dpicore_create(&cfg, NULL, NULL);
    T_CHECK(core != NULL);
    if (core == NULL) {
        return;
    }
    T_CHECK_EQ(dpicore_start(core), 0);
    port = dpicore_pac_port(core);
    T_CHECK(port != 0);

    T_CHECK_EQ(pac_request(port, "GET", "/proxy.pac", buf, sizeof(buf), &len),
               0);
    T_CHECK(strstr(buf, "HTTP/1.1 200") != NULL);
    /* Escaped forms present verbatim in the script. */
    T_CHECK(strstr(buf, "evil\\\"quote.example") != NULL);
    T_CHECK(strstr(buf, "back\\\\slash.example") != NULL);
    /* No escaped-quote breakout sequence from the entries. */
    T_CHECK(strstr(buf, "\\\";") == NULL);
    /* Control-byte entry is dropped, valid entries survive. */
    T_CHECK(strstr(buf, "tab\tinside") == NULL);
    /* Exactly one final PROXY return. */
    T_CHECK(strstr(buf, "PROXY 127.0.0.1:18081; DIRECT") != NULL);
    T_CHECK_EQ(count_occurrences_text(buf, "PROXY 127.0.0.1:"), 1);

    dpicore_stop(core);
    dpicore_destroy(core);
}

/* A bypass list whose expanded rules exceed the body cap still yields a
 * complete valid PAC (200): the rules that fit plus the final return. */
static void test_pac_overflow_partial(void) {
    dpi_config_t cfg;
    dpicore_t *core;
    char buf[16384];
    size_t len = 0;
    uint16_t port;
    char bypass[512];
    size_t pos = 0;
    int i;

    for (i = 0; i < 170; i++) {
        int n = snprintf(bypass + pos, sizeof(bypass) - pos, "%saa",
                         i ? "," : "");
        if (n <= 0 || (size_t)n >= sizeof(bypass) - pos) {
            break;
        }
        pos += (size_t)n;
    }

    dpi_config_default(&cfg);
    cfg.enable_http = false;
    cfg.enable_socks = false;
    cfg.enable_pac = true;
    cfg.http_port = 18082;
    cfg.pac_port = 0;
    dpi_config_set_pac_bypass(&cfg, bypass);

    core = dpicore_create(&cfg, NULL, NULL);
    T_CHECK(core != NULL);
    if (core == NULL) {
        return;
    }
    T_CHECK_EQ(dpicore_start(core), 0);
    port = dpicore_pac_port(core);
    T_CHECK(port != 0);

    T_CHECK_EQ(pac_request(port, "GET", "/proxy.pac", buf, sizeof(buf), &len),
               0);
    T_CHECK(strstr(buf, "HTTP/1.1 200") != NULL);
    T_CHECK(strstr(buf, "HTTP/1.1 500") == NULL);
    T_CHECK(strstr(buf, "return \"PROXY 127.0.0.1:18082; DIRECT\";") != NULL);
    T_CHECK(strstr(buf, "dnsDomainIs(host, \".aa\")") != NULL);
    {
        int rules = count_occurrences_text(buf, "dnsDomainIs(host,");
        T_CHECK(rules > 50);
        T_CHECK(rules < 170);
    }

    dpicore_stop(core);
    dpicore_destroy(core);
}

int test_pac_suite(void) {
    T_SUITE_BEGIN("pac");
    test_pac_listener();
    test_pac_bypass_injection();
    test_pac_overflow_partial();
    return g_failures;
}
