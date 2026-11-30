/* test_socks5.c - greeting and request wire codec. */
#include "test_util.h"

#include "internal.h"

#include <arpa/inet.h>
#include <string.h>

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

int test_socks5_suite(void) {
    T_SUITE_BEGIN("socks5");
    test_greeting();
    test_request_ipv4();
    test_request_domain();
    test_request_ipv6();
    test_request_errors();
    test_reply();
    return g_failures;
}
