/* test_desync.c - Stage A primitives, plan builder and TTL helpers. */
#include "test_util.h"
#include "test_tls_build.h"

#include "internal.h"

#include <netinet/in.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static uint8_t g_ch[8192];

static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static size_t strip_records(const uint8_t *buf, size_t len, uint8_t *body,
                            size_t cap) {
    size_t off = 0;
    size_t out = 0;

    while (off < len) {
        size_t rl;
        if (len - off < 5 || buf[off] != 0x16) {
            return 0;
        }
        rl = ((size_t)buf[off + 3] << 8) | (size_t)buf[off + 4];
        if (rl > len - off - 5 || out + rl > cap) {
            return 0;
        }
        memcpy(body + out, buf + off + 5, rl);
        out += rl;
        off += 5 + rl;
    }
    return out;
}

static int find_ext(const uint8_t *buf, size_t len, uint16_t want,
                    size_t *data_off, size_t *data_len) {
    size_t off = 9;
    size_t end;
    size_t ext_end;

    if (len < 9) {
        return -1;
    }
    end = 9 + (((size_t)buf[6] << 16) | ((size_t)buf[7] << 8) | buf[8]);
    if (end != len || end - off < 34) {
        return -1;
    }
    off += 34;
    if (end - off < 1) {
        return -1;
    }
    {
        size_t sid = buf[off++];
        if (sid > end - off) {
            return -1;
        }
        off += sid;
    }
    if (end - off < 2) {
        return -1;
    }
    {
        size_t cs = rd16(buf + off);
        off += 2;
        if (cs > end - off) {
            return -1;
        }
        off += cs;
    }
    if (end - off < 1) {
        return -1;
    }
    {
        size_t cm = buf[off++];
        if (cm > end - off) {
            return -1;
        }
        off += cm;
    }
    if (end - off < 2) {
        return -1;
    }
    {
        size_t et = rd16(buf + off);
        off += 2;
        if (et != end - off) {
            return -1;
        }
        ext_end = off + et;
    }
    while (off < ext_end) {
        uint16_t type;
        size_t elen;
        if (ext_end - off < 4) {
            return -1;
        }
        type = rd16(buf + off);
        elen = rd16(buf + off + 2);
        off += 4;
        if (elen > ext_end - off) {
            return -1;
        }
        if (type == want) {
            *data_off = off;
            *data_len = elen;
            return 0;
        }
        off += elen;
    }
    return -1;
}

static void check_segments(const dpi_desync_plan_t *plan) {
    size_t acc = 0;
    uint16_t i;

    T_CHECK(plan->nseg >= 1);
    T_CHECK(plan->nseg <= DPI_MAX_DESYNC_CHUNKS);
    for (i = 0; i < plan->nseg; i++) {
        T_CHECK(plan->seg_len[i] > 0);
        T_CHECK_EQ(plan->seg_off[i], acc);
        T_CHECK(plan->seg_off[i] <= plan->app_len);
        T_CHECK(plan->seg_len[i] <= plan->app_len - plan->seg_off[i]);
        acc += plan->seg_len[i];
    }
    T_CHECK_EQ(acc, plan->app_len);
}

static int contains(const uint8_t *hay, size_t n, const char *needle) {
    size_t m = strlen(needle);
    size_t i;

    if (m == 0 || m > n) {
        return 0;
    }
    for (i = 0; i + m <= n; i++) {
        if (memcmp(hay + i, needle, m) == 0) {
            return 1;
        }
    }
    return 0;
}

static void test_record_split(void) {
    size_t len = 0;
    size_t ch_len = 0;
    dpi_tls_info_t info;
    unsigned n;

    T_CHECK_EQ(build_clienthello(g_ch, sizeof(g_ch), &len, "split.example.com",
                                 0, 0, 0, 1, 0, 32),
               0);
    ch_len = len;
    T_CHECK_EQ(dpi_tls_parse_client_hello(g_ch, ch_len, &info), 0);
    T_CHECK(info.sni_len > 0);

    for (n = 2; n <= 4; n++) {
        uint8_t *out = NULL;
        size_t out_len = 0;
        size_t new_off = 0;
        uint8_t body[8192];
        size_t body_len;
        size_t off;
        unsigned records = 0;
        int rc = dpi_tls_record_split(g_ch, ch_len, info.sni_mid, n, &out,
                                      &out_len, &new_off);
        T_CHECK_EQ(rc, 0);
        if (rc != 0) {
            continue;
        }
        body_len = strip_records(out, out_len, body, sizeof(body));
        T_CHECK_EQ(body_len, ch_len - 5);
        T_CHECK_MEM_EQ(body, g_ch + 5, ch_len - 5);

        off = 0;
        while (off < out_len) {
            size_t rl;
            T_CHECK(out[off] == 0x16);
            T_CHECK(out[off + 1] == g_ch[1]);
            T_CHECK(out[off + 2] == g_ch[2]);
            rl = ((size_t)out[off + 3] << 8) | out[off + 4];
            T_CHECK(off + 5 + rl <= out_len);
            off += 5 + rl;
            records++;
        }
        T_CHECK_EQ(records, n);
        T_CHECK_EQ(off, out_len);
        T_CHECK(new_off < out_len);
        if (new_off < out_len) {
            T_CHECK(out[new_off] == g_ch[info.sni_mid]);
        }
        free(out);
    }

    /* Splitting exactly at the hostname start relocates it contiguously. */
    {
        uint8_t *out = NULL;
        size_t out_len = 0;
        size_t new_off = 0;
        int rc = dpi_tls_record_split(g_ch, ch_len, info.sni_offset, 2, &out,
                                      &out_len, &new_off);
        T_CHECK_EQ(rc, 0);
        if (rc == 0) {
            T_CHECK(new_off + info.sni_len <= out_len);
            T_CHECK_MEM_EQ(out + new_off, info.sni, info.sni_len);
        }
        free(out);
    }

    /* Invalid input. */
    {
        uint8_t *out = NULL;
        size_t out_len = 0;
        T_CHECK_EQ(dpi_tls_record_split(NULL, 10, 5, 2, &out, &out_len, NULL),
                   -EINVAL);
        T_CHECK_EQ(dpi_tls_record_split(g_ch, 4, 5, 2, &out, &out_len, NULL),
                   -EINVAL);
        T_CHECK_EQ(dpi_tls_record_split(g_ch, ch_len, 5, 1, &out, &out_len,
                                        NULL),
                   0);
        free(out);
        out = NULL;
        /* Coalesced second record: primitive expects exactly one record. */
        {
            uint8_t copy[8192];
            memcpy(copy, g_ch, ch_len);
            memcpy(copy + ch_len, g_ch, 5);
            T_CHECK_EQ(dpi_tls_record_split(copy, ch_len + 5, 40, 2, &out,
                                            &out_len, NULL),
                       -EINVAL);
        }
        /* Unsupported record version minor. */
        {
            uint8_t copy[8192];
            memcpy(copy, g_ch, ch_len);
            copy[2] = 0x05;
            T_CHECK_EQ(dpi_tls_record_split(copy, ch_len, 40, 2, &out, &out_len,
                                            NULL),
                       -EINVAL);
        }
    }
}

static void test_pad(void) {
    size_t len = 0;
    size_t ch_len;
    dpi_tls_info_t before;
    dpi_tls_info_t after;
    uint8_t *out = NULL;
    size_t out_len = 0;
    size_t ext_off = 0;
    size_t ext_len = 0;

    T_CHECK_EQ(build_clienthello(g_ch, sizeof(g_ch), &len, "pad.example", 1,
                                 32, 0, 1, 0, 16),
               0);
    ch_len = len;
    T_CHECK_EQ(dpi_tls_parse_client_hello(g_ch, ch_len, &before), 0);

    T_CHECK_EQ(dpi_tls_pad(g_ch, ch_len, 1024, &out, &out_len), 0);
    T_CHECK(out != NULL);
    if (out) {
        T_CHECK(out_len >= 1024);
        T_CHECK_EQ(out_len % 4, 0);
        T_CHECK_EQ(out[0], 0x16);
        T_CHECK_EQ(out[1], g_ch[1]);
        T_CHECK_EQ(out[2], g_ch[2]);
        T_CHECK_EQ(((size_t)out[3] << 8) | out[4], out_len - 5);
        T_CHECK_EQ(((size_t)out[6] << 16) | ((size_t)out[7] << 8) | out[8],
                   out_len - 9);
        T_CHECK_EQ(find_ext(out, out_len, 0x0015, &ext_off, &ext_len), 0);
        T_CHECK_EQ(ext_off + ext_len, out_len);
        T_CHECK_EQ(dpi_tls_parse_client_hello(out, out_len, &after), 0);
        T_CHECK(after.is_tls);
        T_CHECK(after.is_client_hello);
        T_CHECK(after.complete);
        T_CHECK_EQ(after.sni_len, before.sni_len);
        T_CHECK(strcmp(after.sni, before.sni) == 0);
        T_CHECK_EQ(after.sni_offset, before.sni_offset);
        free(out);
        out = NULL;
    }

    /* Default target is 512. */
    T_CHECK_EQ(dpi_tls_pad(g_ch, ch_len, 0, &out, &out_len), 0);
    T_CHECK(out_len >= 512);
    free(out);
    out = NULL;

    /* Target below the input size: exact copy. */
    T_CHECK_EQ(dpi_tls_pad(g_ch, ch_len, 1, &out, &out_len), 0);
    T_CHECK_EQ(out_len, ch_len);
    T_CHECK_MEM_EQ(out, g_ch, ch_len);
    free(out);
    out = NULL;

    /* Not a ClientHello. */
    {
        static const uint8_t http[] = "GET / HTTP/1.1\r\nHost: x\r\n\r\n";
        T_CHECK_EQ(dpi_tls_pad(http, sizeof(http) - 1, 512, &out, &out_len),
                   -EINVAL);
    }
    /* Trailing byte inside the record is rejected. */
    {
        uint8_t copy[8192];
        memcpy(copy, g_ch, ch_len);
        copy[ch_len] = 0;
        T_CHECK_EQ(dpi_tls_pad(copy, ch_len + 1, 1024, &out, &out_len),
                   -EINVAL);
    }

    /* Client already sent RFC 7685 padding: appending a second padding
     * extension would create a duplicate extension type. Padding is
     * skipped (-EINVAL) when more bytes are needed, and is a plain copy
     * when the target is already met. */
    {
        size_t plen = 0;
        T_CHECK_EQ(build_clienthello(g_ch, sizeof(g_ch), &plen, "pad.example",
                                     1, 32, 0, 1, 1, 16),
                   0);
        T_CHECK_EQ(dpi_tls_pad(g_ch, plen, 1024, &out, &out_len), -EINVAL);
        T_CHECK_EQ(dpi_tls_pad(g_ch, plen, 1, &out, &out_len), 0);
        T_CHECK_EQ(out_len, plen);
        free(out);
        out = NULL;
    }
}

static void test_host_mix(void) {
    static const char req[] = "GET / HTTP/1.1\r\nHost: example.com\r\n\r\n";
    static const char want[] = "GET / HTTP/1.1\r\nhOsT:  example.com\r\n\r\n";
    static const char nohost[] = "GET / HTTP/1.1\r\nX-A: b\r\n\r\n";
    uint8_t *out = NULL;
    size_t out_len = 0;

    T_CHECK_EQ(dpi_http_host_mix((const uint8_t *)req, sizeof(req) - 1, true,
                                 true, &out, &out_len),
               0);
    T_CHECK_EQ(out_len, sizeof(want) - 1);
    T_CHECK_MEM_EQ(out, want, sizeof(want) - 1);
    free(out);
    out = NULL;

    T_CHECK_EQ(dpi_http_host_mix((const uint8_t *)nohost, sizeof(nohost) - 1,
                                 true, true, &out, &out_len),
               0);
    T_CHECK_EQ(out_len, sizeof(nohost) - 1);
    T_CHECK_MEM_EQ(out, nohost, sizeof(nohost) - 1);
    free(out);
    out = NULL;

    /* Case only, no extra space. */
    {
        static const char lower[] = "POST /x HTTP/1.1\r\nhost: a\r\n\r\n";
        static const char lower_want[] = "POST /x HTTP/1.1\r\nhOsT: a\r\n\r\n";
        T_CHECK_EQ(dpi_http_host_mix((const uint8_t *)lower, sizeof(lower) - 1,
                                     true, false, &out, &out_len),
                   0);
        T_CHECK_EQ(out_len, sizeof(lower_want) - 1);
        T_CHECK_MEM_EQ(out, lower_want, sizeof(lower_want) - 1);
        free(out);
        out = NULL;
    }

    /* Space only, original case. */
    {
        static const char want2[] = "GET / HTTP/1.1\r\nHost:  example.com\r\n\r\n";
        T_CHECK_EQ(dpi_http_host_mix((const uint8_t *)req, sizeof(req) - 1,
                                     false, true, &out, &out_len),
                   0);
        T_CHECK_EQ(out_len, sizeof(want2) - 1);
        T_CHECK_MEM_EQ(out, want2, sizeof(want2) - 1);
        free(out);
        out = NULL;
    }
}

static void test_build_plan(void) {
    size_t ch_len = 0;
    dpi_tls_info_t tls;
    dpi_config_t cfg;
    uint32_t flags;

    T_CHECK_EQ(build_clienthello(g_ch, sizeof(g_ch), &ch_len, "plan.example",
                                 1, 64, 1, 1, 0, 32),
               0);
    T_CHECK_EQ(dpi_tls_parse_client_hello(g_ch, ch_len, &tls), 0);

    memset(&cfg, 0, sizeof(cfg));
    cfg.tcp_split_count = 3;
    cfg.tls_record_count = 3;
    cfg.chunk_delay_ms = 1;
    cfg.ttl = 1;
    cfg.ttl_delay_ms = 5;
    cfg.fast_retransmit_tail = true;
    cfg.pad_target = 1024;

    for (flags = 0; flags < 64; flags++) {
        dpi_desync_plan_t plan;
        int rc;

        cfg.flags = flags;
        rc = dpi_desync_build_plan(&cfg, g_ch, ch_len, &tls, &plan);
        T_CHECK_MSG(rc == 0, "flags 0x%x rc %d", flags, rc);
        if (rc != 0) {
            continue;
        }
        T_CHECK_EQ(plan.kind, DPI_PAYLOAD_TLS);
        T_CHECK_EQ(plan.app_len > 0, 1);
        check_segments(&plan);
        T_CHECK(plan.sni_len == tls.sni_len);
        T_CHECK_EQ(plan.sni_offset, tls.sni_offset);
        /* Without record splitting the SNI is contiguous at its offset.
         * With record splitting at the SNI midpoint the hostname spans
         * two records by design, so it is not contiguous in app_buf. */
        if (!(flags & DPI_STRAT_TLS_REC_SPLIT) && plan.sni_len > 0 &&
            plan.sni_offset + plan.sni_len <= plan.app_len) {
            T_CHECK_MEM_EQ(plan.app_buf + plan.sni_offset, tls.sni,
                           tls.sni_len);
        }
        if (flags == 0) {
            /* No strategies: bytes pass through untouched and the plan
             * must not claim a transform (stats honesty). */
            T_CHECK(!plan.transformed);
            T_CHECK_EQ(plan.app_len, ch_len);
            T_CHECK_MEM_EQ(plan.app_buf, g_ch, ch_len);
        }
        if ((flags & DPI_STRAT_TLS_PAD) || (flags & DPI_STRAT_TLS_REC_SPLIT)) {
            T_CHECK(plan.transformed);
        }
        if (flags & DPI_STRAT_TLS_PAD) {
            T_CHECK(plan.app_len >= 1024);
        }
        if (flags & DPI_STRAT_TTL_DISORDER) {
            T_CHECK(plan.use_ttl);
            T_CHECK(plan.low_ttl >= 1 && plan.low_ttl <= 6);
            T_CHECK_EQ(plan.seg_low_ttl[0], 1);
            if (plan.nseg > 1) {
                uint16_t i;
                int restored = 0;
                for (i = 1; i < plan.nseg; i++) {
                    if (!plan.seg_low_ttl[i]) {
                        restored = 1;
                    }
                }
                T_CHECK(restored);
            }
            if (cfg.fast_retransmit_tail && plan.app_len >= 6) {
                T_CHECK(plan.nseg >= 4);
            }
        } else {
            T_CHECK(!plan.use_ttl);
        }
        if ((flags & DPI_STRAT_TCP_SPLIT) &&
            !(flags & DPI_STRAT_TTL_DISORDER)) {
            T_CHECK_EQ(plan.nseg, 3);
            T_CHECK_EQ(plan.seg_delay_ms[0], 0);
            T_CHECK_EQ(plan.seg_delay_ms[1], cfg.chunk_delay_ms);
        }
        dpi_desync_plan_free(&plan);
    }

    /* Explicit split offset controls both Stage A and Stage B. */
    {
        dpi_desync_plan_t plan;
        cfg.flags = DPI_STRAT_TCP_SPLIT;
        cfg.split_offset = 40;
        T_CHECK_EQ(dpi_desync_build_plan(&cfg, g_ch, ch_len, &tls, &plan), 0);
        T_CHECK_EQ(plan.nseg, 3);
        T_CHECK_EQ(plan.seg_off[1], 40);
        check_segments(&plan);
        dpi_desync_plan_free(&plan);
    }

    /* Record split before the SNI shifts it by one record header, and the
     * hostname bytes must be found at the remapped offset. */
    {
        dpi_desync_plan_t plan;
        cfg.flags = DPI_STRAT_TLS_REC_SPLIT;
        cfg.split_offset = 40;
        T_CHECK(tls.sni_offset > 40);
        T_CHECK_EQ(dpi_desync_build_plan(&cfg, g_ch, ch_len, &tls, &plan), 0);
        T_CHECK(plan.transformed);
        /* Shifted by one record header per record boundary before it. */
        T_CHECK(plan.sni_offset >= tls.sni_offset + 5);
        T_CHECK_EQ((plan.sni_offset - tls.sni_offset) % 5, 0);
        T_CHECK(plan.sni_offset + plan.sni_len <= plan.app_len);
        if (plan.sni_offset + plan.sni_len <= plan.app_len) {
            T_CHECK_MEM_EQ(plan.app_buf + plan.sni_offset, "plan.example", 12);
        }
        check_segments(&plan);
        dpi_desync_plan_free(&plan);
        cfg.split_offset = 0;
    }

    /* TCP split count is capped at DPI_MAX_TCP_SPLIT by the slicer. */
    {
        dpi_desync_plan_t plan;
        cfg.flags = DPI_STRAT_TCP_SPLIT;
        cfg.split_offset = 0;
        cfg.tcp_split_count = 12;
        T_CHECK_EQ(dpi_desync_build_plan(&cfg, g_ch, ch_len, &tls, &plan), 0);
        T_CHECK_EQ(plan.nseg, DPI_MAX_TCP_SPLIT);
        check_segments(&plan);
        dpi_desync_plan_free(&plan);
        cfg.tcp_split_count = 3;
    }

    /* TTL only: decoy [0,40), then the tail. */
    {
        dpi_desync_plan_t plan;
        cfg.flags = DPI_STRAT_TTL_DISORDER;
        cfg.split_offset = 40;
        cfg.fast_retransmit_tail = false;
        T_CHECK_EQ(dpi_desync_build_plan(&cfg, g_ch, ch_len, &tls, &plan), 0);
        T_CHECK_EQ(plan.nseg, 2);
        T_CHECK_EQ(plan.seg_len[0], 40);
        T_CHECK_EQ(plan.seg_low_ttl[0], 1);
        T_CHECK_EQ(plan.seg_low_ttl[1], 0);
        T_CHECK_EQ(plan.seg_delay_ms[1], cfg.ttl_delay_ms);
        check_segments(&plan);
        dpi_desync_plan_free(&plan);
    }

    /* HTTP plan kind + Host rewrite. */
    {
        static const char req[] = "GET / HTTP/1.1\r\nHost: example.com\r\n\r\n";
        dpi_desync_plan_t plan;
        cfg.flags = DPI_STRAT_HTTP_HOST_MIX;
        cfg.split_offset = 0;
        cfg.http_host_mix_case = true;
        cfg.http_host_mix_space = true;
        T_CHECK_EQ(dpi_desync_build_plan(&cfg, (const uint8_t *)req,
                                         sizeof(req) - 1, NULL, &plan),
                   0);
        T_CHECK_EQ(plan.kind, DPI_PAYLOAD_HTTP);
        T_CHECK(contains(plan.app_buf, plan.app_len, "hOsT:  example.com"));
        T_CHECK_EQ(plan.nseg, 1);
        check_segments(&plan);
        dpi_desync_plan_free(&plan);
    }

    /* RAW plan. */
    {
        static const uint8_t raw[] = "hello world";
        dpi_desync_plan_t plan;
        cfg.flags = 0;
        T_CHECK_EQ(dpi_desync_build_plan(&cfg, raw, sizeof(raw) - 1, NULL,
                                         &plan),
                   0);
        T_CHECK_EQ(plan.kind, DPI_PAYLOAD_RAW);
        T_CHECK_EQ(plan.nseg, 1);
        T_CHECK_EQ(plan.app_len, sizeof(raw) - 1);
        T_CHECK_MEM_EQ(plan.app_buf, raw, sizeof(raw) - 1);
        dpi_desync_plan_free(&plan);
    }

    /* Tiny payloads with every split strategy: valid 1-segment plans. */
    {
        static const uint8_t tiny[] = {0x16, 0x03, 0x01, 0x00, 0x01, 'x'};
        size_t n;

        cfg.flags = DPI_STRAT_TCP_SPLIT | DPI_STRAT_TTL_DISORDER |
                    DPI_STRAT_TLS_REC_SPLIT;
        cfg.split_offset = 0;
        cfg.http_host_mix_case = false;
        cfg.http_host_mix_space = false;
        for (n = 1; n <= sizeof(tiny); n++) {
            dpi_desync_plan_t plan;
            T_CHECK_EQ(dpi_desync_build_plan(&cfg, tiny, n, NULL, &plan), 0);
            check_segments(&plan);
            T_CHECK_MEM_EQ(plan.app_buf, tiny, n);
            dpi_desync_plan_free(&plan);
        }
    }

    /* Invalid arguments. */
    {
        dpi_desync_plan_t plan;
        cfg.flags = 0;
        T_CHECK_EQ(dpi_desync_build_plan(NULL, g_ch, ch_len, &tls, &plan),
                   -EINVAL);
        T_CHECK_EQ(dpi_desync_build_plan(&cfg, NULL, ch_len, &tls, &plan),
                   -EINVAL);
        T_CHECK_EQ(dpi_desync_build_plan(&cfg, g_ch, 0, &tls, &plan), -EINVAL);
    }
}

static void test_ttl_helpers(void) {
    int fd;
    int orig = 0;
    int level = 0;
    int opt = 0;
    int val = 0;
    socklen_t vlen;

    fd = socket(AF_INET, SOCK_DGRAM, 0);
    T_CHECK(fd >= 0);
    if (fd >= 0) {
        T_CHECK_EQ(dpi_sock_set_low_ttl(fd, 3, &orig, &level, &opt), 0);
        T_CHECK_EQ(level, IPPROTO_IP);
        T_CHECK_EQ(opt, IP_TTL);
        T_CHECK(orig > 0);
        vlen = sizeof(val);
        T_CHECK_EQ(getsockopt(fd, IPPROTO_IP, IP_TTL, &val, &vlen), 0);
        T_CHECK_EQ(val, 3);
        T_CHECK_EQ(dpi_sock_restore_ttl(fd, orig, level, opt), 0);
        vlen = sizeof(val);
        T_CHECK_EQ(getsockopt(fd, IPPROTO_IP, IP_TTL, &val, &vlen), 0);
        T_CHECK_EQ(val, orig);
        close(fd);
    }

    fd = socket(AF_INET6, SOCK_DGRAM, 0);
    if (fd >= 0) {
        T_CHECK_EQ(dpi_sock_set_low_ttl(fd, 4, &orig, &level, &opt), 0);
        T_CHECK_EQ(level, IPPROTO_IPV6);
        T_CHECK_EQ(opt, IPV6_UNICAST_HOPS);
        vlen = sizeof(val);
        T_CHECK_EQ(getsockopt(fd, IPPROTO_IPV6, IPV6_UNICAST_HOPS, &val, &vlen),
                   0);
        T_CHECK_EQ(val, 4);
        T_CHECK_EQ(dpi_sock_restore_ttl(fd, orig, level, opt), 0);
        close(fd);
    }

    T_CHECK_EQ(dpi_sock_set_low_ttl(-1, 1, &orig, &level, &opt), -EINVAL);
    T_CHECK_EQ(dpi_sock_restore_ttl(-1, 64, IPPROTO_IP, IP_TTL), -EINVAL);
}

int test_desync_suite(void) {
    int before = g_failures;

    T_SUITE_BEGIN("desync");
    test_record_split();
    test_pad();
    test_host_mix();
    test_build_plan();
    test_ttl_helpers();
    return g_failures - before;
}
