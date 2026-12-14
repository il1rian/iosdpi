/*
 * dns.c - asynchronous resolver: literal fast path, TTL cache, worker pool,
 * RFC 1035 UDP client and optional DoH hook.
 *
 * Threading: dpi_dns_resolve() may be called from the loop thread. Accepted
 * worker completions are posted as allocation-free loop tasks; loop shutdown
 * discards queued callbacks but runs their cleanup hooks. Workers block on
 * their own queue; the cache uses a lock order of resolver lock then cache lock.
 */
#define _GNU_SOURCE 1
#include "internal.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define DNS_WORKERS 8
#define DNS_CACHE_BUCKETS 256
#define DNS_CACHE_MAX 1024
#define DNS_QUEUE_MAX 256
#define DNS_UDP_TIMEOUT_MS 1200
#define DNS_UDP_RETRANSMIT_MS 400
#define DNS_UDP_WRONG_ID_GRACE_MS 250
#define DNS_NEGATIVE_TTL_MS 10000
#define DNS_UDP_BUF 2048

typedef struct dns_cache_entry {
    struct dns_cache_entry *next;
    char *host;
    dpi_addr_list_t addrs;
    int err; /* 0 = positive entry, <0 = short-lived negative entry */
    uint64_t expires_ms;
} dns_cache_entry_t;

/* One coalesced waiter attached to an in-flight job (same host requested
 * again before the first lookup finished). Ports differ per waiter. */
typedef struct dns_waiter {
    struct dns_waiter *next;
    dpi_resolve_cb cb;
    void *user;
    uint16_t port;
} dns_waiter_t;

typedef struct dns_job {
    struct dns_job *next;          /* worker queue */
    struct dns_job *inflight_next; /* dpi_dns inflight list */
    char *host;
    uint16_t port;
    dpi_resolve_cb cb;
    void *user;
    dns_waiter_t *waiters;
    uint64_t gen; /* cache generation when enqueued (coalescing guard) */
    dpi_loop_task_t completion_task;
    int result_err;
    dpi_addr_list_t result_addrs; /* port == job->port applied */
} dns_job_t;

typedef struct dns_completion {
    dpi_resolve_cb cb;
    void *user;
    int err;
    dpi_addr_list_t addrs;
} dns_completion_t;

struct dpi_dns {
    struct dpicore *core;
    dpi_loop_t *loop;

    pthread_mutex_t lock;
    pthread_cond_t cond;
    dns_job_t *head;
    dns_job_t *tail;
    dns_job_t *inflight;
    size_t qlen;
    int stopping;
    pthread_t workers[DNS_WORKERS];
    int nworkers;

    pthread_mutex_t cache_lock;
    dns_cache_entry_t *cache[DNS_CACHE_BUCKETS];
    size_t cache_count;
    uint64_t cache_gen;
    uint16_t cache_ttl_sec;

    int has_server;
    int is_doh_url;
    char server_str[DPI_MAX_DNS_SERVER];
    struct sockaddr_storage server;
    socklen_t server_len;

    dpi_doh_fn doh_fn;
    void *doh_user;
};

typedef struct dns_snapshot {
    int has_server;
    int is_doh_url;
    char server_str[DPI_MAX_DNS_SERVER];
    struct sockaddr_storage server;
    socklen_t server_len;
    dpi_doh_fn doh_fn;
    void *doh_user;
    uint16_t cache_ttl_sec;
} dns_snapshot_t;

/* ------------------------------------------------------------------ */
/* Small helpers                                                      */
/* ------------------------------------------------------------------ */

static uint16_t rd_u16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t rd_u32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static uint32_t host_hash(const char *s) {
    uint32_t h = 2166136261u;
    while (*s) {
        unsigned char c = (unsigned char)*s++;
        if (c >= 'A' && c <= 'Z') {
            c = (unsigned char)(c + ('a' - 'A'));
        }
        h ^= c;
        h *= 16777619u;
    }
    return h;
}

static bool host_equal(const char *a, const char *b) {
    while (*a && *b) {
        unsigned char ca = (unsigned char)*a++;
        unsigned char cb = (unsigned char)*b++;
        if (ca >= 'A' && ca <= 'Z') {
            ca = (unsigned char)(ca + ('a' - 'A'));
        }
        if (cb >= 'A' && cb <= 'Z') {
            cb = (unsigned char)(cb + ('a' - 'A'));
        }
        if (ca != cb) {
            return false;
        }
    }
    return *a == '\0' && *b == '\0';
}

static socklen_t family_len(int family) {
    if (family == AF_INET) {
        return (socklen_t)sizeof(struct sockaddr_in);
    }
    if (family == AF_INET6) {
        return (socklen_t)sizeof(struct sockaddr_in6);
    }
    return 0;
}

static void set_port(struct sockaddr_storage *ss, uint16_t port) {
    if (ss->ss_family == AF_INET) {
        ((struct sockaddr_in *)(void *)ss)->sin_port = htons(port);
    } else if (ss->ss_family == AF_INET6) {
        ((struct sockaddr_in6 *)(void *)ss)->sin6_port = htons(port);
    }
}

static int literal_addr(const char *host, uint16_t port,
                        struct sockaddr_storage *ss, socklen_t *slen) {
    struct sockaddr_in sin;
    struct sockaddr_in6 sin6;

    memset(&sin, 0, sizeof(sin));
    if (inet_pton(AF_INET, host, &sin.sin_addr) == 1) {
        sin.sin_family = AF_INET;
        sin.sin_port = htons(port);
        memset(ss, 0, sizeof(*ss));
        memcpy(ss, &sin, sizeof(sin));
        *slen = (socklen_t)sizeof(sin);
        return 0;
    }
    memset(&sin6, 0, sizeof(sin6));
    if (inet_pton(AF_INET6, host, &sin6.sin6_addr) == 1) {
        sin6.sin6_family = AF_INET6;
        sin6.sin6_port = htons(port);
        memset(ss, 0, sizeof(*ss));
        memcpy(ss, &sin6, sizeof(sin6));
        *slen = (socklen_t)sizeof(sin6);
        return 0;
    }
    return -1;
}

static int parse_port_strict(const char *s, size_t len, uint16_t *out) {
    unsigned long v = 0;
    size_t i;

    if (!s || len == 0) {
        return -1;
    }
    for (i = 0; i < len; i++) {
        if (s[i] < '0' || s[i] > '9') {
            return -1;
        }
        v = v * 10u + (unsigned long)(s[i] - '0');
        if (v > 65535u) {
            return -1;
        }
    }
    if (v == 0) {
        return -1;
    }
    *out = (uint16_t)v;
    return 0;
}

static int ascii_strncaseeq(const char *a, const char *b, size_t n) {
    size_t i;

    for (i = 0; i < n; i++) {
        unsigned char ca = (unsigned char)a[i];
        unsigned char cb = (unsigned char)b[i];
        if (ca == '\0' || cb == '\0') {
            return 0;
        }
        if (ca >= 'A' && ca <= 'Z') {
            ca = (unsigned char)(ca + ('a' - 'A'));
        }
        if (cb >= 'A' && cb <= 'Z') {
            cb = (unsigned char)(cb + ('a' - 'A'));
        }
        if (ca != cb) {
            return 0;
        }
    }
    return 1;
}

/* Parse "ip", "ip:port", "[v6]" or "[v6]:port" (default port 53). */
static int parse_server(const char *s, struct sockaddr_storage *ss,
                        socklen_t *slen) {
    char host[64];
    uint16_t port = 53;
    size_t hlen;
    const char *p;
    const char *colon;
    int colons = 0;

    memset(ss, 0, sizeof(*ss));
    *slen = 0;
    if (!s || !*s) {
        return -1;
    }

    if (s[0] == '[') {
        const char *close = strchr(s + 1, ']');
        if (!close) {
            return -1;
        }
        hlen = (size_t)(close - (s + 1));
        if (hlen == 0 || hlen >= sizeof(host)) {
            return -1;
        }
        memcpy(host, s + 1, hlen);
        host[hlen] = '\0';
        if (close[1] == ':') {
            if (parse_port_strict(close + 2, strlen(close + 2), &port) != 0) {
                return -1;
            }
        } else if (close[1] != '\0') {
            return -1;
        }
        {
            struct sockaddr_in6 *sin6 = (struct sockaddr_in6 *)(void *)ss;
            if (inet_pton(AF_INET6, host, &sin6->sin6_addr) != 1) {
                return -1;
            }
            sin6->sin6_family = AF_INET6;
            sin6->sin6_port = htons(port);
            *slen = (socklen_t)sizeof(*sin6);
            return 0;
        }
    }

    for (p = s; *p; p++) {
        if (*p == ':') {
            colons++;
        }
    }
    if (colons == 1) {
        colon = strchr(s, ':');
        hlen = (size_t)(colon - s);
        if (hlen == 0 || hlen >= sizeof(host)) {
            return -1;
        }
        memcpy(host, s, hlen);
        host[hlen] = '\0';
        if (parse_port_strict(colon + 1, strlen(colon + 1), &port) != 0) {
            return -1;
        }
        {
            struct sockaddr_in *sin = (struct sockaddr_in *)(void *)ss;
            if (inet_pton(AF_INET, host, &sin->sin_addr) == 1) {
                sin->sin_family = AF_INET;
                sin->sin_port = htons(port);
                *slen = (socklen_t)sizeof(*sin);
                return 0;
            }
        }
        return -1;
    }

    hlen = strlen(s);
    if (hlen == 0 || hlen >= sizeof(host)) {
        return -1;
    }
    memcpy(host, s, hlen);
    host[hlen] = '\0';

    {
        struct sockaddr_in *sin = (struct sockaddr_in *)(void *)ss;
        if (inet_pton(AF_INET, host, &sin->sin_addr) == 1) {
            sin->sin_family = AF_INET;
            sin->sin_port = htons(port);
            *slen = (socklen_t)sizeof(*sin);
            return 0;
        }
    }
    {
        struct sockaddr_in6 *sin6 = (struct sockaddr_in6 *)(void *)ss;
        if (inet_pton(AF_INET6, host, &sin6->sin6_addr) == 1) {
            sin6->sin6_family = AF_INET6;
            sin6->sin6_port = htons(port);
            *slen = (socklen_t)sizeof(*sin6);
            return 0;
        }
    }
    return -1;
}

static int validate_doh_url(const char *s) {
    const char *rest;
    const char *auth_end;
    const char *p;
    size_t len;
    size_t alen;

    if (!s || !ascii_strncaseeq(s, "https://", 8)) {
        return -1;
    }
    len = strlen(s);
    if (len <= 8 || len >= DPI_MAX_DNS_SERVER) {
        return -1;
    }
    for (p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c <= 0x20 || c >= 0x7f) {
            return -1;
        }
    }

    rest = s + 8;
    auth_end = rest;
    while (*auth_end && *auth_end != '/' && *auth_end != '?' &&
           *auth_end != '#') {
        if (*auth_end == '@') {
            return -1;
        }
        auth_end++;
    }
    alen = (size_t)(auth_end - rest);
    if (alen == 0) {
        return -1;
    }

    if (rest[0] == '[') {
        const char *close = memchr(rest + 1, ']', alen - 1);
        char v6[64];
        size_t v6len;
        struct in6_addr addr6;

        if (!close) {
            return -1;
        }
        v6len = (size_t)(close - (rest + 1));
        if (v6len == 0 || v6len >= sizeof(v6)) {
            return -1;
        }
        memcpy(v6, rest + 1, v6len);
        v6[v6len] = '\0';
        if (inet_pton(AF_INET6, v6, &addr6) != 1) {
            return -1;
        }
        if (close + 1 != auth_end) {
            uint16_t port = 0;
            if (close[1] != ':' ||
                parse_port_strict(close + 2,
                                  (size_t)(auth_end - (close + 2)), &port) != 0) {
                return -1;
            }
        }
        return 0;
    }

    {
        const char *colon = NULL;
        int colons = 0;
        size_t host_len;

        for (p = rest; p < auth_end; p++) {
            if (*p == ':') {
                colons++;
                colon = p;
            }
        }
        if (colons > 1) {
            return -1;
        }
        if (colons == 1) {
            uint16_t port = 0;
            host_len = (size_t)(colon - rest);
            if (host_len == 0 ||
                parse_port_strict(colon + 1,
                                  (size_t)(auth_end - (colon + 1)), &port) != 0) {
                return -1;
            }
        } else {
            host_len = alen;
        }
        if (host_len == 0 || rest[0] == '.') {
            return -1;
        }
        for (p = rest; p < rest + host_len; p++) {
            unsigned char c = (unsigned char)*p;
            bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      (c >= '0' && c <= '9') || c == '-' || c == '.';
            if (!ok) {
                return -1;
            }
            if (c == '.' && (p + 1 < rest + host_len) && p[1] == '.') {
                return -1;
            }
        }
    }
    return 0;
}

dpi_dns_kind_t dpi_dns_classify_server(const char *server) {
    struct sockaddr_storage ss;
    socklen_t slen = 0;

    if (server == NULL || server[0] == '\0') {
        return DPI_DNS_SYSTEM;
    }
    if (strlen(server) >= DPI_MAX_DNS_SERVER) {
        return DPI_DNS_INVALID;
    }
    if (ascii_strncaseeq(server, "https://", 8)) {
        return validate_doh_url(server) == 0 ? DPI_DNS_DOH : DPI_DNS_INVALID;
    }
    if (parse_server(server, &ss, &slen) == 0) {
        return DPI_DNS_UDP;
    }
    return DPI_DNS_INVALID;
}

/* ------------------------------------------------------------------ */
/* RFC 1035 wire codec                                                */
/* ------------------------------------------------------------------ */

static int build_query_type(const char *host, uint16_t id, uint16_t qtype,
                            uint8_t *out, size_t cap, size_t *out_len) {
    size_t hlen;
    size_t off;
    size_t label_start;
    size_t name_len = 0;
    size_t i;

    if (!host || !out || !out_len) {
        return -EINVAL;
    }
    hlen = strlen(host);
    if (hlen == 0 || hlen > 253) {
        return -EINVAL;
    }
    if (host[hlen - 1] == '.') {
        hlen--;
    }
    if (hlen == 0) {
        return -EINVAL;
    }
    if (cap < 12) {
        return -EMSGSIZE;
    }

    out[0] = (uint8_t)(id >> 8);
    out[1] = (uint8_t)(id & 0xFF);
    out[2] = 0x01; /* RD */
    out[3] = 0x00;
    out[4] = 0x00;
    out[5] = 0x01; /* QDCOUNT */
    out[6] = 0x00;
    out[7] = 0x00;
    out[8] = 0x00;
    out[9] = 0x00;
    out[10] = 0x00;
    out[11] = 0x00;

    off = 12;
    label_start = 0;
    for (i = 0; i <= hlen; i++) {
        if (i == hlen || host[i] == '.') {
            size_t llen = i - label_start;
            if (llen == 0 || llen > 63) {
                return -EINVAL;
            }
            if (name_len + 1 + llen + 1 > 255) {
                return -EINVAL;
            }
            if (off + 1 + llen > cap) {
                return -EMSGSIZE;
            }
            out[off++] = (uint8_t)llen;
            memcpy(out + off, host + label_start, llen);
            off += llen;
            name_len += 1 + llen;
            label_start = i + 1;
        }
    }
    if (off + 1 > cap) {
        return -EMSGSIZE;
    }
    out[off++] = 0;
    if (off + 4 > cap) {
        return -EMSGSIZE;
    }
    out[off++] = (uint8_t)(qtype >> 8);
    out[off++] = (uint8_t)(qtype & 0xFF);
    out[off++] = 0x00;
    out[off++] = 0x01; /* QCLASS IN */
    *out_len = off;
    return 0;
}

int dpi_dns_build_query_type(const char *host, uint16_t id, uint16_t qtype,
                             uint8_t *out, size_t cap, size_t *out_len) {
    if (qtype == 0) {
        return -EINVAL;
    }
    return build_query_type(host, id, qtype, out, cap, out_len);
}

int dpi_dns_build_query(const char *host, uint16_t id, uint8_t *out,
                        size_t cap, size_t *out_len) {
    return build_query_type(host, id, 1, out, cap, out_len);
}

/*
 * Advance past a possibly-compressed name.  Pointers must point strictly
 * backwards and the number of jumps is bounded, so loops terminate.
 */
static int name_advance(const uint8_t *pkt, size_t len, size_t *off) {
    size_t cur = *off;
    size_t ret = 0;
    size_t name_len = 0;
    unsigned jumps = 0;
    bool jumped = false;

    for (;;) {
        uint8_t b;

        if (cur >= len) {
            return -EPROTO;
        }
        b = pkt[cur];
        if ((b & 0xC0) == 0xC0) {
            size_t ptr;
            if (cur + 1 >= len) {
                return -EPROTO;
            }
            ptr = ((size_t)(b & 0x3F) << 8) | (size_t)pkt[cur + 1];
            if (ptr >= cur) {
                return -EPROTO; /* must be strictly backwards */
            }
            if (++jumps > 128) {
                return -EPROTO;
            }
            if (!jumped) {
                ret = cur + 2;
                jumped = true;
            }
            cur = ptr;
            continue;
        }
        if ((b & 0xC0) != 0) {
            return -EPROTO;
        }
        if (b == 0) {
            if (!jumped) {
                ret = cur + 1;
            }
            break;
        }
        if (cur + 1 + (size_t)b > len) {
            return -EPROTO;
        }
        name_len += 1 + (size_t)b;
        if (name_len > 255) {
            return -EPROTO;
        }
        cur += 1 + (size_t)b;
    }
    *off = ret;
    return 0;
}

static int parse_answer_internal(const uint8_t *pkt, size_t len,
                                 uint16_t expect_id,
                                 struct sockaddr_storage *out,
                                 size_t *out_count, uint32_t *min_ttl) {
    size_t cap;
    size_t found = 0;
    size_t off = 12;
    uint16_t qd;
    uint16_t an;
    uint16_t i;
    uint32_t ttl_min = 0;
    bool have_ttl = false;

    if (!pkt || !out_count) {
        return -EINVAL;
    }
    cap = *out_count;
    *out_count = 0;
    if (min_ttl) {
        *min_ttl = 0;
    }
    if (len < 12) {
        return -EPROTO;
    }
    if (rd_u16(pkt) != expect_id) {
        return -EPROTO;
    }
    if ((pkt[2] & 0x80) == 0) {
        return -EPROTO; /* not a response */
    }
    if ((pkt[3] & 0x0F) != 0) {
        return -EPROTO; /* RCODE != NOERROR */
    }
    qd = rd_u16(pkt + 4);
    an = rd_u16(pkt + 6);

    for (i = 0; i < qd; i++) {
        if (name_advance(pkt, len, &off) != 0) {
            return -EPROTO;
        }
        if (len - off < 4) {
            return -EPROTO;
        }
        off += 4;
    }

    for (i = 0; i < an; i++) {
        uint16_t type;
        uint16_t cls;
        uint32_t ttl;
        uint16_t rdlen;

        if (name_advance(pkt, len, &off) != 0) {
            return -EPROTO;
        }
        if (len - off < 10) {
            return -EPROTO;
        }
        type = rd_u16(pkt + off);
        cls = rd_u16(pkt + off + 2);
        ttl = rd_u32(pkt + off + 4);
        rdlen = rd_u16(pkt + off + 8);
        off += 10;
        if ((size_t)rdlen > len - off) {
            return -EPROTO;
        }

        if (cls == 1 && type == 1 && rdlen == 4) {
            if (found < cap && out) {
                struct sockaddr_in *sin = (struct sockaddr_in *)(void *)&out[found];
                memset(sin, 0, sizeof(*sin));
                sin->sin_family = AF_INET;
                memcpy(&sin->sin_addr, pkt + off, 4);
            }
            found++;
            if (!have_ttl || ttl < ttl_min) {
                ttl_min = ttl;
                have_ttl = true;
            }
        } else if (cls == 1 && type == 28 && rdlen == 16) {
            if (found < cap && out) {
                struct sockaddr_in6 *sin6 =
                    (struct sockaddr_in6 *)(void *)&out[found];
                memset(sin6, 0, sizeof(*sin6));
                sin6->sin6_family = AF_INET6;
                memcpy(&sin6->sin6_addr, pkt + off, 16);
            }
            found++;
            if (!have_ttl || ttl < ttl_min) {
                ttl_min = ttl;
                have_ttl = true;
            }
        }
        off += rdlen;
    }

    *out_count = found < cap ? found : cap;
    if (min_ttl && have_ttl) {
        *min_ttl = ttl_min;
    }
    return 0;
}

int dpi_dns_parse_answer(const uint8_t *pkt, size_t len, uint16_t expect_id,
                         struct sockaddr_storage *out, size_t *out_count) {
    return parse_answer_internal(pkt, len, expect_id, out, out_count, NULL);
}

int dpi_dns_parse_answer_ip(const uint8_t *pkt, size_t len, uint16_t expect_id,
                            char *ip_out, size_t ip_out_cap) {
    struct sockaddr_storage addrs[4];
    size_t count = 4;
    int rc;

    if (!pkt || !ip_out || ip_out_cap == 0) {
        return -EINVAL;
    }
    ip_out[0] = '\0';
    rc = parse_answer_internal(pkt, len, expect_id, addrs, &count, NULL);
    if (rc != 0) {
        return rc;
    }
    if (count == 0) {
        return -ENOENT;
    }
    if (addrs[0].ss_family == AF_INET) {
        const struct sockaddr_in *sin =
            (const struct sockaddr_in *)(const void *)&addrs[0];
        if (!inet_ntop(AF_INET, &sin->sin_addr, ip_out, (socklen_t)ip_out_cap)) {
            return -ENOSPC;
        }
        return 0;
    }
    if (addrs[0].ss_family == AF_INET6) {
        const struct sockaddr_in6 *sin6 =
            (const struct sockaddr_in6 *)(const void *)&addrs[0];
        if (!inet_ntop(AF_INET6, &sin6->sin6_addr, ip_out,
                       (socklen_t)ip_out_cap)) {
            return -ENOSPC;
        }
        return 0;
    }
    return -EPROTO;
}

/* ------------------------------------------------------------------ */
/* Cache                                                              */
/* ------------------------------------------------------------------ */

static void cache_prune_locked(dpi_dns_t *dns, uint64_t now) {
    size_t b;

    for (b = 0; b < DNS_CACHE_BUCKETS; b++) {
        dns_cache_entry_t **pp = &dns->cache[b];
        while (*pp) {
            dns_cache_entry_t *e = *pp;
            if (e->expires_ms <= now) {
                *pp = e->next;
                free(e->host);
                free(e);
                dns->cache_count--;
            } else {
                pp = &e->next;
            }
        }
    }
}

static bool cache_get(dpi_dns_t *dns, const char *host,
                      dpi_addr_list_t *list, int *err_out) {
    uint32_t h = host_hash(host) & (DNS_CACHE_BUCKETS - 1);
    uint64_t now = dpi_now_ms();
    dns_cache_entry_t **pp;
    bool hit = false;

    /* Serialize cache reads with resolver changes and cache flushes. */
    pthread_mutex_lock(&dns->lock);
    pthread_mutex_lock(&dns->cache_lock);
    pp = &dns->cache[h];
    while (*pp) {
        dns_cache_entry_t *e = *pp;
        if (host_equal(e->host, host)) {
            if (e->expires_ms <= now) {
                *pp = e->next;
                free(e->host);
                free(e);
                dns->cache_count--;
                break;
            }
            if (list) {
                *list = e->addrs;
            }
            if (err_out) {
                *err_out = e->err;
            }
            hit = true;
            break;
        }
        pp = &e->next;
    }
    pthread_mutex_unlock(&dns->cache_lock);
    pthread_mutex_unlock(&dns->lock);
    return hit;
}

static void cache_put(dpi_dns_t *dns, const char *host,
                      const dpi_addr_list_t *list, int err,
                      uint32_t answer_ttl, uint16_t cache_ttl_sec,
                      uint64_t expected_gen) {
    uint32_t h;
    uint64_t ttl_ms;
    uint64_t now;
    dns_cache_entry_t *e;
    char *copy;

    if (!host || !*host) {
        return;
    }
    if (err == 0 && (list == NULL || list->count == 0)) {
        return;
    }
    if (err != 0) {
        /* Failures are cached only briefly: a dead tracker domain must not
         * re-consume a worker at full timeout cost on every Safari retry,
         * but a transient outage must not stick for the positive TTL. */
        ttl_ms = DNS_NEGATIVE_TTL_MS;
    } else {
        ttl_ms = (uint64_t)cache_ttl_sec * 1000u;
        if (answer_ttl > 0) {
            uint64_t at = (uint64_t)answer_ttl * 1000u;
            if (at < ttl_ms) {
                ttl_ms = at;
            }
        }
    }
    if (ttl_ms == 0) {
        return;
    }
    now = dpi_now_ms();
    h = host_hash(host) & (DNS_CACHE_BUCKETS - 1);
    copy = strdup(host);
    if (!copy) {
        return;
    }

    /* Resolver configuration and generation are snapshotted under lock.
     * Hold the same lock through insertion so an update cannot interleave
     * between generation validation and cache publication. Lock order is
     * always dns->lock followed by cache_lock. */
    pthread_mutex_lock(&dns->lock);
    if (dns->cache_gen != expected_gen) {
        pthread_mutex_unlock(&dns->lock);
        free(copy);
        return;
    }
    pthread_mutex_lock(&dns->cache_lock);
    for (e = dns->cache[h]; e; e = e->next) {
        if (host_equal(e->host, host)) {
            memset(&e->addrs, 0, sizeof(e->addrs));
            if (err == 0 && list != NULL) {
                e->addrs = *list;
            }
            e->err = err;
            e->expires_ms = now + ttl_ms;
            pthread_mutex_unlock(&dns->cache_lock);
            pthread_mutex_unlock(&dns->lock);
            free(copy);
            return;
        }
    }
    if (dns->cache_count >= DNS_CACHE_MAX) {
        cache_prune_locked(dns, now);
    }
    if (dns->cache_count >= DNS_CACHE_MAX) {
        pthread_mutex_unlock(&dns->cache_lock);
        pthread_mutex_unlock(&dns->lock);
        free(copy);
        return;
    }
    e = (dns_cache_entry_t *)calloc(1, sizeof(*e));
    if (!e) {
        pthread_mutex_unlock(&dns->cache_lock);
        pthread_mutex_unlock(&dns->lock);
        free(copy);
        return;
    }
    e->host = copy;
    memset(&e->addrs, 0, sizeof(e->addrs));
    if (err == 0 && list != NULL) {
        e->addrs = *list;
    }
    e->err = err;
    e->expires_ms = now + ttl_ms;
    e->next = dns->cache[h];
    dns->cache[h] = e;
    dns->cache_count++;
    pthread_mutex_unlock(&dns->cache_lock);
    pthread_mutex_unlock(&dns->lock);
}

static void cache_clear_with_dns_lock(dpi_dns_t *dns) {
    size_t b;

    pthread_mutex_lock(&dns->cache_lock);
    for (b = 0; b < DNS_CACHE_BUCKETS; b++) {
        dns_cache_entry_t *e = dns->cache[b];
        while (e) {
            dns_cache_entry_t *next = e->next;
            free(e->host);
            free(e);
            e = next;
        }
        dns->cache[b] = NULL;
    }
    dns->cache_count = 0;
    dns->cache_gen++;
    pthread_mutex_unlock(&dns->cache_lock);
}

void dpi_dns_flush_cache(dpi_dns_t *dns) {
    if (dns == NULL) {
        return;
    }
    pthread_mutex_lock(&dns->lock);
    cache_clear_with_dns_lock(dns);
    pthread_mutex_unlock(&dns->lock);
}

/* ------------------------------------------------------------------ */
/* Loop completion                                                    */
/* ------------------------------------------------------------------ */

static void addr_list_set_port(dpi_addr_list_t *list, uint16_t port) {
    size_t i;

    if (list == NULL) {
        return;
    }
    for (i = 0; i < list->count && i < DPI_MAX_RESOLVED_ADDRS; i++) {
        set_port(&list->addrs[i], port);
    }
}

static void completion_run(void *p) {
    dns_completion_t *c = (dns_completion_t *)p;
    c->cb(c->user, c->err, c->err == 0 ? &c->addrs : NULL);
}

static void completion_free(void *p) {
    free(p);
}

static void dns_job_free(void *p) {
    dns_job_t *job = (dns_job_t *)p;
    if (job != NULL) {
        dns_waiter_t *w = job->waiters;
        while (w != NULL) {
            dns_waiter_t *next = w->next;
            free(w);
            w = next;
        }
        free(job->host);
        free(job);
    }
}

static void dns_job_completion_run(void *p) {
    dns_job_t *job = (dns_job_t *)p;
    const dpi_addr_list_t *list =
        job->result_err == 0 ? &job->result_addrs : NULL;
    dns_waiter_t *w;

    job->cb(job->user, job->result_err, list);
    for (w = job->waiters; w != NULL; w = w->next) {
        if (job->result_err == 0) {
            dpi_addr_list_t copy = job->result_addrs;
            addr_list_set_port(&copy, w->port);
            w->cb(w->user, 0, &copy);
        } else {
            w->cb(w->user, job->result_err, NULL);
        }
    }
}

static int post_job_result(dpi_dns_t *dns, dns_job_t *job, int err,
                           const dpi_addr_list_t *list) {
    job->result_err = err;
    memset(&job->result_addrs, 0, sizeof(job->result_addrs));
    if (err == 0) {
        if (list == NULL || list->count == 0 ||
            list->count > DPI_MAX_RESOLVED_ADDRS) {
            job->result_err = -EINVAL;
        } else {
            job->result_addrs = *list;
        }
    }
    job->completion_task.cb = dns_job_completion_run;
    job->completion_task.user = job;
    job->completion_task.cleanup = dns_job_free;
    return dpi_loop_post_task(dns->loop, &job->completion_task);
}

static int post_result(dpi_dns_t *dns, dpi_resolve_cb cb, void *user, int err,
                       const dpi_addr_list_t *list) {
    dns_completion_t *c = (dns_completion_t *)calloc(1, sizeof(*c));

    if (!c) {
        return -ENOMEM;
    }
    c->cb = cb;
    c->user = user;
    c->err = err;
    if (err == 0) {
        if (!list || list->count == 0 ||
            list->count > DPI_MAX_RESOLVED_ADDRS) {
            c->err = -EINVAL;
        } else {
            c->addrs = *list;
        }
    }
    if (dpi_loop_post_cleanup(dns->loop, completion_run, c,
                               completion_free) != 0) {
        free(c);
        return -ECANCELED;
    }
    return 0;
}

/* Detach `job` from the inflight list and snapshot its waiter list.
 * Called by the finishing worker before the result is posted, so no new
 * waiter can attach after the snapshot (later lookups hit the cache-entry
 * published before posting, or start a fresh job). */
static void job_finish_detach(dpi_dns_t *dns, dns_job_t *job) {
    dns_job_t **pp;

    pthread_mutex_lock(&dns->lock);
    pp = &dns->inflight;
    while (*pp != NULL) {
        if (*pp == job) {
            *pp = job->inflight_next;
            break;
        }
        pp = &(*pp)->inflight_next;
    }
    job->inflight_next = NULL;
    pthread_mutex_unlock(&dns->lock);
}

/* ------------------------------------------------------------------ */
/* UDP DNS client                                                     */
/* ------------------------------------------------------------------ */

static uint16_t random_id(void) {
    static _Thread_local uint32_t state;
    uint32_t x;

    if (state == 0) {
        state = (uint32_t)dpi_now_ms() ^ (uint32_t)getpid() ^
                (uint32_t)(uintptr_t)&state;
        if (state == 0) {
            state = 0x9e3779b9u;
        }
    }
    x = state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    state = x ? x : 0x9e3779b9u;
    return (uint16_t)(state >> 8);
}

static int udp_exchange(const struct sockaddr_storage *server,
                        socklen_t server_len, const char *host, uint16_t qtype,
                        uint8_t *resp, size_t *resp_len, uint16_t *resp_id) {
    int fd;
    uint8_t query[512];
    size_t qlen = 0;
    uint16_t id = random_id();
    uint64_t deadline;
    struct pollfd pfd;

    fd = socket(server->ss_family, SOCK_DGRAM, 0);
    if (fd < 0) {
        return -errno;
    }
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
    if (connect(fd, (const struct sockaddr *)server, server_len) != 0) {
        int e = errno;
        close(fd);
        return -e;
    }
    if (build_query_type(host, id, qtype, query, sizeof(query), &qlen) != 0) {
        close(fd);
        return -EINVAL;
    }
    if (send(fd, query, qlen, 0) != (ssize_t)qlen) {
        int e = errno;
        close(fd);
        return -e;
    }

    deadline = dpi_now_ms() + DNS_UDP_TIMEOUT_MS;
    {
        uint64_t retransmit_at = dpi_now_ms() + DNS_UDP_RETRANSMIT_MS;
        uint64_t first_wrong_id_ms = 0;
        int wrong_id_count = 0;
        int retransmitted = 0;

        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        for (;;) {
            uint64_t now = dpi_now_ms();
            uint64_t wake_at = deadline;
            int pr;
            ssize_t r;

            if (!retransmitted && retransmit_at < wake_at) {
                wake_at = retransmit_at;
            }
            if (first_wrong_id_ms != 0) {
                uint64_t grace_end = first_wrong_id_ms +
                                     DNS_UDP_WRONG_ID_GRACE_MS;
                if (grace_end < wake_at) {
                    wake_at = grace_end;
                }
            }
            if (now >= wake_at) {
                if (first_wrong_id_ms != 0 &&
                    now >= first_wrong_id_ms + DNS_UDP_WRONG_ID_GRACE_MS) {
                    /* A mismatched (likely injected/spoofed) answer arrived
                     * but ours did not follow within a short grace: fail
                     * this qtype as a parse error so the caller tries the
                     * next qtype quickly instead of pinning a worker for
                     * the full timeout on every retry. */
                    close(fd);
                    return -EPROTO;
                }
                if (!retransmitted && now >= retransmit_at) {
                    retransmitted = 1;
                    (void)send(fd, query, qlen, 0);
                    continue;
                }
                if (now >= deadline) {
                    close(fd);
                    return -ETIMEDOUT;
                }
                continue;
            }
            pr = poll(&pfd, 1, (int)(wake_at - now));
            if (pr < 0) {
                if (errno == EINTR) {
                    continue;
                }
                {
                    int e = errno;
                    close(fd);
                    return -e;
                }
            }
            if (pr == 0) {
                continue; /* wake_at reached; handled at loop top */
            }
            r = recv(fd, resp, *resp_len, 0);
            if (r < 0) {
                if (errno == EINTR) {
                    continue;
                }
                {
                    int e = errno;
                    close(fd);
                    return -e;
                }
            }
            if (r < 2 ||
                (uint16_t)(((uint16_t)resp[0] << 8) | resp[1]) != id) {
                if (first_wrong_id_ms == 0) {
                    first_wrong_id_ms = dpi_now_ms();
                }
                wrong_id_count++;
                if (wrong_id_count >= 8) {
                    close(fd);
                    return -EPROTO;
                }
                continue;
            }
            *resp_len = (size_t)r;
            *resp_id = id;
            close(fd);
            return 0;
        }
    }
}

static int udp_resolve(const struct sockaddr_storage *server,
                       socklen_t server_len, const char *host,
                       dpi_addr_list_t *list, uint32_t *ttl_out,
                       int *err_out) {
    static const uint16_t types[2] = {1, 28}; /* A, AAAA */
    size_t t;
    int last_err = -EHOSTUNREACH;

    for (t = 0; t < 2; t++) {
        uint8_t resp[DNS_UDP_BUF];
        size_t rlen = sizeof(resp);
        uint16_t id = 0;
        struct sockaddr_storage addrs[4];
        size_t count = 4;
        uint32_t ttl = 0;
        int rc;

        rc = udp_exchange(server, server_len, host, types[t], resp, &rlen, &id);
        if (rc != 0) {
            last_err = rc;
            if (rc == -EPROTO) {
                continue; /* spoofed/mismatched answer: try next qtype */
            }
            break; /* transport error (e.g. timeout/refused); fail fast */
        }
        rc = parse_answer_internal(resp, rlen, id, addrs, &count, &ttl);
        if (rc != 0) {
            last_err = rc;
            continue;
        }
        if (count == 0) {
            last_err = -ENOENT;
            continue;
        }
        {
            size_t i;
            size_t n = 0;

            memset(list, 0, sizeof(*list));
            for (i = 0; i < count && n < DPI_MAX_RESOLVED_ADDRS; i++) {
                socklen_t alen = family_len(addrs[i].ss_family);
                if (alen == 0) {
                    continue;
                }
                memcpy(&list->addrs[n], &addrs[i], sizeof(list->addrs[n]));
                list->lens[n] = alen;
                n++;
            }
            list->count = n;
        }
        if (list->count == 0) {
            last_err = -EPROTO;
            continue;
        }
        if (ttl_out) {
            *ttl_out = ttl;
        }
        if (err_out) {
            *err_out = 0;
        }
        return 0;
    }
    if (err_out) {
        *err_out = last_err;
    }
    return -EHOSTUNREACH;
}

/* ------------------------------------------------------------------ */
/* Workers                                                            */
/* ------------------------------------------------------------------ */

static int resolve_host(const dns_snapshot_t *snap, struct dpicore *core,
                        const char *host, dpi_addr_list_t *list,
                        uint32_t *ttl_out) {
    if (snap->has_server) {
        int udp_err = 0;
        if (udp_resolve(&snap->server, snap->server_len, host, list,
                        ttl_out, &udp_err) == 0) {
            return 0;
        }
        DPI_LOG(core, DPI_LOG_WARN,
                "dns: UDP query to %s failed for %s (%s)", snap->server_str,
                host, strerror(udp_err < 0 ? -udp_err : EHOSTUNREACH));
        return -EHOSTUNREACH;
    }

    if (snap->is_doh_url || snap->doh_fn != NULL) {
        char ip[128];
        int rc;

        if (snap->doh_fn == NULL) {
            DPI_LOG(core, DPI_LOG_WARN,
                    "dns: DoH server '%s' configured for %s without DoH hook",
                    snap->server_str, host);
            return -EHOSTUNREACH;
        }
        memset(ip, 0, sizeof(ip));
        rc = snap->doh_fn(host, ip, sizeof(ip), snap->doh_user);
        ip[sizeof(ip) - 1] = '\0';
        memset(list, 0, sizeof(*list));
        if (rc == 0 &&
            literal_addr(ip, 0, &list->addrs[0], &list->lens[0]) == 0) {
            list->count = 1;
            if (ttl_out) {
                *ttl_out = 0;
            }
            return 0;
        }
        if (rc != 0) {
            DPI_LOG(core, DPI_LOG_WARN,
                    "dns: DoH lookup failed for %s (%s, err=%d)", host,
                    snap->is_doh_url ? snap->server_str : "hook", rc);
        } else {
            DPI_LOG(core, DPI_LOG_WARN,
                    "dns: DoH returned invalid IP '%s' for %s", ip, host);
        }
        return -EHOSTUNREACH;
    }

    {
        struct addrinfo hints;
        struct addrinfo *res = NULL;
        struct addrinfo *ai;
        int gai_rc;

        memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        gai_rc = getaddrinfo(host, NULL, &hints, &res);
        if (gai_rc == 0 && res) {
            memset(list, 0, sizeof(*list));
            for (ai = res; ai; ai = ai->ai_next) {
                size_t i;
                int dup = 0;

                if (list->count >= DPI_MAX_RESOLVED_ADDRS) {
                    break;
                }
                if ((ai->ai_family != AF_INET && ai->ai_family != AF_INET6) ||
                    ai->ai_addrlen == 0 ||
                    ai->ai_addrlen > sizeof(struct sockaddr_storage)) {
                    continue;
                }
                for (i = 0; i < list->count; i++) {
                    if (list->lens[i] == ai->ai_addrlen &&
                        memcmp(&list->addrs[i], ai->ai_addr,
                               ai->ai_addrlen) == 0) {
                        dup = 1;
                        break;
                    }
                }
                if (dup) {
                    continue;
                }
                memcpy(&list->addrs[list->count], ai->ai_addr,
                       ai->ai_addrlen);
                list->lens[list->count] = (socklen_t)ai->ai_addrlen;
                list->count++;
            }
            freeaddrinfo(res);
            if (list->count > 0) {
                if (ttl_out) {
                    *ttl_out = 0;
                }
                return 0;
            }
        } else if (gai_rc != 0) {
            DPI_LOG(core, DPI_LOG_WARN, "dns: system lookup failed for %s: %s",
                    host, gai_strerror(gai_rc));
        }
    }
    return -EHOSTUNREACH;
}

static void run_job(dpi_dns_t *dns, dns_job_t *job) {
    dns_snapshot_t snap;
    dpi_addr_list_t list;
    uint32_t ttl = 0;
    uint64_t gen;
    int cached_err = 0;

    memset(&snap, 0, sizeof(snap));
    pthread_mutex_lock(&dns->lock);
    gen = dns->cache_gen;
    snap.has_server = dns->has_server;
    snap.is_doh_url = dns->is_doh_url;
    memcpy(snap.server_str, dns->server_str, sizeof(snap.server_str));
    snap.server = dns->server;
    snap.server_len = dns->server_len;
    snap.doh_fn = dns->doh_fn;
    snap.doh_user = dns->doh_user;
    snap.cache_ttl_sec = dns->cache_ttl_sec;
    pthread_mutex_unlock(&dns->lock);

    /* Queued duplicates (enqueued before coalescing existed for them, or
     * racing a just-finished lookup) re-check the cache before paying for
     * a network lookup. Generation must still match the snapshot. */
    memset(&list, 0, sizeof(list));
    if (cache_get(dns, job->host, &list, &cached_err)) {
        int cur_gen_matches;
        pthread_mutex_lock(&dns->lock);
        cur_gen_matches = (dns->cache_gen == gen);
        pthread_mutex_unlock(&dns->lock);
        if (cur_gen_matches) {
            job_finish_detach(dns, job);
            if (cached_err != 0) {
                if (post_job_result(dns, job, cached_err, NULL) != 0) {
                    dns_job_free(job);
                }
                return;
            }
            addr_list_set_port(&list, job->port);
            if (post_job_result(dns, job, 0, &list) != 0) {
                dns_job_free(job);
            }
            return;
        }
    }

    memset(&list, 0, sizeof(list));
    if (resolve_host(&snap, dns->core, job->host, &list, &ttl) != 0) {
        DPI_STAT_INC(dns->core, dns_failures);
        cache_put(dns, job->host, NULL, -EHOSTUNREACH, 0,
                  snap.cache_ttl_sec, gen);
        job_finish_detach(dns, job);
        if (post_job_result(dns, job, -EHOSTUNREACH, NULL) != 0) {
            dns_job_free(job);
        }
        return;
    }
    addr_list_set_port(&list, job->port);
    cache_put(dns, job->host, &list, 0, ttl, snap.cache_ttl_sec, gen);
    job_finish_detach(dns, job);
    if (post_job_result(dns, job, 0, &list) != 0) {
        dns_job_free(job);
    }
}

static void *worker_main(void *arg) {
    dpi_dns_t *dns = (dpi_dns_t *)arg;

    for (;;) {
        dns_job_t *job;

        pthread_mutex_lock(&dns->lock);
        while (!dns->stopping && !dns->head) {
            pthread_cond_wait(&dns->cond, &dns->lock);
        }
        if (dns->stopping) {
            pthread_mutex_unlock(&dns->lock);
            break;
        }
        job = dns->head;
        dns->head = job->next;
        if (!dns->head) {
            dns->tail = NULL;
        }
        dns->qlen--;
        pthread_mutex_unlock(&dns->lock);

        run_job(dns, job);
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Public API                                                         */
/* ------------------------------------------------------------------ */

static uint16_t clamp_cache_ttl(uint16_t cache_ttl_sec) {
    if (cache_ttl_sec < 30) {
        return 30;
    }
    if (cache_ttl_sec > 3600) {
        return 3600;
    }
    return cache_ttl_sec;
}

static void apply_server_locked(dpi_dns_t *dns, const char *server,
                                uint16_t cache_ttl_sec, bool *changed_out) {
    uint16_t ttl = clamp_cache_ttl(cache_ttl_sec);
    dpi_dns_kind_t kind = dpi_dns_classify_server(server);
    int new_has_server = 0;
    int new_is_doh = 0;
    struct sockaddr_storage new_ss;
    socklen_t new_slen = 0;
    char new_str[DPI_MAX_DNS_SERVER];
    bool changed = false;

    memset(&new_ss, 0, sizeof(new_ss));
    new_str[0] = '\0';

    if (kind == DPI_DNS_UDP) {
        if (parse_server(server, &new_ss, &new_slen) == 0) {
            new_has_server = 1;
            snprintf(new_str, sizeof(new_str), "%s", server);
        }
    } else if (kind == DPI_DNS_DOH) {
        new_is_doh = 1;
        snprintf(new_str, sizeof(new_str), "%s", server);
    } else if (kind == DPI_DNS_INVALID) {
        DPI_LOG(dns->core, DPI_LOG_WARN, "dns: bad server '%s', using system",
                server ? server : "");
    }

    if (dns->cache_ttl_sec != ttl || dns->has_server != new_has_server ||
        dns->is_doh_url != new_is_doh ||
        strcmp(dns->server_str, new_str) != 0) {
        changed = true;
    }

    dns->cache_ttl_sec = ttl;
    dns->has_server = new_has_server;
    dns->is_doh_url = new_is_doh;
    dns->server = new_ss;
    dns->server_len = new_slen;
    memcpy(dns->server_str, new_str, sizeof(dns->server_str));

    if (changed_out) {
        *changed_out = changed;
    }
}

int dpi_dns_create(struct dpicore *core, const char *server,
                   uint16_t cache_ttl_sec, dpi_dns_t **out) {
    dpi_dns_t *dns;
    int i;

    if (!core || !out) {
        return -EINVAL;
    }
    *out = NULL;
    dns = (dpi_dns_t *)calloc(1, sizeof(*dns));
    if (!dns) {
        return -ENOMEM;
    }
    dns->core = core;
    dns->loop = core->loop;
    if (!dns->loop) {
        free(dns);
        return -EINVAL;
    }
    pthread_mutex_init(&dns->lock, NULL);
    pthread_cond_init(&dns->cond, NULL);
    pthread_mutex_init(&dns->cache_lock, NULL);

    apply_server_locked(dns, server, cache_ttl_sec, NULL);

    for (i = 0; i < DNS_WORKERS; i++) {
        int rc = pthread_create(&dns->workers[i], NULL, worker_main, dns);
        if (rc != 0) {
            int j;
            pthread_mutex_lock(&dns->lock);
            dns->stopping = 1;
            pthread_cond_broadcast(&dns->cond);
            pthread_mutex_unlock(&dns->lock);
            for (j = 0; j < i; j++) {
                pthread_join(dns->workers[j], NULL);
            }
            pthread_mutex_destroy(&dns->cache_lock);
            pthread_cond_destroy(&dns->cond);
            pthread_mutex_destroy(&dns->lock);
            free(dns);
            return -rc;
        }
        dns->nworkers++;
    }
    *out = dns;
    return 0;
}

int dpi_dns_update(dpi_dns_t *dns, const char *server, uint16_t cache_ttl_sec) {
    bool changed = false;

    if (!dns) {
        return -EINVAL;
    }
    pthread_mutex_lock(&dns->lock);
    apply_server_locked(dns, server, cache_ttl_sec, &changed);
    if (changed) {
        cache_clear_with_dns_lock(dns);
    }
    pthread_mutex_unlock(&dns->lock);
    return 0;
}

void dpi_dns_destroy(dpi_dns_t *dns) {
    dns_job_t *job;
    size_t b;
    int i;

    if (!dns) {
        return;
    }
    pthread_mutex_lock(&dns->lock);
    dns->stopping = 1;
    pthread_cond_broadcast(&dns->cond);
    pthread_mutex_unlock(&dns->lock);
    for (i = 0; i < dns->nworkers; i++) {
        pthread_join(dns->workers[i], NULL);
    }

    job = dns->head;
    dns->head = NULL;
    dns->tail = NULL;
    dns->qlen = 0;
    while (job) {
        dns_job_t *next = job->next;
        dns_job_free(job);
        job = next;
    }

    pthread_mutex_lock(&dns->cache_lock);
    for (b = 0; b < DNS_CACHE_BUCKETS; b++) {
        dns_cache_entry_t *e = dns->cache[b];
        while (e) {
            dns_cache_entry_t *next = e->next;
            free(e->host);
            free(e);
            e = next;
        }
        dns->cache[b] = NULL;
    }
    dns->cache_count = 0;
    pthread_mutex_unlock(&dns->cache_lock);

    pthread_mutex_destroy(&dns->cache_lock);
    pthread_cond_destroy(&dns->cond);
    pthread_mutex_destroy(&dns->lock);
    free(dns);
}

void dpi_dns_set_doh(dpi_dns_t *dns, dpi_doh_fn fn, void *user) {
    if (dns == NULL) {
        return;
    }
    pthread_mutex_lock(&dns->lock);
    if (dns->doh_fn != fn || dns->doh_user != user) {
        dns->doh_fn = fn;
        dns->doh_user = user;
        cache_clear_with_dns_lock(dns);
    }
    pthread_mutex_unlock(&dns->lock);
}

int dpi_dns_resolve(dpi_dns_t *dns, const char *host, uint16_t port,
                    dpi_resolve_cb cb, void *user) {
    dpi_addr_list_t list;
    int cached_err = 0;
    dns_job_t *job;
    dns_waiter_t *waiter;

    if (!dns || !host || !*host || !cb) {
        return -EINVAL;
    }

    memset(&list, 0, sizeof(list));
    if (literal_addr(host, port, &list.addrs[0], &list.lens[0]) == 0) {
        list.count = 1;
        return post_result(dns, cb, user, 0, &list);
    }

    if (cache_get(dns, host, &list, &cached_err)) {
        DPI_STAT_INC(dns->core, dns_cache_hits);
        if (cached_err != 0) {
            return post_result(dns, cb, user, cached_err, NULL);
        }
        addr_list_set_port(&list, port);
        return post_result(dns, cb, user, 0, &list);
    }

    DPI_STAT_INC(dns->core, dns_cache_misses);

    /* Coalesce with an identical in-flight lookup: Safari routinely opens
     * several connections to one host before the first answer lands. */
    waiter = (dns_waiter_t *)calloc(1, sizeof(*waiter));
    if (waiter != NULL) {
        dns_job_t *found = NULL;

        waiter->cb = cb;
        waiter->user = user;
        waiter->port = port;
        pthread_mutex_lock(&dns->lock);
        if (!dns->stopping) {
            dns_job_t *j;
            for (j = dns->inflight; j != NULL; j = j->inflight_next) {
                if (j->gen == dns->cache_gen && host_equal(j->host, host)) {
                    found = j;
                    break;
                }
            }
        }
        if (found != NULL) {
            dns_waiter_t **tail = &found->waiters;
            while (*tail != NULL) {
                tail = &(*tail)->next;
            }
            *tail = waiter;
        }
        pthread_mutex_unlock(&dns->lock);
        if (found != NULL) {
            return 0;
        }
        free(waiter);
        waiter = NULL;
    }

    job = (dns_job_t *)calloc(1, sizeof(*job));
    if (!job) {
        return post_result(dns, cb, user, -ENOMEM, NULL);
    }
    job->host = strdup(host);
    if (!job->host) {
        free(job);
        return post_result(dns, cb, user, -ENOMEM, NULL);
    }
    job->port = port;
    job->cb = cb;
    job->user = user;

    pthread_mutex_lock(&dns->lock);
    if (dns->stopping) {
        pthread_mutex_unlock(&dns->lock);
        free(job->host);
        free(job);
        return post_result(dns, cb, user, -ECANCELED, NULL);
    }
    if (dns->qlen >= DNS_QUEUE_MAX) {
        pthread_mutex_unlock(&dns->lock);
        free(job->host);
        free(job);
        return post_result(dns, cb, user, -EBUSY, NULL);
    }
    job->gen = dns->cache_gen;
    job->inflight_next = dns->inflight;
    dns->inflight = job;
    if (dns->tail) {
        dns->tail->next = job;
    } else {
        dns->head = job;
    }
    dns->tail = job;
    dns->qlen++;
    DPI_STAT_INC(dns->core, dns_queries);
    pthread_cond_signal(&dns->cond);
    pthread_mutex_unlock(&dns->lock);
    return 0;
}
