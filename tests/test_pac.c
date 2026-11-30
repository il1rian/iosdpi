/* test_pac.c - PAC listener over a real loopback connection. */
#include "test_util.h"

#include "internal.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static int tcp_connect(uint16_t port) {
    int fd;
    struct sockaddr_in sin;

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_port = htons(port);
    sin.sin_addr.s_addr = htonl(0x7f000001u);
    if (connect(fd, (struct sockaddr *)&sin, sizeof(sin)) != 0) {
        close(fd);
        return -1;
    }
    (void)dpi_set_nonblock(fd);
    return fd;
}

static int read_all(int fd, char *buf, size_t cap, size_t *out_len) {
    size_t used = 0;
    uint64_t deadline = dpi_now_ms() + 3000;

    for (;;) {
        struct pollfd pfd;
        uint64_t now = dpi_now_ms();
        int remain;
        int rc;
        ssize_t n;

        if (now >= deadline) {
            return -1;
        }
        remain = (int)(deadline - now);
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        rc = poll(&pfd, 1, remain);
        if (rc == 0) {
            return -1;
        }
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        n = recv(fd, buf + used, cap - used - 1, 0);
        if (n > 0) {
            used += (size_t)n;
            if (used >= cap - 1) {
                break;
            }
            continue;
        }
        if (n == 0) {
            break;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            continue;
        }
        return -1;
    }
    buf[used] = '\0';
    *out_len = used;
    return 0;
}

static int pac_request(uint16_t port, const char *method, const char *target,
                       char *buf, size_t cap, size_t *len) {
    int fd;
    char req[256];
    int n;

    fd = tcp_connect(port);
    if (fd < 0) {
        return -1;
    }
    n = snprintf(req, sizeof(req),
                 "%s %s HTTP/1.1\r\nHost: 127.0.0.1\r\n"
                 "Connection: close\r\n\r\n",
                 method, target);
    if (n <= 0 || send(fd, req, (size_t)n, 0) != n) {
        close(fd);
        return -1;
    }
    n = read_all(fd, buf, cap, len);
    close(fd);
    return n;
}

static void test_pac_listener(void) {
    dpi_config_t cfg;
    dpicore_t *core;
    char buf[16384];
    size_t len = 0;
    uint16_t port;
    int rc;

    dpi_config_default(&cfg);
    cfg.enable_http = false;
    cfg.enable_socks = false;
    cfg.enable_pac = true;
    cfg.http_port = 18080;
    cfg.pac_port = 0;
    dpi_config_set_pac_bypass(&cfg, "example.com,.internal, ");

    core = dpicore_create(&cfg, NULL, NULL);
    T_CHECK(core != NULL);
    if (core == NULL) {
        return;
    }
    rc = dpicore_start(core);
    T_CHECK_EQ(rc, 0);
    if (rc != 0) {
        dpicore_destroy(core);
        return;
    }

    port = dpicore_pac_port(core);
    T_CHECK(port != 0);

    T_CHECK_EQ(pac_request(port, "GET", "/proxy.pac", buf, sizeof(buf), &len),
               0);
    T_CHECK(strstr(buf, "HTTP/1.1 200") != NULL);
    T_CHECK(strstr(buf, "application/x-ns-proxy-autoconfig") != NULL);
    T_CHECK(strstr(buf, "function FindProxyForURL(url, host)") != NULL);
    T_CHECK(strstr(buf, "PROXY 127.0.0.1:18080; DIRECT") != NULL);
    T_CHECK(strstr(buf, "dnsDomainIs(host, \".example.com\")") != NULL);
    T_CHECK(strstr(buf, "host == \"example.com\"") != NULL);
    T_CHECK(strstr(buf, "dnsDomainIs(host, \".internal\")") != NULL);

    T_CHECK_EQ(pac_request(port, "GET", "/", buf, sizeof(buf), &len), 0);
    T_CHECK(strstr(buf, "HTTP/1.1 200") != NULL);
    T_CHECK(strstr(buf, "PROXY 127.0.0.1:18080; DIRECT") != NULL);

    T_CHECK_EQ(pac_request(port, "GET", "/nope", buf, sizeof(buf), &len), 0);
    T_CHECK(strstr(buf, "HTTP/1.1 404") != NULL);

    T_CHECK_EQ(pac_request(port, "HEAD", "/proxy.pac", buf, sizeof(buf), &len),
               0);
    T_CHECK(strstr(buf, "HTTP/1.1 200") != NULL);
    {
        char *hend = strstr(buf, "\r\n\r\n");
        T_CHECK(hend != NULL);
        if (hend != NULL) {
            T_CHECK_EQ((size_t)(hend + 4 - buf), len);
        }
    }

    dpicore_stop(core);
    T_CHECK_EQ(dpicore_pac_port(core), port);
    dpicore_destroy(core);
}

int test_pac_suite(void) {
    T_SUITE_BEGIN("pac");
    test_pac_listener();
    return g_failures;
}
