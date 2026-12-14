/*
 * socks5.c - SOCKS5 listener and wire codec.
 */
#include "internal.h"

#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

extern uint16_t dpi_listener_local_port(const dpi_listener_t *l);

#define SOCKS_MAX_INPUT 4096u
#define SOCKS_IO_TIMEOUT 65535u

/* ================================================================== */
/* Wire codec                                                         */
/* ================================================================== */

int dpi_socks5_parse_greeting(const uint8_t *buf, size_t len, size_t *need) {
    size_t total;
    size_t n;

    if (buf == NULL || need == NULL) {
        return -EPROTO;
    }
    if (len < 2) {
        *need = 2;
        return 0;
    }
    if (buf[0] != 0x05) {
        *need = 0;
        return -EPROTO;
    }
    n = buf[1];
    if (n == 0) {
        *need = 0;
        return -EPROTO;
    }
    total = 2 + n;
    *need = total;
    if (len < total) {
        return 0;
    }
    return 1;
}

int dpi_socks5_parse_request(const uint8_t *buf, size_t len, char *host,
                             size_t hostcap, uint16_t *port, uint8_t *cmd_out,
                             size_t *need) {
    uint8_t atyp;
    size_t total;
    size_t p;
    uint16_t pnum;

    if (buf == NULL || host == NULL || hostcap == 0 || port == NULL ||
        cmd_out == NULL || need == NULL) {
        return -EPROTO;
    }
    host[0] = '\0';
    *port = 0;
    *cmd_out = 0;
    *need = 0;

    if (len < 4) {
        *need = 4;
        return 0;
    }
    if (buf[0] != 0x05 || buf[2] != 0x00) {
        return -EPROTO;
    }
    *cmd_out = buf[1];
    atyp = buf[3];

    if (atyp == 0x01) {
        total = 10;
        *need = total;
        if (len < total) {
            return 0;
        }
        if (inet_ntop(AF_INET, buf + 4, host, (socklen_t)hostcap) == NULL) {
            return -EPROTO;
        }
        p = 8;
    } else if (atyp == 0x03) {
        size_t dlen;
        size_t i;

        if (len < 5) {
            *need = 5;
            return 0;
        }
        dlen = buf[4];
        if (dlen == 0) {
            return -EPROTO;
        }
        total = 5 + dlen + 2;
        *need = total;
        if (len < total) {
            return 0;
        }
        if (dlen >= hostcap) {
            return -EPROTO;
        }
        for (i = 0; i < dlen; i++) {
            uint8_t c = buf[5 + i];
            if (c <= 0x20 || c >= 0x7f) {
                return -EPROTO;
            }
        }
        memcpy(host, buf + 5, dlen);
        host[dlen] = '\0';
        p = 5 + dlen;
    } else if (atyp == 0x04) {
        total = 22;
        *need = total;
        if (len < total) {
            return 0;
        }
        if (inet_ntop(AF_INET6, buf + 4, host, (socklen_t)hostcap) == NULL) {
            return -EPROTO;
        }
        p = 20;
    } else {
        return -EPROTO;
    }

    pnum = (uint16_t)(((uint16_t)buf[p] << 8) | (uint16_t)buf[p + 1]);
    if (pnum == 0) {
        return -EPROTO;
    }
    *port = pnum;
    return 1;
}

int dpi_socks5_build_reply(uint8_t *out, size_t cap, uint8_t rep,
                           const struct sockaddr *bnd) {
    if (out == NULL || cap < 10) {
        return -EINVAL;
    }
    memset(out, 0, 10);
    out[0] = 0x05;
    out[1] = rep;
    out[2] = 0x00;

    if (bnd != NULL && bnd->sa_family == AF_INET) {
        const struct sockaddr_in *sin = (const struct sockaddr_in *)bnd;
        out[3] = 0x01;
        memcpy(out + 4, &sin->sin_addr, 4);
        memcpy(out + 8, &sin->sin_port, 2);
        return 10;
    }
    if (bnd != NULL && bnd->sa_family == AF_INET6) {
        const struct sockaddr_in6 *sin6 = (const struct sockaddr_in6 *)bnd;
        if (cap < 22) {
            return -EINVAL;
        }
        memset(out, 0, 22);
        out[0] = 0x05;
        out[1] = rep;
        out[2] = 0x00;
        out[3] = 0x04;
        memcpy(out + 4, &sin6->sin6_addr, 16);
        memcpy(out + 20, &sin6->sin6_port, 2);
        return 22;
    }

    out[3] = 0x01;
    return 10;
}

/* ================================================================== */
/* Listener                                                           */
/* ================================================================== */

enum socks_stage {
    SOCKS_GREETING = 0,
    SOCKS_REQUEST,
    SOCKS_TUNNEL
};

struct socks_conn {
    struct dpicore *core;
    dpi_active_t registry;
    int fd;
    dpi_buf_t in;
    dpi_buf_t out;
    size_t out_off;
    dpi_timer_t *timer;
    enum socks_stage stage;
    int close_after_out;
    char host[DPI_MAX_HOST_LEN];
    uint16_t port;
    uint8_t cmd;
    uint8_t *prebuf;
    size_t prebuf_len;
};

static void socks_free_conn(struct socks_conn *c) {
    if (c == NULL) {
        return;
    }
    dpi_core_untrack_active(c->core, &c->registry);
    if (c->timer != NULL) {
        dpi_timer_cancel(c->timer);
        c->timer = NULL;
    }
    dpi_buf_free(&c->in);
    dpi_buf_free(&c->out);
    free(c->prebuf);
    free(c);
}

static void socks_close_conn(struct socks_conn *c) {
    if (c == NULL) {
        return;
    }
    if (c->fd >= 0) {
        if (c->core != NULL && c->core->loop != NULL) {
            (void)dpi_loop_del(c->core->loop, c->fd);
        }
        dpi_close(c->fd);
        c->fd = -1;
    }
    socks_free_conn(c);
}

static void socks_force_close(void *object) {
    socks_close_conn((struct socks_conn *)object);
}

static void socks_timer_cb(void *user) {
    struct socks_conn *c = (struct socks_conn *)user;

    c->timer = NULL;
    socks_close_conn(c);
}

static int socks_flush(struct socks_conn *c) {
    int sflags = 0;
#ifdef MSG_NOSIGNAL
    sflags |= MSG_NOSIGNAL;
#endif

    while (c->out_off < c->out.len) {
        ssize_t n = send(c->fd, c->out.p + c->out_off, c->out.len - c->out_off,
                         sflags);
        if (n > 0) {
            c->out_off += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            return 0;
        }
        return -1;
    }
    dpi_buf_consume(&c->out, c->out.len);
    c->out_off = 0;
    return 1;
}

static int socks_has_out(const struct socks_conn *c) {
    return c->out.len > c->out_off;
}

static void socks_update(struct socks_conn *c) {
    uint32_t ev = 0;

    if (c->stage != SOCKS_TUNNEL) {
        ev |= DPI_EV_READ;
    }
    if (socks_has_out(c)) {
        ev |= DPI_EV_WRITE;
    }
    (void)dpi_loop_mod(c->core->loop, c->fd, ev);
}

static void socks_start_tunnel(struct socks_conn *c) {
    /* Remove the fd from the loop BEFORE handing it to the tunnel. */
    if (c->core->loop != NULL && c->fd >= 0) {
        (void)dpi_loop_del(c->core->loop, c->fd);
    }

    int rc = dpi_tunnel_start(c->core, c->fd, c->host, c->port, c->prebuf,
                              c->prebuf_len, 0);

    if (rc == 0) {
        c->fd = -1;
        socks_free_conn(c);
        return;
    }
    socks_close_conn(c);
}

static void socks_process(struct socks_conn *c) {
    for (;;) {
        int fr;

        if (socks_has_out(c)) {
            fr = socks_flush(c);
            if (fr == 0) {
                socks_update(c);
                return;
            }
            if (fr < 0) {
                socks_close_conn(c);
                return;
            }
        }
        if (c->close_after_out) {
            socks_close_conn(c);
            return;
        }

        if (c->stage == SOCKS_GREETING) {
            size_t need = 0;
            size_t nmethods;
            int rc = dpi_socks5_parse_greeting(c->in.p, c->in.len, &need);

            if (rc == 0) {
                socks_update(c);
                return;
            }
            if (rc < 0) {
                socks_close_conn(c);
                return;
            }
            nmethods = c->in.p[1];
            if (memchr(c->in.p + 2, 0x00, nmethods) != NULL) {
                const uint8_t ok[2] = {0x05, 0x00};
                if (dpi_buf_append(&c->out, ok, 2) != 0) {
                    socks_close_conn(c);
                    return;
                }
                c->stage = SOCKS_REQUEST;
            } else {
                const uint8_t no[2] = {0x05, 0xff};
                if (dpi_buf_append(&c->out, no, 2) != 0) {
                    socks_close_conn(c);
                    return;
                }
                c->close_after_out = 1;
            }
            dpi_buf_consume(&c->in, need);
            continue;
        }

        if (c->stage == SOCKS_REQUEST) {
            size_t need = 0;
            char host[DPI_MAX_HOST_LEN];
            uint16_t port = 0;
            uint8_t cmd = 0;
            int rc = dpi_socks5_parse_request(c->in.p, c->in.len, host,
                                              sizeof(host), &port, &cmd, &need);

            if (rc == 0) {
                socks_update(c);
                return;
            }
            if (rc < 0) {
                uint8_t rep[10];
                uint8_t code = 0x01;
                int n;

                if (c->in.len >= 4 && c->in.p[0] == 0x05 &&
                    c->in.p[3] != 0x01 && c->in.p[3] != 0x03 &&
                    c->in.p[3] != 0x04) {
                    code = 0x08;
                }
                n = dpi_socks5_build_reply(rep, sizeof(rep), code, NULL);
                if (n > 0) {
                    (void)dpi_buf_append(&c->out, rep, (size_t)n);
                }
                c->close_after_out = 1;
                socks_update(c);
                continue;
            }

            dpi_buf_consume(&c->in, need);
            if (cmd != 0x01) {
                uint8_t rep[10];
                int n = dpi_socks5_build_reply(rep, sizeof(rep), 0x07, NULL);
                if (n > 0) {
                    (void)dpi_buf_append(&c->out, rep, (size_t)n);
                }
                c->close_after_out = 1;
                continue;
            }

            snprintf(c->host, sizeof(c->host), "%s", host);
            c->port = port;
            c->cmd = cmd;

            if (c->in.len != 0) {
                c->prebuf = (uint8_t *)malloc(c->in.len);
                if (c->prebuf == NULL) {
                    socks_close_conn(c);
                    return;
                }
                memcpy(c->prebuf, c->in.p, c->in.len);
                c->prebuf_len = c->in.len;
            }
            dpi_buf_consume(&c->in, c->in.len);

            {
                uint8_t rep[10];
                int n = dpi_socks5_build_reply(rep, sizeof(rep), 0x00, NULL);
                if (n <= 0 || dpi_buf_append(&c->out, rep, (size_t)n) != 0) {
                    socks_close_conn(c);
                    return;
                }
            }
            c->stage = SOCKS_TUNNEL;
            continue;
        }

        if (c->stage == SOCKS_TUNNEL) {
            socks_start_tunnel(c);
            return;
        }
    }
}

/* True when the buffered greeting/request is complete, so processing can
 * start and any pipelined payload stays in the kernel socket buffer for
 * the tunnel instead of tripping the input cap. */
static int socks_input_complete(struct socks_conn *c) {
    if (c->stage == SOCKS_GREETING) {
        size_t need = 0;
        return dpi_socks5_parse_greeting(c->in.p, c->in.len, &need) == 1;
    }
    if (c->stage == SOCKS_REQUEST) {
        size_t need = 0;
        char host[DPI_MAX_HOST_LEN];
        uint16_t port = 0;
        uint8_t cmd = 0;
        return dpi_socks5_parse_request(c->in.p, c->in.len, host, sizeof(host),
                                        &port, &cmd, &need) == 1;
    }
    return 0;
}

static void socks_on_io(dpi_loop_t *loop, int fd, uint32_t events, void *user) {
    struct socks_conn *c = (struct socks_conn *)user;

    (void)loop;

    if (events & DPI_EV_READ) {
        for (;;) {
            uint8_t tmp[1024];
            size_t space;
            ssize_t n;

            if (c->in.len >= SOCKS_MAX_INPUT) {
                socks_close_conn(c);
                return;
            }
            space = SOCKS_MAX_INPUT - c->in.len;
            if (space > sizeof(tmp)) {
                space = sizeof(tmp);
            }
            n = recv(fd, tmp, space, 0);
            if (n > 0) {
                if (dpi_buf_append(&c->in, tmp, (size_t)n) != 0) {
                    socks_close_conn(c);
                    return;
                }
                if (socks_input_complete(c)) {
                    break;
                }
                continue;
            }
            if (n == 0) {
                socks_close_conn(c);
                return;
            }
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            socks_close_conn(c);
            return;
        }
    }

    socks_process(c);
}

static void socks_on_accept(struct dpicore *core, int fd, void *user) {
    struct socks_conn *c;
    uint32_t timeout;

    (void)user;

    c = (struct socks_conn *)calloc(1, sizeof(*c));
    if (c == NULL) {
        dpi_close(fd);
        return;
    }
    c->core = core;
    c->fd = fd;
    dpi_core_track_active(core, &c->registry, c, socks_force_close);
    c->stage = SOCKS_GREETING;
    dpi_buf_init(&c->in);
    dpi_buf_init(&c->out);

    if (dpi_loop_add(core->loop, fd, DPI_EV_READ, socks_on_io, c) != 0) {
        socks_close_conn(c);
        return;
    }
    timeout = core->cfg.io_timeout_ms != 0 ? core->cfg.io_timeout_ms
                                           : SOCKS_IO_TIMEOUT;
    c->timer = dpi_timer_add(core->loop, timeout, socks_timer_cb, c);
    if (c->timer == NULL) {
        socks_close_conn(c);
    }
}

int dpi_socks5_start(struct dpicore *core) {
    dpi_listener_t *l = NULL;
    int rc;

    if (core == NULL) {
        return -EINVAL;
    }
    if (core->socks_listener != NULL) {
        return 0;
    }
    rc = dpi_listener_open(core, core->cfg.bind_addr, core->cfg.socks_port, 128,
                           socks_on_accept, NULL, &l);
    if (rc != 0) {
        return rc;
    }
    core->socks_listener = l;
    core->cfg.socks_port = dpi_listener_local_port(l);
    return 0;
}

void dpi_socks5_stop(struct dpicore *core) {
    if (core == NULL || core->socks_listener == NULL) {
        return;
    }
    dpi_listener_close((dpi_listener_t *)core->socks_listener);
    core->socks_listener = NULL;
}
