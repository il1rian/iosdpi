/*
 * tls_parser.c - bounds-checked TLS ClientHello parser.
 *
 * The parser never trusts fixed offsets: modern ClientHellos carry large
 * post-quantum key shares, so SNI can live past byte 1000.  Everything is
 * found by walking the handshake structure, with every read checked against
 * the end of the handshake body.
 */
#include "internal.h"

#include <string.h>

#define TLS_RECORD_HANDSHAKE 0x16u
#define TLS_HANDSHAKE_CLIENT_HELLO 0x01u
#define TLS_EXT_SERVER_NAME 0x0000u

static uint16_t rd_u16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t rd_u24(const uint8_t *p) {
    return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[2];
}

int dpi_tls_looks_like(const uint8_t *buf, size_t len) {
    if (!buf || len < 5) {
        return -1;
    }
    if (buf[0] == TLS_RECORD_HANDSHAKE && buf[1] == 0x03 && buf[2] <= 0x04) {
        return 1;
    }
    return 0;
}

size_t dpi_tls_record_total_len(const uint8_t *buf, size_t len) {
    size_t frag;

    if (!buf || len < 5) {
        return 0;
    }
    if (dpi_tls_looks_like(buf, len) != 1) {
        return 0;
    }
    frag = ((size_t)buf[3] << 8) | (size_t)buf[4];
    if (frag == 0 || frag > 18432) {
        return 0;
    }
    return 5 + frag;
}

/*
 * Parse a ClientHello.  `end` is the absolute offset one past the declared
 * handshake body (5-byte record header + 4-byte handshake header + hs_len).
 * The NEED macro is overflow-safe because the invariant off <= end is kept
 * at every step.
 */
int dpi_tls_parse_client_hello(const uint8_t *buf, size_t len,
                               dpi_tls_info_t *out) {
    size_t frag_len;
    size_t total_hs;
    size_t end;
    size_t off;
    size_t ext_end;
    size_t sni_off = 0;
    size_t sni_len = 0;
    uint32_t hs_len;
    bool have_sni_ext = false;

    if (!out) {
        return -EINVAL;
    }
    memset(out, 0, sizeof(*out));

    if (!buf || len < 5) {
        return -EAGAIN;
    }
    if (buf[0] != TLS_RECORD_HANDSHAKE || buf[1] != 0x03) {
        out->is_tls = false;
        return 0;
    }
    if (buf[2] > 0x04) {
        return -EPROTO;
    }

    frag_len = ((size_t)buf[3] << 8) | (size_t)buf[4];
    if (frag_len > len - 5) {
        return -EAGAIN;
    }
    out->record_len = 5 + frag_len;
    if (frag_len < 4) {
        /* Not even a handshake header: cannot be a ClientHello record. */
        return -EAGAIN;
    }

    out->record_version = rd_u16(buf + 1);

    if (buf[5] != TLS_HANDSHAKE_CLIENT_HELLO) {
        out->is_tls = true;
        out->is_client_hello = false;
        return 0;
    }

    hs_len = rd_u24(buf + 6);
    total_hs = 4 + (size_t)hs_len;
    if (total_hs > frag_len) {
        /* Handshake continues in a later record; caller must fall back. */
        return -EAGAIN;
    }
    end = 5 + total_hs;
    /* end <= 5 + frag_len <= len, so every read below is in-bounds. */

    off = 9;
#define NEED(n)                                                                \
    do {                                                                       \
        if ((size_t)(n) > end - off) {                                         \
            return -EPROTO;                                                    \
        }                                                                      \
    } while (0)

    NEED(2); /* legacy_version */
    out->legacy_version = rd_u16(buf + off);
    off += 2;

    NEED(32); /* random */
    off += 32;

    NEED(1); /* session_id */
    {
        size_t sid_len = buf[off];
        off += 1;
        NEED(sid_len);
        off += sid_len;
    }

    NEED(2); /* cipher_suites */
    {
        size_t cs_len = rd_u16(buf + off);
        off += 2;
        NEED(cs_len);
        off += cs_len;
    }

    NEED(1); /* compression_methods */
    {
        size_t cm_len = buf[off];
        off += 1;
        NEED(cm_len);
        off += cm_len;
    }

    NEED(2); /* extensions length */
    {
        size_t ext_len = rd_u16(buf + off);
        off += 2;
        if (ext_len > end - off) {
            return -EPROTO;
        }
        ext_end = off + ext_len;
    }

    while (off < ext_end) {
        uint16_t ext_type;
        size_t ext_len;
        size_t data;

        if (ext_end - off < 4) {
            return -EPROTO;
        }
        ext_type = rd_u16(buf + off);
        ext_len = rd_u16(buf + off + 2);
        off += 4;
        if (ext_len > ext_end - off) {
            return -EPROTO;
        }
        data = off;

        if (ext_type == TLS_EXT_SERVER_NAME) {
            size_t list_len;
            size_t list_end;
            size_t p;

            if (have_sni_ext) {
                return -EPROTO; /* duplicate server_name extension */
            }
            have_sni_ext = true;
            if (ext_len < 2) {
                return -EPROTO;
            }
            list_len = rd_u16(buf + data);
            p = data + 2;
            if (list_len > ext_end - p) {
                return -EPROTO;
            }
            list_end = p + list_len;
            while (p < list_end) {
                uint8_t name_type;
                size_t name_len;
                size_t name_off;

                if (list_end - p < 3) {
                    return -EPROTO;
                }
                name_type = buf[p];
                name_len = rd_u16(buf + p + 1);
                p += 3;
                if (name_type != 0) {
                    return -EPROTO;
                }
                if (name_len < 1 || name_len > DPI_MAX_SNI_LEN) {
                    return -EPROTO;
                }
                if (name_len > list_end - p) {
                    return -EPROTO;
                }
                name_off = p;
                if (sni_len == 0) {
                    sni_off = name_off;
                    sni_len = name_len;
                    memcpy(out->sni, buf + name_off, name_len);
                    out->sni[name_len] = '\0';
                }
                p += name_len;
            }
        }

        off = data + ext_len;
    }

    if (off != ext_end || off != end) {
        return -EPROTO;
    }
#undef NEED

    out->is_tls = true;
    out->is_client_hello = true;
    out->complete = true;
    out->handshake_len = total_hs;
    out->sni_offset = sni_off;
    out->sni_len = sni_len;
    out->sni_mid = sni_len ? sni_off + sni_len / 2 : 0;
    return 0;
}
