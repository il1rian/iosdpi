/* test_engine.c - buffers, address parsing, event loop and timers. */
#include "test_util.h"

#include "internal.h"

#include <pthread.h>
#include <string.h>
#include <sys/socket.h>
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
    return g_failures;
}
