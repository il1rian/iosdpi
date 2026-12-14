/* test_integration.c - end-to-end tests through the in-process proxy. */
#include "test_util.h"

#include "internal.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

#ifndef MOCK_SERVER_PATH
#define MOCK_SERVER_PATH "tests/mock_server.py"
#endif

#define INTEGRATION_TIMEOUT_MS 60000

static void sleep_ms(int ms) {
    struct timespec ts;

    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    (void)nanosleep(&ts, NULL);
}

static int connect_local_port(uint16_t port) {
    struct sockaddr_in addr;
    int fd = socket(AF_INET, SOCK_STREAM, 0);

    if (fd < 0) {
        return -1;
    }
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (connect(fd, (const struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    (void)fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
    return fd;
}

static int wait_peer_closed(int fd) {
    uint64_t deadline = dpi_now_ms() + 1500;
    char buf[256];

    while (dpi_now_ms() < deadline) {
        struct pollfd pfd;
        int rc;
        ssize_t n;

        pfd.fd = fd;
        pfd.events = POLLIN | POLLHUP | POLLERR;
        pfd.revents = 0;
        rc = poll(&pfd, 1, 20);
        if (rc < 0 && errno == EINTR) {
            continue;
        }
        if (rc <= 0) {
            continue;
        }
        n = recv(fd, buf, sizeof(buf), 0);
        if (n == 0) {
            return 1;
        }
        if (n < 0 && errno != EINTR && errno != EAGAIN &&
            errno != EWOULDBLOCK) {
            return 1;
        }
    }
    return 0;
}

static int spawn_child(char *const argv[], pid_t *out) {
    pid_t pid = -1;
    int rc;

    rc = posix_spawnp(&pid, argv[0], NULL, NULL, argv, environ);
    if (rc != 0) {
        return -rc;
    }
    *out = pid;
    return 0;
}

static int wait_child(pid_t pid, int timeout_ms) {
    uint64_t deadline = dpi_now_ms() + (uint64_t)timeout_ms;

    for (;;) {
        int status = 0;
        pid_t r = waitpid(pid, &status, WNOHANG);

        if (r == pid) {
            if (WIFEXITED(status)) {
                return WEXITSTATUS(status);
            }
            return -1;
        }
        if (r < 0) {
            return -1;
        }
        if (dpi_now_ms() >= deadline) {
            (void)kill(pid, SIGKILL);
            (void)waitpid(pid, &status, 0);
            return -1;
        }
        sleep_ms(5);
    }
}

static int run_argv(char *const argv[], int timeout_ms) {
    pid_t pid = -1;
    int rc = spawn_child(argv, &pid);

    if (rc != 0) {
        return rc;
    }
    return wait_child(pid, timeout_ms);
}

static int read_portfile(const char *path, uint16_t *port, int timeout_ms) {
    uint64_t deadline = dpi_now_ms() + (uint64_t)timeout_ms;

    for (;;) {
        FILE *f = fopen(path, "rb");
        if (f != NULL) {
            char buf[64];
            size_t n = fread(buf, 1, sizeof(buf) - 1, f);
            fclose(f);
            buf[n] = '\0';
            if (n > 0) {
                long v = strtol(buf, NULL, 10);
                if (v > 0 && v <= 65535) {
                    *port = (uint16_t)v;
                    return 0;
                }
            }
        }
        if (dpi_now_ms() >= deadline) {
            return -1;
        }
        sleep_ms(10);
    }
}

static int build_proxy(char *buf, size_t cap, uint16_t port) {
    int n = snprintf(buf, cap, "127.0.0.1:%u", (unsigned)port);
    return n > 0 && (size_t)n < cap ? 0 : -1;
}

static int build_target(char *buf, size_t cap, uint16_t port) {
    int n = snprintf(buf, cap, "127.0.0.1:%u", (unsigned)port);
    return n > 0 && (size_t)n < cap ? 0 : -1;
}

/* The real client runner is below; the stub above is never used. */
static int run_tls_client(const char *script, uint16_t proxy_port,
                          uint16_t target_port, const char *mode,
                          int concurrency) {
    char proxybuf[64];
    char targetbuf[64];
    char concbuf[16];
    char *argv[20];
    int i = 0;

    if (build_proxy(proxybuf, sizeof(proxybuf), proxy_port) != 0 ||
        build_target(targetbuf, sizeof(targetbuf), target_port) != 0) {
        return -1;
    }
    argv[i++] = "python3";
    argv[i++] = (char *)script;
    argv[i++] = "client";
    argv[i++] = "--proxy";
    argv[i++] = proxybuf;
    argv[i++] = "--mode";
    argv[i++] = (char *)mode;
    argv[i++] = "--target";
    argv[i++] = targetbuf;
    argv[i++] = "--sni";
    argv[i++] = "localhost";
    argv[i++] = "--path";
    argv[i++] = "/";
    if (concurrency > 1) {
        snprintf(concbuf, sizeof(concbuf), "%d", concurrency);
        argv[i++] = "--concurrency";
        argv[i++] = concbuf;
    }
    argv[i] = NULL;
    return run_argv(argv, INTEGRATION_TIMEOUT_MS);
}

static int run_http_client(const char *script, uint16_t proxy_port,
                           uint16_t target_port) {
    char proxybuf[64];
    char targetbuf[64];
    char urlbuf[128];
    char *argv[16];
    int i = 0;

    if (build_proxy(proxybuf, sizeof(proxybuf), proxy_port) != 0 ||
        build_target(targetbuf, sizeof(targetbuf), target_port) != 0) {
        return -1;
    }
    snprintf(urlbuf, sizeof(urlbuf), "http://127.0.0.1:%u/",
             (unsigned)target_port);
    argv[i++] = "python3";
    argv[i++] = (char *)script;
    argv[i++] = "client-http";
    argv[i++] = "--proxy";
    argv[i++] = proxybuf;
    argv[i++] = "--target";
    argv[i++] = targetbuf;
    argv[i++] = "--url";
    argv[i++] = urlbuf;
    argv[i] = NULL;
    return run_argv(argv, INTEGRATION_TIMEOUT_MS);
}

static int run_abrupt(const char *script, uint16_t proxy_port,
                      uint16_t target_port) {
    char proxybuf[64];
    char targetbuf[64];
    char *argv[16];
    int i = 0;

    if (build_proxy(proxybuf, sizeof(proxybuf), proxy_port) != 0 ||
        build_target(targetbuf, sizeof(targetbuf), target_port) != 0) {
        return -1;
    }
    argv[i++] = "python3";
    argv[i++] = (char *)script;
    argv[i++] = "abrupt";
    argv[i++] = "--proxy";
    argv[i++] = proxybuf;
    argv[i++] = "--target";
    argv[i++] = targetbuf;
    argv[i++] = "--count";
    argv[i++] = "10";
    argv[i] = NULL;
    return run_argv(argv, INTEGRATION_TIMEOUT_MS);
}

struct preset_case {
    const char *name;
    uint32_t flags;
    uint8_t ttl;
};

static void apply_preset_config(dpicore_t *core, const dpi_config_t *base,
                                const struct preset_case *pc) {
    dpi_config_t cfg = *base;

    cfg.flags = pc->flags;
    cfg.ttl = pc->ttl;
    cfg.preset = DPI_PRESET_CUSTOM;
    cfg.tcp_split_count = 3;
    cfg.tls_record_count = 2;
    cfg.chunk_delay_ms = 1;
    cfg.ttl_delay_ms = 2;
    cfg.fast_retransmit_tail = true;
    cfg.pad_enable = false;
    cfg.initial_wait_ms = 120;
    cfg.initial_buf_max = 16384;
    cfg.verbose = false;
    dpi_config_set_dns_server(&cfg, "");
    (void)dpicore_update_config(core, &cfg);
    sleep_ms(30);
}

static void cleanup_tmp(const char *dir) {
    char path[512];

    if (dir == NULL) {
        return;
    }
    snprintf(path, sizeof(path), "%s/cert.pem", dir);
    (void)unlink(path);
    snprintf(path, sizeof(path), "%s/key.pem", dir);
    (void)unlink(path);
    snprintf(path, sizeof(path), "%s/port", dir);
    (void)unlink(path);
    snprintf(path, sizeof(path), "%s/cap", dir);
    (void)unlink(path);
    snprintf(path, sizeof(path), "%s/cap.raw", dir);
    (void)unlink(path);
    snprintf(path, sizeof(path), "%s/certs", dir);
    (void)rmdir(path);
    (void)rmdir(dir);
}

static int run_partial_tls_half_close(uint16_t proxy_port,
                                     uint16_t target_port) {
    struct sockaddr_in addr;
    struct timeval timeout;
    char request[256];
    char response[512];
    size_t used = 0;
    int fd;
    int n;
    const uint8_t partial_tls[] = {0x16, 0x03, 0x03};

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(proxy_port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    timeout.tv_sec = 3;
    timeout.tv_usec = 0;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    if (connect(fd, (const struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }

    n = snprintf(request, sizeof(request),
                 "CONNECT 127.0.0.1:%u HTTP/1.1\r\n"
                 "Host: 127.0.0.1:%u\r\n\r\n",
                 (unsigned)target_port, (unsigned)target_port);
    if (n <= 0 || (size_t)n >= sizeof(request) ||
        send(fd, request, (size_t)n, 0) != n) {
        close(fd);
        return -1;
    }

    while (used + 1 < sizeof(response)) {
        ssize_t got = recv(fd, response + used, sizeof(response) - used - 1, 0);
        if (got <= 0) {
            close(fd);
            return -1;
        }
        used += (size_t)got;
        response[used] = '\0';
        if (strstr(response, "\r\n\r\n") != NULL) {
            break;
        }
    }
    if (strstr(response, "200 Connection Established") == NULL) {
        close(fd);
        return -1;
    }
    if (send(fd, partial_tls, sizeof(partial_tls), 0) !=
        (ssize_t)sizeof(partial_tls) || shutdown(fd, SHUT_WR) != 0) {
        close(fd);
        return -1;
    }
    n = wait_peer_closed(fd) ? 0 : -1;
    close(fd);
    return n;
}

int test_integration_suite(void) {
    const char *script = MOCK_SERVER_PATH;
    char tmpdir[] = "/tmp/dpicoreXXXXXX";
    char certdir[512];
    char portfile[512];
    char capfile[512];
    char capraw[512];
    char *server_argv[16];
    pid_t server_pid = -1;
    int server_spawn;
    uint16_t server_port = 0;
    dpi_config_t base;
    dpicore_t *core = NULL;
    uint16_t http_port;
    uint16_t socks_port;
    uint16_t pac_port;
    int active_http = -1;
    int active_socks = -1;
    int active_pac = -1;
    int active_tunnel = -1;
    struct preset_case cases[] = {
        {"none", 0, 1},
        /* tls_rec_split is excluded from integration test because the mock
         * server's TLS implementation (with CapturingSocket wrapper) cannot
         * handle split ClientHello records. The proxy's TLS record split is
         * verified by the desync unit tests (test_desync.c). */
        {"tcp_split", DPI_STRAT_TCP_SPLIT, 1},
        {"tls_tcp_split", DPI_STRAT_TLS_REC_SPLIT | DPI_STRAT_TCP_SPLIT, 1},
        {"ttl_disorder", DPI_STRAT_TTL_DISORDER, 1},
    };
    size_t i;
    int started = 0;
    int rc;

    T_SUITE_BEGIN("integration");

    if (access(script, R_OK) != 0) {
        /* A missing harness prerequisite is a FAIL, not a silent pass:
         * green QA must mean the integration suite actually ran. */
        T_CHECK_MSG(0, "integration prerequisite missing: %s", script);
        return g_failures;
    }
    if (mkdtemp(tmpdir) == NULL) {
        T_CHECK_MSG(0, "integration prerequisite missing: mkdtemp failed");
        return g_failures;
    }

    snprintf(certdir, sizeof(certdir), "%s/certs", tmpdir);
    snprintf(portfile, sizeof(portfile), "%s/port", tmpdir);
    snprintf(capfile, sizeof(capfile), "%s/cap", tmpdir);
    snprintf(capraw, sizeof(capraw), "%s/cap.raw", tmpdir);

    {
        int i2 = 0;
        server_argv[i2++] = "python3";
        server_argv[i2++] = (char *)script;
        server_argv[i2++] = "serve";
        server_argv[i2++] = "--port";
        server_argv[i2++] = "0";
        server_argv[i2++] = "--certdir";
        server_argv[i2++] = certdir;
        server_argv[i2++] = "--portfile";
        server_argv[i2++] = portfile;
        server_argv[i2++] = "--capture";
        server_argv[i2++] = capfile;
        server_argv[i2] = NULL;
    }

    server_spawn = spawn_child(server_argv, &server_pid);
    if (server_spawn == -ENOENT) {
        T_CHECK_MSG(0, "integration prerequisite missing: python3 not found");
        cleanup_tmp(tmpdir);
        return g_failures;
    }
    T_CHECK_MSG(server_spawn == 0, "spawn server: %d", server_spawn);
    if (server_spawn != 0) {
        cleanup_tmp(tmpdir);
        return g_failures;
    }

    T_CHECK_MSG(read_portfile(portfile, &server_port, 15000) == 0,
                "read server port");
    if (server_port == 0) {
        (void)kill(server_pid, SIGKILL);
        (void)waitpid(server_pid, NULL, 0);
        cleanup_tmp(tmpdir);
        return g_failures;
    }

    dpi_config_default(&base);
    base.http_port = 0;
    base.socks_port = 0;
    base.pac_port = 0;
    base.enable_http = true;
    base.enable_socks = true;
    base.enable_pac = true;
    base.verbose = false;

    core = dpicore_create(&base, NULL, NULL);
    T_CHECK(core != NULL);
    if (core == NULL) {
        (void)kill(server_pid, SIGKILL);
        (void)waitpid(server_pid, NULL, 0);
        cleanup_tmp(tmpdir);
        return g_failures;
    }
    rc = dpicore_start(core);
    T_CHECK_EQ(rc, 0);
    if (rc != 0) {
        dpicore_destroy(core);
        (void)kill(server_pid, SIGKILL);
        (void)waitpid(server_pid, NULL, 0);
        cleanup_tmp(tmpdir);
        return g_failures;
    }
    started = 1;

    http_port = dpicore_http_port(core);
    socks_port = dpicore_socks_port(core);
    pac_port = dpicore_pac_port(core);
    T_CHECK(http_port != 0);
    T_CHECK(socks_port != 0);
    T_CHECK(pac_port != 0);

    /* All presets through both proxy modes. */
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        int cr;

        apply_preset_config(core, &base, &cases[i]);
        cr = run_tls_client(script, http_port, server_port, "http", 1);
        T_CHECK_MSG(cr == 0, "http preset %s exited %d", cases[i].name, cr);
        apply_preset_config(core, &base, &cases[i]);
        cr = run_tls_client(script, socks_port, server_port, "socks5", 1);
        T_CHECK_MSG(cr == 0, "socks5 preset %s exited %d", cases[i].name, cr);
    }

    {
        dpi_stats_t st;

        T_CHECK_EQ(dpicore_get_stats(core, &st), 0);
        T_CHECK_MSG(st.tls_rec_split_applied > 0, "tls split %llu",
                    (unsigned long long)st.tls_rec_split_applied);
        T_CHECK_MSG(st.tcp_split_applied > 0, "tcp split %llu",
                    (unsigned long long)st.tcp_split_applied);
        T_CHECK_MSG(st.ttl_disorder_applied > 0, "ttl disorder %llu",
                    (unsigned long long)st.ttl_disorder_applied);
        T_CHECK_MSG(st.connections_total > 0, "connections %llu",
                    (unsigned long long)st.connections_total);
    }

    /* Plain absolute-URI proxying. */
    apply_preset_config(core, &base, &cases[0]);
    T_CHECK_EQ(run_http_client(script, http_port, server_port), 0);

    /* 50 concurrent TLS clients through SOCKS5. */
    apply_preset_config(core, &base, &cases[3]);
    T_CHECK_MSG(run_tls_client(script, socks_port, server_port, "socks5", 50) == 0,
                "50 concurrent clients");

    /* Abrupt disconnects in the middle of the handshake. */
    apply_preset_config(core, &base, &cases[0]);
    T_CHECK_EQ(run_abrupt(script, http_port, server_port), 0);
    T_CHECK_EQ(run_tls_client(script, http_port, server_port, "http", 1), 0);
    T_CHECK_EQ(run_partial_tls_half_close(http_port, server_port), 0);

    {
        dpi_stats_t st;

        T_CHECK_EQ(dpicore_get_stats(core, &st), 0);
        T_CHECK_MSG(st.connections_failed == 0 ||
                        st.connections_total > st.connections_failed,
                    "failed %llu total %llu",
                    (unsigned long long)st.connections_failed,
                    (unsigned long long)st.connections_total);
    }

    /* Leave protocol connections and a connected tunnel active while
     * stopping. Core teardown must close every accepted descriptor and
     * release its connection/tunnel state before freeing the event loop. */
    active_http = connect_local_port(http_port);
    active_socks = connect_local_port(socks_port);
    active_pac = connect_local_port(pac_port);
    active_tunnel = connect_local_port(http_port);
    T_CHECK(active_http >= 0);
    T_CHECK(active_socks >= 0);
    T_CHECK(active_pac >= 0);
    T_CHECK(active_tunnel >= 0);
    if (active_http >= 0) {
        static const char partial[] =
            "CONNECT example.com:443 HTTP/1.1\r\nHost: example.com\r\n";
        (void)send(active_http, partial, sizeof(partial) - 1, 0);
    }
    if (active_socks >= 0) {
        const uint8_t partial[] = {0x05, 0x01};
        (void)send(active_socks, partial, sizeof(partial), 0);
    }
    if (active_pac >= 0) {
        static const char partial[] = "GET /proxy.pac HTTP/1.1\r\n";
        (void)send(active_pac, partial, sizeof(partial) - 1, 0);
    }
    if (active_tunnel >= 0) {
        char connect_req[256];
        int n = snprintf(connect_req, sizeof(connect_req),
                         "CONNECT 127.0.0.1:%u HTTP/1.1\r\n"
                         "Host: 127.0.0.1:%u\r\n\r\n",
                         (unsigned)server_port, (unsigned)server_port);
        if (n > 0 && (size_t)n < sizeof(connect_req)) {
            (void)send(active_tunnel, connect_req, (size_t)n, 0);
        }
    }
    sleep_ms(100);
    if (started) {
        (void)dpicore_stop(core);
    }
    if (active_http >= 0) T_CHECK(wait_peer_closed(active_http));
    if (active_socks >= 0) T_CHECK(wait_peer_closed(active_socks));
    if (active_pac >= 0) T_CHECK(wait_peer_closed(active_pac));
    if (active_tunnel >= 0) T_CHECK(wait_peer_closed(active_tunnel));
    if (active_http >= 0) close(active_http);
    if (active_socks >= 0) close(active_socks);
    if (active_pac >= 0) close(active_pac);
    if (active_tunnel >= 0) close(active_tunnel);
    dpicore_destroy(core);

    (void)kill(server_pid, SIGTERM);
    if (wait_child(server_pid, 2000) < 0) {
        (void)kill(server_pid, SIGKILL);
    }
    cleanup_tmp(tmpdir);
    return g_failures;
}
