/* test_tls_parser.c - ClientHello parser: structure, truncation, fuzz. */
#include "test_util.h"
#include "test_tls_build.h"

#include "internal.h"

static uint8_t g_ch[8192];

static void check_sni(const uint8_t *buf, const dpi_tls_info_t *info,
                      const char *sni) {
    size_t n = strlen(sni);

    T_CHECK(info->is_tls);
    T_CHECK(info->is_client_hello);
    T_CHECK(info->complete);
    T_CHECK_EQ(info->sni_len, n);
    T_CHECK(strcmp(info->sni, sni) == 0);
    T_CHECK(info->sni_offset + n <= 8192);
    if (info->sni_offset + n <= 8192) {
        T_CHECK_MEM_EQ(buf + info->sni_offset, sni, n);
    }
    T_CHECK_EQ(info->sni_mid, info->sni_offset + n / 2);
    T_CHECK_EQ(info->sni_mid, info->sni_offset + info->sni_len / 2);
}

int test_tls_parser_suite(void) {
    int before = g_failures;
    size_t len = 0;
    dpi_tls_info_t info;
    uint32_t rng = 0x12345678u;

    T_SUITE_BEGIN("tls_parser");

    /* 1. TLS 1.2 ClientHello with SNI. */
    T_CHECK_EQ(build_clienthello(g_ch, sizeof(g_ch), &len, "www.example.com", 0,
                                 0, 0, 1, 0, 32),
               0);
    T_CHECK(len > 0);
    memset(&info, 0xEE, sizeof(info));
    T_CHECK_EQ(dpi_tls_parse_client_hello(g_ch, len, &info), 0);
    check_sni(g_ch, &info, "www.example.com");
    T_CHECK_EQ(info.record_len, len);
    /* Parsing one complete ClientHello must report only that record's
     * boundary even when the TCP read also contains the next TLS record. */
    {
        static const uint8_t next_record[] = {
            0x17, 0x03, 0x03, 0x00, 0x01, 0x00
        };
        uint8_t coalesced[8192];
        memcpy(coalesced, g_ch, len);
        memcpy(coalesced + len, next_record, sizeof(next_record));
        T_CHECK_EQ(dpi_tls_parse_client_hello(
                       coalesced, len + sizeof(next_record), &info), 0);
        T_CHECK_EQ(dpi_tls_record_total_len(coalesced,
                                            len + sizeof(next_record)), len);
        T_CHECK_EQ(info.record_len, len);
        check_sni(coalesced, &info, "www.example.com");
    }
    T_CHECK_EQ(info.record_version, 0x0301);
    T_CHECK_EQ(info.legacy_version, 0x0303);
    T_CHECK_EQ(info.handshake_len, len - 5);
    T_CHECK_EQ(dpi_tls_looks_like(g_ch, len), 1);
    T_CHECK_EQ(dpi_tls_record_total_len(g_ch, len), len);

    /* 2. TLS 1.3 with a 1216-byte (ML-KEM sized) key share before SNI. */
    T_CHECK_EQ(build_clienthello(g_ch, sizeof(g_ch), &len, "pq.example.test", 1,
                                 1216, 1, 1, 0, 32),
               0);
    T_CHECK_EQ(dpi_tls_parse_client_hello(g_ch, len, &info), 0);
    check_sni(g_ch, &info, "pq.example.test");
    T_CHECK_MSG(info.sni_offset > 1000, "sni_offset=%zu", info.sni_offset);

    /* 3. Same, key share after SNI. */
    T_CHECK_EQ(build_clienthello(g_ch, sizeof(g_ch), &len, "after.example", 1,
                                 1216, 0, 1, 0, 0),
               0);
    T_CHECK_EQ(dpi_tls_parse_client_hello(g_ch, len, &info), 0);
    check_sni(g_ch, &info, "after.example");

    /* 4. No SNI extension: parses, zero SNI fields. */
    T_CHECK_EQ(build_clienthello(g_ch, sizeof(g_ch), &len, NULL, 1, 32, 0, 0, 0,
                                 16),
               0);
    T_CHECK_EQ(dpi_tls_parse_client_hello(g_ch, len, &info), 0);
    T_CHECK(info.is_tls);
    T_CHECK(info.is_client_hello);
    T_CHECK(info.complete);
    T_CHECK_EQ(info.sni_len, 0);
    T_CHECK_EQ(info.sni_offset, 0);
    T_CHECK_EQ(info.sni_mid, 0);

    /* 5. Truncation at every prefix: exactly -EAGAIN (record incomplete),
     * never -EPROTO (which would make the tunnel forward a partial record
     * opaquely instead of waiting for the rest). */
    T_CHECK_EQ(build_clienthello(g_ch, sizeof(g_ch), &len, "trunc.example", 1,
                                 64, 1, 1, 1, 32),
               0);
    {
        size_t i;
        for (i = 0; i <= len; i++) {
            int rc = dpi_tls_parse_client_hello(g_ch, i, &info);
            if (i == len) {
                T_CHECK_EQ(rc, 0);
            } else {
                T_CHECK_MSG(rc == -EAGAIN, "prefix %zu returned %d", i, rc);
            }
        }
    }

    /* 6. Corruption of length/extension bytes: no crash. */
    {
        uint8_t copy[8192];
        size_t i;
        for (i = 0; i < 400; i++) {
            int rc;
            size_t pos = (size_t)(t_rand(&rng) % (len < 160 ? len : 160));
            memcpy(copy, g_ch, len);
            copy[pos] ^= (uint8_t)(1u << (t_rand(&rng) & 7u));
            rc = dpi_tls_parse_client_hello(copy, len, &info);
            T_CHECK_MSG(rc == 0 || rc == -EAGAIN || rc == -EPROTO,
                        "corrupt pos %zu rc %d", pos, rc);
            if (rc == 0) {
                T_CHECK(info.sni_offset + info.sni_len <= len);
                T_CHECK_EQ(info.sni_mid,
                           info.sni_len ? info.sni_offset + info.sni_len / 2 : 0);
                if (info.sni_len > 0 &&
                    info.sni_offset + info.sni_len <= len) {
                    T_CHECK(memcmp(copy + info.sni_offset, info.sni,
                                   info.sni_len) == 0);
                }
            }
        }
    }

    /* 7. Fuzz: random buffers, 0..2000 bytes. */
    {
        uint8_t *buf = (uint8_t *)malloc(2000);
        size_t i;
        T_CHECK(buf != NULL);
        if (buf) {
            for (i = 0; i < 1200; i++) {
                size_t n = (size_t)(t_rand(&rng) % 2001u);
                int rc;
                t_rand_fill(buf, n, &rng);
                rc = dpi_tls_parse_client_hello(buf, n, &info);
                T_CHECK_MSG(rc == 0 || rc == -EAGAIN || rc == -EPROTO,
                            "fuzz iter %zu len %zu rc %d", i, n, rc);
                if (rc == 0) {
                    T_CHECK(info.sni_offset + info.sni_len <= n);
                }
            }
            free(buf);
        }
    }

    /* 8. Record helpers and edge cases. */
    {
        uint8_t hdr[8];
        memset(hdr, 0, sizeof(hdr));
        T_CHECK_EQ(dpi_tls_looks_like(hdr, 0), -1);
        T_CHECK_EQ(dpi_tls_looks_like(hdr, 4), -1);
        T_CHECK_EQ(dpi_tls_record_total_len(hdr, 4), 0);
        hdr[0] = 0x17;
        hdr[1] = 0x03;
        hdr[2] = 0x01;
        T_CHECK_EQ(dpi_tls_looks_like(hdr, 5), 0);
        T_CHECK_EQ(dpi_tls_record_total_len(hdr, 5), 0);
        hdr[0] = 0x16;
        hdr[1] = 0x03;
        hdr[2] = 0x05;
        T_CHECK_EQ(dpi_tls_looks_like(hdr, 5), 0);
        hdr[2] = 0x03;
        hdr[3] = 0x00;
        hdr[4] = 0x00;
        T_CHECK_EQ(dpi_tls_record_total_len(hdr, 5), 0);
        hdr[3] = 0x00;
        hdr[4] = 0x01;
        T_CHECK_EQ(dpi_tls_record_total_len(hdr, 5), 6);
        hdr[3] = 0x48;
        hdr[4] = 0x00;
        T_CHECK_EQ(dpi_tls_record_total_len(hdr, 5), 18437);
        hdr[3] = 0x48;
        hdr[4] = 0x01;
        T_CHECK_EQ(dpi_tls_record_total_len(hdr, 5), 0);
    }

    /* 9. Non-TLS and non-ClientHello handshake. */
    {
        static const uint8_t http[] = "GET / HTTP/1.1\r\nHost: x\r\n\r\n";
        T_CHECK_EQ(dpi_tls_parse_client_hello(http, sizeof(http) - 1, &info), 0);
        T_CHECK(!info.is_tls);
        T_CHECK(!info.is_client_hello);
    }
    {
        uint8_t copy[8192];
        T_CHECK_EQ(build_clienthello(g_ch, sizeof(g_ch), &len, "x.example", 1, 0,
                                     0, 1, 0, 0),
                   0);
        memcpy(copy, g_ch, len);
        copy[5] = 0x02; /* ServerHello handshake type */
        T_CHECK_EQ(dpi_tls_parse_client_hello(copy, len, &info), 0);
        T_CHECK(info.is_tls);
        T_CHECK(!info.is_client_hello);
        T_CHECK(!info.complete);
    }
    {
        uint8_t copy[8192];
        memcpy(copy, g_ch, len);
        copy[2] = 0x05; /* bad record version */
        T_CHECK_EQ(dpi_tls_parse_client_hello(copy, len, &info), -EPROTO);
    }
    {
        uint8_t copy[8192];
        memcpy(copy, g_ch, len);
        copy[6] = 0xFF; /* absurd handshake length -> spanning record */
        copy[7] = 0xFF;
        copy[8] = 0xFF;
        T_CHECK_EQ(dpi_tls_parse_client_hello(copy, len, &info), -EAGAIN);
    }

    return g_failures - before;
}
