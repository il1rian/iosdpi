/*
 * internal.h - private interfaces shared across core/src modules.
 *
 * OWNERSHIP MAP (do not cross-edit):
 *   engine.c      : event loop, timers, tunnel state machine, dpicore_* API
 *   http_proxy.c  : HTTP listener + request parser/rewriter
 *   socks5.c      : SOCKS5 listener + wire parser
 *   pac.c         : PAC listener
 *   tls_parser.c  : bounds-checked ClientHello parser
 *   desync.c      : Stage A rewriting, Stage B plan, TTL helpers
 *   dns.c         : cache, worker pool, RFC1035 client, DoH hook
 *   util.c        : sockets, buffers, address helpers, logging
 *
 * Every prototype here is a locked contract. If a signature must change,
 * change it here first and update all call sites in the same commit.
 */
#ifndef DPICORE_INTERNAL_H
#define DPICORE_INTERNAL_H

#include "dpicore.h"
#include "dpicore_types.h"

#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <sys/socket.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ================================================================== */
/* Core object                                                        */
/* ================================================================== */

struct dpi_loop;
struct dpi_dns;

typedef struct dpi_active {
    struct dpi_active *next;
    void *object;
    void (*close)(void *object);
    int registered;
} dpi_active_t;

struct dpicore {
    dpi_config_t cfg;
    dpi_stats_t stats;
    pthread_mutex_t stats_lock;
    pthread_mutex_t callback_lock; /* protects DoH callback + DNS handle */
    pthread_mutex_t cfg_lock;      /* serializes cfg assignment vs identity reads in update_config/getters */
    pthread_mutex_t lifecycle_lock; /* serializes start/stop/destroy transitions */
    pthread_mutex_t update_lock;   /* serializes concurrent update_config calls */

    struct dpi_loop *loop;
    struct dpi_dns *dns;

    dpi_log_fn log_fn;
    void *log_user;

    /* Listener handles owned by the protocol modules (cast to their own
     * private structs). NULL when the listener is disabled/stopped. */
    void *http_listener;
    void *socks_listener;
    void *pac_listener;
    dpi_active_t *active_head;

    atomic_int verbose;
    dpi_doh_fn doh_fn;
    void *doh_user;

    pthread_t thread;
    atomic_int running;      /* 1 while the loop thread is alive        */
    atomic_int stop_requested;
    atomic_int started_once; /* read lock-free on stop/destroy fast paths */
};

/* Locked statistics increment; safe from any thread. */
#define DPI_STAT_ADD(core, field, n)                                            \
    do {                                                                        \
        pthread_mutex_lock(&(core)->stats_lock);                                \
        (core)->stats.field += (uint64_t)(n);                                   \
        pthread_mutex_unlock(&(core)->stats_lock);                              \
    } while (0)

#define DPI_STAT_INC(core, field) DPI_STAT_ADD((core), field, 1)

/* ================================================================== */
/* Logging (util.c)                                                   */
/* ================================================================== */

void dpi_log_impl(struct dpicore *core, dpi_log_level_t level, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

#define DPI_LOG(core, lvl, ...) dpi_log_impl((core), (lvl), __VA_ARGS__)

/* ================================================================== */
/* Dynamic byte buffer (util.c)                                       */
/* ================================================================== */

typedef struct dpi_buf {
    uint8_t *p;
    size_t len;
    size_t cap;
} dpi_buf_t;

void dpi_buf_init(dpi_buf_t *b);
int dpi_buf_reserve(dpi_buf_t *b, size_t extra);          /* 0 / -ENOMEM */
int dpi_buf_append(dpi_buf_t *b, const void *data, size_t n);
int dpi_buf_consume(dpi_buf_t *b, size_t n);              /* memmove head */
void dpi_buf_free(dpi_buf_t *b);

/* ================================================================== */
/* Socket helpers (util.c)                                            */
/* ================================================================== */

int dpi_set_nonblock(int fd);
int dpi_set_cloexec(int fd);
int dpi_set_nosigpipe(int fd);   /* no-op where SO_NOSIGPIPE is absent */
int dpi_set_nodelay(int fd);
int dpi_set_maxseg(int fd, int mss); /* best-effort, 0 on success */
void dpi_close(int fd);

/*
 * Create a bound+listening TCP socket.
 * Returns fd >= 0, or negative errno. `port` may be 0 to auto-assign;
 * use dpi_listener_port() to learn the real port. Sets SO_REUSEADDR,
 * O_NONBLOCK, FD_CLOEXEC and SO_NOSIGPIPE.
 */
int dpi_make_listener(const char *addr, uint16_t port, int backlog,
                      char *err, size_t errlen);

/* getsockname() port, or 0. */
uint16_t dpi_listener_port(int fd);

/* Parse "host:port", "[v6]:port", "host" (defport). 0 on success. */
int dpi_parse_hostport(const char *s, char *host, size_t hostcap,
                       uint16_t *port, uint16_t defport);

/* Format a sockaddr as text. Returns buf, or NULL. */
const char *dpi_addr_to_str(const struct sockaddr *sa, char *buf, size_t buflen,
                            uint16_t *port);

/* ================================================================== */
/* Event loop + timers (engine.c)                                     */
/* ================================================================== */

typedef struct dpi_loop dpi_loop_t;
typedef struct dpi_timer dpi_timer_t;

typedef void (*dpi_io_cb)(dpi_loop_t *loop, int fd, uint32_t events, void *user);
typedef void (*dpi_task_cb)(void *user);

typedef struct dpi_loop_task {
    struct dpi_loop_task *next;
    dpi_task_cb cb;
    void *user;
    void (*cleanup)(void *user);
    int heap_owned;
} dpi_loop_task_t;

#define DPI_EV_READ 0x1u
#define DPI_EV_WRITE 0x2u

int dpi_loop_init(dpi_loop_t **out);
void dpi_loop_free(dpi_loop_t *loop);

/* Register fd. events must be non-zero. */
int dpi_loop_add(dpi_loop_t *loop, int fd, uint32_t events, dpi_io_cb cb, void *user);
/*
 * Change interest. events == 0 disables the fd without unregistering it
 * (no callbacks fire, no busy loop). Re-arm with DPI_EV_READ/WRITE.
 */
int dpi_loop_mod(dpi_loop_t *loop, int fd, uint32_t events);
int dpi_loop_del(dpi_loop_t *loop, int fd);

int dpi_loop_run(dpi_loop_t *loop);   /* returns 0 after dpi_loop_stop() */
void dpi_loop_stop(dpi_loop_t *loop);

/* Thread-safe wakeup; `cb` runs on the loop thread, in order, soon. */
int dpi_loop_post(dpi_loop_t *loop, dpi_task_cb cb, void *user);
int dpi_loop_post_cleanup(dpi_loop_t *loop, dpi_task_cb cb, void *user,
                          void (*cleanup)(void *user));
int dpi_loop_post_task(dpi_loop_t *loop, dpi_loop_task_t *task);

void dpi_core_track_active(struct dpicore *core, dpi_active_t *active,
                           void *object, void (*close)(void *object));
void dpi_core_untrack_active(struct dpicore *core, dpi_active_t *active);
void dpi_core_close_active(struct dpicore *core);

uint64_t dpi_now_ms(void); /* CLOCK_MONOTONIC milliseconds */

/*
 * One-shot timer. cb runs on the loop thread. Cancel from any thread.
 * Cancelling from inside the callback is allowed. delay_ms == 0 fires on
 * the next loop turn.
 */
dpi_timer_t *dpi_timer_add(dpi_loop_t *loop, uint64_t delay_ms, dpi_task_cb cb, void *user);
void dpi_timer_cancel(dpi_timer_t *timer);

/* ================================================================== */
/* TLS parser (tls_parser.c)                                          */
/* ================================================================== */

typedef struct dpi_tls_info {
    bool is_tls;          /* record 0x16, version 0x03 0x00..0x04        */
    bool is_client_hello; /* handshake type 0x01                         */
    bool complete;        /* full ClientHello present in the buffer      */
    uint16_t record_version;
    uint16_t legacy_version;
    size_t sni_offset;    /* absolute offset of first SNI byte in buffer */
    size_t sni_len;
    size_t sni_mid;       /* sni_offset + sni_len / 2                    */
    size_t handshake_len; /* declared handshake length + 4               */
    size_t record_len;    /* complete first TLS record length (header+body) */
    char sni[DPI_MAX_SNI_LEN + 1];
} dpi_tls_info_t;

/* 1 = TLS record, 0 = not TLS, -1 = need more bytes (< 5). */
int dpi_tls_looks_like(const uint8_t *buf, size_t len);

/*
 * Total bytes of the first TLS record (5 + record length), or 0 when the
 * header is incomplete/invalid. Used to decide when the ClientHello is
 * fully buffered.
 */
size_t dpi_tls_record_total_len(const uint8_t *buf, size_t len);

/*
 * Parse a ClientHello. Returns 0 when `out` is filled (out->is_tls tells
 * whether the buffer actually held TLS), -EAGAIN when more bytes are
 * needed, -EPROTO on malformed input. Never reads past buf[len].
 */
int dpi_tls_parse_client_hello(const uint8_t *buf, size_t len, dpi_tls_info_t *out);

/* ================================================================== */
/* Desync pipeline (desync.c)                                         */
/* ================================================================== */

typedef enum dpi_payload_kind {
    DPI_PAYLOAD_RAW = 0,
    DPI_PAYLOAD_TLS = 1,
    DPI_PAYLOAD_HTTP = 2
} dpi_payload_kind_t;

typedef struct dpi_desync_plan {
    uint8_t *app_buf;     /* Stage A output, owned by the plan           */
    size_t app_len;
    size_t sni_offset;    /* updated SNI offset inside app_buf, or 0     */
    size_t sni_len;
    uint8_t kind;         /* dpi_payload_kind_t                          */

    /* Stage B segmentation over app_buf. Segment i covers
     * [seg_off[i], seg_off[i] + seg_len[i]). */
    uint16_t nseg;
    size_t seg_off[DPI_MAX_DESYNC_CHUNKS];
    size_t seg_len[DPI_MAX_DESYNC_CHUNKS];
    uint16_t seg_delay_ms[DPI_MAX_DESYNC_CHUNKS]; /* delay BEFORE segment */
    uint8_t seg_low_ttl[DPI_MAX_DESYNC_CHUNKS];   /* send with low TTL    */

    bool use_ttl;
    uint8_t low_ttl;
    bool use_oob;         /* inject one MSG_OOB byte before segment 0    */
    bool transformed;     /* a Stage A rewrite actually changed the bytes */
} dpi_desync_plan_t;

/*
 * Build the full plan for the first `len` payload bytes. `tls` may be NULL
 * or have is_tls == false for raw/HTTP payloads. Returns 0 on success and
 * fills plan (always at least one segment covering all bytes), or a
 * negative errno. The plan must be released with dpi_desync_plan_free().
 */
int dpi_desync_build_plan(const dpi_config_t *cfg, const uint8_t *data, size_t len,
                          const dpi_tls_info_t *tls, dpi_desync_plan_t *plan);
void dpi_desync_plan_free(dpi_desync_plan_t *plan);

/* Stage A primitives, individually testable. All allocate *out (caller
 * frees). Return 0 on success, negative errno on invalid input. */

/* Re-frame the handshake bytes in `in` (a complete TLS record) into
 * `n_records` valid records, splitting at split_at (clamped into
 * [5, in_len-1] and nudged to stay inside the record body). The inner
 * handshake header and its length field are never duplicated or changed.
 * new_sni_off receives the relocated SNI offset (or 0). */
int dpi_tls_record_split(const uint8_t *in, size_t in_len, size_t split_at,
                         unsigned n_records, uint8_t **out, size_t *out_len,
                         size_t *new_sni_off);

/* RFC 7685 padding: extend the ClientHello with a padding extension so the
 * handshake is at least `target` bytes (aligned to 4, capped at 4096). */
int dpi_tls_pad(const uint8_t *in, size_t in_len, size_t target,
                uint8_t **out, size_t *out_len);

/* Rewrite a plain-HTTP request: split is not applied here (that is Stage B),
 * this only re-cases "Host:" and optionally inserts a space. */
int dpi_http_host_mix(const uint8_t *in, size_t in_len, bool mix_case,
                      bool extra_space, uint8_t **out, size_t *out_len);

/* Transport helpers. Detect the connected socket family via getsockname(),
 * save the original TTL, and restore it. Return 0 on success. */
int dpi_sock_set_low_ttl(int fd, uint8_t low_ttl, int *orig_ttl,
                         int *level_out, int *opt_out);
int dpi_sock_restore_ttl(int fd, int orig_ttl, int level, int opt);

/* ================================================================== */
/* DNS (dns.c)                                                        */
/* ================================================================== */

typedef struct dpi_dns dpi_dns_t;

#define DPI_MAX_RESOLVED_ADDRS 4

/* Up to DPI_MAX_RESOLVED_ADDRS candidate addresses (port already applied)
 * for one host, in resolver preference order. The tunnel races/falls back
 * across this list instead of pinning a single possibly-dead address. */
typedef struct dpi_addr_list {
    struct sockaddr_storage addrs[DPI_MAX_RESOLVED_ADDRS];
    socklen_t lens[DPI_MAX_RESOLVED_ADDRS];
    size_t count;
} dpi_addr_list_t;

typedef void (*dpi_resolve_cb)(void *user, int err,
                               const dpi_addr_list_t *addrs);

/*
 * Create a resolver bound to `core`'s loop. server may be NULL/empty for
 * the system resolver, "ip" / "ip:port" / "[v6]:port" for direct UDP DNS,
 * or "https://..." for DoH (handled by the host DoH callback).
 */
int dpi_dns_create(struct dpicore *core, const char *server, uint16_t cache_ttl_sec,
                   dpi_dns_t **out);
void dpi_dns_destroy(dpi_dns_t *dns);
void dpi_dns_set_doh(dpi_dns_t *dns, dpi_doh_fn fn, void *user);
int dpi_dns_update(dpi_dns_t *dns, const char *server, uint16_t cache_ttl_sec);
void dpi_dns_flush_cache(dpi_dns_t *dns);

/*
 * Resolve asynchronously. When the loop remains active, an accepted operation
 * invokes `cb` exactly once on the loop thread, with err == 0 and a sockaddr
 * (port filled in) or err < 0. During shutdown, queued callbacks are cancelled
 * and their completion storage is reclaimed without invoking user callbacks.
 * `host` may be a literal IPv4/IPv6 address, in which case cb is posted
 * immediately. The callback must not free `dns`.
 */
int dpi_dns_resolve(dpi_dns_t *dns, const char *host, uint16_t port,
                    dpi_resolve_cb cb, void *user);

/* Wire codec, exposed for unit tests. */
int dpi_dns_build_query(const char *host, uint16_t id, uint8_t *out, size_t cap,
                        size_t *out_len);
int dpi_dns_parse_answer(const uint8_t *pkt, size_t len, uint16_t expect_id,
                         struct sockaddr_storage *out, size_t *out_count);

/* ================================================================== */
/* Listeners and tunnels (engine.c)                                   */
/* ================================================================== */

typedef struct dpi_listener dpi_listener_t;
typedef void (*dpi_accept_cb)(struct dpicore *core, int fd, void *user);

/* Open a listener; on_accept is called with an accepted, non-blocking,
 * SIGPIPE-safe fd. Returns 0 and sets *out, or negative errno. */
int dpi_listener_open(struct dpicore *core, const char *addr, uint16_t port,
                      int backlog, dpi_accept_cb on_accept, void *user,
                      dpi_listener_t **out);
void dpi_listener_close(dpi_listener_t *l);

/* Tunnel flags. */
#define DPI_TUNNEL_PLAIN_HTTP 0x1u /* rewrite absolute-URI requests client->upstream */

/*
 * Take ownership of client_fd and connect to host:port through the desync
 * pipeline. prebuf (may be NULL) is data already read from the client that
 * must be treated as the head of the client->server stream. Returns 0 when
 * ownership was taken, negative errno when the caller still owns the fd
 * (in which case the tunnel did not start; close it yourself).
 */
int dpi_tunnel_start(struct dpicore *core, int client_fd, const char *host,
                     uint16_t port, const uint8_t *prebuf, size_t prebuf_len,
                     uint32_t flags);

/* Reply with a minimal HTTP error and close. Used by the HTTP listener. */
void dpi_tunnel_http_error(struct dpicore *core, int fd, int status,
                           const char *reason);

/* ================================================================== */
/* Protocol listeners                                                 */
/* ================================================================== */

int dpi_http_proxy_start(struct dpicore *core);
void dpi_http_proxy_stop(struct dpicore *core);
int dpi_socks5_start(struct dpicore *core);
void dpi_socks5_stop(struct dpicore *core);
int dpi_pac_start(struct dpicore *core);
void dpi_pac_stop(struct dpicore *core);

/* ================================================================== */
/* HTTP request parsing (http_proxy.c), exposed for unit tests         */
/* ================================================================== */

typedef struct dpi_http_request {
    char method[16];
    char host[DPI_MAX_HOST_LEN];
    uint16_t port;
    char path[DPI_MAX_PATH_LEN];
    size_t header_len;   /* bytes consumed including the blank line */
    bool is_connect;
    bool absolute_uri;
} dpi_http_request_t;

/* 1 = complete request parsed, 0 = need more bytes, -EPROTO = malformed. */
int dpi_http_parse_request(const uint8_t *buf, size_t len, dpi_http_request_t *out);

/* Rewrite "GET http://host/path HTTP/1.1" to origin-form, strip
 * Proxy-Connection. Returns 0 and allocates *out. */
int dpi_http_rewrite_request(const uint8_t *buf, size_t len,
                             const dpi_http_request_t *req, uint8_t **out,
                             size_t *out_len);

/* ================================================================== */
/* SOCKS5 wire parsing (socks5.c), exposed for unit tests              */
/* ================================================================== */

/* Greeting: VER NMETHODS METHODS...; 1 complete, 0 need more, -EPROTO. */
int dpi_socks5_parse_greeting(const uint8_t *buf, size_t len, size_t *need);

/* Request: VER CMD RSV ATYP ADDR PORT; 1 complete, 0 need more, -EPROTO.
 * On success fills host (textual) and port. cmd_out receives the raw CMD. */
int dpi_socks5_parse_request(const uint8_t *buf, size_t len, char *host,
                             size_t hostcap, uint16_t *port, uint8_t *cmd_out,
                             size_t *need);

/* Build a reply: VER REP RSV ATYP BND.ADDR BND.PORT (10 bytes, IPv4 zero
 * when bnd is NULL). Returns bytes written. */
int dpi_socks5_build_reply(uint8_t *out, size_t cap, uint8_t rep,
                           const struct sockaddr *bnd);

#ifdef __cplusplus
}
#endif

#endif /* DPICORE_INTERNAL_H */
