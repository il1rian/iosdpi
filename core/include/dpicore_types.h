/*
 * dpicore_types.h - shared value types for the dpicore DPI-bypass engine.
 *
 * This header is the single source of truth for configuration, strategy
 * flags, presets, statistics and callback signatures. It is consumed by:
 *   - the engine sources under core/src
 *   - host tests under tests
 *   - the Swift bridging header under ios/Bridging
 *
 * It must stay dependency-free: C11 + <stdint.h>/<stdbool.h>/<stddef.h>.
 * No Darwin- or Linux-specific headers belong here.
 */
#ifndef DPICORE_TYPES_H
#define DPICORE_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DPICORE_VERSION_MAJOR 1
#define DPICORE_VERSION_MINOR 0
#define DPICORE_VERSION_PATCH 0

/* ------------------------------------------------------------------ */
/* Hard limits (fixed-size fields keep the struct Swift-friendly).     */
/* ------------------------------------------------------------------ */

/* Maximum number of transport chunks the send pipeline may produce. */
#define DPI_MAX_DESYNC_CHUNKS 12
/* Effective cap for TCP-split slicing (slice_lengths); the plan itself may
 * still grow beyond this via the TTL fast-retransmit tail expansion. */
#define DPI_MAX_TCP_SPLIT 8
/* Maximum bytes buffered before the initial-payload decision. */
#define DPI_MAX_INITIAL_BUF 16384
/* Maximum SNI hostname length accepted from a ClientHello. */
#define DPI_MAX_SNI_LEN 255
/* Maximum host name accepted from HTTP/SOCKS5 clients. */
#define DPI_MAX_HOST_LEN 256
/* Maximum request-line/path kept by the HTTP parser. */
#define DPI_MAX_PATH_LEN 1024
/* Maximum log message length handed to the log callback. */
#define DPI_MAX_LOG_LINE 512
/* PAC bypass list buffer. */
#define DPI_MAX_PAC_RULES 512
/* DNS server string buffer ("ip", "ip:port", "[v6]:port", or "https://..."). */
#define DPI_MAX_DNS_SERVER 256

/* ------------------------------------------------------------------ */
/* Strategy flags. Combine with bitwise OR into dpi_config_t.flags.    */
/* ------------------------------------------------------------------ */

typedef enum dpi_strategy {
    DPI_STRAT_NONE = 0,
    /* Stage A: rewrite the TLS handshake into >=2 valid records. */
    DPI_STRAT_TLS_REC_SPLIT = 1u << 0,
    /* Stage B: send the first payload as multiple TCP segments. */
    DPI_STRAT_TCP_SPLIT = 1u << 1,
    /* Stage B: low-TTL decoy segment followed by the real tail. */
    DPI_STRAT_TTL_DISORDER = 1u << 2,
    /* Stage A: obfuscate a plain-HTTP Host header. */
    DPI_STRAT_HTTP_HOST_MIX = 1u << 3,
    /* Stage A: RFC 7685 ClientHello padding. */
    DPI_STRAT_TLS_PAD = 1u << 4,
    /* Stage B: optional MSG_OOB byte (off by default). */
    DPI_STRAT_OOB = 1u << 5
} dpi_strategy_t;

/* ------------------------------------------------------------------ */
/* Presets. dpi_config_apply_preset() writes flags + tuning fields.    */
/* ------------------------------------------------------------------ */

typedef enum dpi_preset {
    DPI_PRESET_NONE = 0,          /* plain passthrough, no desync        */
    DPI_PRESET_TLS_REC_SPLIT,     /* TLS record split only               */
    DPI_PRESET_TLS_TCP_SPLIT,     /* TLS record split + TCP segmentation */
    DPI_PRESET_TTL_DISORDER_FAST, /* TTL disorder + fast-retransmit tail */
    DPI_PRESET_AGGRESSIVE,        /* all of the above + padding          */
    DPI_PRESET_CUSTOM,            /* caller supplies the fields          */
    DPI_PRESET_COUNT
} dpi_preset_t;

/* ------------------------------------------------------------------ */
/* Logging.                                                            */
/* ------------------------------------------------------------------ */

typedef enum dpi_log_level {
    DPI_LOG_TRACE = 0,
    DPI_LOG_DEBUG = 1,
    DPI_LOG_INFO = 2,
    DPI_LOG_WARN = 3,
    DPI_LOG_ERROR = 4
} dpi_log_level_t;

/*
 * Log callback. Invoked from the engine thread (or a DNS worker thread for
 * resolution diagnostics). `msg` is NUL-terminated and only valid for the
 * duration of the call. Must be thread-safe and must not call back into the
 * engine.
 */
typedef void (*dpi_log_fn)(dpi_log_level_t level, const char *msg, void *user);

/*
 * Optional host-provided DNS-over-HTTPS resolver (RFC 8484).
 *
 * Invoked from a DNS worker thread, never from the event loop. The callback
 * should block until it has a textual IP literal and write it into ip_out
 * ("203.0.113.7" or "2001:db8::1"). Return 0 on success, negative on error.
 * iOS wires this to URLSession so the core needs no TLS library.
 */
typedef int (*dpi_doh_fn)(const char *hostname, char *ip_out, size_t ip_out_len,
                          void *user);

/* ------------------------------------------------------------------ */
/* DNS endpoint classification.                                       */
/* ------------------------------------------------------------------ */

typedef enum dpi_dns_kind {
    DPI_DNS_INVALID = -1,
    DPI_DNS_SYSTEM = 0,
    DPI_DNS_UDP = 1,
    DPI_DNS_DOH = 2
} dpi_dns_kind_t;

/* ------------------------------------------------------------------ */
/* Configuration.                                                      */
/* ------------------------------------------------------------------ */

typedef struct dpi_config {
    /* --- listeners ------------------------------------------------- */
    char bind_addr[64];        /* default "127.0.0.1"; "0.0.0.0" for LAN   */
    uint16_t http_port;        /* default 8080                              */
    uint16_t socks_port;       /* default 10808                             */
    uint16_t pac_port;         /* default 8081                              */
    bool enable_http;
    bool enable_socks;
    bool enable_pac;

    /* --- strategy -------------------------------------------------- */
    uint32_t flags;            /* dpi_strategy_t bitmask                    */
    int32_t preset;            /* dpi_preset_t, informational for the UI    */

    /* --- Stage A / Stage B split tuning ---------------------------- */
    uint16_t split_offset;     /* 0 = auto (SNI midpoint)                   */
    uint8_t tcp_split_count;   /* 2..DPI_MAX_TCP_SPLIT, default 3           */
    uint8_t tls_record_count;  /* 2..4 records for tls_rec_split            */
    uint16_t chunk_delay_ms;   /* inter-segment delay, 0..10                */

    /* --- TTL disorder ---------------------------------------------- */
    uint8_t ttl;               /* low TTL value, 1..6, default 1            */
    uint16_t ttl_delay_ms;     /* delay after low-TTL chunk, 1..20          */
    bool fast_retransmit_tail; /* split tail into >=3 chunks, default true  */

    /* --- plain-HTTP obfuscation ------------------------------------ */
    bool http_host_mix_case;   /* "hOsT:" mixed case                        */
    bool http_host_mix_space;  /* extra space after the colon               */

    /* --- TLS padding (RFC 7685) ------------------------------------ */
    bool pad_enable;
    uint16_t pad_target;       /* target ClientHello size, 0 = auto 512     */

    /* --- misc ------------------------------------------------------ */
    bool oob_inject;           /* default false                             */
    uint16_t initial_wait_ms;  /* max wait for initial payload, default 120 */
    uint16_t initial_buf_max;  /* cap, clamped to DPI_MAX_INITIAL_BUF       */
    uint16_t io_timeout_ms;    /* idle connection timeout, default/max 65535 ms */
    bool verbose;

    /* --- DNS ------------------------------------------------------- */
    char dns_server[DPI_MAX_DNS_SERVER]; /* "ip", "ip:port", "https://..."; empty=system */
    uint16_t dns_cache_ttl_sec;          /* default 300                     */

    /* --- PAC ------------------------------------------------------- */
    /* Comma-separated domain suffixes that go DIRECT instead of PROXY.   */
    char pac_bypass[DPI_MAX_PAC_RULES];
} dpi_config_t;

/* ------------------------------------------------------------------ */
/* Statistics. Written by the engine thread, read under a lock.        */
/* ------------------------------------------------------------------ */

typedef struct dpi_stats {
    uint64_t connections_total;
    uint64_t connections_active;
    uint64_t connections_failed;
    uint64_t bytes_up;
    uint64_t bytes_down;
    uint64_t desync_applied;
    uint64_t tls_sni_parsed;
    uint64_t tls_rec_split_applied;
    uint64_t tcp_split_applied;
    uint64_t ttl_disorder_applied;
    uint64_t http_rewritten;
    uint64_t dns_cache_hits;
    uint64_t dns_cache_misses;
    uint64_t dns_failures;
    uint64_t dns_queries;
    uint64_t timeouts;
    uint64_t start_unix;
} dpi_stats_t;

#ifdef __cplusplus
}
#endif

#endif /* DPICORE_TYPES_H */
