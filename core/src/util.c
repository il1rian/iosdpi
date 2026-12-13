/*
 * util.c - logging, byte buffers, socket helpers, address parsing.
 */
#include "internal.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/* ================================================================== */
/* Logging                                                            */
/* ================================================================== */

void dpi_log_impl(struct dpicore *core, dpi_log_level_t level, const char *fmt, ...) {
    char msg[DPI_MAX_LOG_LINE];
    char line[DPI_MAX_LOG_LINE];
    const char *tag;
    va_list ap;

    if (core == NULL || core->log_fn == NULL) {
        return;
    }
    if ((level == DPI_LOG_TRACE || level == DPI_LOG_DEBUG) && !atomic_load(&core->verbose)) {
        return;
    }

    va_start(ap, fmt);
    msg[0] = '\0';
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    switch (level) {
    case DPI_LOG_TRACE:
        tag = "TRACE";
        break;
    case DPI_LOG_DEBUG:
        tag = "DEBUG";
        break;
    case DPI_LOG_INFO:
        tag = "INFO";
        break;
    case DPI_LOG_WARN:
        tag = "WARN";
        break;
    case DPI_LOG_ERROR:
    default:
        tag = "ERROR";
        break;
    }

    int n = snprintf(line, sizeof(line), "[%s] %s", tag, msg);
    if (n < 0) {
        return;
    }
    if ((size_t)n >= sizeof(line)) {
        n = (int)(sizeof(line) - 1);
    }
    core->log_fn(level, line, core->log_user);
}

/* ================================================================== */
/* Byte buffer                                                        */
/* ================================================================== */

void dpi_buf_init(dpi_buf_t *b) {
    if (b == NULL) {
        return;
    }
    b->p = NULL;
    b->len = 0;
    b->cap = 0;
}

int dpi_buf_reserve(dpi_buf_t *b, size_t extra) {
    size_t need;
    size_t cap;
    uint8_t *p;

    if (b == NULL) {
        return -EINVAL;
    }
    if (extra > SIZE_MAX - b->len - 1) {
        return -ENOMEM;
    }
    need = b->len + extra + 1; /* +1 keeps room for the NUL */
    if (need <= b->cap) {
        if (b->p != NULL) {
            b->p[b->len] = 0;
        }
        return 0;
    }

    cap = b->cap != 0 ? b->cap : 512;
    while (cap < need) {
        if (cap > SIZE_MAX / 2) {
            cap = need;
            break;
        }
        cap *= 2;
    }

    p = (uint8_t *)realloc(b->p, cap);
    if (p == NULL) {
        return -ENOMEM;
    }
    b->p = p;
    b->cap = cap;
    b->p[b->len] = 0;
    return 0;
}

int dpi_buf_append(dpi_buf_t *b, const void *data, size_t n) {
    int rc;

    if (b == NULL || (data == NULL && n != 0)) {
        return -EINVAL;
    }
    if (n == 0) {
        return 0;
    }
    rc = dpi_buf_reserve(b, n);
    if (rc != 0) {
        return rc;
    }
    memcpy(b->p + b->len, data, n);
    b->len += n;
    b->p[b->len] = 0;
    return 0;
}

int dpi_buf_consume(dpi_buf_t *b, size_t n) {
    if (b == NULL) {
        return -EINVAL;
    }
    if (n >= b->len) {
        b->len = 0;
        if (b->p != NULL) {
            b->p[0] = 0;
        }
        return 0;
    }
    memmove(b->p, b->p + n, b->len - n);
    b->len -= n;
    b->p[b->len] = 0;
    return 0;
}

void dpi_buf_free(dpi_buf_t *b) {
    if (b == NULL) {
        return;
    }
    free(b->p);
    b->p = NULL;
    b->len = 0;
    b->cap = 0;
}

/* ================================================================== */
/* Socket helpers                                                     */
/* ================================================================== */

int dpi_set_nonblock(int fd) {
    int flags;

    if (fd < 0) {
        return -EBADF;
    }
    flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0) {
        return -errno;
    }
    if (fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        return -errno;
    }
    return 0;
}

int dpi_set_cloexec(int fd) {
    int flags;

    if (fd < 0) {
        return -EBADF;
    }
    flags = fcntl(fd, F_GETFD, 0);
    if (flags < 0) {
        return -errno;
    }
    if (fcntl(fd, F_SETFD, flags | FD_CLOEXEC) < 0) {
        return -errno;
    }
    return 0;
}

int dpi_set_nosigpipe(int fd) {
#ifdef SO_NOSIGPIPE
    int one = 1;
    if (fd < 0) {
        return -EBADF;
    }
    if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one)) < 0) {
        return -errno;
    }
#else
    (void)fd;
#endif
    return 0;
}

int dpi_set_nodelay(int fd) {
    int one = 1;

    if (fd < 0) {
        return -EBADF;
    }
    if (setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one)) < 0) {
        return -errno;
    }
    return 0;
}

int dpi_set_maxseg(int fd, int mss) {
    if (fd < 0 || mss <= 0) {
        return -EINVAL;
    }
#ifdef TCP_MAXSEG
    if (setsockopt(fd, IPPROTO_TCP, TCP_MAXSEG, &mss, sizeof(mss)) < 0) {
        return -errno;
    }
    return 0;
#else
    (void)mss;
    return 0;
#endif
}

void dpi_close(int fd) {
    if (fd < 0) {
        return;
    }
    /* Do not retry on EINTR: on Linux/macOS an interrupted close has
     * usually already released the fd, and retrying could close an
     * unrelated fd that reused the number in the meantime. */
    (void)close(fd);
}

int dpi_make_listener(const char *addr, uint16_t port, int backlog,
                      char *err, size_t errlen) {
    struct addrinfo hints;
    struct addrinfo *res = NULL;
    struct addrinfo *ai;
    char portstr[16];
    int rc;
    int last_err = -EINVAL;
    int fd = -1;

    if (err != NULL && errlen > 0) {
        err[0] = '\0';
    }
    if (addr == NULL || addr[0] == '\0') {
        addr = "127.0.0.1";
    }
    if (backlog <= 0) {
        backlog = 128;
    }

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_PASSIVE;
    snprintf(portstr, sizeof(portstr), "%u", (unsigned)port);

    rc = getaddrinfo(addr, portstr, &hints, &res);
    if (rc != 0) {
        if (err != NULL && errlen > 0) {
            snprintf(err, errlen, "getaddrinfo(%s): %s", addr, gai_strerror(rc));
        }
        return -EINVAL;
    }

    for (ai = res; ai != NULL; ai = ai->ai_next) {
        int one = 1;

        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) {
            last_err = -errno;
            continue;
        }
        (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#ifdef IPV6_V6ONLY
        if (ai->ai_family == AF_INET6) {
            (void)setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &one, sizeof(one));
        }
#endif
        if (bind(fd, ai->ai_addr, ai->ai_addrlen) < 0) {
            last_err = -errno;
            if (err != NULL && errlen > 0) {
                snprintf(err, errlen, "bind(%s:%u): %s", addr, (unsigned)port,
                         strerror(errno));
            }
            dpi_close(fd);
            fd = -1;
            continue;
        }
        if (listen(fd, backlog) < 0) {
            last_err = -errno;
            if (err != NULL && errlen > 0) {
                snprintf(err, errlen, "listen(%s:%u): %s", addr, (unsigned)port,
                         strerror(errno));
            }
            dpi_close(fd);
            fd = -1;
            continue;
        }
        if (dpi_set_nonblock(fd) != 0 || dpi_set_cloexec(fd) != 0) {
            last_err = -errno;
            dpi_close(fd);
            fd = -1;
            continue;
        }
        (void)dpi_set_nosigpipe(fd);
        break;
    }

    freeaddrinfo(res);
    if (fd < 0) {
        if (err != NULL && errlen > 0 && err[0] == '\0') {
            snprintf(err, errlen, "cannot bind %s:%u: %s", addr, (unsigned)port,
                     strerror(-last_err));
        }
        return last_err;
    }
    return fd;
}

uint16_t dpi_listener_port(int fd) {
    struct sockaddr_storage ss;
    socklen_t slen = sizeof(ss);

    if (fd < 0) {
        return 0;
    }
    memset(&ss, 0, sizeof(ss));
    if (getsockname(fd, (struct sockaddr *)&ss, &slen) != 0) {
        return 0;
    }
    if (ss.ss_family == AF_INET) {
        return ntohs(((struct sockaddr_in *)&ss)->sin_port);
    }
    if (ss.ss_family == AF_INET6) {
        return ntohs(((struct sockaddr_in6 *)&ss)->sin6_port);
    }
    return 0;
}

/* ================================================================== */
/* Address parsing                                                    */
/* ================================================================== */

static int parse_port(const char *s, uint16_t *port) {
    unsigned long v = 0;
    const char *p;

    if (s == NULL || *s == '\0') {
        return -EINVAL;
    }
    for (p = s; *p != '\0'; p++) {
        if (*p < '0' || *p > '9') {
            return -EINVAL;
        }
        v = v * 10u + (unsigned long)(*p - '0');
        if (v > 65535u) {
            return -EINVAL;
        }
    }
    if (v == 0) {
        return -EINVAL;
    }
    *port = (uint16_t)v;
    return 0;
}

int dpi_parse_hostport(const char *s, char *host, size_t hostcap,
                       uint16_t *port, uint16_t defport) {
    const char *start;
    const char *end;
    const char *colon = NULL;
    size_t n;
    size_t i;
    int colons = 0;

    if (s == NULL || host == NULL || hostcap == 0 || port == NULL) {
        return -EINVAL;
    }
    host[0] = '\0';
    *port = defport;

    if (s[0] == '[') {
        end = strchr(s + 1, ']');
        if (end == NULL) {
            return -EINVAL;
        }
        start = s + 1;
        n = (size_t)(end - start);
        if (n == 0 || n >= hostcap) {
            return -EINVAL;
        }
        memcpy(host, start, n);
        host[n] = '\0';
        if (end[1] == '\0') {
            *port = defport;
            return 0;
        }
        if (end[1] != ':') {
            return -EINVAL;
        }
        return parse_port(end + 2, port);
    }

    if (s[0] == '\0') {
        return -EINVAL;
    }
    for (i = 0; s[i] != '\0'; i++) {
        if (s[i] == ':') {
            colons++;
            colon = s + i;
        }
    }

    if (colons == 1) {
        n = (size_t)(colon - s);
        if (n == 0 || n >= hostcap) {
            return -EINVAL;
        }
        memcpy(host, s, n);
        host[n] = '\0';
        return parse_port(colon + 1, port);
    }

    /* Zero or many colons: treat the whole string as the host. A bare
     * IPv6 literal is only accepted in bracketed form by most callers,
     * but passing it through here is harmless. */
    n = strlen(s);
    if (n == 0 || n >= hostcap) {
        return -EINVAL;
    }
    memcpy(host, s, n + 1);
    *port = defport;
    return 0;
}

const char *dpi_addr_to_str(const struct sockaddr *sa, char *buf, size_t buflen,
                            uint16_t *port) {
    char tmp[INET6_ADDRSTRLEN];
    uint16_t p = 0;

    if (sa == NULL || buf == NULL || buflen == 0) {
        return NULL;
    }
    buf[0] = '\0';

    if (sa->sa_family == AF_INET) {
        const struct sockaddr_in *sin = (const struct sockaddr_in *)sa;
        if (inet_ntop(AF_INET, &sin->sin_addr, tmp, sizeof(tmp)) == NULL) {
            return NULL;
        }
        p = ntohs(sin->sin_port);
        snprintf(buf, buflen, "%s:%u", tmp, (unsigned)p);
    } else if (sa->sa_family == AF_INET6) {
        const struct sockaddr_in6 *sin6 = (const struct sockaddr_in6 *)sa;
        if (inet_ntop(AF_INET6, &sin6->sin6_addr, tmp, sizeof(tmp)) == NULL) {
            return NULL;
        }
        p = ntohs(sin6->sin6_port);
        snprintf(buf, buflen, "[%s]:%u", tmp, (unsigned)p);
    } else {
        return NULL;
    }

    if (port != NULL) {
        *port = p;
    }
    return buf;
}
