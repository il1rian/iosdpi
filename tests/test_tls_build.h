/* test_tls_build.h - synthetic, structurally valid ClientHello builder.
 *
 * Shared by the TLS parser and desync suites.  Everything is written with
 * explicit bounds checks; the helper returns 0 on success and -1 when the
 * caller buffer is too small or the arguments are invalid.
 */
#ifndef TEST_TLS_BUILD_H
#define TEST_TLS_BUILD_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct tlsb_writer {
    uint8_t *p;
    size_t cap;
    size_t len;
    int err;
} tlsb_writer_t;

static inline void tlsb_init(tlsb_writer_t *w, uint8_t *p, size_t cap) {
    w->p = p;
    w->cap = cap;
    w->len = 0;
    w->err = 0;
}

static inline void tlsb_u8(tlsb_writer_t *w, uint8_t v) {
    if (w->err || w->len + 1 > w->cap) {
        w->err = 1;
        return;
    }
    w->p[w->len++] = v;
}

static inline void tlsb_u16(tlsb_writer_t *w, uint16_t v) {
    tlsb_u8(w, (uint8_t)(v >> 8));
    tlsb_u8(w, (uint8_t)(v & 0xFF));
}

static inline void tlsb_u24(tlsb_writer_t *w, uint32_t v) {
    tlsb_u8(w, (uint8_t)(v >> 16));
    tlsb_u8(w, (uint8_t)((v >> 8) & 0xFF));
    tlsb_u8(w, (uint8_t)(v & 0xFF));
}

static inline void tlsb_bytes(tlsb_writer_t *w, const void *p, size_t n) {
    if (w->err || n > w->cap - w->len) {
        w->err = 1;
        return;
    }
    if (n) {
        memcpy(w->p + w->len, p, n);
        w->len += n;
    }
}

static inline void tlsb_fill(tlsb_writer_t *w, uint8_t v, size_t n) {
    if (w->err || n > w->cap - w->len) {
        w->err = 1;
        return;
    }
    memset(w->p + w->len, v, n);
    w->len += n;
}

/*
 * Build one complete ClientHello record.
 *
 *   tls13              select TLS 1.3 cipher list + supported_versions
 *   keyshare_bytes     size of the key_share key_exchange field (0 = omit)
 *   keyshare_before_sni  order of the key_share and SNI extensions
 *   include_sni        emit the server_name extension
 *   include_padding    emit a 16-byte RFC 7685 padding extension
 *   session_id_len     session id length (clamped to 32)
 */
static inline int build_clienthello(uint8_t *out, size_t cap, size_t *out_len,
                                    const char *sni, int tls13,
                                    size_t keyshare_bytes,
                                    int keyshare_before_sni, int include_sni,
                                    int include_padding,
                                    uint16_t session_id_len) {
    tlsb_writer_t w;
    size_t hs_len_off;
    size_t ext_total_off;
    size_t ext_start;
    size_t sni_len = 0;
    size_t sid;
    size_t i;

    if (!out || !out_len) {
        return -1;
    }
    if (include_sni) {
        if (!sni) {
            return -1;
        }
        sni_len = strlen(sni);
        if (sni_len < 1 || sni_len > 255) {
            return -1;
        }
    }
    if (keyshare_bytes > 0xFFFFu - 6u) {
        return -1;
    }
    sid = session_id_len;
    if (sid > 32) {
        sid = 32;
    }

    tlsb_init(&w, out, cap);

    /* Record header (backpatched later). */
    tlsb_u8(&w, 0x16);
    tlsb_u8(&w, 0x03);
    tlsb_u8(&w, 0x01);
    tlsb_u8(&w, 0x00);
    tlsb_u8(&w, 0x00);

    /* Handshake header (length backpatched). */
    tlsb_u8(&w, 0x01);
    hs_len_off = w.len;
    tlsb_u8(&w, 0x00);
    tlsb_u8(&w, 0x00);
    tlsb_u8(&w, 0x00);

    tlsb_u16(&w, 0x0303); /* legacy_version */
    for (i = 0; i < 32; i++) {
        tlsb_u8(&w, (uint8_t)(0xA0 + i)); /* random */
    }
    tlsb_u8(&w, (uint8_t)sid);
    for (i = 0; i < sid; i++) {
        tlsb_u8(&w, (uint8_t)(0x40 + i));
    }

    /* Cipher suites. */
    if (tls13) {
        tlsb_u16(&w, 6);
        tlsb_u16(&w, 0x1301);
        tlsb_u16(&w, 0x1302);
        tlsb_u16(&w, 0x1303);
    } else {
        tlsb_u16(&w, 8);
        tlsb_u16(&w, 0xC02F);
        tlsb_u16(&w, 0xC030);
        tlsb_u16(&w, 0x009C);
        tlsb_u16(&w, 0x009D);
    }

    /* Compression methods. */
    tlsb_u8(&w, 1);
    tlsb_u8(&w, 0);

    ext_total_off = w.len;
    tlsb_u16(&w, 0);
    ext_start = w.len;

    if (keyshare_bytes > 0 && keyshare_before_sni) {
        tlsb_u16(&w, 0x0033);
        tlsb_u16(&w, (uint16_t)(6 + keyshare_bytes));
        tlsb_u16(&w, (uint16_t)(4 + keyshare_bytes)); /* client_shares len */
        tlsb_u16(&w, 0x001D);                          /* x25519 */
        tlsb_u16(&w, (uint16_t)keyshare_bytes);
        for (i = 0; i < keyshare_bytes; i++) {
            tlsb_u8(&w, (uint8_t)(i * 7u + 3u));
        }
    }

    if (include_sni) {
        tlsb_u16(&w, 0x0000);
        tlsb_u16(&w, (uint16_t)(5 + sni_len));
        tlsb_u16(&w, (uint16_t)(3 + sni_len)); /* server_name_list len */
        tlsb_u8(&w, 0);
        tlsb_u16(&w, (uint16_t)sni_len);
        tlsb_bytes(&w, sni, sni_len);
    }

    if (keyshare_bytes > 0 && !keyshare_before_sni) {
        tlsb_u16(&w, 0x0033);
        tlsb_u16(&w, (uint16_t)(6 + keyshare_bytes));
        tlsb_u16(&w, (uint16_t)(4 + keyshare_bytes));
        tlsb_u16(&w, 0x001D);
        tlsb_u16(&w, (uint16_t)keyshare_bytes);
        for (i = 0; i < keyshare_bytes; i++) {
            tlsb_u8(&w, (uint8_t)(i * 7u + 3u));
        }
    }

    if (tls13) {
        tlsb_u16(&w, 0x002B); /* supported_versions */
        tlsb_u16(&w, 3);
        tlsb_u8(&w, 2);
        tlsb_u16(&w, 0x0304);
    }

    if (include_padding) {
        tlsb_u16(&w, 0x0015);
        tlsb_u16(&w, 16);
        for (i = 0; i < 16; i++) {
            tlsb_u8(&w, 0);
        }
    }

    if (w.err) {
        return -1;
    }

    /* Backpatch record, handshake and extensions lengths. */
    {
        size_t total = w.len;
        size_t hs_len = total - 9;
        size_t ext_len = total - ext_start;

        if (hs_len > 0xFFFFFFu || ext_len > 0xFFFFu || total - 5 > 0xFFFFu) {
            return -1;
        }
        out[3] = (uint8_t)((total - 5) >> 8);
        out[4] = (uint8_t)((total - 5) & 0xFF);
        out[hs_len_off + 0] = (uint8_t)(hs_len >> 16);
        out[hs_len_off + 1] = (uint8_t)((hs_len >> 8) & 0xFF);
        out[hs_len_off + 2] = (uint8_t)(hs_len & 0xFF);
        out[ext_total_off + 0] = (uint8_t)(ext_len >> 8);
        out[ext_total_off + 1] = (uint8_t)(ext_len & 0xFF);
    }

    *out_len = w.len;
    return 0;
}

#endif /* TEST_TLS_BUILD_H */
