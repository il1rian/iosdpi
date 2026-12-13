/* test_socks5.c - greeting and request wire codec. */
#include "test_util.h"

#include "internal.h"

#include <arpa/inet.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

static void test_greeting(void) {
    uint8_t g1[] = {0x05, 0x02, 0x00, 0x02};
    uint8_t g2[] = {0x05, 0x02, 0x00};
    uint8_t g3[] = {0x05};
    uint8_t g4[] = {0x04, 0x01, 0x00};
    uint8_t g5[] = {0x05, 0x00};
    uint8_t g6[] = {0x05, 0x01, 0x02};
    size_t need = 0;

    T_CHECK_EQ(dpi_socks5_parse_greeting(g1, sizeof(g1), &need), 1);
    T_CHECK_EQ(need, 4);

    T_CHECK_EQ(dpi_socks5_parse_greeting(g2, sizeof(g2), &need), 0);
    T_CHECK_EQ(need, 4);

    T_CHECK_EQ(dpi_socks5_parse_greeting(g3, sizeof(g3), &need), 0);
    T_CHECK_EQ(need, 2);

    T_CHECK_EQ(dpi_socks5_parse_greeting(g4, sizeof(g4), &need), -EPROTO);
    T_CHECK_EQ(dpi_socks5_parse_greeting(g5, sizeof(g5), &need), -EPROTO);
    T_CHECK_EQ(dpi_socks5_parse_greeting(g6, sizeof(g6), &need), 1);
}

static void test_request_ipv4(void) {
    uint8_t req[] = {0x05, 0x01, 0x00, 0x01, 127, 0, 0, 1, 0x1f, 0x90};
    char host[DPI_MAX_HOST_LEN];
    uint16_t port = 0;
    uint8_t cmd = 0;
    size_t need = 0;

    T_CHECK_EQ(dpi_socks5_parse_request(req, sizeof(req), host, sizeof(host),
                                        &port, &cmd, &need),
               1);
    T_CHECK(strcmp(host, "127.0.0.1") == 0);
    T_CHECK_EQ(port, 8080);
    T_CHECK_EQ(cmd, 1);
    T_CHECK_EQ(need, sizeof(req));

    T_CHECK_EQ(dpi_socks5_parse_request(req, 4, host, sizeof(host), &port, &cmd,
                                        &need),
               0);
    T_CHECK_EQ(need, 10);
    T_CHECK_EQ(dpi_socks5_parse_request(req, 9, host, sizeof(host), &port, &cmd,
                                        &need),
               0);
}

static void test_request_domain(void) {
    uint8_t req[64];
    char host[DPI_MAX_HOST_LEN];
    uint16_t port = 0;
    uint8_t cmd = 0;
    size_t need = 0;
    size_t total;

    memset(req, 0, sizeof(req));
    req[0] = 0x05;
    req[1] = 0x01;
    req[2] = 0x00;
    req[3] = 0x03;
    req[4] = 11;
    memcpy(req + 5, "example.com", 11);
    req[16] = 0x00;
    req[17] = 0x50;
    total = 18;

    T_CHECK_EQ(dpi_socks5_parse_request(req, total, host, sizeof(host), &port,
                                        &cmd, &need),
               1);
    T_CHECK(strcmp(host, "example.com") == 0);
    T_CHECK_EQ(port, 80);
    T_CHECK_EQ(cmd, 1);
    T_CHECK_EQ(need, total);

    T_CHECK_EQ(dpi_socks5_parse_request(req, 6, host, sizeof(host), &port, &cmd,
                                        &need),
               0);
    T_CHECK_EQ(need, total);

    req[4] = 0;
    T_CHECK_EQ(dpi_socks5_parse_request(req, total, host, sizeof(host), &port,
                                        &cmd, &need),
               -EPROTO);
}

static void test_request_ipv6(void) {
    uint8_t req[22];
    char host[DPI_MAX_HOST_LEN];
    uint16_t port = 0;
    uint8_t cmd = 0;
    size_t need = 0;

    memset(req, 0, sizeof(req));
    req[0] = 0x05;
    req[1] = 0x01;
    req[2] = 0x00;
    req[3] = 0x04;
    req[19] = 1; /* ::1 */
    req[20] = 0x01;
    req[21] = 0xbb;

    T_CHECK_EQ(dpi_socks5_parse_request(req, sizeof(req), host, sizeof(host),
                                        &port, &cmd, &need),
               1);
    T_CHECK(strcmp(host, "::1") == 0);
    T_CHECK_EQ(port, 443);
    T_CHECK_EQ(cmd, 1);

    T_CHECK_EQ(dpi_socks5_parse_request(req, 22, host, sizeof(host), &port, &cmd,
                                        &need),
               1);
}

static void test_request_errors(void) {
    uint8_t bad_ver[] = {0x04, 0x01, 0x00, 0x01, 127, 0, 0, 1, 0, 80};
    uint8_t bad_rsv[] = {0x05, 0x01, 0x01, 0x01, 127, 0, 0, 1, 0, 80};
    uint8_t bad_atyp[] = {0x05, 0x01, 0x00, 0x09, 127, 0, 0, 1, 0, 80};
    uint8_t zero_port[] = {0x05, 0x01, 0x00, 0x01, 127, 0, 0, 1, 0, 0};
    uint8_t bind_cmd[] = {0x05, 0x02, 0x00, 0x01, 127, 0, 0, 1, 0x1f, 0x90};
    char host[DPI_MAX_HOST_LEN];
    uint16_t port = 0;
    uint8_t cmd = 0;
    size_t need = 0;

    T_CHECK_EQ(dpi_socks5_parse_request(bad_ver, sizeof(bad_ver), host,
                                        sizeof(host), &port, &cmd, &need),
               -EPROTO);
    T_CHECK_EQ(dpi_socks5_parse_request(bad_rsv, sizeof(bad_rsv), host,
                                        sizeof(host), &port, &cmd, &need),
               -EPROTO);
    T_CHECK_EQ(dpi_socks5_parse_request(bad_atyp, sizeof(bad_atyp), host,
                                        sizeof(host), &port, &cmd, &need),
               -EPROTO);
    T_CHECK_EQ(dpi_socks5_parse_request(zero_port, sizeof(zero_port), host,
                                        sizeof(host), &port, &cmd, &need),
               -EPROTO);
    T_CHECK_EQ(dpi_socks5_parse_request(bind_cmd, sizeof(bind_cmd), host,
                                        sizeof(host), &port, &cmd, &need),
               1);
    T_CHECK_EQ(cmd, 2);
}

static void test_reply(void) {
    uint8_t out[32];
    struct sockaddr_in sin;
    struct sockaddr_in6 sin6;
    int n;

    n = dpi_socks5_build_reply(out, sizeof(out), 0x00, NULL);
    T_CHECK_EQ(n, 10);
    T_CHECK_EQ(out[0], 0x05);
    T_CHECK_EQ(out[1], 0x00);
    T_CHECK_EQ(out[2], 0x00);
    T_CHECK_EQ(out[3], 0x01);
    T_CHECK_EQ(out[4], 0);
    T_CHECK_EQ(out[8], 0);
    T_CHECK_EQ(out[9], 0);

    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_port = htons(5678);
    sin.sin_addr.s_addr = htonl(0x01020304u);
    n = dpi_socks5_build_reply(out, sizeof(out), 0x05, (struct sockaddr *)&sin);
    T_CHECK_EQ(n, 10);
    T_CHECK_EQ(out[1], 0x05);
    T_CHECK_EQ(out[3], 0x01);
    T_CHECK_EQ(out[4], 1);
    T_CHECK_EQ(out[5], 2);
    T_CHECK_EQ(out[6], 3);
    T_CHECK_EQ(out[7], 4);
    T_CHECK_EQ(out[8], (5678 >> 8) & 0xff);
    T_CHECK_EQ(out[9], 5678 & 0xff);

    memset(&sin6, 0, sizeof(sin6));
    sin6.sin6_family = AF_INET6;
    sin6.sin6_port = htons(443);
    sin6.sin6_addr = in6addr_loopback;
    n = dpi_socks5_build_reply(out, sizeof(out), 0x00,
                               (struct sockaddr *)&sin6);
    T_CHECK_EQ(n, 22);
    T_CHECK_EQ(out[3], 0x04);
    T_CHECK_EQ(out[20], 0x01);
    T_CHECK_EQ(out[21], 0xbb);

    T_CHECK_EQ(dpi_socks5_build_reply(out, 9, 0x00, NULL), -EINVAL);
    T_CHECK_EQ(dpi_socks5_build_reply(out, 10, 0x00,
                                      (struct sockaddr *)&sin6),
               -EINVAL);
}

/* ---------- listener: pipelined greeting+request+payload ---------- */

struct socks_upstream {
    int lfd;
    uint16_t port;
    pthread_t th;
    uint8_t buf[8192];
    size_t len;
};

static void *socks_upstream_main(void *arg) {
    struct socks_upstream *up = (struct socks_upstream *)arg;
    struct pollfd pfd;
    struct timeval tv;
    int fd;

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
    while (up->len < 6000) {
        ssize_t n = recv(fd, up->buf + up->len, sizeof(up->buf) - up->len, 0);
        if (n <= 0) {
            break;
        }
        up->len += (size_t)n;
    }
    close(fd);
    return NULL;
}

static int socks_send_all(int fd, const uint8_t *buf, size_t len) {
    while (len > 0) {
        ssize_t n = send(fd, buf, len, 0);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            return -1;
        }
        buf += (size_t)n;
        len -= (size_t)n;
    }
    return 0;
}

static void test_socks_listener_pipelined(void) {
    dpi_config_t cfg;
    dpicore_t *core;
    struct socks_upstream up;
    struct sockaddr_in sin;
    socklen_t slen = sizeof(sin);
    uint16_t socks_port;
    int fd;
    uint8_t flight[8192];
    size_t flen = 0;
    uint8_t replies[64];
    size_t got = 0;
    uint64_t deadline;
    size_t i;
    int up_rc;

    memset(&up, 0, sizeof(up));
    up.lfd = socket(AF_INET, SOCK_STREAM, 0);
    T_CHECK(up.lfd >= 0);
    if (up.lfd < 0) {
        return;
    }
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = htonl(0x7f000001u);
    sin.sin_port = 0;
    T_CHECK_EQ(bind(up.lfd, (struct sockaddr *)&sin, sizeof(sin)), 0);
    T_CHECK_EQ(listen(up.lfd, 4), 0);
    T_CHECK_EQ(getsockname(up.lfd, (struct sockaddr *)&sin, &slen), 0);
    up.port = ntohs(sin.sin_port);
    up_rc = pthread_create(&up.th, NULL, socks_upstream_main, &up);
    T_CHECK_EQ(up_rc, 0);

    dpi_config_default(&cfg);
    cfg.enable_http = false;
    cfg.enable_socks = true;
    cfg.enable_pac = false;
    cfg.socks_port = 0;
    core = dpicore_create(&cfg, NULL, NULL);
    T_CHECK(core != NULL);
    if (core == NULL) {
        close(up.lfd);
        return;
    }
    T_CHECK_EQ(dpicore_start(core), 0);
    socks_port = dpicore_socks_port(core);
    T_CHECK(socks_port != 0);

    fd = socket(AF_INET, SOCK_STREAM, 0);
    T_CHECK(fd >= 0);
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_port = htons(socks_port);
    sin.sin_addr.s_addr = htonl(0x7f000001u);
    T_CHECK_EQ(connect(fd, (struct sockaddr *)&sin, sizeof(sin)), 0);

    /* Greeting + CONNECT request + 6000 payload bytes in one flight:
     * processing must start at the complete request instead of capping
     * the input (4096) and closing. */
    flight[flen++] = 0x05;
    flight[flen++] = 0x01;
    flight[flen++] = 0x00;
    flight[flen++] = 0x05;
    flight[flen++] = 0x01;
    flight[flen++] = 0x00;
    flight[flen++] = 0x01;
    flight[flen++] = 127;
    flight[flen++] = 0;
    flight[flen++] = 0;
    flight[flen++] = 1;
    flight[flen++] = (uint8_t)(up.port >> 8);
    flight[flen++] = (uint8_t)(up.port & 0xFF);
    for (i = 0; i < 6000; i++) {
        flight[flen++] = 'S';
    }
    T_CHECK_EQ(socks_send_all(fd, flight, flen), 0);

    deadline = dpi_now_ms() + 8000;
    while (got < 12 && dpi_now_ms() < deadline) {
        struct pollfd pfd;
        ssize_t n;

        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (poll(&pfd, 1, 200) <= 0) {
            continue;
        }
        n = recv(fd, replies + got, sizeof(replies) - got, 0);
        if (n <= 0) {
            break;
        }
        got += (size_t)n;
    }
    T_CHECK(got >= 12);
    if (got >= 12) {
        T_CHECK_EQ(replies[0], 0x05);
        T_CHECK_EQ(replies[1], 0x00);
        T_CHECK_EQ(replies[2], 0x05);
        T_CHECK_EQ(replies[3], 0x00);
    }
    close(fd);
    if (up_rc == 0) {
        pthread_join(up.th, NULL);
    }
    close(up.lfd);
    T_CHECK_EQ(up.len, 6000);
    for (i = 0; i < up.len && i < 6000; i++) {
        if (up.buf[i] != 'S') {
            break;
        }
    }
    T_CHECK_EQ(i, 6000);

    T_CHECK_EQ(dpicore_stop(core), 0);
    dpicore_destroy(core);
}

int test_socks5_suite(void) {
    T_SUITE_BEGIN("socks5");
    test_greeting();
    test_request_ipv4();
    test_request_domain();
    test_request_ipv6();
    test_request_errors();
    test_reply();
    test_socks_listener_pipelined();
    return g_failures;
}
