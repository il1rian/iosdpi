/* test_dns.c - RFC 1035 codec plus literal/cache/DoH resolver paths. */
#define _GNU_SOURCE 1
#include "test_util.h"

#include "internal.h"

#include <arpa/inet.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

static void wr16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFF);
}

static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xFF);
    p[2] = (uint8_t)((v >> 8) & 0xFF);
    p[3] = (uint8_t)(v & 0xFF);
}

/* Build a minimal response for example.com with one answer. */
static size_t build_response(uint8_t *pkt, uint16_t id, uint16_t flags,
                             uint16_t type, const uint8_t *rdata,
                             uint16_t rdlen) {
    size_t off = 12;

    wr16(pkt + 0, id);
    wr16(pkt + 2, flags);
    wr16(pkt + 4, 1); /* QDCOUNT */
    wr16(pkt + 6, 1); /* ANCOUNT */
    wr16(pkt + 8, 0);
    wr16(pkt + 10, 0);

    pkt[off++] = 7;
    memcpy(pkt + off, "example", 7);
    off += 7;
    pkt[off++] = 3;
    memcpy(pkt + off, "com", 3);
    off += 3;
    pkt[off++] = 0;
    wr16(pkt + off, 1); /* QTYPE A */
    off += 2;
    wr16(pkt + off, 1); /* QCLASS IN */
    off += 2;

    pkt[off++] = 0xC0;
    pkt[off++] = 0x0C; /* pointer to the question name */
    wr16(pkt + off, type);
    off += 2;
    wr16(pkt + off, 1); /* class IN */
    off += 2;
    wr32(pkt + off, 300);
    off += 4;
    wr16(pkt + off, rdlen);
    off += 2;
    memcpy(pkt + off, rdata, rdlen);
    off += rdlen;
    return off;
}

static void test_codec(void) {
    static const uint8_t expect[] = {
        0x12, 0x34, 0x01, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x07, 'e',  'x',  'a',  'm',  'p',  'l',  'e',
        0x03, 'c',  'o',  'm',  0x00, 0x00, 0x01, 0x00, 0x01};
    uint8_t buf[512];
    size_t len = 0;
    size_t i;

    T_CHECK_EQ(dpi_dns_build_query("example.com", 0x1234, buf, sizeof(buf),
                                   &len),
               0);
    T_CHECK_EQ(len, sizeof(expect));
    T_CHECK_MEM_EQ(buf, expect, sizeof(expect));

    T_CHECK_EQ(dpi_dns_build_query("example.com.", 0x1234, buf, sizeof(buf),
                                   &len),
               0);
    T_CHECK_EQ(len, sizeof(expect));
    T_CHECK_MEM_EQ(buf, expect, sizeof(expect));

    T_CHECK_EQ(dpi_dns_build_query("", 1, buf, sizeof(buf), &len), -EINVAL);
    T_CHECK_EQ(dpi_dns_build_query(".", 1, buf, sizeof(buf), &len), -EINVAL);
    T_CHECK_EQ(dpi_dns_build_query("a..b", 1, buf, sizeof(buf), &len),
               -EINVAL);
    T_CHECK_EQ(dpi_dns_build_query(".a", 1, buf, sizeof(buf), &len), -EINVAL);
    T_CHECK_EQ(dpi_dns_build_query("a.", 1, buf, sizeof(buf), &len), 0);
    T_CHECK_EQ(dpi_dns_build_query("example.com", 1, buf, 12, &len),
               -EMSGSIZE);

    {
        char label[65];
        memset(label, 'a', 64);
        label[64] = '\0';
        T_CHECK_EQ(dpi_dns_build_query(label, 1, buf, sizeof(buf), &len),
                   -EINVAL);
    }
    {
        char host[300];
        size_t pos = 0;
        for (i = 0; i < 127; i++) {
            host[pos++] = 'a';
            host[pos++] = '.';
        }
        host[pos] = '\0';
        T_CHECK_EQ(dpi_dns_build_query(host, 1, buf, sizeof(buf), &len),
                   -EINVAL);
    }
}

static void test_parse(void) {
    uint8_t pkt[512];
    struct sockaddr_storage addrs[8];
    size_t count;
    size_t len;

    {
        static const uint8_t a[4] = {93, 184, 216, 34};
        struct sockaddr_in *sin;
        len = build_response(pkt, 0x1234, 0x8180, 1, a, 4);
        count = 8;
        T_CHECK_EQ(dpi_dns_parse_answer(pkt, len, 0x1234, addrs, &count), 0);
        T_CHECK_EQ(count, 1);
        sin = (struct sockaddr_in *)(void *)&addrs[0];
        T_CHECK_EQ(sin->sin_family, AF_INET);
        T_CHECK_EQ(sin->sin_port, 0);
        T_CHECK_MEM_EQ(&sin->sin_addr, a, 4);
    }
    {
        static const uint8_t aaaa[16] = {0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 0,
                                         0,    0,    0,    0,    0, 0, 0, 1};
        struct sockaddr_in6 *sin6;
        len = build_response(pkt, 0x2222, 0x8180, 28, aaaa, 16);
        count = 8;
        T_CHECK_EQ(dpi_dns_parse_answer(pkt, len, 0x2222, addrs, &count), 0);
        T_CHECK_EQ(count, 1);
        sin6 = (struct sockaddr_in6 *)(void *)&addrs[0];
        T_CHECK_EQ(sin6->sin6_family, AF_INET6);
        T_CHECK_MEM_EQ(&sin6->sin6_addr, aaaa, 16);
    }

    {
        static const uint8_t a[4] = {1, 2, 3, 4};
        len = build_response(pkt, 0x1234, 0x8180, 1, a, 4);
        count = 8;
        T_CHECK_EQ(dpi_dns_parse_answer(pkt, len, 0x9999, addrs, &count),
                   -EPROTO);
        count = 8;
        T_CHECK_EQ(dpi_dns_parse_answer(pkt, len, 0x1234, addrs, &count), 0);
        count = 8;
        pkt[3] = 0x83; /* NXDOMAIN */
        T_CHECK_EQ(dpi_dns_parse_answer(pkt, len, 0x1234, addrs, &count),
                   -EPROTO);
        pkt[3] = 0x80;
        pkt[2] = 0x01; /* QR=0 */
        T_CHECK_EQ(dpi_dns_parse_answer(pkt, len, 0x1234, addrs, &count),
                   -EPROTO);
        pkt[2] = 0x81;
        count = 8;
        T_CHECK_EQ(dpi_dns_parse_answer(pkt, 10, 0x1234, addrs, &count),
                   -EPROTO);
        count = 8;
        T_CHECK_EQ(dpi_dns_parse_answer(pkt, len - 1, 0x1234, addrs, &count),
                   -EPROTO);
        count = 8;
        T_CHECK_EQ(dpi_dns_parse_answer(pkt, 20, 0x1234, addrs, &count),
                   -EPROTO);
    }

    /* Compression loop: answer name points at itself. */
    {
        static const uint8_t a[4] = {1, 2, 3, 4};
        len = build_response(pkt, 0x1234, 0x8180, 1, a, 4);
        pkt[29] = 0xC0;
        pkt[30] = 0x1D; /* offset of the pointer itself */
        count = 8;
        T_CHECK_EQ(dpi_dns_parse_answer(pkt, len, 0x1234, addrs, &count),
                   -EPROTO);
    }
    /* Forward pointer. */
    {
        static const uint8_t a[4] = {1, 2, 3, 4};
        len = build_response(pkt, 0x1234, 0x8180, 1, a, 4);
        pkt[29] = 0xC0;
        pkt[30] = 0x40;
        count = 8;
        T_CHECK_EQ(dpi_dns_parse_answer(pkt, len, 0x1234, addrs, &count),
                   -EPROTO);
    }
    /* Two A answers, capacity one: only one stored, no overflow. */
    {
        static const uint8_t a1[4] = {1, 1, 1, 1};
        static const uint8_t a2[4] = {2, 2, 2, 2};
        uint8_t extra[16];
        size_t off;
        len = build_response(pkt, 0x3333, 0x8180, 1, a1, 4);
        off = len;
        pkt[off++] = 0xC0;
        pkt[off++] = 0x0C;
        wr16(pkt + off, 1);
        off += 2;
        wr16(pkt + off, 1);
        off += 2;
        wr32(pkt + off, 60);
        off += 4;
        wr16(pkt + off, 4);
        off += 2;
        memcpy(pkt + off, a2, 4);
        off += 4;
        wr16(pkt + 6, 2); /* ANCOUNT */
        count = 8;
        T_CHECK_EQ(dpi_dns_parse_answer(pkt, off, 0x3333, addrs, &count), 0);
        T_CHECK_EQ(count, 2);
        count = 1;
        T_CHECK_EQ(dpi_dns_parse_answer(pkt, off, 0x3333, addrs, &count), 0);
        T_CHECK_EQ(count, 1);
        (void)extra;
    }

    /* Truncated question name. */
    {
        static const uint8_t a[4] = {1, 2, 3, 4};
        len = build_response(pkt, 0x1234, 0x8180, 1, a, 4);
        pkt[12] = 40; /* label runs past the packet */
        count = 8;
        T_CHECK_EQ(dpi_dns_parse_answer(pkt, len, 0x1234, addrs, &count),
                   -EPROTO);
    }
}

/* ------------------------------------------------------------------ */
/* Loop / resolver integration                                        */
/* ------------------------------------------------------------------ */

typedef struct resolve_ctx {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int done;
    int err;
    struct sockaddr_storage addr;
    socklen_t addrlen;
} resolve_ctx_t;

static void resolve_cb(void *user, int err, const struct sockaddr_storage *addr,
                       socklen_t addrlen) {
    resolve_ctx_t *ctx = (resolve_ctx_t *)user;

    pthread_mutex_lock(&ctx->mu);
    ctx->done = 1;
    ctx->err = err;
    if (err == 0 && addr) {
        memcpy(&ctx->addr, addr, sizeof(*addr));
        ctx->addrlen = addrlen;
    }
    pthread_cond_signal(&ctx->cv);
    pthread_mutex_unlock(&ctx->mu);
}

static void ctx_init(resolve_ctx_t *ctx) {
    memset(ctx, 0, sizeof(*ctx));
    pthread_mutex_init(&ctx->mu, NULL);
    pthread_cond_init(&ctx->cv, NULL);
}

static void ctx_destroy(resolve_ctx_t *ctx) {
    pthread_cond_destroy(&ctx->cv);
    pthread_mutex_destroy(&ctx->mu);
}

static int ctx_wait(resolve_ctx_t *ctx, int seconds) {
    struct timespec ts;
    int rc = 0;

    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += seconds;
    pthread_mutex_lock(&ctx->mu);
    while (!ctx->done && rc == 0) {
        rc = pthread_cond_timedwait(&ctx->cv, &ctx->mu, &ts);
    }
    pthread_mutex_unlock(&ctx->mu);
    return ctx->done ? 0 : -1;
}

static void *loop_thread(void *arg) {
    dpi_loop_run((dpi_loop_t *)arg);
    return NULL;
}

static int doh_fake(const char *hostname, char *ip_out, size_t ip_out_len,
                    void *user) {
    (void)hostname;
    (void)user;
    if (ip_out_len < 12) {
        return -1;
    }
    memcpy(ip_out, "203.0.113.9", 12);
    return 0;
}

static void test_resolver(void) {
    struct dpicore core;
    dpi_loop_t *loop = NULL;
    dpi_dns_t *dns = NULL;
    pthread_t th;
    resolve_ctx_t ctx;

    memset(&core, 0, sizeof(core));
    pthread_mutex_init(&core.stats_lock, NULL);
    T_CHECK_EQ(dpi_loop_init(&loop), 0);
    T_CHECK(loop != NULL);
    if (!loop) {
        pthread_mutex_destroy(&core.stats_lock);
        return;
    }
    core.loop = loop;
    T_CHECK_EQ(pthread_create(&th, NULL, loop_thread, loop), 0);

    T_CHECK_EQ(dpi_dns_create(&core, NULL, 300, &dns), 0);
    T_CHECK(dns != NULL);
    if (dns) {
        /* IPv4 literal. */
        ctx_init(&ctx);
        T_CHECK_EQ(dpi_dns_resolve(dns, "127.0.0.1", 8080, resolve_cb, &ctx),
                   0);
        T_CHECK_EQ(ctx_wait(&ctx, 5), 0);
        T_CHECK_EQ(ctx.err, 0);
        T_CHECK_EQ(ctx.addr.ss_family, AF_INET);
        T_CHECK_EQ(((struct sockaddr_in *)(void *)&ctx.addr)->sin_port,
                   htons(8080));
        T_CHECK_MEM_EQ(&((struct sockaddr_in *)(void *)&ctx.addr)->sin_addr,
                       "\x7f\x00\x00\x01", 4);
        ctx_destroy(&ctx);

        /* IPv6 literal. */
        ctx_init(&ctx);
        T_CHECK_EQ(dpi_dns_resolve(dns, "::1", 9090, resolve_cb, &ctx), 0);
        T_CHECK_EQ(ctx_wait(&ctx, 5), 0);
        T_CHECK_EQ(ctx.err, 0);
        T_CHECK_EQ(ctx.addr.ss_family, AF_INET6);
        T_CHECK_EQ(((struct sockaddr_in6 *)(void *)&ctx.addr)->sin6_port,
                   htons(9090));
        ctx_destroy(&ctx);

        /* DoH hook takes precedence over getaddrinfo for a fake name. */
        dpi_dns_set_doh(dns, doh_fake, NULL);
        ctx_init(&ctx);
        T_CHECK_EQ(dpi_dns_resolve(dns, "doh.invalid", 443, resolve_cb, &ctx),
                   0);
        T_CHECK_EQ(ctx_wait(&ctx, 5), 0);
        T_CHECK_EQ(ctx.err, 0);
        T_CHECK_EQ(ctx.addr.ss_family, AF_INET);
        T_CHECK_MEM_EQ(&((struct sockaddr_in *)(void *)&ctx.addr)->sin_addr,
                       "\xcb\x00\x71\x09", 4);
        ctx_destroy(&ctx);
        dpi_dns_set_doh(dns, NULL, NULL);

        /* System resolution + cache hit for localhost. */
        ctx_init(&ctx);
        T_CHECK_EQ(dpi_dns_resolve(dns, "localhost", 80, resolve_cb, &ctx), 0);
        T_CHECK_EQ(ctx_wait(&ctx, 5), 0);
        T_CHECK_EQ(ctx.err, 0);
        T_CHECK(ctx.addr.ss_family == AF_INET || ctx.addr.ss_family == AF_INET6);
        ctx_destroy(&ctx);

        ctx_init(&ctx);
        T_CHECK_EQ(dpi_dns_resolve(dns, "localhost", 81, resolve_cb, &ctx), 0);
        T_CHECK_EQ(ctx_wait(&ctx, 5), 0);
        T_CHECK_EQ(ctx.err, 0);
        ctx_destroy(&ctx);
        {
            dpi_stats_t st;
            memset(&st, 0, sizeof(st));
            pthread_mutex_lock(&core.stats_lock);
            st = core.stats;
            pthread_mutex_unlock(&core.stats_lock);
            T_CHECK(st.dns_cache_misses >= 1);
            T_CHECK(st.dns_cache_hits >= 1);
            T_CHECK(st.dns_queries >= 1);
        }

        /* Invalid arguments. */
        T_CHECK_EQ(dpi_dns_resolve(NULL, "x", 1, resolve_cb, &ctx), -EINVAL);
        T_CHECK_EQ(dpi_dns_resolve(dns, "", 1, resolve_cb, &ctx), -EINVAL);
        T_CHECK_EQ(dpi_dns_resolve(dns, "x", 1, NULL, &ctx), -EINVAL);

        dpi_dns_destroy(dns);
    }

    dpi_loop_stop(loop);
    pthread_join(th, NULL);
    dpi_loop_free(loop);
    pthread_mutex_destroy(&core.stats_lock);

    /* A resolver needs a loop. */
    {
        dpi_dns_t *bad = NULL;
        memset(&core, 0, sizeof(core));
        pthread_mutex_init(&core.stats_lock, NULL);
        T_CHECK_EQ(dpi_dns_create(&core, NULL, 300, &bad), -EINVAL);
        T_CHECK(bad == NULL);
        pthread_mutex_destroy(&core.stats_lock);
    }
    dpi_dns_destroy(NULL);
}

int test_dns_suite(void) {
    int before = g_failures;

    T_SUITE_BEGIN("dns");
    test_codec();
    test_parse();
    test_resolver();
    return g_failures - before;
}
