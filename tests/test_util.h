/* test_util.h - minimal assertion harness shared by all suites. */
#ifndef TEST_UTIL_H
#define TEST_UTIL_H

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Atomic: some checks run on loop/DNS threads (e.g. posted tasks). */
extern _Atomic int g_checks;
extern _Atomic int g_failures;

#define T_CHECK(cond)                                                          \
    do {                                                                       \
        atomic_fetch_add_explicit(&g_checks, 1, memory_order_relaxed);                                                            \
        if (!(cond)) {                                                         \
            atomic_fetch_add_explicit(&g_failures, 1, memory_order_relaxed);                                                      \
            fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
        }                                                                      \
    } while (0)

#define T_CHECK_MSG(cond, ...)                                                 \
    do {                                                                       \
        atomic_fetch_add_explicit(&g_checks, 1, memory_order_relaxed);                                                            \
        if (!(cond)) {                                                         \
            atomic_fetch_add_explicit(&g_failures, 1, memory_order_relaxed);                                                      \
            fprintf(stderr, "  FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond);  \
            fprintf(stderr, __VA_ARGS__);                                      \
            fputc('\n', stderr);                                               \
        }                                                                      \
    } while (0)

#define T_CHECK_EQ(a, b)                                                       \
    do {                                                                       \
        long long _a = (long long)(a);                                         \
        long long _b = (long long)(b);                                         \
        atomic_fetch_add_explicit(&g_checks, 1, memory_order_relaxed);                                                            \
        if (_a != _b) {                                                        \
            atomic_fetch_add_explicit(&g_failures, 1, memory_order_relaxed);                                                      \
            fprintf(stderr, "  FAIL %s:%d: %s == %s (%lld vs %lld)\n",         \
                    __FILE__, __LINE__, #a, #b, _a, _b);                       \
        }                                                                      \
    } while (0)

#define T_CHECK_MEM_EQ(a, b, n)                                                \
    do {                                                                       \
        atomic_fetch_add_explicit(&g_checks, 1, memory_order_relaxed);                                                            \
        if (memcmp((a), (b), (n)) != 0) {                                      \
            atomic_fetch_add_explicit(&g_failures, 1, memory_order_relaxed);                                                      \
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
