/* test_util.h - minimal assertion harness shared by all suites. */
#ifndef TEST_UTIL_H
#define TEST_UTIL_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern int g_checks;
extern int g_failures;

#define T_CHECK(cond)                                                          \
    do {                                                                       \
        g_checks++;                                                            \
        if (!(cond)) {                                                         \
            g_failures++;                                                      \
            fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
        }                                                                      \
    } while (0)

#define T_CHECK_MSG(cond, ...)                                                 \
    do {                                                                       \
        g_checks++;                                                            \
        if (!(cond)) {                                                         \
            g_failures++;                                                      \
            fprintf(stderr, "  FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond);  \
            fprintf(stderr, __VA_ARGS__);                                      \
            fputc('\n', stderr);                                               \
        }                                                                      \
    } while (0)

#define T_CHECK_EQ(a, b)                                                       \
    do {                                                                       \
        long long _a = (long long)(a);                                         \
        long long _b = (long long)(b);                                         \
        g_checks++;                                                            \
        if (_a != _b) {                                                        \
            g_failures++;                                                      \
            fprintf(stderr, "  FAIL %s:%d: %s == %s (%lld vs %lld)\n",         \
                    __FILE__, __LINE__, #a, #b, _a, _b);                       \
        }                                                                      \
    } while (0)

#define T_CHECK_MEM_EQ(a, b, n)                                                \
    do {                                                                       \
        g_checks++;                                                            \
        if (memcmp((a), (b), (n)) != 0) {                                      \
            g_failures++;                                                      \
            fprintf(stderr, "  FAIL %s:%d: memcmp(%s, %s, %s)\n", __FILE__,    \
                    __LINE__, #a, #b, #n);                                     \
        }                                                                      \
    } while (0)

#define T_SUITE_BEGIN(name)                                                    \
    do {                                                                       \
        fprintf(stdout, "[suite] %s\n", name);                                 \
        fflush(stdout);                                                        \
    } while (0)

/* xorshift32 - deterministic fuzz input, no libc rand(). */
static inline uint32_t t_rand(uint32_t *state) {
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x ? x : 0x9e3779b9u;
    return *state;
}

/* Fill buf with pseudo-random bytes. */
static inline void t_rand_fill(uint8_t *buf, size_t n, uint32_t *state) {
    size_t i;
    for (i = 0; i < n; i++) {
        buf[i] = (uint8_t)(t_rand(state) >> 24);
    }
}

/* Each suite returns the number of failures it observed. */
int test_tls_parser_suite(void);
int test_desync_suite(void);
int test_dns_suite(void);
int test_http_proxy_suite(void);
int test_socks5_suite(void);
int test_pac_suite(void);
int test_engine_suite(void);
int test_integration_suite(void);

#endif /* TEST_UTIL_H */
