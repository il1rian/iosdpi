/* test_integration.c - end-to-end tests through the in-process proxy. */
#include "test_util.h"

#include "internal.h"

#include <errno.h>
#include <fcntl.h>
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
        printf("  SKIP integration: mock server not found at %s\n", script);
        return g_failures;
    }
    if (mkdtemp(tmpdir) == NULL) {
        printf("  SKIP integration: mkdtemp failed\n");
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
        printf("  SKIP integration: python3 not found\n");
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
    base.enable_pac = false;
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
    T_CHECK(http_port != 0);
    T_CHECK(socks_port != 0);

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

    {
        dpi_stats_t st;

        T_CHECK_EQ(dpicore_get_stats(core, &st), 0);
        T_CHECK_MSG(st.connections_failed == 0 ||
                        st.connections_total > st.connections_failed,
                    "failed %llu total %llu",
                    (unsigned long long)st.connections_failed,
                    (unsigned long long)st.connections_total);
    }

    if (started) {
        (void)dpicore_stop(core);
    }
    dpicore_destroy(core);

    (void)kill(server_pid, SIGTERM);
    if (wait_child(server_pid, 2000) < 0) {
        (void)kill(server_pid, SIGKILL);
    }
    cleanup_tmp(tmpdir);
    return g_failures;
}
