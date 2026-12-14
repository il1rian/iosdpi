/*
 * desync.c - Stage A payload rewriting, Stage B segmentation plan and
 * socket TTL helpers.
 *
 * Stage A order (documented contract):
 *   TLS:  RFC 7685 padding first (it re-frames the handshake), then the
 *         record split.  If only one of the two flags is set, only that
 *         transform runs.
 *   HTTP: Host header case/space mixing.
 * Stage B then slices the resulting contiguous buffer into transport
 * chunks.  Stage A output is always one contiguous allocation owned by the
 * plan.
 */
#include "internal.h"

#include <stdlib.h>
#include <string.h>

#define TLS_RECORD_HEADER 5u
#define TLS_MAX_RECORD_BODY 65535u
#define TLS_MAX_PAD_TOTAL 4096u

static uint16_t rd_u16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static uint32_t rd_u24(const uint8_t *p) {
    return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | (uint32_t)p[2];
}

static void wr_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFF);
}

static void wr_u24(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 16);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)(v & 0xFF);
}

static size_t clamp_size(size_t v, size_t lo, size_t hi) {
    if (v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

/*
 * Split `total` bytes into n slices.  The first boundary is at `split`
 * (clamped so every slice keeps at least one byte); the remaining bytes are
 * distributed as evenly as possible.  Returns the effective slice count
 * (2..8, never more than `total`).
 */
static unsigned slice_lengths(size_t total, size_t split, unsigned n,
                              size_t *lens) {
    size_t first;
    size_t remaining;
    size_t base;
    size_t rem;
    unsigned i;

    if (total < 2) {
        return 0;
    }
    if (n < 2) {
        n = 2;
    }
    if (n > DPI_MAX_TCP_SPLIT) {
        n = DPI_MAX_TCP_SPLIT;
    }
    if ((size_t)n > total) {
        n = (unsigned)total;
    }
    first = clamp_size(split, 1, total - (size_t)(n - 1));
    remaining = total - first;
    base = remaining / (size_t)(n - 1);
    rem = remaining % (size_t)(n - 1);

    lens[0] = first;
    for (i = 1; i < n; i++) {
        lens[i] = base + ((size_t)(i - 1) < rem ? 1u : 0u);
    }
    return n;
}

/*
 * Map a body index (offset relative to the first handshake byte, i.e. an
 * absolute input offset minus 5) into the re-framed output.  Slice i's body
 * starts at output offset sum_{j<i}(5 + lens[j]) + 5.
 */
static size_t map_body_offset(size_t b, const size_t *lens, unsigned n) {
    size_t in_start = 0;
    size_t out_start = 0;
    unsigned i;

    for (i = 0; i < n; i++) {
        if (b < in_start + lens[i]) {
            return out_start + TLS_RECORD_HEADER + (b - in_start);
        }
        in_start += lens[i];
        out_start += TLS_RECORD_HEADER + lens[i];
    }
    return 0;
}

int dpi_tls_record_split(const uint8_t *in, size_t in_len, size_t split_at,
                         unsigned n_records, uint8_t **out, size_t *out_len,
                         size_t *new_sni_off) {
    size_t body_len;
    size_t lens[8];
    size_t out_sz;
    size_t pos;
    size_t in_pos;
    size_t bsplit;
    unsigned n;
    unsigned i;
    uint8_t *buf;

    if (out) {
        *out = NULL;
    }
    if (out_len) {
        *out_len = 0;
    }
    if (new_sni_off) {
        *new_sni_off = 0;
    }
    if (!in || !out || !out_len || in_len < 6) {
        return -EINVAL;
    }
    if (in[0] != 0x16 || in[1] != 0x03 || in[2] > 0x04) {
        return -EINVAL;
    }
    if (((size_t)in[3] << 8 | (size_t)in[4]) != in_len - TLS_RECORD_HEADER) {
        return -EINVAL; /* not exactly one record */
    }
    body_len = in_len - TLS_RECORD_HEADER;
    if (body_len < 2 || body_len > TLS_MAX_RECORD_BODY) {
        return -EINVAL;
    }

    n = n_records;
    if (n < 2) {
        n = 2;
    }
    if (n > 8) {
        n = 8;
    }
    bsplit = split_at > TLS_RECORD_HEADER ? split_at - TLS_RECORD_HEADER : 1;
    n = slice_lengths(body_len, bsplit, n, lens);
    if (n < 2) {
        return -EINVAL;
    }
    bsplit = lens[0];

    out_sz = (size_t)in_len - TLS_RECORD_HEADER +
             TLS_RECORD_HEADER * (size_t)n;
    buf = (uint8_t *)malloc(out_sz);
    if (!buf) {
        return -ENOMEM;
    }

    pos = 0;
    in_pos = TLS_RECORD_HEADER;
    for (i = 0; i < n; i++) {
        buf[pos++] = 0x16;
        buf[pos++] = in[1];
        buf[pos++] = in[2];
        buf[pos++] = (uint8_t)(lens[i] >> 8);
        buf[pos++] = (uint8_t)(lens[i] & 0xFF);
        memcpy(buf + pos, in + in_pos, lens[i]);
        pos += lens[i];
        in_pos += lens[i];
    }

    if (new_sni_off) {
        /*
         * The helper only receives split_at, so it can only relocate that
         * split point; the caller (build_plan) remaps the real SNI offset.
         * The split point is the first byte of slice 1, whose body starts
         * after slice 0 and its own 5-byte record header.
         */
        *new_sni_off = map_body_offset(bsplit, lens, n);
    }
    *out = buf;
    *out_len = out_sz;
    return 0;
}

/*
 * Locate the 2-byte extensions-length field of a single-record ClientHello.
 * Returns 0 and the field offset + declared extensions byte count.
 */
static int locate_extensions(const uint8_t *buf, size_t len,
                             size_t *ext_len_off, size_t *ext_total) {
    size_t hs_len;
    size_t end;
    size_t off;

    if (len < 9) {
        return -EINVAL;
    }
    hs_len = rd_u24(buf + 6);
    if (hs_len != len - 9) {
        return -EINVAL;
    }
    end = len;
    off = 9;

    if (end - off < 34) {
        return -EINVAL;
    }
    off += 34; /* legacy_version + random */

    if (end - off < 1) {
        return -EINVAL;
    }
    {
        size_t sid = buf[off++];
        if (sid > end - off) {
            return -EINVAL;
        }
        off += sid;
    }
    if (end - off < 2) {
        return -EINVAL;
    }
    {
        size_t cs = rd_u16(buf + off);
        off += 2;
        if (cs > end - off) {
            return -EINVAL;
        }
        off += cs;
    }
    if (end - off < 1) {
        return -EINVAL;
    }
    {
        size_t cm = buf[off++];
        if (cm > end - off) {
            return -EINVAL;
        }
        off += cm;
    }
    if (end - off < 2) {
        return -EINVAL;
    }
    {
        size_t et = rd_u16(buf + off);
        if (et != end - off - 2) {
            return -EINVAL;
        }
        *ext_len_off = off;
        *ext_total = et;
    }
    return 0;
}

int dpi_tls_pad(const uint8_t *in, size_t in_len, size_t target,
                uint8_t **out, size_t *out_len) {
    size_t ext_len_off = 0;
    size_t ext_total = 0;
    size_t base;
    size_t total;
    size_t pad_len;
    size_t hs_len;
    uint8_t *buf;

    if (out) {
        *out = NULL;
    }
    if (out_len) {
        *out_len = 0;
    }
    if (!in || !out || !out_len || in_len < 9) {
        return -EINVAL;
    }
    if (in[0] != 0x16 || in[1] != 0x03 || in[2] > 0x04) {
        return -EINVAL;
    }
    if (in[5] != 0x01) {
        return -EINVAL;
    }
    if (((size_t)in[3] << 8 | (size_t)in[4]) != in_len - 5) {
        return -EINVAL; /* not exactly one record */
    }
    hs_len = rd_u24(in + 6);
    if (hs_len != in_len - 9) {
        return -EINVAL; /* handshake has trailing bytes */
    }
    if (locate_extensions(in, in_len, &ext_len_off, &ext_total) != 0) {
        return -EINVAL;
    }

    if (target == 0) {
        target = 512;
    }
    if (target < in_len) {
        target = in_len;
    }
    if (target > TLS_MAX_PAD_TOTAL) {
        target = TLS_MAX_PAD_TOTAL;
    }

    if (in_len >= target) {
        buf = (uint8_t *)malloc(in_len);
        if (!buf) {
            return -ENOMEM;
        }
        memcpy(buf, in, in_len);
        *out = buf;
        *out_len = in_len;
        return 0;
    }

    /* If the client already sent an RFC 7685 padding extension, appending
     * a second one would produce a ClientHello with a duplicate extension
     * type, which strict servers reject. Skip padding in that case (the
     * caller treats -EINVAL as "forward unpadded"). */
    {
        size_t eoff = ext_len_off + 2;
        size_t eend = eoff + ext_total;

        while (eoff + 4 <= eend) {
            uint16_t etype = rd_u16(in + eoff);
            size_t elen = rd_u16(in + eoff + 2);

            if (etype == 0x0015) {
                return -EINVAL;
            }
            eoff += 4 + elen;
            if (eoff > eend) {
                return -EINVAL;
            }
        }
        if (eoff != eend) {
            return -EINVAL;
        }
    }

    base = in_len + 4; /* type(2) + length(2) */
    total = base;
    if (total < target) {
        total = target;
    }
    total = (total + 3u) & ~(size_t)3u; /* 4-byte aligned record */
    pad_len = total - base;
    if (pad_len > 0xFFFFu) {
        return -EINVAL;
    }
    if (total > 18432 || total - 5 > TLS_MAX_RECORD_BODY) {
        return -EINVAL;
    }
    if ((size_t)ext_total + 4 + pad_len > 0xFFFFu) {
        return -EINVAL;
    }
    if ((size_t)hs_len + 4 + pad_len > 0xFFFFFFu) {
        return -EINVAL;
    }

    buf = (uint8_t *)malloc(total);
    if (!buf) {
        return -ENOMEM;
    }
    memcpy(buf, in, in_len);

    /* Record length, handshake length, extensions total length. */
    wr_u16(buf + 3, (uint16_t)((in_len - 5) + 4 + pad_len));
    wr_u24(buf + 6, (uint32_t)((size_t)hs_len + 4 + pad_len));
    wr_u16(buf + ext_len_off, (uint16_t)((size_t)ext_total + 4 + pad_len));

    /* RFC 7685 padding extension: type 0x0015, length, zero bytes. */
    buf[in_len + 0] = 0x00;
    buf[in_len + 1] = 0x15;
    wr_u16(buf + in_len + 2, (uint16_t)pad_len);
    memset(buf + in_len + 4, 0, pad_len);

    *out = buf;
    *out_len = total;
    return 0;
}

/* Return the offset of a line-initial Host: header, or (size_t)-1. */
static size_t find_host_header(const uint8_t *in, size_t len) {
    size_t i = 0;

    while (i < len) {
        size_t line_end = i;
        while (line_end < len && in[line_end] != '\n') {
            line_end++;
        }
        if (line_end - i >= 5 && (in[i] == 'H' || in[i] == 'h') &&
            (in[i + 1] == 'o' || in[i + 1] == 'O') &&
            (in[i + 2] == 's' || in[i + 2] == 'S') &&
            (in[i + 3] == 't' || in[i + 3] == 'T') && in[i + 4] == ':') {
            return i;
        }
        i = line_end < len ? line_end + 1 : len;
    }
    return (size_t)-1;
}

int dpi_http_host_mix(const uint8_t *in, size_t in_len, bool mix_case,
                      bool extra_space, uint8_t **out, size_t *out_len) {
    size_t host;
    size_t out_sz;
    size_t pos;
    uint8_t *buf;

    if (out) {
        *out = NULL;
    }
    if (out_len) {
        *out_len = 0;
    }
    if (!in || !out || !out_len) {
        return -EINVAL;
    }

    out_sz = in_len + (extra_space ? 1u : 0u);
    buf = (uint8_t *)malloc(out_sz ? out_sz : 1u);
    if (!buf) {
        return -ENOMEM;
    }

    host = find_host_header(in, in_len);
    if (host == (size_t)-1) {
        if (in_len) {
            memcpy(buf, in, in_len);
        }
        *out = buf;
        *out_len = in_len;
        return 0;
    }

    pos = 0;
    if (host) {
        memcpy(buf, in, host);
        pos = host;
    }
    if (mix_case) {
        buf[pos++] = 'h';
        buf[pos++] = 'O';
        buf[pos++] = 's';
        buf[pos++] = 'T';
        buf[pos++] = ':';
    } else {
        memcpy(buf + pos, in + host, 5);
        pos += 5;
    }
    if (extra_space) {
        buf[pos++] = ' ';
    }
    if (in_len > host + 5) {
        memcpy(buf + pos, in + host + 5, in_len - host - 5);
        pos += in_len - host - 5;
    }

    *out = buf;
    *out_len = pos;
    return 0;
}

static bool http_method_prefix(const uint8_t *in, size_t len) {
    static const char *const methods[] = {"GET",     "POST",  "HEAD",
                                          "PUT",     "DELETE", "OPTIONS",
                                          "CONNECT", "PATCH", "TRACE"};
    size_t i;

    for (i = 0; i < sizeof(methods) / sizeof(methods[0]); i++) {
        size_t mlen = strlen(methods[i]);
        if (len > mlen && memcmp(in, methods[i], mlen) == 0 &&
            in[mlen] == ' ') {
            return true;
        }
    }
    return false;
}

static bool looks_like_http(const uint8_t *in, size_t len) {
    size_t scan = len < 4096 ? len : 4096;
    return http_method_prefix(in, len) &&
           find_host_header(in, scan) != (size_t)-1;
}

int dpi_desync_build_plan(const dpi_config_t *cfg, const uint8_t *data,
                          size_t len, const dpi_tls_info_t *tls,
                          dpi_desync_plan_t *plan) {
    const uint8_t *stage = data;
    size_t stage_len = len;
    uint8_t *owned = NULL;
    size_t sni_off = 0;
    size_t sni_len = 0;
    size_t sni_mid = 0;
    size_t split_off;
    size_t lens[DPI_MAX_DESYNC_CHUNKS];
    uint16_t delays[DPI_MAX_DESYNC_CHUNKS];
    uint8_t low[DPI_MAX_DESYNC_CHUNKS];
    unsigned n = 0;
    unsigned i;
    size_t acc;
    bool is_tls;
    bool tcp;
    bool ttl;

    if (!plan) {
        return -EINVAL;
    }
    memset(plan, 0, sizeof(*plan));
    if (!cfg || !data || len == 0) {
        return -EINVAL;
    }

    is_tls = tls && tls->is_tls && tls->is_client_hello;
    if (is_tls && tls->sni_len > 0 &&
        (tls->sni_offset > len || tls->sni_len > len - tls->sni_offset)) {
        /* Inconsistent caller-supplied SNI bounds: trust nothing. */
        is_tls = false;
    }
    if (is_tls) {
        plan->kind = (uint8_t)DPI_PAYLOAD_TLS;
        sni_off = tls->sni_offset;
        sni_len = tls->sni_len;
        sni_mid = tls->sni_len ? tls->sni_offset + tls->sni_len / 2 : 0;
    } else if (looks_like_http(data, len)) {
        plan->kind = (uint8_t)DPI_PAYLOAD_HTTP;
    } else {
        plan->kind = (uint8_t)DPI_PAYLOAD_RAW;
    }

    /* ---------------- Stage A ---------------- */
    if (is_tls && (cfg->flags & DPI_STRAT_TLS_PAD)) {
        uint8_t *tmp = NULL;
        size_t tmplen = 0;
        int rc = dpi_tls_pad(stage, stage_len, cfg->pad_target, &tmp, &tmplen);
        if (rc == 0) {
            if (tmplen != stage_len) {
                plan->transformed = true;
            }
            free(owned);
            owned = tmp;
            stage = owned;
            stage_len = tmplen;
        } else if (rc == -ENOMEM) {
            free(owned);
            return -ENOMEM;
        }
    }

    if (is_tls && (cfg->flags & DPI_STRAT_TLS_REC_SPLIT)) {
        uint8_t *tmp = NULL;
        size_t tmplen = 0;
        size_t new_off = 0;
        size_t rec_split_at;
        unsigned want = cfg->tls_record_count;
        size_t body_len;
        size_t bsplit;
        size_t local[8];
        unsigned got;
        int rc;

        if (cfg->split_offset >= TLS_RECORD_HEADER &&
            (size_t)cfg->split_offset < stage_len) {
            rec_split_at = cfg->split_offset;
        } else if (sni_mid >= TLS_RECORD_HEADER && sni_mid < stage_len) {
            rec_split_at = sni_mid;
        } else {
            rec_split_at = stage_len / 2;
        }
        rc = dpi_tls_record_split(stage, stage_len, rec_split_at, want, &tmp,
                                  &tmplen, &new_off);
        if (rc == 0) {
            if (tmplen != stage_len) {
                plan->transformed = true;
            }
            body_len = stage_len - TLS_RECORD_HEADER;
            bsplit = rec_split_at > TLS_RECORD_HEADER
                         ? rec_split_at - TLS_RECORD_HEADER
                         : 1;
            got = slice_lengths(body_len, bsplit, want, local);
            if (got >= 2) {
                if (sni_len && sni_off >= TLS_RECORD_HEADER &&
                    sni_off - TLS_RECORD_HEADER < body_len) {
                    sni_off = map_body_offset(sni_off - TLS_RECORD_HEADER, local,
                                              got);
                }
                if (sni_len && sni_mid >= TLS_RECORD_HEADER &&
                    sni_mid - TLS_RECORD_HEADER < body_len) {
                    sni_mid = map_body_offset(sni_mid - TLS_RECORD_HEADER, local,
                                              got);
                }
            }
            free(owned);
            owned = tmp;
            stage = owned;
            stage_len = tmplen;
        } else if (rc == -ENOMEM) {
            free(owned);
            return -ENOMEM;
        }
    }

    if (!is_tls && plan->kind == (uint8_t)DPI_PAYLOAD_HTTP &&
        (cfg->flags & DPI_STRAT_HTTP_HOST_MIX) &&
        (cfg->http_host_mix_case || cfg->http_host_mix_space)) {
        uint8_t *tmp = NULL;
        size_t tmplen = 0;
        int rc = dpi_http_host_mix(stage, stage_len, cfg->http_host_mix_case,
                                   cfg->http_host_mix_space, &tmp, &tmplen);
        if (rc == 0) {
            if (tmplen != stage_len ||
                (tmplen > 0 && memcmp(tmp, stage, tmplen) != 0)) {
                plan->transformed = true;
            }
            free(owned);
            owned = tmp;
            stage = owned;
            stage_len = tmplen;
        } else if (rc == -ENOMEM) {
            free(owned);
            return -ENOMEM;
        }
    }

    if (!owned) {
        owned = (uint8_t *)malloc(stage_len);
        if (!owned) {
            return -ENOMEM;
        }
        memcpy(owned, stage, stage_len);
        stage = owned;
    }
    plan->app_buf = owned;
    plan->app_len = stage_len;
    plan->sni_offset = sni_len ? sni_off : 0;
    plan->sni_len = sni_len;

    /* ---------------- Stage B ---------------- */
    if (stage_len < 2) {
        n = 1;
        lens[0] = stage_len;
        delays[0] = 0;
        low[0] = 0;
        goto emit;
    }

    if (cfg->split_offset >= 1 && (size_t)cfg->split_offset < stage_len) {
        split_off = cfg->split_offset;
    } else if (sni_len && sni_mid >= 1 && sni_mid < stage_len) {
        split_off = sni_mid;
    } else if (sni_len && plan->sni_offset >= 1 &&
               plan->sni_offset < stage_len) {
        split_off = plan->sni_offset;
    } else {
        split_off = stage_len / 2;
    }
    split_off = clamp_size(split_off, 1, stage_len - 1);

    tcp = (cfg->flags & DPI_STRAT_TCP_SPLIT) != 0;
    ttl = (cfg->flags & DPI_STRAT_TTL_DISORDER) != 0;

    for (i = 0; i < DPI_MAX_DESYNC_CHUNKS; i++) {
        delays[i] = 0;
        low[i] = 0;
    }

    if (ttl) {
        unsigned want;

        if (tcp) {
            want = cfg->tcp_split_count;
            if (want < 2) {
                want = 2;
            }
            if (want > DPI_MAX_TCP_SPLIT) {
                want = DPI_MAX_TCP_SPLIT;
            }
            if ((size_t)want > stage_len) {
                want = (unsigned)stage_len;
            }
            n = slice_lengths(stage_len, split_off, want, lens);
            if (n < 2) {
                n = 1;
                lens[0] = stage_len;
                goto emit;
            }
            low[0] = 1;
            delays[0] = 0;
            for (i = 1; i < n; i++) {
                delays[i] = (i == 1) ? (uint16_t)(cfg->ttl_delay_ms
                                                      ? cfg->ttl_delay_ms
                                                      : 1)
                                     : 0;
            }
        } else {
            n = 2;
            lens[0] = split_off;
            lens[1] = stage_len - split_off;
            low[0] = 1;
            delays[0] = 0;
            delays[1] = (uint16_t)(cfg->ttl_delay_ms ? cfg->ttl_delay_ms : 1);
        }

        if (cfg->fast_retransmit_tail && lens[n - 1] >= 6 &&
            n + 2 <= DPI_MAX_DESYNC_CHUNKS) {
            size_t tail = lens[n - 1];
            size_t p1 = tail / 3;
            size_t p2;
            size_t p3;
            uint16_t first_delay = delays[n - 1];

            if (p1 < 1) {
                p1 = 1;
            }
            p2 = (tail - p1) / 2;
            if (p2 < 1) {
                p2 = 1;
            }
            p3 = tail - p1 - p2;
            lens[n - 1] = p1;
            delays[n - 1] = first_delay;
            lens[n] = p2;
            delays[n] = 1;
            low[n] = 0;
            lens[n + 1] = p3;
            delays[n + 1] = 1;
            low[n + 1] = 0;
            n += 2;
        }
    } else if (tcp) {
        unsigned want = cfg->tcp_split_count;

        if (want < 2) {
            want = 2;
        }
        if (want > DPI_MAX_TCP_SPLIT) {
            want = DPI_MAX_TCP_SPLIT;
        }
        if ((size_t)want > stage_len) {
            want = (unsigned)stage_len;
        }
        n = slice_lengths(stage_len, split_off, want, lens);
        if (n < 2) {
            n = 1;
            lens[0] = stage_len;
            goto emit;
        }
        delays[0] = 0;
        for (i = 1; i < n; i++) {
            delays[i] = cfg->chunk_delay_ms;
        }
    } else {
        n = 1;
        lens[0] = stage_len;
        delays[0] = 0;
        low[0] = 0;
    }

emit:
    acc = 0;
    for (i = 0; i < n; i++) {
        plan->seg_off[i] = acc;
        plan->seg_len[i] = lens[i];
        plan->seg_delay_ms[i] = delays[i];
        plan->seg_low_ttl[i] = low[i];
        acc += lens[i];
    }
    if (acc != stage_len || n == 0 || n > DPI_MAX_DESYNC_CHUNKS) {
        free(plan->app_buf);
        memset(plan, 0, sizeof(*plan));
        return -EINVAL;
    }
    plan->nseg = (uint16_t)n;

    for (i = 0; i < n; i++) {
        if (low[i]) {
            plan->use_ttl = true;
            break;
        }
    }
    if (plan->use_ttl) {
        unsigned lt = cfg->ttl;
        if (lt < 1) {
            lt = 1;
        }
        if (lt > 6) {
            lt = 6;
        }
        plan->low_ttl = (uint8_t)lt;
    }
    plan->use_oob = cfg->oob_inject;
    return 0;
}

void dpi_desync_plan_free(dpi_desync_plan_t *plan) {
    if (!plan) {
        return;
    }
    free(plan->app_buf);
    memset(plan, 0, sizeof(*plan));
}

int dpi_sock_set_low_ttl(int fd, uint8_t low_ttl, int *orig_ttl,
                         int *level_out, int *opt_out) {
    struct sockaddr_storage ss;
    socklen_t slen = sizeof(ss);
    int level;
    int opt;
    int cur = 0;
    socklen_t cur_len = sizeof(cur);
    int value;

    if (fd < 0 || !orig_ttl || !level_out || !opt_out) {
        return -EINVAL;
    }
    memset(&ss, 0, sizeof(ss));
    if (getsockname(fd, (struct sockaddr *)&ss, &slen) != 0) {
        return -errno;
    }
    if (ss.ss_family == AF_INET) {
        level = IPPROTO_IP;
        opt = IP_TTL;
    } else if (ss.ss_family == AF_INET6) {
        level = IPPROTO_IPV6;
        opt = IPV6_UNICAST_HOPS;
    } else {
        return -EAFNOSUPPORT;
    }
    if (getsockopt(fd, level, opt, &cur, &cur_len) != 0) {
        return -errno;
    }
    value = (int)low_ttl;
    if (setsockopt(fd, level, opt, &value, sizeof(value)) != 0) {
        return -errno;
    }
    *orig_ttl = cur;
    *level_out = level;
    *opt_out = opt;
    return 0;
}

int dpi_sock_restore_ttl(int fd, int orig_ttl, int level, int opt) {
    if (fd < 0) {
        return -EINVAL;
    }
    if (setsockopt(fd, level, opt, &orig_ttl, sizeof(orig_ttl)) != 0) {
        return -errno;
    }
    return 0;
}
