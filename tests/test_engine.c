/* test_engine.c - buffers, address parsing, event loop and timers. */
#include "test_util.h"

#include "internal.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

/* ================================================================== */
/* Buffers and helpers                                                */
/* ================================================================== */

static void test_buffers(void) {
    dpi_buf_t b;
    uint8_t data[600];
    size_t i;

    dpi_buf_init(&b);
    T_CHECK(b.p == NULL);
    T_CHECK_EQ(b.len, 0);

    for (i = 0; i < sizeof(data); i++) {
        data[i] = (uint8_t)(i & 0xff);
    }
    T_CHECK_EQ(dpi_buf_append(&b, data, sizeof(data)), 0);
    T_CHECK_EQ(b.len, sizeof(data));
    T_CHECK(b.cap > b.len);
    T_CHECK_EQ(b.p[b.len], 0);
    T_CHECK_MEM_EQ(b.p, data, sizeof(data));

    T_CHECK_EQ(dpi_buf_append(&b, "0123456789", 10), 0);
    T_CHECK_EQ(b.len, 610);
    T_CHECK_EQ(b.p[b.len], 0);

    T_CHECK_EQ(dpi_buf_consume(&b, 100), 0);
    T_CHECK_EQ(b.len, 510);
    T_CHECK_EQ(b.p[0], data[100]);
    T_CHECK_EQ(b.p[b.len], 0);

    T_CHECK_EQ(dpi_buf_consume(&b, 1000), 0);
    T_CHECK_EQ(b.len, 0);
    T_CHECK_EQ(b.p[0], 0);

    T_CHECK_EQ(dpi_buf_append(&b, "", 0), 0);
    T_CHECK_EQ(b.len, 0);

    dpi_buf_free(&b);
    T_CHECK(b.p == NULL);
    T_CHECK_EQ(b.len, 0);
    T_CHECK_EQ(b.cap, 0);
}

static void test_hostport(void) {
    char host[DPI_MAX_HOST_LEN];
    uint16_t port = 0;

    T_CHECK_EQ(dpi_parse_hostport("example.com:443", host, sizeof(host), &port,
                                  80),
               0);
    T_CHECK(strcmp(host, "example.com") == 0);
    T_CHECK_EQ(port, 443);

    T_CHECK_EQ(dpi_parse_hostport("[::1]:8080", host, sizeof(host), &port, 80),
               0);
    T_CHECK(strcmp(host, "::1") == 0);
    T_CHECK_EQ(port, 8080);

    T_CHECK_EQ(dpi_parse_hostport("example.com", host, sizeof(host), &port, 80),
               0);
    T_CHECK(strcmp(host, "example.com") == 0);
    T_CHECK_EQ(port, 80);

    T_CHECK_EQ(dpi_parse_hostport("::1", host, sizeof(host), &port, 443), 0);
    T_CHECK(strcmp(host, "::1") == 0);
    T_CHECK_EQ(port, 443);

    T_CHECK_EQ(dpi_parse_hostport("[2001:db8::1]", host, sizeof(host), &port,
                                  443),
               0);
    T_CHECK(strcmp(host, "2001:db8::1") == 0);
    T_CHECK_EQ(port, 443);

    T_CHECK(dpi_parse_hostport("", host, sizeof(host), &port, 80) != 0);
    T_CHECK(dpi_parse_hostport(":80", host, sizeof(host), &port, 80) != 0);
    T_CHECK(dpi_parse_hostport("host:abc", host, sizeof(host), &port, 80) != 0);
    T_CHECK(dpi_parse_hostport("host:0", host, sizeof(host), &port, 80) != 0);
    T_CHECK(dpi_parse_hostport("host:70000", host, sizeof(host), &port, 80) !=
            0);
    T_CHECK(dpi_parse_hostport("[::1]x", host, sizeof(host), &port, 80) != 0);
    T_CHECK(dpi_parse_hostport("[::1", host, sizeof(host), &port, 80) != 0);
    T_CHECK(dpi_parse_hostport("a:1:2:3", host, sizeof(host), &port, 80) == 0);
    T_CHECK(strcmp(host, "a:1:2:3") == 0);
    T_CHECK_EQ(port, 80);
}

static void test_addr_to_str(void) {
    struct sockaddr_in sin;
    struct sockaddr_in6 sin6;
    char buf[128];
    uint16_t port = 0;

    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_port = htons(1234);
    sin.sin_addr.s_addr = htonl(0x7f000001u);
    T_CHECK(dpi_addr_to_str((const struct sockaddr *)&sin, buf, sizeof(buf),
                            &port) != NULL);
    T_CHECK(strcmp(buf, "127.0.0.1:1234") == 0);
    T_CHECK_EQ(port, 1234);

    memset(&sin6, 0, sizeof(sin6));
    sin6.sin6_family = AF_INET6;
    sin6.sin6_port = htons(443);
    sin6.sin6_addr = in6addr_loopback;
    T_CHECK(dpi_addr_to_str((const struct sockaddr *)&sin6, buf, sizeof(buf),
                            &port) != NULL);
    T_CHECK(strcmp(buf, "[::1]:443") == 0);
    T_CHECK_EQ(port, 443);
}

static void test_now_ms(void) {
    uint64_t a = dpi_now_ms();
    uint64_t b = dpi_now_ms();

    T_CHECK(a != 0);
    T_CHECK(b >= a);
}

/* ================================================================== */
/* Event loop                                                         */
/* ================================================================== */

static void *loop_thread_fn(void *arg) {
    (void)dpi_loop_run((dpi_loop_t *)arg);
    return NULL;
}

struct post_ctx {
    dpi_loop_t *loop;
    int write_fd;
    pthread_t loop_thread;
    int task_ran;
    int read_ran;
    int read_val;
};

static void post_write_task(void *user) {
    struct post_ctx *c = (struct post_ctx *)user;
    char b = 'Z';

    c->task_ran = 1;
    T_CHECK(pthread_equal(pthread_self(), c->loop_thread));
    T_CHECK_EQ(write(c->write_fd, &b, 1), 1);
}

static void post_read_cb(dpi_loop_t *loop, int fd, uint32_t events, void *user) {
    struct post_ctx *c = (struct post_ctx *)user;
    char b = 0;
    ssize_t n;

    (void)events;
    c->read_ran++;
    n = read(fd, &b, 1);
    if (n == 1) {
        c->read_val = b;
    }
    dpi_loop_stop(loop);
}

static void test_loop_post_and_read(void) {
    struct post_ctx c;
    dpi_loop_t *loop = NULL;
    pthread_t th;
    int sv[2];

    memset(&c, 0, sizeof(c));
    T_CHECK_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    T_CHECK_EQ(dpi_set_nonblock(sv[0]), 0);
    T_CHECK_EQ(dpi_loop_init(&loop), 0);

    c.loop = loop;
    c.write_fd = sv[1];
    T_CHECK_EQ(dpi_loop_add(loop, sv[0], DPI_EV_READ, post_read_cb, &c), 0);
    T_CHECK_EQ(pthread_create(&th, NULL, loop_thread_fn, loop), 0);
    c.loop_thread = th;

    T_CHECK_EQ(dpi_loop_post(loop, post_write_task, &c), 0);
    T_CHECK_EQ(pthread_join(th, NULL), 0);

    T_CHECK_EQ(c.task_ran, 1);
    T_CHECK_EQ(c.read_ran, 1);
    T_CHECK_EQ(c.read_val, 'Z');

    dpi_loop_free(loop);
    close(sv[0]);
    close(sv[1]);
}

struct timer_ctx {
    dpi_loop_t *loop;
    int order[3];
    int count;
};

struct timer_item {
    struct timer_ctx *ctx;
    int which;
};

static void timer_cb(void *user) {
    struct timer_item *it = (struct timer_item *)user;

    if (it->ctx->count < 3) {
        it->ctx->order[it->ctx->count] = it->which;
    }
    it->ctx->count++;
    if (it->ctx->count >= 3) {
        dpi_loop_stop(it->ctx->loop);
    }
}

static void test_timer_order(void) {
    struct timer_ctx ctx;
    struct timer_item items[3];
    dpi_loop_t *loop = NULL;
    pthread_t th;
    uint64_t delays[3] = {60, 10, 30};
    int i;

    memset(&ctx, 0, sizeof(ctx));
    T_CHECK_EQ(dpi_loop_init(&loop), 0);
    ctx.loop = loop;

    for (i = 0; i < 3; i++) {
        items[i].ctx = &ctx;
        items[i].which = i;
        T_CHECK(dpi_timer_add(loop, delays[i], timer_cb, &items[i]) != NULL);
    }

    T_CHECK_EQ(pthread_create(&th, NULL, loop_thread_fn, loop), 0);
    T_CHECK_EQ(pthread_join(th, NULL), 0);

    T_CHECK_EQ(ctx.count, 3);
    T_CHECK_EQ(ctx.order[0], 1);
    T_CHECK_EQ(ctx.order[1], 2);
    T_CHECK_EQ(ctx.order[2], 0);

    dpi_loop_free(loop);
}

struct cancel_ctx {
    dpi_loop_t *loop;
    int cancelled_ran;
    int stop_ran;
};

static void cancelled_cb(void *user) {
    struct cancel_ctx *c = (struct cancel_ctx *)user;
    c->cancelled_ran++;
}

static void cancel_stop_cb(void *user) {
    struct cancel_ctx *c = (struct cancel_ctx *)user;
    c->stop_ran++;
    dpi_loop_stop(c->loop);
}

static void test_timer_cancel(void) {
    struct cancel_ctx ctx;
    dpi_loop_t *loop = NULL;
    dpi_timer_t *t1;
    dpi_timer_t *t2;
    pthread_t th;

    memset(&ctx, 0, sizeof(ctx));
    T_CHECK_EQ(dpi_loop_init(&loop), 0);
    ctx.loop = loop;

    t1 = dpi_timer_add(loop, 10, cancelled_cb, &ctx);
    T_CHECK(t1 != NULL);
    dpi_timer_cancel(t1);
    t2 = dpi_timer_add(loop, 20, cancel_stop_cb, &ctx);
    T_CHECK(t2 != NULL);

    T_CHECK_EQ(pthread_create(&th, NULL, loop_thread_fn, loop), 0);
    T_CHECK_EQ(pthread_join(th, NULL), 0);

    T_CHECK_EQ(ctx.cancelled_ran, 0);
    T_CHECK_EQ(ctx.stop_ran, 1);

    dpi_loop_free(loop);
}

struct mod_ctx {
    dpi_loop_t *loop;
    int fd;
    int peer_fd;  /* store the actual peer fd instead of assuming fd+1 */
    int read_count;
    int stop_ran;
    char last_byte;
};

static void mod_read_cb(dpi_loop_t *loop, int fd, uint32_t events, void *user) {
    struct mod_ctx *c = (struct mod_ctx *)user;
    char b;

    (void)loop;
    (void)events;
    c->read_count++;
    if (read(fd, &b, 1) == 1) {
        c->last_byte = b;
    }
}

static void mod_task(void *user) {
    struct mod_ctx *c = (struct mod_ctx *)user;
    char b = 'x';

    T_CHECK_EQ(dpi_loop_mod(c->loop, c->fd, DPI_EV_READ), 0);
    T_CHECK_EQ(dpi_loop_mod(c->loop, c->fd, 0), 0);
    T_CHECK_EQ(dpi_loop_mod(c->loop, c->fd, 0), 0);
    T_CHECK_EQ(write(c->peer_fd, &b, 1), 1);
}

static void mod_stop_cb(void *user) {
    struct mod_ctx *c = (struct mod_ctx *)user;
    c->stop_ran++;
    dpi_loop_stop(c->loop);
}

static void test_loop_mod_zero(void) {
    struct mod_ctx ctx;
    dpi_loop_t *loop = NULL;
    pthread_t th;
    int sv[2];
    char b;

    memset(&ctx, 0, sizeof(ctx));
    T_CHECK_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    T_CHECK_EQ(dpi_set_nonblock(sv[0]), 0);
    T_CHECK_EQ(dpi_loop_init(&loop), 0);
    ctx.loop = loop;
    ctx.fd = sv[0];
    ctx.peer_fd = sv[1];

    T_CHECK_EQ(dpi_loop_add(loop, sv[0], DPI_EV_READ, mod_read_cb, &ctx), 0);
    T_CHECK_EQ(pthread_create(&th, NULL, loop_thread_fn, loop), 0);

    T_CHECK_EQ(dpi_loop_post(loop, mod_task, &ctx), 0);
    T_CHECK(dpi_timer_add(loop, 40, mod_stop_cb, &ctx) != NULL);
    T_CHECK_EQ(pthread_join(th, NULL), 0);

    T_CHECK_EQ(ctx.read_count, 0);
    T_CHECK_EQ(ctx.stop_ran, 1);
    T_CHECK_EQ(read(sv[0], &b, 1), 1);
    T_CHECK_EQ(b, 'x');

    dpi_loop_free(loop);
    close(sv[0]);
    close(sv[1]);
}

struct stop_ctx {
    dpi_loop_t *loop;
    int ran;
};

static void stop_ctx_task(void *user) {
    struct stop_ctx *c = (struct stop_ctx *)user;
    c->ran = 1;
    dpi_loop_stop(c->loop);
}

static void test_loop_stop_from_task(void) {
    struct stop_ctx ctx;
    dpi_loop_t *loop = NULL;

    memset(&ctx, 0, sizeof(ctx));
    T_CHECK_EQ(dpi_loop_init(&loop), 0);
    ctx.loop = loop;
    T_CHECK_EQ(dpi_loop_post(loop, stop_ctx_task, &ctx), 0);
    T_CHECK_EQ(dpi_loop_run(loop), 0);
    T_CHECK_EQ(ctx.ran, 1);
    dpi_loop_free(loop);
}

static void test_loop_add_errors(void) {
    dpi_loop_t *loop = NULL;
    int sv[2];

    T_CHECK_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, sv), 0);
    T_CHECK_EQ(dpi_loop_init(&loop), 0);
    T_CHECK(dpi_loop_add(loop, sv[0], 0, NULL, NULL) < 0);
    T_CHECK(dpi_loop_mod(loop, sv[0], DPI_EV_READ) < 0);
    T_CHECK(dpi_loop_del(loop, sv[0]) < 0);
    T_CHECK_EQ(dpi_loop_add(loop, sv[0], DPI_EV_READ, mod_read_cb, NULL), 0);
    T_CHECK_EQ(dpi_loop_del(loop, sv[0]), 0);
    dpi_loop_free(loop);
    close(sv[0]);
    close(sv[1]);
}

/* ================================================================== */
/* Config defaults, presets and clamping (locked contract surface)    */
/* ================================================================== */

static void test_config(void) {
    dpi_config_t cfg;
    struct dpicore *core;

    dpi_config_default(&cfg);
    T_CHECK_EQ(cfg.http_port, 8080);
    T_CHECK_EQ(cfg.socks_port, 10808);
    T_CHECK_EQ(cfg.pac_port, 8081);
    T_CHECK(cfg.enable_http && cfg.enable_socks && cfg.enable_pac);
    T_CHECK_EQ(cfg.flags, 0);
    T_CHECK_EQ(cfg.preset, DPI_PRESET_NONE);
    T_CHECK_EQ(cfg.tcp_split_count, 3);
    T_CHECK_EQ(cfg.tls_record_count, 2);
    T_CHECK_EQ(cfg.chunk_delay_ms, 1);
    T_CHECK_EQ(cfg.ttl, 1);
    T_CHECK_EQ(cfg.ttl_delay_ms, 2);
    T_CHECK(cfg.fast_retransmit_tail);
    T_CHECK_EQ(cfg.initial_wait_ms, 120);
    T_CHECK_EQ(cfg.initial_buf_max, DPI_MAX_INITIAL_BUF);
    T_CHECK_EQ(cfg.io_timeout_ms, 65535);
    T_CHECK_EQ(cfg.dns_cache_ttl_sec, 300);
    T_CHECK(strcmp(cfg.bind_addr, "127.0.0.1") == 0);

    memset(&cfg, 0xFF, sizeof(cfg));
    T_CHECK_EQ(dpi_config_apply_preset(&cfg, DPI_PRESET_NONE), 0);
    T_CHECK_EQ(cfg.flags, 0);
    T_CHECK_EQ(cfg.preset, DPI_PRESET_NONE);

    memset(&cfg, 0xFF, sizeof(cfg));
    T_CHECK_EQ(dpi_config_apply_preset(&cfg, DPI_PRESET_TLS_REC_SPLIT), 0);
    T_CHECK_EQ(cfg.flags, DPI_STRAT_TLS_REC_SPLIT);
    T_CHECK_EQ(cfg.tls_record_count, 2);

    memset(&cfg, 0xFF, sizeof(cfg));
    T_CHECK_EQ(dpi_config_apply_preset(&cfg, DPI_PRESET_TLS_TCP_SPLIT), 0);
    T_CHECK_EQ(cfg.flags, DPI_STRAT_TLS_REC_SPLIT | DPI_STRAT_TCP_SPLIT);
    T_CHECK_EQ(cfg.tls_record_count, 2);
    T_CHECK_EQ(cfg.tcp_split_count, 3);

    memset(&cfg, 0xFF, sizeof(cfg));
    T_CHECK_EQ(dpi_config_apply_preset(&cfg, DPI_PRESET_TTL_DISORDER_FAST), 0);
    T_CHECK_EQ(cfg.flags, DPI_STRAT_TTL_DISORDER);
    T_CHECK_EQ(cfg.ttl, 1);
    T_CHECK_EQ(cfg.ttl_delay_ms, 2);
    T_CHECK(cfg.fast_retransmit_tail);

    memset(&cfg, 0xFF, sizeof(cfg));
    T_CHECK_EQ(dpi_config_apply_preset(&cfg, DPI_PRESET_AGGRESSIVE), 0);
    T_CHECK_EQ(cfg.flags, DPI_STRAT_TLS_REC_SPLIT | DPI_STRAT_TCP_SPLIT |
                              DPI_STRAT_TTL_DISORDER | DPI_STRAT_TLS_PAD);
    T_CHECK_EQ(cfg.tls_record_count, 3);
    T_CHECK_EQ(cfg.tcp_split_count, 4);
    T_CHECK_EQ(cfg.pad_target, 512);

    /* CUSTOM preserves caller fields but records the preset value. */
    memset(&cfg, 0xFF, sizeof(cfg));
    cfg.flags = 0x1234;
    T_CHECK_EQ(dpi_config_apply_preset(&cfg, DPI_PRESET_CUSTOM), 0);
    T_CHECK_EQ(cfg.flags, 0x1234);
    T_CHECK_EQ(cfg.preset, DPI_PRESET_CUSTOM);

    T_CHECK(dpi_config_apply_preset(&cfg, (dpi_preset_t)99) != 0);
    T_CHECK(dpi_config_apply_preset(NULL, DPI_PRESET_NONE) != 0);
    T_CHECK(strcmp(dpi_preset_name(DPI_PRESET_AGGRESSIVE), "Aggressive") == 0);
    T_CHECK(strcmp(dpi_preset_name((dpi_preset_t)99), "Custom") == 0);
    T_CHECK(dpi_version_string() != NULL);

    /* Clamping on create: poisoned config is sanitized in the copy. */
    memset(&cfg, 0, sizeof(cfg));
    cfg.ttl = 255;
    cfg.ttl_delay_ms = 0;
    cfg.chunk_delay_ms = 99;
    cfg.tcp_split_count = 1;
    cfg.tls_record_count = 99;
    cfg.initial_wait_ms = 60000;
    cfg.initial_buf_max = 0;
    cfg.io_timeout_ms = 0;
    cfg.dns_cache_ttl_sec = 0;
    cfg.flags = 0xFFFFFF00u | DPI_STRAT_TLS_PAD;
    cfg.preset = 99;
    memset(cfg.bind_addr, 'x', sizeof(cfg.bind_addr));
    core = dpicore_create(&cfg, NULL, NULL);
    T_CHECK(core != NULL);
    if (core != NULL) {
        T_CHECK_EQ(core->cfg.ttl, 6);
        T_CHECK_EQ(core->cfg.ttl_delay_ms, 2);
        T_CHECK_EQ(core->cfg.chunk_delay_ms, 10);
        T_CHECK_EQ(core->cfg.tcp_split_count, 2);
        T_CHECK_EQ(core->cfg.tls_record_count, 4);
        T_CHECK_EQ(core->cfg.initial_wait_ms, 5000);
        T_CHECK_EQ(core->cfg.initial_buf_max, DPI_MAX_INITIAL_BUF);
        T_CHECK_EQ(core->cfg.io_timeout_ms, 65535);
        T_CHECK_EQ(core->cfg.dns_cache_ttl_sec, 300);
        T_CHECK_EQ(core->cfg.flags, DPI_STRAT_TLS_PAD);
        T_CHECK_EQ(core->cfg.preset, DPI_PRESET_CUSTOM);
        T_CHECK_EQ(core->cfg.bind_addr[sizeof(core->cfg.bind_addr) - 1], 0);
        dpicore_destroy(core);
    }

    /* String helpers truncate and always NUL-terminate. */
    {
        char big[600];
        memset(big, 'y', sizeof(big) - 1);
        big[sizeof(big) - 1] = '\0';
        dpi_config_default(&cfg);
        dpi_config_set_dns_server(&cfg, big);
        T_CHECK_EQ(strlen(dpi_config_get_dns_server(&cfg)),
                   DPI_MAX_DNS_SERVER - 1);
        dpi_config_set_pac_bypass(&cfg, big);
        T_CHECK_EQ(strlen(dpi_config_get_pac_bypass(&cfg)),
                   DPI_MAX_PAC_RULES - 1);
        dpi_config_set_bind_addr(&cfg, NULL);
        T_CHECK_EQ(strlen(dpi_config_get_bind_addr(&cfg)), 0);
    }
}

/* ================================================================== */
/* Lifecycle invariants                                               */
/* ================================================================== */

/* Portable two-thread rendezvous (Darwin has no pthread_barrier_*):
 * both threads block until the second arrival releases both. */
struct test_barrier {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    int arrived;
};

static void test_barrier_init(struct test_barrier *b) {
    pthread_mutex_init(&b->lock, NULL);
    pthread_cond_init(&b->cond, NULL);
    b->arrived = 0;
}

static void test_barrier_wait(struct test_barrier *b) {
    pthread_mutex_lock(&b->lock);
    if (++b->arrived >= 2) {
        pthread_cond_broadcast(&b->cond);
    } else {
        while (b->arrived < 2) {
            pthread_cond_wait(&b->cond, &b->lock);
        }
    }
    pthread_mutex_unlock(&b->lock);
}

static void test_barrier_destroy(struct test_barrier *b) {
    pthread_mutex_destroy(&b->lock);
    pthread_cond_destroy(&b->cond);
}

struct conc_stop_ctx {
    dpicore_t *core;
    struct test_barrier *barrier;
    int rc;
};

static void *conc_stop_main(void *arg) {
    struct conc_stop_ctx *c = (struct conc_stop_ctx *)arg;

    test_barrier_wait(c->barrier);
    c->rc = dpicore_stop(c->core);
    return NULL;
}

static void sleep_ms_test(int ms) {
    struct timespec ts;

    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    (void)nanosleep(&ts, NULL);
}

static void test_lifecycle(void) {
    dpi_config_t cfg;
    dpicore_t *core;
    dpi_stats_t st;
    uint16_t http_port;
    int iter;

    T_CHECK_EQ(dpicore_start(NULL), -EINVAL);
    T_CHECK_EQ(dpicore_stop(NULL), -EINVAL);
    T_CHECK_EQ(dpicore_get_stats(NULL, &st), -EINVAL);
    dpi_config_default(&cfg);
    T_CHECK_EQ(dpicore_update_config(NULL, &cfg), -EINVAL);

    cfg.http_port = 0;
    cfg.socks_port = 0;
    cfg.pac_port = 0;
    core = dpicore_create(&cfg, NULL, NULL);
    T_CHECK(core != NULL);
    if (core == NULL) {
        return;
    }
    T_CHECK_EQ(dpicore_update_config(core, NULL), -EINVAL);
    T_CHECK_EQ(dpicore_get_stats(core, NULL), -EINVAL);
    T_CHECK_EQ(dpicore_stop(core), 0); /* stop before start */
    T_CHECK_EQ(dpicore_start(core), 0);
    T_CHECK_EQ(dpicore_start(core), 0); /* double start is a no-op */
    http_port = dpicore_http_port(core);
    T_CHECK(http_port != 0);

    /* Listener identity is immutable while running. */
    {
        dpi_config_t upd = cfg;

        upd.http_port = 9999;
        upd.socks_port = 9998;
        upd.pac_port = 9997;
        upd.enable_http = false;
        upd.enable_socks = false;
        upd.enable_pac = false;
        dpi_config_set_bind_addr(&upd, "0.0.0.0");
        upd.verbose = true;
        T_CHECK_EQ(dpicore_update_config(core, &upd), 0);
        /* Poll until the posted update is applied (verbose flips), so the
         * identity assertions below cannot pass vacuously pre-apply. */
        {
            uint64_t deadline = dpi_now_ms() + 3000;

            while (!core->cfg.verbose && dpi_now_ms() < deadline) {
                sleep_ms_test(5);
            }
            T_CHECK(core->cfg.verbose);
        }
        T_CHECK_EQ(dpicore_http_port(core), http_port);
        T_CHECK(core->cfg.enable_http);
        T_CHECK(strcmp(core->cfg.bind_addr, "127.0.0.1") == 0);
    }

    T_CHECK_EQ(dpicore_stop(core), 0);
    T_CHECK_EQ(dpicore_stop(core), 0); /* double stop */
    T_CHECK_EQ(dpicore_start(core), 0); /* restart same handle */
    T_CHECK_EQ(dpicore_stop(core), 0);
    dpicore_destroy(core);

    /* Bind conflict: start fails and releases everything it bound. */
    {
        int hold = socket(AF_INET, SOCK_STREAM, 0);
        struct sockaddr_in sin;
        socklen_t slen = sizeof(sin);
        uint16_t held_port = 0;

        T_CHECK(hold >= 0);
        if (hold >= 0) {
            int one = 1;
            (void)setsockopt(hold, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
            memset(&sin, 0, sizeof(sin));
            sin.sin_family = AF_INET;
            sin.sin_addr.s_addr = htonl(0x7f000001u);
            sin.sin_port = 0;
            T_CHECK_EQ(bind(hold, (struct sockaddr *)&sin, sizeof(sin)), 0);
            T_CHECK_EQ(listen(hold, 4), 0);
            T_CHECK_EQ(getsockname(hold, (struct sockaddr *)&sin, &slen), 0);
            held_port = ntohs(sin.sin_port);

            dpi_config_default(&cfg);
            cfg.enable_http = true;
            cfg.enable_socks = false;
            cfg.enable_pac = false;
            cfg.http_port = held_port;
            core = dpicore_create(&cfg, NULL, NULL);
            T_CHECK(core != NULL);
            if (core != NULL) {
                T_CHECK(dpicore_start(core) != 0);
                dpicore_destroy(core);
            }
            close(hold);

            core = dpicore_create(&cfg, NULL, NULL);
            T_CHECK(core != NULL);
            if (core != NULL) {
                T_CHECK_EQ(dpicore_start(core), 0);
                T_CHECK_EQ(dpicore_stop(core), 0);
                dpicore_destroy(core);
            }
        }
    }

    /* Concurrent double-stop must join/teardown exactly once. */
    for (iter = 0; iter < 30; iter++) {
        struct test_barrier barrier;
        struct conc_stop_ctx a;
        struct conc_stop_ctx b;
        pthread_t ta;
        pthread_t tb;

        dpi_config_default(&cfg);
        cfg.http_port = 0;
        cfg.socks_port = 0;
        cfg.pac_port = 0;
        core = dpicore_create(&cfg, NULL, NULL);
        T_CHECK(core != NULL);
        if (core == NULL) {
            continue;
        }
        T_CHECK_EQ(dpicore_start(core), 0);
        test_barrier_init(&barrier);
        a.core = core;
        a.barrier = &barrier;
        a.rc = -999;
        b.core = core;
        b.barrier = &barrier;
        b.rc = -999;
        T_CHECK_EQ(pthread_create(&ta, NULL, conc_stop_main, &a), 0);
        T_CHECK_EQ(pthread_create(&tb, NULL, conc_stop_main, &b), 0);
        pthread_join(ta, NULL);
        pthread_join(tb, NULL);
        test_barrier_destroy(&barrier);
        T_CHECK_EQ(a.rc, 0);
        T_CHECK_EQ(b.rc, 0);
        dpicore_destroy(core);
    }
}

int test_engine_suite(void) {
    T_SUITE_BEGIN("engine");
    test_buffers();
    test_hostport();
    test_addr_to_str();
    test_now_ms();
    test_loop_add_errors();
    test_loop_post_and_read();
    test_timer_order();
    test_timer_cancel();
    test_loop_mod_zero();
    test_loop_stop_from_task();
    test_config();
    test_lifecycle();
    return g_failures;
}
