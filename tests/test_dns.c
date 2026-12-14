/* test_dns.c - RFC 1035 codec plus literal/cache/DoH resolver paths. */
#define _GNU_SOURCE 1
#include "test_util.h"

#include "internal.h"

#include <arpa/inet.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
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
    size_t addr_count;
} resolve_ctx_t;

static void resolve_cb(void *user, int err, const dpi_addr_list_t *list) {
    resolve_ctx_t *ctx = (resolve_ctx_t *)user;

    pthread_mutex_lock(&ctx->mu);
    ctx->done = 1;
    ctx->err = err;
    ctx->addr_count = 0;
    if (err == 0 && list && list->count > 0) {
        memcpy(&ctx->addr, &list->addrs[0], sizeof(ctx->addr));
        ctx->addrlen = list->lens[0];
        ctx->addr_count = list->count;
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

/* Gated DoH fake: blocks until released, proving coalescing. */
struct gated_doh {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int open;
    int entered;
    int calls;
};

static int doh_gated(const char *hostname, char *ip_out, size_t ip_out_len,
                     void *user) {
    struct gated_doh *g = (struct gated_doh *)user;

    (void)hostname;
    pthread_mutex_lock(&g->mu);
    g->calls++;
    g->entered++;
    pthread_cond_broadcast(&g->cv);
    while (!g->open) {
        pthread_cond_wait(&g->cv, &g->mu);
    }
    pthread_mutex_unlock(&g->mu);
    if (ip_out_len < 10) {
        return -1;
    }
    memcpy(ip_out, "127.0.0.1", 10);
    return 0;
}

/* Two concurrent lookups for the same host (the Safari burst shape) must
 * share one in-flight network lookup, each with its own port applied. */
static void test_resolver_coalesce(void) {
    struct dpicore core;
    dpi_loop_t *loop = NULL;
    dpi_dns_t *dns = NULL;
    pthread_t th;
    struct gated_doh g;
    resolve_ctx_t ctx1;
    resolve_ctx_t ctx2;
    uint64_t deadline;
    int entered = 0;

    memset(&g, 0, sizeof(g));
    pthread_mutex_init(&g.mu, NULL);
    pthread_cond_init(&g.cv, NULL);

    memset(&core, 0, sizeof(core));
    pthread_mutex_init(&core.stats_lock, NULL);
    T_CHECK_EQ(dpi_loop_init(&loop), 0);
    if (!loop) {
        pthread_mutex_destroy(&core.stats_lock);
        pthread_mutex_destroy(&g.mu);
        pthread_cond_destroy(&g.cv);
        return;
    }
    core.loop = loop;
    T_CHECK_EQ(pthread_create(&th, NULL, loop_thread, loop), 0);
    T_CHECK_EQ(dpi_dns_create(&core, NULL, 300, &dns), 0);
    T_CHECK(dns != NULL);
    if (dns) {
        dpi_dns_set_doh(dns, doh_gated, &g);
        ctx_init(&ctx1);
        ctx_init(&ctx2);
        T_CHECK_EQ(dpi_dns_resolve(dns, "coal.example", 443, resolve_cb,
                                   &ctx1),
                   0);
        T_CHECK_EQ(dpi_dns_resolve(dns, "coal.example", 8443, resolve_cb,
                                   &ctx2),
                   0);
        deadline = dpi_now_ms() + 5000;
        while (dpi_now_ms() < deadline) {
            pthread_mutex_lock(&g.mu);
            entered = g.entered;
            pthread_mutex_unlock(&g.mu);
            if (entered >= 1) {
                break;
            }
            {
                struct timespec ts = {0, 5 * 1000 * 1000};
                nanosleep(&ts, NULL);
            }
        }
        T_CHECK_EQ(entered, 1);
        /* Release the gate on every path so destroy cannot hang. */
        pthread_mutex_lock(&g.mu);
        g.open = 1;
        pthread_cond_broadcast(&g.cv);
        pthread_mutex_unlock(&g.mu);
        T_CHECK_EQ(ctx_wait(&ctx1, 5), 0);
        T_CHECK_EQ(ctx_wait(&ctx2, 5), 0);
        T_CHECK_EQ(ctx1.err, 0);
        T_CHECK_EQ(ctx2.err, 0);
        T_CHECK_EQ(ctx1.addr_count, 1);
        T_CHECK_EQ(ctx2.addr_count, 1);
        T_CHECK_EQ(((struct sockaddr_in *)(void *)&ctx1.addr)->sin_port,
                   htons(443));
        T_CHECK_EQ(((struct sockaddr_in *)(void *)&ctx2.addr)->sin_port,
                   htons(8443));
        pthread_mutex_lock(&g.mu);
        T_CHECK_EQ(g.calls, 1);
        pthread_mutex_unlock(&g.mu);
        ctx_destroy(&ctx1);
        ctx_destroy(&ctx2);
        dpi_dns_destroy(dns);
    }
    dpi_loop_stop(loop);
    pthread_join(th, NULL);
    dpi_loop_free(loop);
    pthread_mutex_destroy(&core.stats_lock);
    pthread_mutex_destroy(&g.mu);
    pthread_cond_destroy(&g.cv);
}

static void test_classify(void) {
    char overlong[DPI_MAX_DNS_SERVER + 16];

    /* System */
    T_CHECK_EQ(dpi_dns_classify_server(NULL), DPI_DNS_SYSTEM);
    T_CHECK_EQ(dpi_dns_classify_server(""), DPI_DNS_SYSTEM);

    /* Valid UDP IPv4 / IPv6 */
    T_CHECK_EQ(dpi_dns_classify_server("1.1.1.1"), DPI_DNS_UDP);
    T_CHECK_EQ(dpi_dns_classify_server("208.67.222.222:443"), DPI_DNS_UDP);
    T_CHECK_EQ(dpi_dns_classify_server("94.140.14.14:5353"), DPI_DNS_UDP);
    T_CHECK_EQ(dpi_dns_classify_server("127.0.0.1:1"), DPI_DNS_UDP);
    T_CHECK_EQ(dpi_dns_classify_server("127.0.0.1:65535"), DPI_DNS_UDP);
    T_CHECK_EQ(dpi_dns_classify_server("2606:4700:4700::1111"), DPI_DNS_UDP);
    T_CHECK_EQ(dpi_dns_classify_server("[2606:4700:4700::1111]"), DPI_DNS_UDP);
    T_CHECK_EQ(dpi_dns_classify_server("[2606:4700:4700::1111]:5353"),
               DPI_DNS_UDP);
    T_CHECK_EQ(dpi_dns_classify_server("::1"), DPI_DNS_UDP);

    /* Valid DoH URLs */
    T_CHECK_EQ(dpi_dns_classify_server("https://1.1.1.1/dns-query"),
               DPI_DNS_DOH);
    T_CHECK_EQ(dpi_dns_classify_server("https://8.8.8.8/dns-query"),
               DPI_DNS_DOH);
    T_CHECK_EQ(dpi_dns_classify_server("https://9.9.9.9/dns-query"),
               DPI_DNS_DOH);
    T_CHECK_EQ(dpi_dns_classify_server("https://94.140.14.14/dns-query"),
               DPI_DNS_DOH);
    T_CHECK_EQ(dpi_dns_classify_server("https://dns.nextdns.io/a1b2c3"),
               DPI_DNS_DOH);
    T_CHECK_EQ(dpi_dns_classify_server("HTTPS://1.0.0.1/dns-query"),
               DPI_DNS_DOH);
    T_CHECK_EQ(
        dpi_dns_classify_server("https://[2606:4700:4700::1111]:443/dns-query"),
        DPI_DNS_DOH);

    /* Invalid configs */
    T_CHECK_EQ(dpi_dns_classify_server("http://1.1.1.1/dns-query"),
               DPI_DNS_INVALID);
    T_CHECK_EQ(dpi_dns_classify_server("https://"), DPI_DNS_INVALID);
    T_CHECK_EQ(dpi_dns_classify_server("https:///dns-query"), DPI_DNS_INVALID);
    T_CHECK_EQ(dpi_dns_classify_server("https://user@1.1.1.1/dns-query"),
               DPI_DNS_INVALID);
    T_CHECK_EQ(dpi_dns_classify_server("https://1.1.1.1/dns query"),
               DPI_DNS_INVALID);
    T_CHECK_EQ(dpi_dns_classify_server("https://1.1.1.1:0/dns-query"),
               DPI_DNS_INVALID);
    T_CHECK_EQ(dpi_dns_classify_server("https://1.1.1.1:70000/dns-query"),
               DPI_DNS_INVALID);
    T_CHECK_EQ(dpi_dns_classify_server("1.1.1.1:0"), DPI_DNS_INVALID);
    T_CHECK_EQ(dpi_dns_classify_server("1.1.1.1:65536"), DPI_DNS_INVALID);
    T_CHECK_EQ(dpi_dns_classify_server("1.1.1.1:abc"), DPI_DNS_INVALID);
    T_CHECK_EQ(dpi_dns_classify_server("1.1.1.1: 53"), DPI_DNS_INVALID);
    T_CHECK_EQ(dpi_dns_classify_server("1.1.1.1:+53"), DPI_DNS_INVALID);
    T_CHECK_EQ(dpi_dns_classify_server("1.1.1.1:"), DPI_DNS_INVALID);
    T_CHECK_EQ(dpi_dns_classify_server(":53"), DPI_DNS_INVALID);
    T_CHECK_EQ(dpi_dns_classify_server("[::1]:0"), DPI_DNS_INVALID);
    T_CHECK_EQ(dpi_dns_classify_server("[::1]:70000"), DPI_DNS_INVALID);
    T_CHECK_EQ(dpi_dns_classify_server("[::1]extra"), DPI_DNS_INVALID);
    T_CHECK_EQ(dpi_dns_classify_server("[not-v6]"), DPI_DNS_INVALID);
    T_CHECK_EQ(dpi_dns_classify_server("dns.google"), DPI_DNS_INVALID);
    T_CHECK_EQ(dpi_dns_classify_server(" 1.1.1.1"), DPI_DNS_INVALID);

    memset(overlong, 'a', sizeof(overlong) - 1);
    memcpy(overlong, "https://", 8);
    overlong[sizeof(overlong) - 1] = '\0';
    T_CHECK_EQ(dpi_dns_classify_server(overlong), DPI_DNS_INVALID);
}

static void test_wire_helpers(void) {
    uint8_t q[512];
    size_t qlen = 0;
    uint8_t pkt[512];
    size_t plen = 0;
    char ip[128];

    T_CHECK_EQ(dpi_dns_build_query_type("example.com", 0, 1, q, sizeof(q), &qlen),
               0);
    T_CHECK(qlen > 12);
    T_CHECK_EQ(q[0], 0);
    T_CHECK_EQ(q[1], 0);
    T_CHECK_EQ(q[qlen - 4], 0);
    T_CHECK_EQ(q[qlen - 3], 1);

    T_CHECK_EQ(
        dpi_dns_build_query_type("example.com", 0, 28, q, sizeof(q), &qlen), 0);
    T_CHECK_EQ(q[qlen - 4], 0);
    T_CHECK_EQ(q[qlen - 3], 28);

    T_CHECK_EQ(dpi_dns_build_query_type("example.com", 0, 0, q, sizeof(q), &qlen),
               -EINVAL);

    {
        static const uint8_t a[4] = {93, 184, 216, 34};
        plen = build_response(pkt, 0, 0x8180, 1, a, 4);
        T_CHECK_EQ(dpi_dns_parse_answer_ip(pkt, plen, 0, ip, sizeof(ip)), 0);
        T_CHECK(strcmp(ip, "93.184.216.34") == 0);
        T_CHECK_EQ(dpi_dns_parse_answer_ip(pkt, plen, 0, ip, 4), -ENOSPC);
    }
    {
        static const uint8_t aaaa[16] = {0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 0,
                                         0,    0,    0,    0,    0, 0, 0, 1};
        plen = build_response(pkt, 0, 0x8180, 28, aaaa, 16);
        T_CHECK_EQ(dpi_dns_parse_answer_ip(pkt, plen, 0, ip, sizeof(ip)), 0);
        T_CHECK(strcmp(ip, "2001:db8::1") == 0);
    }
    {
        /* NODATA: RCODE=0, ANCOUNT=0 */
        static const uint8_t a[4] = {1, 2, 3, 4};
        plen = build_response(pkt, 0, 0x8180, 1, a, 4);
        wr16(pkt + 6, 0);
        T_CHECK_EQ(dpi_dns_parse_answer_ip(pkt, plen - 16, 0, ip, sizeof(ip)),
                   -ENOENT);
        /* NXDOMAIN: RCODE=3 */
        pkt[3] = 0x83;
        T_CHECK_EQ(dpi_dns_parse_answer_ip(pkt, plen - 16, 0, ip, sizeof(ip)),
                   -EPROTO);
    }
}

typedef struct mock_udp_dns {
    int fd;
    uint16_t port;
    int stop;
    int queries_seen;
    pthread_t th;
} mock_udp_dns_t;

static void *mock_udp_dns_thread(void *arg) {
    mock_udp_dns_t *m = (mock_udp_dns_t *)arg;

    while (!__atomic_load_n(&m->stop, __ATOMIC_ACQUIRE)) {
        struct pollfd pfd;
        uint8_t req[512];
        struct sockaddr_storage peer;
        socklen_t peerlen = sizeof(peer);
        ssize_t n;
        size_t off;
        uint16_t qtype = 0;
        uint8_t resp[512];
        size_t rlen = 0;
        char qname[256];
        size_t qpos = 0;

        pfd.fd = m->fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        if (poll(&pfd, 1, 50) <= 0) {
            continue;
        }
        n = recvfrom(m->fd, req, sizeof(req), 0, (struct sockaddr *)&peer,
                     &peerlen);
        if (n < 12) {
            continue;
        }
        __atomic_fetch_add(&m->queries_seen, 1, __ATOMIC_RELAXED);

        /* Decode first QNAME */
        off = 12;
        while (off < (size_t)n) {
            uint8_t llen = req[off++];
            if (llen == 0) {
                break;
            }
            if (off + llen > (size_t)n || qpos + llen + 2 >= sizeof(qname)) {
                off = (size_t)n;
                break;
            }
            if (qpos > 0) {
                qname[qpos++] = '.';
            }
            memcpy(qname + qpos, req + off, llen);
            qpos += llen;
            off += llen;
        }
        qname[qpos] = '\0';
        if (off + 4 > (size_t)n) {
            continue;
        }
        qtype = (uint16_t)(((uint16_t)req[off] << 8) | req[off + 1]);
        off += 4;

        memcpy(resp, req, off);
        wr16(resp + 2, 0x8180);
        wr16(resp + 4, 1);
        wr16(resp + 6, 0);
        wr16(resp + 8, 0);
        wr16(resp + 10, 0);
        rlen = off;

        if (strcmp(qname, "aaaa.example") == 0 && qtype == 1) {
            /* Return NODATA for A so client falls through to AAAA. */
            wr16(resp + 6, 0);
        } else if (strcmp(qname, "aaaa.example") == 0 && qtype == 28) {
            static const uint8_t aaaa[16] = {0x20, 0x01, 0x0d, 0xb8, 0, 0, 0, 0,
                                             0,    0,    0,    0,    0, 0, 0, 0x42};
            wr16(resp + 6, 1);
            resp[rlen++] = 0xC0;
            resp[rlen++] = 0x0C;
            wr16(resp + rlen, 28);
            rlen += 2;
            wr16(resp + rlen, 1);
            rlen += 2;
            wr32(resp + rlen, 120);
            rlen += 4;
            wr16(resp + rlen, 16);
            rlen += 2;
            memcpy(resp + rlen, aaaa, 16);
            rlen += 16;
        } else if (strcmp(qname, "fail.example") == 0) {
            wr16(resp + 2, 0x8183); /* NXDOMAIN */
        } else if (strcmp(qname, "multi.example") == 0 && qtype == 1) {
            static const uint8_t a1[4] = {203, 0, 113, 42};
            static const uint8_t a2[4] = {203, 0, 113, 43};
            const uint8_t *addrs[2] = {a1, a2};
            int k;

            wr16(resp + 6, 2);
            for (k = 0; k < 2; k++) {
                resp[rlen++] = 0xC0;
                resp[rlen++] = 0x0C;
                wr16(resp + rlen, 1);
                rlen += 2;
                wr16(resp + rlen, 1);
                rlen += 2;
                wr32(resp + rlen, 120);
                rlen += 4;
                wr16(resp + rlen, 4);
                rlen += 2;
                memcpy(resp + rlen, addrs[k], 4);
                rlen += 4;
            }
        } else {
            static const uint8_t a[4] = {203, 0, 113, 42};
            wr16(resp + 6, 1);
            resp[rlen++] = 0xC0;
            resp[rlen++] = 0x0C;
            wr16(resp + rlen, 1);
            rlen += 2;
            wr16(resp + rlen, 1);
            rlen += 2;
            wr32(resp + rlen, 120);
            rlen += 4;
            wr16(resp + rlen, 4);
            rlen += 2;
            memcpy(resp + rlen, a, 4);
            rlen += 4;
        }
        if (strcmp(qname, "wrongid.example") == 0 && qtype == 1) {
            /* Stray wrong-ID datagram first, then the real answer. */
            uint8_t save0 = resp[0];
            uint8_t save1 = resp[1];

            resp[0] ^= 0xFF;
            resp[1] ^= 0xFF;
            (void)sendto(m->fd, resp, rlen, 0, (const struct sockaddr *)&peer,
                         peerlen);
            resp[0] = save0;
            resp[1] = save1;
        }
        (void)sendto(m->fd, resp, rlen, 0, (const struct sockaddr *)&peer,
                     peerlen);
    }
    return NULL;
}

static int mock_udp_start(mock_udp_dns_t *m) {
    struct sockaddr_in sin;
    socklen_t slen = sizeof(sin);

    memset(m, 0, sizeof(*m));
    m->fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (m->fd < 0) {
        return -1;
    }
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sin.sin_port = 0;
    if (bind(m->fd, (const struct sockaddr *)&sin, sizeof(sin)) != 0) {
        close(m->fd);
        m->fd = -1;
        return -1;
    }
    if (getsockname(m->fd, (struct sockaddr *)&sin, &slen) != 0) {
        close(m->fd);
        m->fd = -1;
        return -1;
    }
    m->port = ntohs(sin.sin_port);
    if (pthread_create(&m->th, NULL, mock_udp_dns_thread, m) != 0) {
        close(m->fd);
        m->fd = -1;
        return -1;
    }
    return 0;
}

static void mock_udp_stop(mock_udp_dns_t *m) {
    if (m->fd < 0) {
        return;
    }
    __atomic_store_n(&m->stop, 1, __ATOMIC_RELEASE);
    pthread_join(m->th, NULL);
    close(m->fd);
    m->fd = -1;
}

static int doh_alt(const char *hostname, char *ip_out, size_t ip_out_len,
                   void *user) {
    int *calls = (int *)user;
    if (calls) {
        __atomic_fetch_add(calls, 1, __ATOMIC_RELAXED);
    }
    (void)hostname;
    if (ip_out_len < 14) {
        return -1;
    }
    memcpy(ip_out, "198.51.100.77", 14);
    return 0;
}

static int doh_fail(const char *hostname, char *ip_out, size_t ip_out_len,
                    void *user) {
    (void)hostname;
    (void)ip_out;
    (void)ip_out_len;
    (void)user;
    return -EIO;
}

static int doh_bad_ip(const char *hostname, char *ip_out, size_t ip_out_len,
                      void *user) {
    (void)hostname;
    (void)user;
    if (ip_out_len < 8) {
        return -1;
    }
    memcpy(ip_out, "notanip", 8);
    return 0;
}

static void test_udp_doh_and_cache_flush(void) {
    mock_udp_dns_t mock;
    char server_buf[64];
    struct dpicore core;
    dpi_loop_t *loop = NULL;
    dpi_dns_t *dns = NULL;
    pthread_t th;
    resolve_ctx_t ctx;
    int doh_calls = 0;

    T_CHECK_EQ(mock_udp_start(&mock), 0);
    if (mock.fd < 0) {
        return;
    }
    snprintf(server_buf, sizeof(server_buf), "127.0.0.1:%u",
             (unsigned)mock.port);

    memset(&core, 0, sizeof(core));
    pthread_mutex_init(&core.stats_lock, NULL);
    T_CHECK_EQ(dpi_loop_init(&loop), 0);
    core.loop = loop;
    T_CHECK_EQ(pthread_create(&th, NULL, loop_thread, loop), 0);

    T_CHECK_EQ(dpi_dns_create(&core, server_buf, 300, &dns), 0);
    T_CHECK(dns != NULL);

    if (dns) {
        int seen_before;

        /* 1. Custom UDP DNS (non-standard loopback port) resolves A record. */
        ctx_init(&ctx);
        T_CHECK_EQ(dpi_dns_resolve(dns, "mock.example", 443, resolve_cb, &ctx),
                   0);
        T_CHECK_EQ(ctx_wait(&ctx, 5), 0);
        T_CHECK_EQ(ctx.err, 0);
        T_CHECK_EQ(ctx.addr.ss_family, AF_INET);
        T_CHECK_MEM_EQ(&((struct sockaddr_in *)(void *)&ctx.addr)->sin_addr,
                       "\xcb\x00\x71\x2a", 4); /* 203.0.113.42 */
        ctx_destroy(&ctx);

        seen_before = __atomic_load_n(&mock.queries_seen, __ATOMIC_RELAXED);
        T_CHECK_EQ(seen_before, 1);

        /* 2. Second lookup hits cache without hitting UDP server. */
        ctx_init(&ctx);
        T_CHECK_EQ(dpi_dns_resolve(dns, "mock.example", 8443, resolve_cb, &ctx),
                   0);
        T_CHECK_EQ(ctx_wait(&ctx, 5), 0);
        T_CHECK_EQ(ctx.err, 0);
        T_CHECK_EQ(((struct sockaddr_in *)(void *)&ctx.addr)->sin_port,
                   htons(8443));
        ctx_destroy(&ctx);
        T_CHECK_EQ(__atomic_load_n(&mock.queries_seen, __ATOMIC_RELAXED),
                   seen_before);

        /* 3. A NODATA -> AAAA fallback on custom UDP DNS. */
        ctx_init(&ctx);
        T_CHECK_EQ(dpi_dns_resolve(dns, "aaaa.example", 443, resolve_cb, &ctx),
                   0);
        T_CHECK_EQ(ctx_wait(&ctx, 5), 0);
        T_CHECK_EQ(ctx.err, 0);
        T_CHECK_EQ(ctx.addr.ss_family, AF_INET6);
        T_CHECK_EQ(((struct sockaddr_in6 *)(void *)&ctx.addr)
                       ->sin6_addr.s6_addr[15],
                   0x42);
        ctx_destroy(&ctx);

        /* 3b. A wrong-ID datagram ahead of the real answer is dropped and
         * the exchange still succeeds within the same query. */
        ctx_init(&ctx);
        T_CHECK_EQ(dpi_dns_resolve(dns, "wrongid.example", 443, resolve_cb,
                                   &ctx),
                   0);
        T_CHECK_EQ(ctx_wait(&ctx, 5), 0);
        T_CHECK_EQ(ctx.err, 0);
        T_CHECK_MEM_EQ(&((struct sockaddr_in *)(void *)&ctx.addr)->sin_addr,
                       "\xcb\x00\x71\x2a", 4); /* 203.0.113.42 */
        ctx_destroy(&ctx);

        /* 3c. Multiple A records are returned as a candidate list (the
         * tunnel falls back across entries instead of pinning addrs[0]). */
        ctx_init(&ctx);
        T_CHECK_EQ(dpi_dns_resolve(dns, "multi.example", 443, resolve_cb,
                                   &ctx),
                   0);
        T_CHECK_EQ(ctx_wait(&ctx, 5), 0);
        T_CHECK_EQ(ctx.err, 0);
        T_CHECK_EQ(ctx.addr_count, 2);
        T_CHECK_MEM_EQ(&((struct sockaddr_in *)(void *)&ctx.addr)->sin_addr,
                       "\xcb\x00\x71\x2a", 4); /* first: 203.0.113.42 */
        ctx_destroy(&ctx);

        /* 4. Custom UDP DNS NXDOMAIN fails closed (does not leak to system). */
        ctx_init(&ctx);
        T_CHECK_EQ(dpi_dns_resolve(dns, "fail.example", 443, resolve_cb, &ctx),
                   0);
        T_CHECK_EQ(ctx_wait(&ctx, 5), 0);
        T_CHECK(ctx.err != 0);
        ctx_destroy(&ctx);

        /* 5. Switching to DoH flushes cache immediately so mock.example re-resolves! */
        dpi_dns_set_doh(dns, doh_alt, &doh_calls);
        T_CHECK_EQ(dpi_dns_update(dns, "https://1.1.1.1/dns-query", 300), 0);
        ctx_init(&ctx);
        T_CHECK_EQ(dpi_dns_resolve(dns, "mock.example", 443, resolve_cb, &ctx),
                   0);
        T_CHECK_EQ(ctx_wait(&ctx, 5), 0);
        T_CHECK_EQ(ctx.err, 0);
        T_CHECK_EQ(ctx.addr.ss_family, AF_INET);
        T_CHECK_MEM_EQ(&((struct sockaddr_in *)(void *)&ctx.addr)->sin_addr,
                       "\xc6\x33\x64\x4d", 4); /* 198.51.100.77 */
        ctx_destroy(&ctx);
        T_CHECK_EQ(__atomic_load_n(&doh_calls, __ATOMIC_RELAXED), 1);

        /* 6. DoH failure fails closed even for "localhost" (no system leak). */
        dpi_dns_set_doh(dns, doh_fail, NULL);
        ctx_init(&ctx);
        T_CHECK_EQ(dpi_dns_resolve(dns, "localhost", 80, resolve_cb, &ctx), 0);
        T_CHECK_EQ(ctx_wait(&ctx, 5), 0);
        T_CHECK(ctx.err != 0);
        ctx_destroy(&ctx);

        /* 7. DoH returning invalid IP fails closed. */
        dpi_dns_set_doh(dns, doh_bad_ip, NULL);
        ctx_init(&ctx);
        T_CHECK_EQ(dpi_dns_resolve(dns, "localhost", 80, resolve_cb, &ctx), 0);
        T_CHECK_EQ(ctx_wait(&ctx, 5), 0);
        T_CHECK(ctx.err != 0);
        ctx_destroy(&ctx);

        /* 8. DoH URL configured without callback fails closed. */
        dpi_dns_set_doh(dns, NULL, NULL);
        ctx_init(&ctx);
        T_CHECK_EQ(dpi_dns_resolve(dns, "localhost", 80, resolve_cb, &ctx), 0);
        T_CHECK_EQ(ctx_wait(&ctx, 5), 0);
        T_CHECK(ctx.err != 0);
        ctx_destroy(&ctx);

        /* 9. Explicit cache flush resets cache. */
        dpi_dns_set_doh(dns, doh_alt, &doh_calls);
        ctx_init(&ctx);
        T_CHECK_EQ(dpi_dns_resolve(dns, "cached.example", 443, resolve_cb, &ctx),
                   0);
        T_CHECK_EQ(ctx_wait(&ctx, 5), 0);
        T_CHECK_EQ(ctx.err, 0);
        ctx_destroy(&ctx);
        dpi_dns_flush_cache(dns);
        ctx_init(&ctx);
        T_CHECK_EQ(dpi_dns_resolve(dns, "cached.example", 443, resolve_cb, &ctx),
                   0);
        T_CHECK_EQ(ctx_wait(&ctx, 5), 0);
        T_CHECK_EQ(ctx.err, 0);
        ctx_destroy(&ctx);
        T_CHECK_EQ(__atomic_load_n(&doh_calls, __ATOMIC_RELAXED), 3);

        dpi_dns_destroy(dns);
    }

    dpi_loop_stop(loop);
    pthread_join(th, NULL);
    dpi_loop_free(loop);
    pthread_mutex_destroy(&core.stats_lock);
    mock_udp_stop(&mock);
}

static void test_engine_dns_update(void) {
    dpi_config_t cfg;
    dpicore_t *core = NULL;

    dpi_config_default(&cfg);
    cfg.http_port = 0;
    cfg.socks_port = 0;
    cfg.pac_port = 0;
    cfg.enable_http = false;
    cfg.enable_socks = false;
    cfg.enable_pac = false;
    dpi_config_set_dns_server(&cfg, "https://1.1.1.1/dns-query");

    core = dpicore_create(&cfg, NULL, NULL);
    T_CHECK(core != NULL);
    if (!core) {
        return;
    }
    dpicore_set_doh_callback(core, doh_fake, NULL);
    T_CHECK_EQ(dpicore_start(core), 0);

    dpi_config_set_dns_server(&cfg, "208.67.222.222:443");
    T_CHECK_EQ(dpicore_update_config(core, &cfg), 0);
    dpicore_flush_dns_cache(core);

    dpi_config_set_dns_server(&cfg, "https://8.8.8.8/dns-query");
    T_CHECK_EQ(dpicore_update_config(core, &cfg), 0);

    T_CHECK_EQ(dpicore_stop(core), 0);
    dpicore_destroy(core);
}

int test_dns_suite(void) {
    int before = g_failures;

    T_SUITE_BEGIN("dns");
    test_codec();
    test_parse();
    test_classify();
    test_wire_helpers();
    test_resolver();
    test_resolver_coalesce();
    test_udp_doh_and_cache_flush();
    test_engine_dns_update();
    return g_failures - before;
}
