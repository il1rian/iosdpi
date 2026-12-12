/* test_http_proxy.c - request parsing and rewriting. */
#include "test_util.h"

#include "internal.h"

#include <stdlib.h>
#include <string.h>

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

    /* Invalid arguments. */
    T_CHECK(dpi_http_rewrite_request(NULL, 0, &req, &out, &out_len) < 0);
}

int test_http_proxy_suite(void) {
    T_SUITE_BEGIN("http_proxy");
    test_connect();
    test_absolute();
    test_origin();
    test_malformed();
    test_partial();
    test_rewrite();
    return g_failures;
}
