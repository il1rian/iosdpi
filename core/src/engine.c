/*
 * engine.c - event loop (poll/kqueue), timers, core lifecycle, listeners
 * and the bidirectional desync tunnel.
 */
#include "internal.h"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* kqueue is the default backend on Apple platforms; defining
 * DPI_FORCE_POLL (e.g. CI via EXTRA_DEFS=-DDPI_FORCE_POLL) selects the
 * portable poll backend there as well, so both paths are exercised. */
#if defined(__APPLE__) && !defined(DPI_FORCE_POLL)
#define DPI_HAVE_KQUEUE 1
#endif

#if defined(DPI_HAVE_KQUEUE)
#include <sys/event.h>
#include <sys/time.h>
#endif

/* ================================================================== */
/* Event loop                                                         */
/* ================================================================== */

#define DPI_WAKE_IDENT 0

struct loop_entry {
    int fd;
    uint32_t events;   /* requested interest, 0 = disabled */
    uint32_t installed;/* filters currently installed (kqueue) */
    dpi_io_cb cb;
    void *user;
    int active;
};

struct dpi_timer {
    struct dpi_loop *loop;
    uint64_t deadline;
    dpi_task_cb cb;
    void *user;
    int cancelled;
    int running;
    size_t heap_index; /* SIZE_MAX when not in the heap */
};

struct ready_item {
    int fd;
    uint32_t events;
};

struct dpi_loop {
    struct loop_entry *entries;
    size_t nentries;
    size_t capentries;

    struct ready_item *ready;
    size_t ready_cap;

    struct pollfd *pfds;
    size_t pfd_cap;

    int wake_r;
    int wake_w;

#if defined(DPI_HAVE_KQUEUE)
    int kq;
#endif

    pthread_mutex_t timer_lock;
    struct dpi_timer **heap;
    size_t heap_len;
    size_t heap_cap;

    pthread_mutex_t task_lock;
    dpi_loop_task_t *task_head;
    dpi_loop_task_t *task_tail;

    atomic_int stop;
    int in_run;
};

static void loop_wake(dpi_loop_t *loop);

uint64_t dpi_now_ms(void) {
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
}

/* -------------------------- timer heap ---------------------------- */

static void heap_swap(dpi_loop_t *loop, size_t a, size_t b) {
    dpi_timer_t *ta = loop->heap[a];
    dpi_timer_t *tb = loop->heap[b];

    loop->heap[a] = tb;
    loop->heap[b] = ta;
    tb->heap_index = a;
    ta->heap_index = b;
}

static void heap_sift_up(dpi_loop_t *loop, size_t i) {
    while (i > 0) {
        size_t parent = (i - 1) / 2;
        if (loop->heap[parent]->deadline <= loop->heap[i]->deadline) {
            break;
        }
        heap_swap(loop, parent, i);
        i = parent;
    }
}

static void heap_sift_down(dpi_loop_t *loop, size_t i) {
    for (;;) {
        size_t left = i * 2 + 1;
        size_t right = left + 1;
        size_t best = i;

        if (left < loop->heap_len &&
            loop->heap[left]->deadline < loop->heap[best]->deadline) {
            best = left;
        }
        if (right < loop->heap_len &&
            loop->heap[right]->deadline < loop->heap[best]->deadline) {
            best = right;
        }
        if (best == i) {
            break;
        }
        heap_swap(loop, i, best);
        i = best;
    }
}

static int heap_push(dpi_loop_t *loop, dpi_timer_t *t) {
    if (loop->heap_len == loop->heap_cap) {
        size_t cap = loop->heap_cap != 0 ? loop->heap_cap * 2 : 64;
        dpi_timer_t **p = (dpi_timer_t **)realloc(loop->heap, cap * sizeof(*p));
        if (p == NULL) {
            return -ENOMEM;
        }
        loop->heap = p;
        loop->heap_cap = cap;
    }
    loop->heap[loop->heap_len] = t;
    t->heap_index = loop->heap_len;
    loop->heap_len++;
    heap_sift_up(loop, t->heap_index);
    return 0;
}

static void heap_remove_at(dpi_loop_t *loop, size_t i) {
    dpi_timer_t *t = loop->heap[i];

    t->heap_index = SIZE_MAX;
    loop->heap_len--;
    if (i != loop->heap_len) {
        loop->heap[i] = loop->heap[loop->heap_len];
        loop->heap[i]->heap_index = i;
        heap_sift_down(loop, i);
        heap_sift_up(loop, i);
    }
}

dpi_timer_t *dpi_timer_add(dpi_loop_t *loop, uint64_t delay_ms, dpi_task_cb cb,
                           void *user) {
    dpi_timer_t *t;

    if (loop == NULL || cb == NULL) {
        return NULL;
    }
    t = (dpi_timer_t *)calloc(1, sizeof(*t));
    if (t == NULL) {
        return NULL;
    }
    t->loop = loop;
    t->deadline = dpi_now_ms() + delay_ms;
    t->cb = cb;
    t->user = user;
    t->heap_index = SIZE_MAX;

    pthread_mutex_lock(&loop->timer_lock);
    if (heap_push(loop, t) != 0) {
        pthread_mutex_unlock(&loop->timer_lock);
        free(t);
        return NULL;
    }
    pthread_mutex_unlock(&loop->timer_lock);

    loop_wake(loop);
    return t;
}

void dpi_timer_cancel(dpi_timer_t *timer) {
    dpi_loop_t *loop;
    int free_now = 0;

    if (timer == NULL) {
        return;
    }
    loop = timer->loop;
    if (loop == NULL) {
        return;
    }

    pthread_mutex_lock(&loop->timer_lock);
    if (!timer->cancelled) {
        timer->cancelled = 1;
        if (timer->heap_index != SIZE_MAX) {
            heap_remove_at(loop, timer->heap_index);
        }
        if (!timer->running) {
            free_now = 1;
        }
    }
    pthread_mutex_unlock(&loop->timer_lock);

    if (free_now) {
        free(timer);
    }
}

static void loop_run_timers(dpi_loop_t *loop) {
    for (;;) {
        dpi_timer_t *t;
        uint64_t now;

        now = dpi_now_ms();
        pthread_mutex_lock(&loop->timer_lock);
        if (loop->heap_len == 0 || loop->heap[0]->deadline > now) {
            pthread_mutex_unlock(&loop->timer_lock);
            break;
        }
        t = loop->heap[0];
        heap_remove_at(loop, 0);
        t->running = 1;
        pthread_mutex_unlock(&loop->timer_lock);

        t->cb(t->user);

        pthread_mutex_lock(&loop->timer_lock);
        t->running = 0;
        pthread_mutex_unlock(&loop->timer_lock);
        free(t);
    }
}

static int loop_next_timeout(dpi_loop_t *loop) {
    uint64_t now;
    uint64_t deadline;
    uint64_t delta;

    pthread_mutex_lock(&loop->timer_lock);
    if (loop->heap_len == 0) {
        pthread_mutex_unlock(&loop->timer_lock);
        return -1;
    }
    deadline = loop->heap[0]->deadline;
    pthread_mutex_unlock(&loop->timer_lock);

    now = dpi_now_ms();
    if (deadline <= now) {
        return 0;
    }
    delta = deadline - now;
    if (delta > 3600000u) {
        return 3600000;
    }
    return (int)delta;
}

/* -------------------------- wakeup -------------------------------- */

static void loop_wake(dpi_loop_t *loop) {
#if defined(DPI_HAVE_KQUEUE)
    struct kevent ev;

    if (loop->kq < 0) {
        return;
    }
    EV_SET(&ev, DPI_WAKE_IDENT, EVFILT_USER, 0, NOTE_TRIGGER, 0, NULL);
    (void)kevent(loop->kq, &ev, 1, NULL, 0, NULL);
#else
    char c = 1;
    if (loop->wake_w >= 0) {
        ssize_t n = write(loop->wake_w, &c, 1);
        (void)n;
    }
#endif
}

void dpi_core_track_active(struct dpicore *core, dpi_active_t *active,
                           void *object, void (*close)(void *object)) {
    if (core == NULL || active == NULL || object == NULL || close == NULL) {
        return;
    }
    active->object = object;
    active->close = close;
    active->next = core->active_head;
    active->registered = 1;
    core->active_head = active;
}

void dpi_core_untrack_active(struct dpicore *core, dpi_active_t *active) {
    dpi_active_t **pp;
    if (core == NULL || active == NULL || !active->registered) {
        return;
    }
    pp = &core->active_head;
    while (*pp != NULL) {
        if (*pp == active) {
            *pp = active->next;
            break;
        }
        pp = &(*pp)->next;
    }
    active->next = NULL;
    active->object = NULL;
    active->close = NULL;
    active->registered = 0;
}

void dpi_core_close_active(struct dpicore *core) {
    if (core == NULL) {
        return;
    }
    while (core->active_head != NULL) {
        dpi_active_t *active = core->active_head;
        void *object = active->object;
        void (*close)(void *) = active->close;
        core->active_head = active->next;
        active->next = NULL;
        active->registered = 0;
        active->object = NULL;
        active->close = NULL;
        if (close != NULL) {
            close(object);
        }
    }
}

/* -------------------------- task queue ---------------------------- */

static int loop_enqueue_task(dpi_loop_t *loop, dpi_loop_task_t *task) {
    if (loop == NULL || task == NULL || task->cb == NULL) {
        return -EINVAL;
    }
    task->next = NULL;
    pthread_mutex_lock(&loop->task_lock);
    if (loop->task_tail != NULL) {
        loop->task_tail->next = task;
    } else {
        loop->task_head = task;
    }
    loop->task_tail = task;
    pthread_mutex_unlock(&loop->task_lock);
    loop_wake(loop);
    return 0;
}

int dpi_loop_post_task(dpi_loop_t *loop, dpi_loop_task_t *task) {
    if (task == NULL) {
        return -EINVAL;
    }
    task->heap_owned = 0;
    return loop_enqueue_task(loop, task);
}

int dpi_loop_post_cleanup(dpi_loop_t *loop, dpi_task_cb cb, void *user,
                          void (*cleanup)(void *user)) {
    dpi_loop_task_t *task;
    int rc;

    if (loop == NULL || cb == NULL) {
        return -EINVAL;
    }
    task = (dpi_loop_task_t *)calloc(1, sizeof(*task));
    if (task == NULL) {
        return -ENOMEM;
    }
    task->cb = cb;
    task->user = user;
    task->cleanup = cleanup;
    task->heap_owned = 1;
    rc = loop_enqueue_task(loop, task);
    if (rc != 0) {
        free(task);
    }
    return rc;
}

int dpi_loop_post(dpi_loop_t *loop, dpi_task_cb cb, void *user) {
    return dpi_loop_post_cleanup(loop, cb, user, NULL);
}

static void loop_run_tasks(dpi_loop_t *loop) {
    dpi_loop_task_t *list;
    dpi_loop_task_t *next;

    pthread_mutex_lock(&loop->task_lock);
    list = loop->task_head;
    loop->task_head = NULL;
    loop->task_tail = NULL;
    pthread_mutex_unlock(&loop->task_lock);

    while (list != NULL) {
        dpi_task_cb cb = list->cb;
        void *user = list->user;
        void (*cleanup)(void *) = list->cleanup;
        int heap_owned = list->heap_owned;
        next = list->next;
        cb(user);
        if (cleanup != NULL) {
            cleanup(user);
        }
        if (heap_owned) {
            free(list);
        }
        list = next;
    }
}

/* -------------------------- entries ------------------------------- */

static size_t entry_lower_bound(const dpi_loop_t *loop, int fd) {
    size_t lo = 0;
    size_t hi = loop->nentries;

    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (loop->entries[mid].fd < fd) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

static struct loop_entry *find_entry(dpi_loop_t *loop, int fd) {
    size_t i = entry_lower_bound(loop, fd);
    if (i < loop->nentries && loop->entries[i].active &&
        loop->entries[i].fd == fd) {
        return &loop->entries[i];
    }
    return NULL;
}

#if defined(DPI_HAVE_KQUEUE)
static void kq_apply(dpi_loop_t *loop, int fd, int filter, int add) {
    struct kevent ev;
    int flags = add ? (EV_ADD | EV_ENABLE) : EV_DELETE;

    EV_SET(&ev, (uintptr_t)fd, (short)filter, (uint16_t)flags, 0, 0, NULL);
    if (kevent(loop->kq, &ev, 1, NULL, 0, NULL) < 0 && errno != ENOENT) {
        /* Broken descriptor: the callback will observe the error. */
    }
}

static void kq_set(dpi_loop_t *loop, struct loop_entry *e, uint32_t want) {
    uint32_t old = e->installed;

    if ((want & DPI_EV_READ) && !(old & DPI_EV_READ)) {
        kq_apply(loop, e->fd, EVFILT_READ, 1);
    } else if (!(want & DPI_EV_READ) && (old & DPI_EV_READ)) {
        kq_apply(loop, e->fd, EVFILT_READ, 0);
    }
    if ((want & DPI_EV_WRITE) && !(old & DPI_EV_WRITE)) {
        kq_apply(loop, e->fd, EVFILT_WRITE, 1);
    } else if (!(want & DPI_EV_WRITE) && (old & DPI_EV_WRITE)) {
        kq_apply(loop, e->fd, EVFILT_WRITE, 0);
    }
    e->installed = want;
}
#endif

int dpi_loop_add(dpi_loop_t *loop, int fd, uint32_t events, dpi_io_cb cb,
                 void *user) {
    struct loop_entry *e;

    if (loop == NULL || fd < 0 || events == 0 || cb == NULL) {
        return -EINVAL;
    }

    e = find_entry(loop, fd);
    if (e != NULL) {
        e->events = events;
        e->cb = cb;
        e->user = user;
#if defined(DPI_HAVE_KQUEUE)
        kq_set(loop, e, events);
#endif
        loop_wake(loop);
        return 0;
    }

    if (loop->nentries == loop->capentries) {
        size_t cap = loop->capentries != 0 ? loop->capentries * 2 : 64;
        struct loop_entry *p =
            (struct loop_entry *)realloc(loop->entries, cap * sizeof(*p));
        if (p == NULL) {
            return -ENOMEM;
        }
        loop->entries = p;
        loop->capentries = cap;
    }

    {
        size_t i = entry_lower_bound(loop, fd);
        if (i < loop->nentries) {
            memmove(&loop->entries[i + 1], &loop->entries[i],
                    (loop->nentries - i) * sizeof(loop->entries[0]));
        }
        e = &loop->entries[i];
        memset(e, 0, sizeof(*e));
        e->fd = fd;
        e->events = events;
        e->cb = cb;
        e->user = user;
        e->active = 1;
        loop->nentries++;
    }

#if defined(DPI_HAVE_KQUEUE)
    kq_set(loop, e, events);
#endif
    loop_wake(loop);
    return 0;
}

int dpi_loop_mod(dpi_loop_t *loop, int fd, uint32_t events) {
    struct loop_entry *e;

    if (loop == NULL || fd < 0) {
        return -EINVAL;
    }
    e = find_entry(loop, fd);
    if (e == NULL) {
        return -ENOENT;
    }
    if (e->events == events) {
        return 0;
    }
    e->events = events;
#if defined(DPI_HAVE_KQUEUE)
    kq_set(loop, e, events);
#endif
    loop_wake(loop);
    return 0;
}

int dpi_loop_del(dpi_loop_t *loop, int fd) {
    struct loop_entry *e;
    size_t i;

    if (loop == NULL || fd < 0) {
        return -EINVAL;
    }
    e = find_entry(loop, fd);
    if (e == NULL) {
        return -ENOENT;
    }
#if defined(DPI_HAVE_KQUEUE)
    kq_set(loop, e, 0);
#endif
    i = (size_t)(e - loop->entries);
    loop->nentries--;
    if (i < loop->nentries) {
        memmove(&loop->entries[i], &loop->entries[i + 1],
                (loop->nentries - i) * sizeof(loop->entries[0]));
    }
    memset(&loop->entries[loop->nentries], 0, sizeof(loop->entries[0]));
    loop_wake(loop);
    return 0;
}

/* -------------------------- loop lifecycle ------------------------ */

int dpi_loop_init(dpi_loop_t **out) {
    dpi_loop_t *loop;

    if (out == NULL) {
        return -EINVAL;
    }
    *out = NULL;
    loop = (dpi_loop_t *)calloc(1, sizeof(*loop));
    if (loop == NULL) {
        return -ENOMEM;
    }
    loop->wake_r = -1;
    loop->wake_w = -1;
#if defined(DPI_HAVE_KQUEUE)
    loop->kq = -1;
#endif
    atomic_init(&loop->stop, 0);
    pthread_mutex_init(&loop->timer_lock, NULL);
    pthread_mutex_init(&loop->task_lock, NULL);

#if defined(DPI_HAVE_KQUEUE)
    loop->kq = kqueue();
    if (loop->kq < 0) {
        int err = -errno;
        pthread_mutex_destroy(&loop->timer_lock);
        pthread_mutex_destroy(&loop->task_lock);
        free(loop);
        return err;
    }
    {
        struct kevent ev;
        EV_SET(&ev, DPI_WAKE_IDENT, EVFILT_USER, EV_ADD | EV_CLEAR, 0, 0, NULL);
        if (kevent(loop->kq, &ev, 1, NULL, 0, NULL) < 0) {
            int err = -errno;
            close(loop->kq);
            pthread_mutex_destroy(&loop->timer_lock);
            pthread_mutex_destroy(&loop->task_lock);
            free(loop);
            return err;
        }
    }
#else
#ifdef __linux__
    {
        int fds[2];
        if (pipe2(fds, O_NONBLOCK | O_CLOEXEC) != 0) {
            int err = -errno;
            pthread_mutex_destroy(&loop->timer_lock);
            pthread_mutex_destroy(&loop->task_lock);
            free(loop);
            return err;
        }
        loop->wake_r = fds[0];
        loop->wake_w = fds[1];
    }
#else
    {
        int fds[2];
        if (pipe(fds) != 0) {
            int err = -errno;
            pthread_mutex_destroy(&loop->timer_lock);
            pthread_mutex_destroy(&loop->task_lock);
            free(loop);
            return err;
        }
        loop->wake_r = fds[0];
        loop->wake_w = fds[1];
        (void)dpi_set_nonblock(loop->wake_r);
        (void)dpi_set_nonblock(loop->wake_w);
        (void)dpi_set_cloexec(loop->wake_r);
        (void)dpi_set_cloexec(loop->wake_w);
    }
#endif
#endif

    *out = loop;
    return 0;
}

void dpi_loop_free(dpi_loop_t *loop) {
    size_t i;

    if (loop == NULL) {
        return;
    }

    pthread_mutex_lock(&loop->timer_lock);
    for (i = 0; i < loop->heap_len; i++) {
        free(loop->heap[i]);
    }
    free(loop->heap);
    loop->heap = NULL;
    loop->heap_len = 0;
    loop->heap_cap = 0;
    pthread_mutex_unlock(&loop->timer_lock);

    while (loop->task_head != NULL) {
        dpi_loop_task_t *task = loop->task_head;
        dpi_loop_task_t *next = task->next;
        void (*cleanup)(void *) = task->cleanup;
        void *user = task->user;
        int heap_owned = task->heap_owned;
        loop->task_head = next;
        if (cleanup != NULL) {
            cleanup(user);
        }
        if (heap_owned) {
            free(task);
        }
    }
    loop->task_tail = NULL;

#if defined(DPI_HAVE_KQUEUE)
    if (loop->kq >= 0) {
        close(loop->kq);
    }
#else
    if (loop->wake_r >= 0) {
        close(loop->wake_r);
    }
    if (loop->wake_w >= 0) {
        close(loop->wake_w);
    }
#endif

    free(loop->entries);
    free(loop->ready);
    free(loop->pfds);
    pthread_mutex_destroy(&loop->timer_lock);
    pthread_mutex_destroy(&loop->task_lock);
    free(loop);
}

void dpi_loop_stop(dpi_loop_t *loop) {
    if (loop == NULL) {
        return;
    }
    atomic_store(&loop->stop, 1);
    loop_wake(loop);
}

/* -------------------------- dispatch ------------------------------ */

#if !defined(DPI_HAVE_KQUEUE)
static int loop_build_pfds(dpi_loop_t *loop) {
    size_t need = loop->nentries + 1;
    size_t i;
    int n = 0;

    if (need > loop->pfd_cap) {
        size_t cap = loop->pfd_cap != 0 ? loop->pfd_cap : 64;
        struct pollfd *p;
        while (cap < need) {
            cap *= 2;
        }
        p = (struct pollfd *)realloc(loop->pfds, cap * sizeof(*p));
        if (p == NULL) {
            return -ENOMEM;
        }
        loop->pfds = p;
        loop->pfd_cap = cap;
    }

    loop->pfds[n].fd = loop->wake_r;
    loop->pfds[n].events = POLLIN;
    loop->pfds[n].revents = 0;
    n++;

    for (i = 0; i < loop->nentries; i++) {
        struct loop_entry *e = &loop->entries[i];
        short ev = 0;

        if (!e->active || e->events == 0) {
            continue;
        }
        if (e->events & DPI_EV_READ) {
            ev |= POLLIN;
        }
        if (e->events & DPI_EV_WRITE) {
            ev |= POLLOUT;
        }
        loop->pfds[n].fd = e->fd;
        loop->pfds[n].events = ev;
        loop->pfds[n].revents = 0;
        n++;
    }
    return n;
}

static void loop_drain_wake(dpi_loop_t *loop) {
    char buf[64];

    for (;;) {
        ssize_t n = read(loop->wake_r, buf, sizeof(buf));
        if (n > 0) {
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        break;
    }
}

static void loop_dispatch_poll(dpi_loop_t *loop, int nfds) {
    size_t count = 0;
    int i;

    for (i = 0; i < nfds; i++) {
        struct pollfd *pfd = &loop->pfds[i];
        struct loop_entry *e;
        uint32_t ev = 0;
        short re;

        if (pfd->fd == loop->wake_r) {
            if (pfd->revents & POLLIN) {
                loop_drain_wake(loop);
            }
            continue;
        }
        re = pfd->revents;
        if (re == 0) {
            continue;
        }
        if (re & POLLIN) {
            ev |= DPI_EV_READ;
        }
        if (re & POLLOUT) {
            ev |= DPI_EV_WRITE;
        }
        if (re & (POLLERR | POLLHUP | POLLNVAL)) {
            e = find_entry(loop, pfd->fd);
            if (e != NULL) {
                ev |= e->events;
            }
        }
        if (ev == 0) {
            continue;
        }

        if (count == loop->ready_cap) {
            size_t cap = loop->ready_cap != 0 ? loop->ready_cap * 2 : 64;
            struct ready_item *r =
                (struct ready_item *)realloc(loop->ready, cap * sizeof(*r));
            if (r == NULL) {
                break;
            }
            loop->ready = r;
            loop->ready_cap = cap;
        }
        loop->ready[count].fd = pfd->fd;
        loop->ready[count].events = ev;
        count++;
    }

    for (i = 0; (size_t)i < count; i++) {
        struct ready_item *item = &loop->ready[i];
        struct loop_entry *e = find_entry(loop, item->fd);
        uint32_t ev;

        if (e == NULL || e->events == 0) {
            continue;
        }
        ev = item->events & e->events;
        if (ev == 0) {
            continue;
        }
        e->cb(loop, item->fd, ev, e->user);
    }
}
#endif /* !DPI_HAVE_KQUEUE */

int dpi_loop_run(dpi_loop_t *loop) {
    if (loop == NULL) {
        return -EINVAL;
    }
    loop->in_run = 1;

    while (!atomic_load(&loop->stop)) {
        loop_run_tasks(loop);
        if (atomic_load(&loop->stop)) {
            break;
        }
        loop_run_timers(loop);
        if (atomic_load(&loop->stop)) {
            break;
        }

#if defined(DPI_HAVE_KQUEUE)
        {
            struct kevent evs[64];
            struct timespec ts;
            struct timespec *tsp = NULL;
            int timeout = loop_next_timeout(loop);
            int n;
            int i;

            if (timeout >= 0) {
                ts.tv_sec = timeout / 1000;
                ts.tv_nsec = (long)(timeout % 1000) * 1000000L;
                tsp = &ts;
            }
            n = kevent(loop->kq, NULL, 0, evs, 64, tsp);
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }
            for (i = 0; i < n; i++) {
                struct kevent *kev = &evs[i];
                struct loop_entry *e;
                uint32_t ev = 0;
                int fd;

                if (kev->filter == EVFILT_USER) {
                    continue;
                }
                fd = (int)kev->ident;
                e = find_entry(loop, fd);
                if (e == NULL || e->events == 0) {
                    continue;
                }
                if (kev->filter == EVFILT_READ) {
                    ev = DPI_EV_READ;
                } else if (kev->filter == EVFILT_WRITE) {
                    ev = DPI_EV_WRITE;
                } else {
                    continue;
                }
                if (kev->flags & EV_EOF) {
                    ev |= e->events;
                }
                if (kev->flags & EV_ERROR) {
                    /* data carries the errno; let the owner clean up. */
                    ev = e->events;
                }
                ev &= e->events;
                if (ev != 0) {
                    e->cb(loop, fd, ev, e->user);
                }
            }
        }
#else
        {
            int nfds = loop_build_pfds(loop);
            int timeout = loop_next_timeout(loop);
            int rc;

            if (nfds < 0) {
                break;
            }
            rc = poll(loop->pfds, (nfds_t)nfds, timeout);
            if (rc < 0) {
                if (errno == EINTR) {
                    continue;
                }
                break;
            }
            if (rc == 0) {
                continue;
            }
            loop_dispatch_poll(loop, nfds);
        }
#endif
    }

    loop->in_run = 0;
    return 0;
}

/* ================================================================== */
/* Configuration API                                                  */
/* ================================================================== */

/*
 * Contract note: dpi_config_t.io_timeout_ms is uint16_t while the spec
 * default is 120000 ms, which does not fit. We clamp to the largest
 * representable value (65535 ms) and treat 0 as that default.
 */
#define DPI_IO_TIMEOUT_MAX 65535u

static uint32_t dpi_io_timeout_ms(const struct dpicore *core) {
    return core->cfg.io_timeout_ms != 0 ? core->cfg.io_timeout_ms
                                        : DPI_IO_TIMEOUT_MAX;
}

static void copy_cstr(char *dst, size_t cap, const char *src) {
    if (cap == 0) {
        return;
    }
    if (src == NULL) {
        src = "";
    }
    snprintf(dst, cap, "%s", src);
    dst[cap - 1] = '\0';
}

void dpi_config_set_bind_addr(dpi_config_t *cfg, const char *value) {
    if (cfg == NULL) {
        return;
    }
    copy_cstr(cfg->bind_addr, sizeof(cfg->bind_addr), value);
}

void dpi_config_set_dns_server(dpi_config_t *cfg, const char *value) {
    if (cfg == NULL) {
        return;
    }
    copy_cstr(cfg->dns_server, sizeof(cfg->dns_server), value);
}

void dpi_config_set_pac_bypass(dpi_config_t *cfg, const char *value) {
    if (cfg == NULL) {
        return;
    }
    copy_cstr(cfg->pac_bypass, sizeof(cfg->pac_bypass), value);
}

const char *dpi_config_get_bind_addr(const dpi_config_t *cfg) {
    return cfg != NULL ? cfg->bind_addr : "";
}

const char *dpi_config_get_dns_server(const dpi_config_t *cfg) {
    return cfg != NULL ? cfg->dns_server : "";
}

const char *dpi_config_get_pac_bypass(const dpi_config_t *cfg) {
    return cfg != NULL ? cfg->pac_bypass : "";
}

void dpi_config_default(dpi_config_t *cfg) {
    if (cfg == NULL) {
        return;
    }
    memset(cfg, 0, sizeof(*cfg));
    copy_cstr(cfg->bind_addr, sizeof(cfg->bind_addr), "127.0.0.1");
    cfg->http_port = 8080;
    cfg->socks_port = 10808;
    cfg->pac_port = 8081;
    cfg->enable_http = true;
    cfg->enable_socks = true;
    cfg->enable_pac = true;

    cfg->flags = 0;
    cfg->preset = DPI_PRESET_NONE;

    cfg->split_offset = 0;
    cfg->tcp_split_count = 3;
    cfg->tls_record_count = 2;
    cfg->chunk_delay_ms = 1;

    cfg->ttl = 1;
    cfg->ttl_delay_ms = 2;
    cfg->fast_retransmit_tail = true;

    cfg->http_host_mix_case = false;
    cfg->http_host_mix_space = false;

    cfg->pad_enable = false;
    cfg->pad_target = 0;

    cfg->oob_inject = false;
    cfg->initial_wait_ms = 120;
    cfg->initial_buf_max = 16384;
    cfg->io_timeout_ms = (uint16_t)DPI_IO_TIMEOUT_MAX;
    cfg->verbose = false;

    cfg->dns_server[0] = '\0';
    cfg->dns_cache_ttl_sec = 300;
    cfg->pac_bypass[0] = '\0';
}

int dpi_config_apply_preset(dpi_config_t *cfg, dpi_preset_t preset) {
    if (cfg == NULL || (int)preset < 0 || (int)preset >= (int)DPI_PRESET_COUNT) {
        return -1;
    }

    switch (preset) {
    case DPI_PRESET_NONE:
        cfg->flags = 0;
        break;
    case DPI_PRESET_TLS_REC_SPLIT:
        cfg->flags = DPI_STRAT_TLS_REC_SPLIT;
        cfg->tls_record_count = 2;
        cfg->chunk_delay_ms = 1;
        break;
    case DPI_PRESET_TLS_TCP_SPLIT:
        cfg->flags = DPI_STRAT_TLS_REC_SPLIT | DPI_STRAT_TCP_SPLIT;
        cfg->tls_record_count = 2;
        cfg->tcp_split_count = 3;
        cfg->chunk_delay_ms = 1;
        break;
    case DPI_PRESET_TTL_DISORDER_FAST:
        cfg->flags = DPI_STRAT_TTL_DISORDER;
        cfg->ttl = 1;
        cfg->ttl_delay_ms = 2;
        cfg->fast_retransmit_tail = true;
        break;
    case DPI_PRESET_AGGRESSIVE:
        cfg->flags = DPI_STRAT_TLS_REC_SPLIT | DPI_STRAT_TCP_SPLIT |
                     DPI_STRAT_TTL_DISORDER | DPI_STRAT_TLS_PAD;
        cfg->tls_record_count = 3;
        cfg->tcp_split_count = 4;
        cfg->pad_target = 512;
        cfg->ttl = 1;
        cfg->ttl_delay_ms = 2;
        cfg->chunk_delay_ms = 1;
        cfg->fast_retransmit_tail = true;
        break;
    case DPI_PRESET_CUSTOM:
        break;
    default:
        return -1;
    }

    cfg->preset = (int32_t)preset;
    return 0;
}

const char *dpi_preset_name(dpi_preset_t preset) {
    switch (preset) {
    case DPI_PRESET_NONE:
        return "None";
    case DPI_PRESET_TLS_REC_SPLIT:
        return "TLS Record Split";
    case DPI_PRESET_TLS_TCP_SPLIT:
        return "TLS + TCP Split";
    case DPI_PRESET_TTL_DISORDER_FAST:
        return "TTL Disorder + Fast Retransmit";
    case DPI_PRESET_AGGRESSIVE:
        return "Aggressive";
    case DPI_PRESET_CUSTOM:
    default:
        return "Custom";
    }
}

const char *dpi_version_string(void) {
    return "1.0.1";
}

/* ================================================================== */
/* Core lifecycle                                                     */
/* ================================================================== */

static void clamp_config(dpi_config_t *c) {
    const uint32_t known = DPI_STRAT_TLS_REC_SPLIT | DPI_STRAT_TCP_SPLIT |
                           DPI_STRAT_TTL_DISORDER | DPI_STRAT_HTTP_HOST_MIX |
                           DPI_STRAT_TLS_PAD | DPI_STRAT_OOB;

    c->bind_addr[sizeof(c->bind_addr) - 1] = '\0';
    c->dns_server[sizeof(c->dns_server) - 1] = '\0';
    c->pac_bypass[sizeof(c->pac_bypass) - 1] = '\0';
    if (c->bind_addr[0] == '\0') {
        copy_cstr(c->bind_addr, sizeof(c->bind_addr), "127.0.0.1");
    }

    c->flags &= known;
    if ((int)c->preset < 0 || (int)c->preset >= (int)DPI_PRESET_COUNT) {
        c->preset = DPI_PRESET_CUSTOM;
    }

    if (c->ttl < 1) {
        c->ttl = 1;
    } else if (c->ttl > 6) {
        c->ttl = 6;
    }
    if (c->ttl_delay_ms == 0) {
        c->ttl_delay_ms = 2;
    } else if (c->ttl_delay_ms > 20) {
        c->ttl_delay_ms = 20;
    }
    if (c->chunk_delay_ms > 10) {
        c->chunk_delay_ms = 10;
    }

    if (c->tcp_split_count == 0) {
        c->tcp_split_count = 3;
    } else if (c->tcp_split_count < 2) {
        c->tcp_split_count = 2;
    } else if (c->tcp_split_count > DPI_MAX_TCP_SPLIT) {
        c->tcp_split_count = DPI_MAX_TCP_SPLIT;
    }

    if (c->tls_record_count == 0) {
        c->tls_record_count = 2;
    } else if (c->tls_record_count < 2) {
        c->tls_record_count = 2;
    } else if (c->tls_record_count > 4) {
        c->tls_record_count = 4;
    }

    if (c->initial_wait_ms == 0) {
        c->initial_wait_ms = 120;
    } else if (c->initial_wait_ms < 10) {
        c->initial_wait_ms = 10;
    } else if (c->initial_wait_ms > 5000) {
        c->initial_wait_ms = 5000;
    }
    if (c->initial_buf_max == 0) {
        c->initial_buf_max = DPI_MAX_INITIAL_BUF;
    } else if (c->initial_buf_max > DPI_MAX_INITIAL_BUF) {
        c->initial_buf_max = DPI_MAX_INITIAL_BUF;
    }
    if (c->io_timeout_ms == 0) {
        c->io_timeout_ms = (uint16_t)DPI_IO_TIMEOUT_MAX;
    }
    if (c->dns_cache_ttl_sec == 0) {
        c->dns_cache_ttl_sec = 300;
    }
}

static void *engine_thread_main(void *arg) {
    struct dpicore *core = (struct dpicore *)arg;

    if (core->loop != NULL) {
        dpi_loop_run(core->loop);
    }
    atomic_store(&core->running, 0);
    return NULL;
}

dpicore_t *dpicore_create(const dpi_config_t *cfg, dpi_log_fn log_fn,
                          void *log_user) {
    struct dpicore *core;

    core = (struct dpicore *)calloc(1, sizeof(*core));
    if (core == NULL) {
        return NULL;
    }

    if (cfg != NULL) {
        core->cfg = *cfg;
    } else {
        dpi_config_default(&core->cfg);
    }
    clamp_config(&core->cfg);

    core->log_fn = log_fn;
    core->log_user = log_user;
    pthread_mutex_init(&core->stats_lock, NULL);
    pthread_mutex_init(&core->callback_lock, NULL);
    pthread_mutex_init(&core->cfg_lock, NULL);
    pthread_mutex_init(&core->lifecycle_lock, NULL);
    pthread_mutex_init(&core->update_lock, NULL);
    atomic_init(&core->running, 0);
    atomic_init(&core->stop_requested, 0);
    atomic_init(&core->started_once, 0);
    atomic_init(&core->verbose, core->cfg.verbose ? 1 : 0);
    core->loop = NULL;
    core->dns = NULL;
    core->http_listener = NULL;
    core->socks_listener = NULL;
    core->pac_listener = NULL;
    core->doh_fn = NULL;
    core->doh_user = NULL;

    return core;
}

static void core_teardown(struct dpicore *core) {
    dpi_dns_t *dns;

    dpi_http_proxy_stop(core);
    dpi_socks5_stop(core);
    dpi_pac_stop(core);
    pthread_mutex_lock(&core->callback_lock);
    dns = core->dns;
    core->dns = NULL;
    pthread_mutex_unlock(&core->callback_lock);
    if (dns != NULL) {
        dpi_dns_destroy(dns);
    }
    dpi_core_close_active(core);
    if (core->loop != NULL) {
        dpi_loop_free(core->loop);
        core->loop = NULL;
    }
}

static int dpicore_start_impl(dpicore_t *core) {
    int rc;
    dpi_dns_t *dns = NULL;

    if (core == NULL) {
        return -EINVAL;
    }
    if (atomic_load(&core->running)) {
        return 0;
    }
    if (atomic_load(&core->started_once)) {
        return -EBUSY;
    }

    atomic_store(&core->stop_requested, 0);

    rc = dpi_loop_init(&core->loop);
    if (rc != 0) {
        core->loop = NULL;
        return rc;
    }

    rc = dpi_dns_create(core, core->cfg.dns_server, core->cfg.dns_cache_ttl_sec,
                        &dns);
    if (rc != 0) {
        dpi_loop_free(core->loop);
        core->loop = NULL;
        return rc;
    }
    pthread_mutex_lock(&core->callback_lock);
    core->dns = dns;
    dpi_dns_set_doh(dns, core->doh_fn, core->doh_user);
    pthread_mutex_unlock(&core->callback_lock);

    if (core->cfg.enable_http) {
        rc = dpi_http_proxy_start(core);
        if (rc != 0) {
            DPI_LOG(core, DPI_LOG_ERROR, "http listener failed: %s",
                    strerror(-rc));
            goto fail;
        }
    }
    if (core->cfg.enable_socks) {
        rc = dpi_socks5_start(core);
        if (rc != 0) {
            DPI_LOG(core, DPI_LOG_ERROR, "socks5 listener failed: %s",
                    strerror(-rc));
            goto fail;
        }
    }
    if (core->cfg.enable_pac) {
        rc = dpi_pac_start(core);
        if (rc != 0) {
            DPI_LOG(core, DPI_LOG_ERROR, "pac listener failed: %s",
                    strerror(-rc));
            goto fail;
        }
    }

    core->stats.start_unix = (uint64_t)time(NULL);

    atomic_store(&core->running, 1);
    atomic_store(&core->started_once, 1);
    rc = pthread_create(&core->thread, NULL, engine_thread_main, core);
    if (rc != 0) {
        atomic_store(&core->running, 0);
        atomic_store(&core->started_once, 0);
        rc = -rc;
        goto fail;
    }
    DPI_LOG(core, DPI_LOG_INFO, "dpicore started (http=%u socks=%u pac=%u)",
            (unsigned)core->cfg.http_port, (unsigned)core->cfg.socks_port,
            (unsigned)core->cfg.pac_port);
    return 0;

fail:
    core_teardown(core);
    atomic_store(&core->running, 0);
    atomic_store(&core->started_once, 0);
    return rc != 0 ? rc : -EIO;
}

int dpicore_start(dpicore_t *core) {
    int rc;

    if (core == NULL) {
        return -EINVAL;
    }
    pthread_mutex_lock(&core->lifecycle_lock);
    rc = dpicore_start_impl(core);
    pthread_mutex_unlock(&core->lifecycle_lock);
    return rc;
}

static int dpicore_stop_impl(dpicore_t *core) {
    if (core == NULL) {
        return -EINVAL;
    }
    if (!atomic_load(&core->started_once)) {
        return 0;
    }

    if (atomic_exchange(&core->stop_requested, 1) == 0 && core->loop != NULL) {
        dpi_loop_stop(core->loop);
    }

    if (pthread_equal(pthread_self(), core->thread)) {
        /* Called from the engine thread: request only, never join self. */
        return 0;
    }

    (void)pthread_join(core->thread, NULL);
    core_teardown(core);
    atomic_store(&core->running, 0);
    atomic_store(&core->started_once, 0);
    atomic_store(&core->stop_requested, 0);
    return 0;
}

int dpicore_stop(dpicore_t *core) {
    int rc;

    if (core == NULL) {
        return -EINVAL;
    }
    if (atomic_load(&core->started_once) &&
        pthread_equal(pthread_self(), core->thread)) {
        /* Engine-thread stop is request-only and must not take the
         * lifecycle lock: another thread may hold it while joining us,
         * and blocking here would deadlock that join. */
        if (atomic_exchange(&core->stop_requested, 1) == 0 &&
            core->loop != NULL) {
            dpi_loop_stop(core->loop);
        }
        return 0;
    }
    pthread_mutex_lock(&core->lifecycle_lock);
    rc = dpicore_stop_impl(core);
    pthread_mutex_unlock(&core->lifecycle_lock);
    return rc;
}

struct cfg_update {
    dpi_config_t cfg;
    struct dpicore *core;
};

static void apply_cfg_update(void *user) {
    struct cfg_update *u = (struct cfg_update *)user;

    pthread_mutex_lock(&u->core->cfg_lock);
    u->core->cfg = u->cfg;
    atomic_store(&u->core->verbose, u->cfg.verbose ? 1 : 0);
    pthread_mutex_unlock(&u->core->cfg_lock);
}

static int dpicore_update_config_impl(dpicore_t *core,
                                      const dpi_config_t *cfg) {
    dpi_config_t copy;
    struct cfg_update *u;

    if (core == NULL || cfg == NULL) {
        return -EINVAL;
    }

    copy = *cfg;
    clamp_config(&copy);

    /* Listener identity is immutable while running. Snapshot it under
     * cfg_lock: the loop thread replaces the whole struct in
     * apply_cfg_update, and an unsynchronized read here raced that write. */
    pthread_mutex_lock(&core->cfg_lock);
    copy_cstr(copy.bind_addr, sizeof(copy.bind_addr), core->cfg.bind_addr);
    copy.http_port = core->cfg.http_port;
    copy.socks_port = core->cfg.socks_port;
    copy.pac_port = core->cfg.pac_port;
    copy.enable_http = core->cfg.enable_http;
    copy.enable_socks = core->cfg.enable_socks;
    copy.enable_pac = core->cfg.enable_pac;
    pthread_mutex_unlock(&core->cfg_lock);

    if (core->loop == NULL || !atomic_load(&core->running) ||
        pthread_equal(pthread_self(), core->thread)) {
        pthread_mutex_lock(&core->cfg_lock);
        core->cfg = copy;
        atomic_store(&core->verbose, copy.verbose ? 1 : 0);
        pthread_mutex_unlock(&core->cfg_lock);
        pthread_mutex_lock(&core->callback_lock);
        if (core->dns != NULL) {
            (void)dpi_dns_update(core->dns, copy.dns_server,
                                 copy.dns_cache_ttl_sec);
        }
        pthread_mutex_unlock(&core->callback_lock);
        return 0;
    }

    u = (struct cfg_update *)calloc(1, sizeof(*u));
    if (u == NULL) {
        return -ENOMEM;
    }
    u->cfg = copy;
    u->core = core;
    pthread_mutex_lock(&core->callback_lock);
    if (core->dns != NULL) {
        (void)dpi_dns_update(core->dns, copy.dns_server,
                             copy.dns_cache_ttl_sec);
    }
    pthread_mutex_unlock(&core->callback_lock);
    if (dpi_loop_post_cleanup(core->loop, apply_cfg_update, u, free) != 0) {
        free(u);
        return -ENOMEM;
    }
    return 0;
}

int dpicore_update_config(dpicore_t *core, const dpi_config_t *cfg) {
    int rc;

    if (core == NULL || cfg == NULL) {
        return -EINVAL;
    }
    /* Serialize concurrent updates so the DNS change (applied under
     * callback_lock inside) and the posted cfg task stay in the same
     * order for every caller. */
    pthread_mutex_lock(&core->update_lock);
    rc = dpicore_update_config_impl(core, cfg);
    pthread_mutex_unlock(&core->update_lock);
    return rc;
}

int dpicore_get_stats(dpicore_t *core, dpi_stats_t *out) {
    if (core == NULL || out == NULL) {
        return -EINVAL;
    }
    pthread_mutex_lock(&core->stats_lock);
    *out = core->stats;
    pthread_mutex_unlock(&core->stats_lock);
    return 0;
}

void dpicore_destroy(dpicore_t *core) {
    if (core == NULL) {
        return;
    }
    if (atomic_load(&core->started_once) &&
        pthread_equal(pthread_self(), core->thread)) {
        /* Destroying from the engine thread would free the core under
         * the still-running loop: refuse (leak) instead of UAF. Stop
         * from another thread first, then destroy. */
        DPI_LOG(core, DPI_LOG_ERROR,
                "dpicore_destroy called from engine thread; refusing");
        return;
    }
    /* Hold the lifecycle lock across the internal stop so no start/stop
     * transition can interleave with mutex teardown. Destroy must still
     * not race other API calls on this core (documented in dpicore.h);
     * a caller blocked on the destroyed lock would be a contract bug. */
    pthread_mutex_lock(&core->lifecycle_lock);
    (void)dpicore_stop_impl(core);
    pthread_mutex_destroy(&core->callback_lock);
    pthread_mutex_destroy(&core->cfg_lock);
    pthread_mutex_destroy(&core->stats_lock);
    pthread_mutex_destroy(&core->update_lock);
    pthread_mutex_unlock(&core->lifecycle_lock);
    pthread_mutex_destroy(&core->lifecycle_lock);
    free(core);
}

void dpicore_set_doh_callback(dpicore_t *core, dpi_doh_fn fn, void *user) {
    if (core == NULL) {
        return;
    }
    pthread_mutex_lock(&core->callback_lock);
    core->doh_fn = fn;
    core->doh_user = user;
    if (core->dns != NULL) {
        dpi_dns_set_doh(core->dns, fn, user);
    }
    pthread_mutex_unlock(&core->callback_lock);
}

void dpicore_flush_dns_cache(dpicore_t *core) {
    if (core == NULL) {
        return;
    }
    pthread_mutex_lock(&core->callback_lock);
    if (core->dns != NULL) {
        dpi_dns_flush_cache(core->dns);
    }
    pthread_mutex_unlock(&core->callback_lock);
}

uint16_t dpicore_http_port(const dpicore_t *core) {
    uint16_t port = 0;
    if (core != NULL) {
        pthread_mutex_lock((pthread_mutex_t *)&core->cfg_lock);
        port = core->cfg.http_port;
        pthread_mutex_unlock((pthread_mutex_t *)&core->cfg_lock);
    }
    return port;
}

uint16_t dpicore_socks_port(const dpicore_t *core) {
    uint16_t port = 0;
    if (core != NULL) {
        pthread_mutex_lock((pthread_mutex_t *)&core->cfg_lock);
        port = core->cfg.socks_port;
        pthread_mutex_unlock((pthread_mutex_t *)&core->cfg_lock);
    }
    return port;
}

uint16_t dpicore_pac_port(const dpicore_t *core) {
    uint16_t port = 0;
    if (core != NULL) {
        pthread_mutex_lock((pthread_mutex_t *)&core->cfg_lock);
        port = core->cfg.pac_port;
        pthread_mutex_unlock((pthread_mutex_t *)&core->cfg_lock);
    }
    return port;
}

/* ================================================================== */
/* Listener helper                                                    */
/* ================================================================== */

struct dpi_listener {
    struct dpicore *core;
    int fd;
    dpi_accept_cb on_accept;
    void *user;
};

uint16_t dpi_listener_local_port(const dpi_listener_t *l) {
    return l != NULL ? dpi_listener_port(l->fd) : 0;
}

static void listener_io(dpi_loop_t *loop, int fd, uint32_t events, void *user) {
    dpi_listener_t *l = (dpi_listener_t *)user;

    (void)loop;
    (void)events;

    for (;;) {
        int cfd;
        int err;

        cfd = accept(fd, NULL, NULL);
        if (cfd < 0) {
            err = errno;
            if (err == EINTR) {
                continue;
            }
            if (err == EAGAIN || err == EWOULDBLOCK) {
                break;
            }
            if (err == EMFILE || err == ENFILE) {
                DPI_LOG(l->core, DPI_LOG_ERROR, "accept: out of descriptors: %s",
                        strerror(err));
                break;
            }
            DPI_LOG(l->core, DPI_LOG_WARN, "accept failed: %s", strerror(err));
            break;
        }

        (void)dpi_set_nonblock(cfd);
        (void)dpi_set_cloexec(cfd);
        (void)dpi_set_nosigpipe(cfd);
        (void)dpi_set_nodelay(cfd);

        l->on_accept(l->core, cfd, l->user);
    }
}

int dpi_listener_open(struct dpicore *core, const char *addr, uint16_t port,
                      int backlog, dpi_accept_cb on_accept, void *user,
                      dpi_listener_t **out) {
    dpi_listener_t *l;
    char err[256];
    int fd;
    int rc;

    if (core == NULL || core->loop == NULL || on_accept == NULL || out == NULL) {
        return -EINVAL;
    }
    *out = NULL;

    fd = dpi_make_listener(addr, port, backlog, err, sizeof(err));
    if (fd < 0) {
        DPI_LOG(core, DPI_LOG_ERROR, "listener %s:%u: %s", addr,
                (unsigned)port, err);
        return fd;
    }

    l = (dpi_listener_t *)calloc(1, sizeof(*l));
    if (l == NULL) {
        dpi_close(fd);
        return -ENOMEM;
    }
    l->core = core;
    l->fd = fd;
    l->on_accept = on_accept;
    l->user = user;

    rc = dpi_loop_add(core->loop, fd, DPI_EV_READ, listener_io, l);
    if (rc != 0) {
        dpi_close(fd);
        free(l);
        return rc;
    }

    *out = l;
    return 0;
}

void dpi_listener_close(dpi_listener_t *l) {
    if (l == NULL) {
        return;
    }
    if (l->core != NULL && l->core->loop != NULL) {
        (void)dpi_loop_del(l->core->loop, l->fd);
    }
    dpi_close(l->fd);
    free(l);
}

/* ================================================================== */
/* Tunnel                                                             */
/* ================================================================== */

#define TUNNEL_HIGH_WATER (256u * 1024u)
#define TUNNEL_LOW_WATER (128u * 1024u)
/* Connect racing: launch the next candidate address this long after the
 * previous one if it has not answered, and bound the whole phase (a
 * silently filtered first address must not hang on kernel SYN retries,
 * which can run for tens of seconds with no code-level timeout). */
#define DPI_CONNECT_STAGGER_MS 250u
#define DPI_CONNECT_TIMEOUT_MS 10000u
/* WAIT_INITIAL: while a known/incomplete first TLS record is still
 * arriving, extend the decide deadline in initial_wait windows, but never
 * past this long after the first byte (anti-trickle bound). */
#define DPI_INITIAL_GRACE_MAX_MS 2000u

enum tunnel_state {
    T_RESOLVE = 0,
    T_CONNECT,
    T_WAIT_INITIAL,
    T_STAGED,
    T_RELAY,
    T_DRAIN,
    T_DONE
};

struct tunnel {
    struct dpicore *core;
    dpi_active_t registry;
    dpi_loop_t *loop;
    int cfd;
    int sfd;
    char host[DPI_MAX_HOST_LEN];
    uint16_t port;
    uint32_t flags;
    enum tunnel_state state;

    dpi_buf_t c2s;
    dpi_buf_t s2c;
    size_t sent_c2s;
    size_t sent_s2c;

    dpi_desync_plan_t plan;
    int plan_valid;
    int seg;
    size_t seg_sent;

    dpi_timer_t *timer;
    dpi_timer_t *idle_timer;

    int ttl_saved;
    int ttl_orig;
    int ttl_level;
    int ttl_opt;
    int ttl_low_active;

    int c_read_paused;
    int s_read_paused;
    int c_eof;
    int s_eof;
    int c_shutdown_done;
    int s_shutdown_done;

    uint64_t bytes_up;
    uint64_t bytes_down;
    int active;
    int delay_satisfied;   /* current segment's delay has been waited for */
    size_t staged_source_len;
    /* Optional monotonic timing from proxy handoff, never TLS contents. */
    uint64_t trace_start_ms;
    uint64_t trace_resolved_ms;
    uint64_t trace_connected_ms;
    uint64_t initial_deadline_ms; /* absolute WAIT_INITIAL deadline */
    uint64_t initial_first_ms;    /* first client bytes seen (WAIT_INITIAL) */

    /* Happy-Eyeballs connect racing (T_CONNECT only). */
    dpi_addr_list_t addrs;
    struct tunnel_attempt {
        int fd;
        int pending;
        struct tunnel *tunnel;
    } attempts[DPI_MAX_RESOLVED_ADDRS];
    size_t next_attempt;
    size_t pending_attempts;
    int last_connect_err;
    uint64_t connect_deadline_ms;
};

static void tunnel_close(struct tunnel *t);
static void tunnel_fail(struct tunnel *t, const char *why);
static void tunnel_http_rewrite_pending(struct tunnel *t);
/* Decide-path helpers return 1 = tunnel alive (no longer waiting),
 * 0 = alive, still T_WAIT_INITIAL, -1 = tunnel failed and FREED:
 * callers must not touch t after a -1. */
static int tunnel_try_decide(struct tunnel *t, int force);
static int tunnel_staged_next(struct tunnel *t);
static void tunnel_update_interest(struct tunnel *t);
static void tunnel_idle_cb(void *user);
static void tunnel_on_client_io(dpi_loop_t *loop, int fd, uint32_t events, void *user);
static void tunnel_on_server_io(dpi_loop_t *loop, int fd, uint32_t events, void *user);
static void tunnel_on_attempt_ready(dpi_loop_t *loop, int fd, uint32_t events, void *user);
static int tunnel_recv_client(struct tunnel *t, size_t limit);
static void tunnel_on_staged_writable(dpi_loop_t *loop, int fd, uint32_t events, void *user);

static int tunnel_send_flags(void) {
    int f = 0;
#ifdef MSG_NOSIGNAL
    f |= MSG_NOSIGNAL;
#endif
    return f;
}

static void tunnel_touch(struct tunnel *t) {
    uint32_t ms;

    if (t->state == T_DONE) {
        return;
    }
    ms = dpi_io_timeout_ms(t->core);
    if (t->idle_timer != NULL) {
        /* Only the loop thread touches or cancels this tunnel's timer.
         * Other threads can still move its heap slot under timer_lock.
         * The loop recomputes its timeout before sleeping, so no wake. */
        dpi_timer_t *timer = t->idle_timer;
        uint64_t deadline = dpi_now_ms() + ms;
        if (deadline != timer->deadline) {
            pthread_mutex_lock(&t->loop->timer_lock);
            uint64_t old = timer->deadline;
            timer->deadline = deadline;
            if (deadline < old) {
                heap_sift_up(t->loop, timer->heap_index);
            } else {
                heap_sift_down(t->loop, timer->heap_index);
            }
            pthread_mutex_unlock(&t->loop->timer_lock);
        }
        return;
    }
    t->idle_timer = dpi_timer_add(t->loop, ms, tunnel_idle_cb, t);
}

static void tunnel_idle_cb(void *user) {
    struct tunnel *t = (struct tunnel *)user;

    t->idle_timer = NULL;
    if (t->state == T_DONE) {
        return;
    }
    DPI_STAT_INC(t->core, timeouts);
    DPI_LOG(t->core, DPI_LOG_DEBUG, "tunnel %s:%u idle timeout", t->host,
            (unsigned)t->port);
    tunnel_close(t);
}

/* First downstream bytes are usually TLS handshake data, not HTTP TTFB.
 * Also report incomplete connections so failed attempts aren't invisible. */
static void tunnel_trace_opening(struct tunnel *t, const char *event) {
    if (!t->trace_start_ms) {
        return;
    }
    uint64_t now = dpi_now_ms();
    uint64_t resolved = t->trace_resolved_ms ? t->trace_resolved_ms : now;
    uint64_t connected = t->trace_connected_ms ? t->trace_connected_ms : now;
    DPI_LOG(t->core, DPI_LOG_DEBUG,
            "opening %s:%u %s dns=%llums tcp=%llums after_connect=%llums total=%llums",
            t->host, (unsigned)t->port, event,
            (unsigned long long)(resolved - t->trace_start_ms),
            (unsigned long long)(connected - resolved),
            (unsigned long long)(now - connected),
            (unsigned long long)(now - t->trace_start_ms));
}

static void tunnel_close(struct tunnel *t) {
    if (t == NULL || t->state == T_DONE) {
        return;
    }
    if (t->bytes_down == 0) {
        tunnel_trace_opening(t, "closed_without_reply");
    }
    t->state = T_DONE;
    dpi_core_untrack_active(t->core, &t->registry);

    if (t->timer != NULL) {
        dpi_timer_cancel(t->timer);
        t->timer = NULL;
    }
    if (t->idle_timer != NULL) {
        dpi_timer_cancel(t->idle_timer);
        t->idle_timer = NULL;
    }

    if (t->cfd >= 0) {
        (void)dpi_loop_del(t->loop, t->cfd);
        dpi_close(t->cfd);
        t->cfd = -1;
    }
    if (t->sfd >= 0) {
        (void)dpi_loop_del(t->loop, t->sfd);
        dpi_close(t->sfd);
        t->sfd = -1;
    }
    {
        size_t i;

        for (i = 0; i < DPI_MAX_RESOLVED_ADDRS; i++) {
            if (t->attempts[i].pending && t->attempts[i].fd >= 0) {
                (void)dpi_loop_del(t->loop, t->attempts[i].fd);
                dpi_close(t->attempts[i].fd);
            }
            t->attempts[i].fd = -1;
            t->attempts[i].pending = 0;
        }
    }

    if (t->plan_valid) {
        dpi_desync_plan_free(&t->plan);
        t->plan_valid = 0;
    }
    dpi_buf_free(&t->c2s);
    dpi_buf_free(&t->s2c);

    if (t->active) {
        DPI_STAT_ADD(t->core, connections_active, (uint64_t)-1);
        DPI_STAT_ADD(t->core, bytes_up, t->bytes_up);
        DPI_STAT_ADD(t->core, bytes_down, t->bytes_down);
        t->active = 0;
    }
    free(t);
}

static void tunnel_force_close(void *object) {
    tunnel_close((struct tunnel *)object);
}

static void tunnel_fail(struct tunnel *t, const char *why) {
    if (t->state == T_DONE) {
        return;
    }
    DPI_STAT_INC(t->core, connections_failed);
    DPI_LOG(t->core, DPI_LOG_WARN, "tunnel %s:%u failed: %s", t->host,
            (unsigned)t->port, why != NULL ? why : "error");
    tunnel_close(t);
}

static int tunnel_setup_fd(struct tunnel *t, int fd, int is_server) {
    if (dpi_set_nonblock(fd) != 0) {
        return -errno;
    }
    (void)dpi_set_cloexec(fd);
    (void)dpi_set_nosigpipe(fd);
    (void)dpi_set_nodelay(fd);
    if (is_server &&
        (t->core->cfg.flags & (DPI_STRAT_TCP_SPLIT |
                               DPI_STRAT_TLS_REC_SPLIT |
                               DPI_STRAT_TTL_DISORDER)) != 0) {
        (void)dpi_set_maxseg(fd, 1200);
    }
    return 0;
}

/* Connect racing return codes: the tunnel stays alive and pending (0),
 * won synchronously (1), or was failed and freed (-1; do not touch t). */
static int tunnel_connect_launch(struct tunnel *t);
static void tunnel_connect_won(struct tunnel *t, int fd);

static int tunnel_connect_maybe_advance(struct tunnel *t) {
    if (t->state != T_CONNECT || t->pending_attempts != 0) {
        return 0;
    }
    if (t->next_attempt < t->addrs.count) {
        return tunnel_connect_launch(t);
    }
    tunnel_fail(t, strerror(t->last_connect_err != 0
                                 ? t->last_connect_err
                                 : EIO));
    return -1;
}

static void tunnel_connect_timer_cb(void *user);

static int tunnel_connect_schedule(struct tunnel *t) {
    uint64_t now;
    uint64_t remaining;
    uint32_t delay;

    if (t->state != T_CONNECT || t->timer != NULL) {
        return 0;
    }
    now = dpi_now_ms();
    if (now >= t->connect_deadline_ms) {
        delay = 1;
    } else {
        remaining = t->connect_deadline_ms - now;
        delay = DPI_CONNECT_STAGGER_MS;
        if (t->next_attempt >= t->addrs.count || remaining < delay) {
            delay = (uint32_t)remaining;
        }
        if (delay == 0) {
            delay = 1;
        }
    }
    t->timer = dpi_timer_add(t->loop, delay, tunnel_connect_timer_cb, t);
    if (t->timer == NULL) {
        /* Without the timer a filtered candidate hangs on kernel SYN
         * retries with no code-level bound; fail instead. */
        tunnel_fail(t, "timer allocation failed");
        return -1;
    }
    return 0;
}

static void tunnel_connect_timer_cb(void *user) {
    struct tunnel *t = (struct tunnel *)user;
    size_t i;
    int rc;

    t->timer = NULL;
    if (t->state != T_CONNECT) {
        return;
    }
    if (dpi_now_ms() >= t->connect_deadline_ms) {
        for (i = 0; i < DPI_MAX_RESOLVED_ADDRS; i++) {
            if (t->attempts[i].pending && t->attempts[i].fd >= 0) {
                (void)dpi_loop_del(t->loop, t->attempts[i].fd);
                dpi_close(t->attempts[i].fd);
            }
            t->attempts[i].fd = -1;
            t->attempts[i].pending = 0;
        }
        t->pending_attempts = 0;
        DPI_STAT_INC(t->core, timeouts);
        tunnel_fail(t, "connect timeout");
        return;
    }
    if (t->next_attempt < t->addrs.count) {
        rc = tunnel_connect_launch(t);
        if (rc < 0) {
            return; /* tunnel freed */
        }
        if (rc == 0) {
            tunnel_connect_schedule(t);
        }
        return;
    }
    tunnel_connect_schedule(t);
}

static void tunnel_on_resolved(void *user, int err,
                               const dpi_addr_list_t *addrs) {
    struct tunnel *t = (struct tunnel *)user;
    int rc;

    if (t->state == T_DONE) {
        return;
    }
    if (err != 0 || addrs == NULL || addrs->count == 0) {
        DPI_STAT_INC(t->core, dns_failures);
        tunnel_fail(t, "resolve failed");
        return;
    }

    if (t->trace_start_ms) {
        t->trace_resolved_ms = dpi_now_ms();
    }
    t->addrs = *addrs;
    if (t->addrs.count > DPI_MAX_RESOLVED_ADDRS) {
        t->addrs.count = DPI_MAX_RESOLVED_ADDRS;
    }
    t->state = T_CONNECT;
    t->next_attempt = 0;
    t->pending_attempts = 0;
    t->last_connect_err = 0;
    t->connect_deadline_ms = dpi_now_ms() + DPI_CONNECT_TIMEOUT_MS;

    rc = tunnel_connect_launch(t);
    if (rc == 0) {
        tunnel_connect_schedule(t);
    }
}

static void tunnel_initial_timeout_cb(void *user) {
    struct tunnel *t = (struct tunnel *)user;

    t->timer = NULL;
    if (t->state == T_DONE) {
        return;
    }
    if (t->state == T_WAIT_INITIAL) {
        uint64_t now;
        size_t limit;
        int rc;

        /* Timers run before fd dispatch in the loop, and a pipelined first
         * flight may still sit in the kernel socket buffer. Drain first so
         * a complete record that arrived just before the deadline is never
         * force-decided from a stale buffer. */
        limit = t->core->cfg.initial_buf_max;
        if (limit == 0 || limit > DPI_MAX_INITIAL_BUF) {
            limit = DPI_MAX_INITIAL_BUF;
        }
        rc = tunnel_recv_client(t, limit);
        if (rc != 0) {
            tunnel_fail(t, strerror(-rc));
            return;
        }
        if (t->state != T_WAIT_INITIAL) {
            return;
        }
        now = dpi_now_ms();
        if (t->c2s.len > 0 && t->initial_first_ms == 0) {
            t->initial_first_ms = now;
        }

        if (now < t->initial_deadline_ms) {
            /* Fired early (timer granularity): re-arm for the remainder so
             * trickled bytes cannot extend the wait past the deadline. */
            t->timer = dpi_timer_add(t->loop,
                                     (uint32_t)(t->initial_deadline_ms - now),
                                     tunnel_initial_timeout_cb, t);
            return;
        }
        if (t->c2s.len == 0) {
            if (t->c_eof) {
                tunnel_try_decide(t, 1);
                return;
            }
            /* No client bytes yet: wait another window for the first
             * payload (still desync-staged when it arrives). The idle
             * timer bounds the total wait. */
            uint32_t ms = t->core->cfg.initial_wait_ms;
            if (ms == 0) {
                ms = 120;
            }
            t->initial_deadline_ms = now + ms;
            t->timer = dpi_timer_add(t->loop, ms, tunnel_initial_timeout_cb, t);
            return;
        }
        /* A complete record decides now. try_decide may free the tunnel
         * (staged-send failure); branch on its return, never t->state. */
        if (tunnel_try_decide(t, 0) != 0) {
            return;
        }
        /* Still incomplete (fragmented across reads/records, possibly
         * merely delayed by concurrent load on the single loop thread):
         * extend in initial_wait windows up to a bounded grace after the
         * first byte instead of force-deciding a partial flight opaque,
         * which would expose the SNI to the DPI. Slow-drip clients hit
         * the grace bound and are then forced. */
        if (!t->c_eof && t->initial_first_ms != 0 &&
            now < t->initial_first_ms + DPI_INITIAL_GRACE_MAX_MS) {
            uint32_t ms = t->core->cfg.initial_wait_ms;
            if (ms == 0) {
                ms = 120;
            }
            t->initial_deadline_ms = now + ms;
            t->timer = dpi_timer_add(t->loop, ms, tunnel_initial_timeout_cb, t);
            return;
        }
        tunnel_try_decide(t, 1);
    }
}

static int tunnel_enter_relay(struct tunnel *t) {
    if (t->timer != NULL) {
        dpi_timer_cancel(t->timer);
        t->timer = NULL;
    }
    t->state = T_RELAY;
    if (dpi_loop_add(t->loop, t->cfd, DPI_EV_READ, tunnel_on_client_io, t) != 0) {
        tunnel_fail(t, "loop add failed");
        return -1;
    }
    if (dpi_loop_add(t->loop, t->sfd, DPI_EV_READ, tunnel_on_server_io, t) != 0) {
        tunnel_fail(t, "loop add failed");
        return -1;
    }
    tunnel_touch(t);
    tunnel_update_interest(t);
    return 1;
}

static void tunnel_connect_won(struct tunnel *t, int fd) {
    size_t i;
    uint32_t initial_ms;
    size_t limit;
    int rc;

    if (t->timer != NULL) {
        dpi_timer_cancel(t->timer);
        t->timer = NULL;
    }
    for (i = 0; i < DPI_MAX_RESOLVED_ADDRS; i++) {
        if (t->attempts[i].pending && t->attempts[i].fd >= 0 &&
            t->attempts[i].fd != fd) {
            (void)dpi_loop_del(t->loop, t->attempts[i].fd);
            dpi_close(t->attempts[i].fd);
            t->attempts[i].fd = -1;
        } else if (t->attempts[i].fd == fd) {
            t->attempts[i].fd = -1;
        }
        t->attempts[i].pending = 0;
    }
    t->pending_attempts = 0;
    t->sfd = fd;
    if (t->trace_start_ms) {
        t->trace_connected_ms = dpi_now_ms();
    }

    t->state = T_WAIT_INITIAL;
    if (dpi_loop_add(t->loop, t->sfd, DPI_EV_READ, tunnel_on_server_io, t) != 0) {
        tunnel_fail(t, "loop add failed");
        return;
    }
    if (dpi_loop_add(t->loop, t->cfd, DPI_EV_READ, tunnel_on_client_io, t) != 0) {
        tunnel_fail(t, "loop add failed");
        return;
    }

    tunnel_touch(t);
    initial_ms = t->core->cfg.initial_wait_ms;
    t->initial_deadline_ms =
        dpi_now_ms() + (initial_ms > 0 ? initial_ms : 120u);
    t->initial_first_ms = 0;
    if (initial_ms > 0) {
        t->timer = dpi_timer_add(t->loop, initial_ms, tunnel_initial_timeout_cb, t);
    }
    /* Drain anything the client already sent (e.g. a ClientHello pipelined
     * behind CONNECT, left in the kernel by the listener header-stop)
     * before deciding, so the decision never depends on a later READ
     * dispatch racing the initial-wait timer. */
    limit = t->core->cfg.initial_buf_max;
    if (limit == 0 || limit > DPI_MAX_INITIAL_BUF) {
        limit = DPI_MAX_INITIAL_BUF;
    }
    rc = tunnel_recv_client(t, limit);
    if (rc != 0) {
        tunnel_fail(t, strerror(-rc));
        return;
    }
    if (t->state == T_WAIT_INITIAL) {
        tunnel_try_decide(t, t->c_eof);
    }
}

static int tunnel_connect_launch(struct tunnel *t) {
    size_t idx = t->next_attempt;
    struct sockaddr_storage addr;
    socklen_t addrlen;
    struct tunnel_attempt *att;
    int fd;
    int rc;
    char addr_str[96];

    if (idx >= t->addrs.count) {
        return tunnel_connect_maybe_advance(t);
    }
    t->next_attempt++;
    addr = t->addrs.addrs[idx];
    addrlen = t->addrs.lens[idx];
    att = &t->attempts[idx];

    fd = socket(addr.ss_family, SOCK_STREAM, 0);
    if (fd < 0) {
        t->last_connect_err = errno;
        return tunnel_connect_maybe_advance(t);
    }
    att->fd = fd;
    att->pending = 0;
    if (tunnel_setup_fd(t, fd, 1) != 0) {
        t->last_connect_err = errno != 0 ? errno : EIO;
        dpi_close(fd);
        att->fd = -1;
        return tunnel_connect_maybe_advance(t);
    }

    rc = connect(fd, (const struct sockaddr *)&addr, addrlen);
    if (rc == 0) {
        att->fd = -1;
        tunnel_connect_won(t, fd);
        return 1;
    }
    /* EINTR may leave the attempt in progress (a retry connect() would
     * spuriously fail EALREADY); treat EINTR/EALREADY like EINPROGRESS. */
    if (errno != EINPROGRESS && errno != EINTR && errno != EALREADY) {
        t->last_connect_err = errno;
        dpi_close(fd);
        att->fd = -1;
        DPI_LOG(t->core, DPI_LOG_DEBUG, "tunnel %s:%u connect %s failed: %s",
                t->host, (unsigned)t->port,
                dpi_addr_to_str((const struct sockaddr *)&addr, addr_str,
                                sizeof(addr_str), NULL) != NULL
                    ? addr_str
                    : "?",
                strerror(t->last_connect_err));
        return tunnel_connect_maybe_advance(t);
    }
    att->pending = 1;
    t->pending_attempts++;
    if (dpi_loop_add(t->loop, fd, DPI_EV_WRITE, tunnel_on_attempt_ready,
                     att) != 0) {
        att->pending = 0;
        t->pending_attempts--;
        t->last_connect_err = EIO;
        dpi_close(fd);
        att->fd = -1;
        return tunnel_connect_maybe_advance(t);
    }
    return 0;
}

static void tunnel_on_attempt_ready(dpi_loop_t *loop, int fd, uint32_t events,
                                    void *user) {
    struct tunnel_attempt *att = (struct tunnel_attempt *)user;
    struct tunnel *t = att->tunnel;
    int soerr = 0;
    socklen_t slen = sizeof(soerr);

    (void)loop;
    (void)events;

    if (t == NULL || t->state != T_CONNECT || !att->pending) {
        return;
    }
    if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &slen) != 0) {
        soerr = ENOTSOCK;
    }
    if (soerr != 0) {
        t->last_connect_err = soerr;
        (void)dpi_loop_del(t->loop, fd);
        dpi_close(fd);
        att->fd = -1;
        att->pending = 0;
        t->pending_attempts--;
        DPI_LOG(t->core, DPI_LOG_DEBUG, "tunnel %s:%u connect attempt failed: %s",
                t->host, (unsigned)t->port, strerror(soerr));
        /* May free the tunnel on total failure; do not touch t after. */
        (void)tunnel_connect_maybe_advance(t);
        return;
    }
    {
        /* Guard stale ready-batch items: dispatch revalidates by fd
         * number only, so an event snapshotted for a previous socket that
         * held this fd number must not declare a win. A still-connecting
         * socket has no peer yet. */
        struct sockaddr_storage peer;
        socklen_t plen = sizeof(peer);

        if (getpeername(fd, (struct sockaddr *)&peer, &plen) != 0) {
            return;
        }
    }
    att->pending = 0;
    t->pending_attempts--;
    tunnel_connect_won(t, fd);
}

static int tunnel_build_fallback_plan(struct tunnel *t, size_t source_len) {
    if (source_len > t->c2s.len) {
        return -EINVAL;
    }
    memset(&t->plan, 0, sizeof(t->plan));
    t->plan.app_buf = (uint8_t *)malloc(source_len != 0 ? source_len : 1);
    if (t->plan.app_buf == NULL) {
        return -ENOMEM;
    }
    if (source_len != 0) {
        memcpy(t->plan.app_buf, t->c2s.p, source_len);
    }
    t->plan.app_len = source_len;
    t->plan.kind = DPI_PAYLOAD_RAW;
    t->plan.nseg = 1;
    t->plan.seg_off[0] = 0;
    t->plan.seg_len[0] = source_len;
    t->plan.seg_delay_ms[0] = 0;
    t->plan.seg_low_ttl[0] = 0;
    t->plan_valid = 1;
    return 0;
}

static int tunnel_decide(struct tunnel *t, const dpi_tls_info_t *tls,
                         size_t source_len) {
    int rc;
    int interesting;

    if (t->state != T_WAIT_INITIAL) {
        return 0;
    }
    if (t->timer != NULL) {
        dpi_timer_cancel(t->timer);
        t->timer = NULL;
    }

    if (source_len > t->c2s.len) {
        source_len = t->c2s.len;
    }
    if (source_len == 0) {
        return tunnel_enter_relay(t);
    }

    memset(&t->plan, 0, sizeof(t->plan));
    t->plan_valid = 0;
    rc = dpi_desync_build_plan(&t->core->cfg, t->c2s.p, source_len, tls, &t->plan);
    if (rc != 0 || t->plan.nseg == 0 || t->plan.nseg > DPI_MAX_DESYNC_CHUNKS ||
        t->plan.app_buf == NULL) {
        if (rc == 0) {
            dpi_desync_plan_free(&t->plan);
        }
        if (tunnel_build_fallback_plan(t, source_len) != 0) {
            tunnel_fail(t, "out of memory");
            return -1;
        }
    } else {
        t->plan_valid = 1;
    }

    if (tls != NULL && tls->is_tls) {
        if (tls->sni_len != 0) {
            DPI_STAT_INC(t->core, tls_sni_parsed);
        }
        if ((t->core->cfg.flags & DPI_STRAT_TLS_REC_SPLIT) != 0 &&
            t->plan.kind == DPI_PAYLOAD_TLS) {
            size_t off = 0;
            unsigned records = 0;
            while (off + 5 <= t->plan.app_len &&
                   t->plan.app_buf[off] == 0x16 &&
                   t->plan.app_buf[off + 1] == 0x03) {
                size_t record_len = ((size_t)t->plan.app_buf[off + 3] << 8) |
                                    t->plan.app_buf[off + 4];
                if (record_len > t->plan.app_len - off - 5) {
                    break;
                }
                off += 5 + record_len;
                records++;
            }
            if (off == t->plan.app_len && records > 1) {
                DPI_STAT_INC(t->core, tls_rec_split_applied);
            }
        }
    }

    /* Honest accounting: kind is set by sniffing alone, so only count a
     * desync when a Stage A rewrite changed bytes or Stage B segmented. */
    interesting = t->plan.nseg > 1 || t->plan.transformed;
    if (interesting) {
        DPI_STAT_INC(t->core, desync_applied);
    }

    t->staged_source_len = source_len;
    t->state = T_STAGED;
    t->seg = 0;
    t->seg_sent = 0;
    t->delay_satisfied = 0;
    (void)dpi_loop_mod(t->loop, t->cfd, 0);
    (void)dpi_loop_mod(t->loop, t->sfd, 0);
    return tunnel_staged_next(t);
}

static int tunnel_try_decide(struct tunnel *t, int force) {
    dpi_tls_info_t tls;
    int have_tls = 0;
    int ready = 0;
    size_t cap;
    size_t source_len = 0;

    if (t->state != T_WAIT_INITIAL) {
        return 1;
    }
    if (t->c2s.len == 0) {
        if (t->c_eof) {
            tunnel_close(t);
            return -1; /* freed */
        }
        return 0;
    }
    if (t->initial_first_ms == 0) {
        t->initial_first_ms = dpi_now_ms();
    }

    if (t->c2s.p[0] != 0x16) {
        ready = 1;
    } else {
        size_t total = dpi_tls_record_total_len(t->c2s.p, t->c2s.len);

        if (total > 0 && t->c2s.len >= total) {
            int prc;

            memset(&tls, 0, sizeof(tls));
            prc = dpi_tls_parse_client_hello(t->c2s.p, total, &tls);
            if (prc == 0) {
                ready = 1;
                have_tls = 1;
                source_len = tls.record_len != 0 ? tls.record_len : total;
            } else if (prc == -EAGAIN && total >= 9 && t->c2s.p[5] == 1) {
                /* Handshake spans multiple TLS records (some stacks
                 * fragment large ClientHellos). The single-record parser
                 * cannot see the SNI, and deciding opaque here would send
                 * the SNI to the DPI intact. Wait for the remaining
                 * records, then defragment in place to one record so the
                 * normal parse + record-split path applies. */
                size_t hs_msg = 4u + (((size_t)t->c2s.p[6] << 16) |
                                      ((size_t)t->c2s.p[7] << 8) |
                                      (size_t)t->c2s.p[8]);
                size_t off = 0;
                size_t hs_got = 0;
                size_t end_off = 0;
                unsigned recs = 0;
                int invalid = 0;
                int clamp_extra = 0;

                while (hs_got < hs_msg) {
                    size_t rt;
                    size_t body;

                    if (off >= t->c2s.len) {
                        break;
                    }
                    rt = dpi_tls_record_total_len(t->c2s.p + off,
                                                  t->c2s.len - off);
                    if (rt == 0) {
                        if (t->c2s.len - off >= 5) {
                            invalid = 1;
                        }
                        break;
                    }
                    if (rt > t->c2s.len - off) {
                        break;
                    }
                    body = rt - 5;
                    if (body > hs_msg - hs_got) {
                        /* Bytes co-recorded after this handshake message:
                         * defrag would drop them, so refuse it below. */
                        clamp_extra = 1;
                        body = hs_msg - hs_got;
                    }
                    hs_got += body;
                    off += rt;
                    end_off = off;
                    recs++;
                }
                if (invalid || clamp_extra) {
                    ready = 1; /* forward untouched, opaquely */
                } else if (hs_got >= hs_msg && recs > 1 &&
                           hs_msg <= 0xffffu) {
                    /* Defragment: dst offset never passes src offset. */
                    size_t dst = 5;
                    size_t copied = 0;
                    size_t roff = 0;
                    size_t rebuilt = 5 + hs_msg;
                    size_t trailing = t->c2s.len - end_off;

                    while (copied < hs_msg && roff < end_off) {
                        size_t rt = dpi_tls_record_total_len(
                            t->c2s.p + roff, t->c2s.len - roff);
                        size_t body = rt - 5;
                        if (body > hs_msg - copied) {
                            body = hs_msg - copied;
                        }
                        memmove(t->c2s.p + dst, t->c2s.p + roff + 5, body);
                        dst += body;
                        copied += body;
                        roff += rt;
                    }
                    if (trailing > 0) {
                        memmove(t->c2s.p + rebuilt, t->c2s.p + end_off,
                                trailing);
                    }
                    t->c2s.p[3] = (uint8_t)(hs_msg >> 8);
                    t->c2s.p[4] = (uint8_t)(hs_msg & 0xffu);
                    t->c2s.len = rebuilt + trailing;
                    memset(&tls, 0, sizeof(tls));
                    if (dpi_tls_parse_client_hello(t->c2s.p, rebuilt,
                                                   &tls) == 0) {
                        ready = 1;
                        have_tls = 1;
                        source_len = rebuilt;
                    } else {
                        ready = 1; /* defragmented stream is still valid */
                    }
                }
                /* else: incomplete fragmented handshake; not ready yet */
            } else if (prc == -EAGAIN && total < 9) {
                /* First fragment smaller than the handshake header: wait
                 * for following records (cap/grace/EOF gates below). */
            } else {
                /* A complete but unsupported record is forwarded opaquely. */
                ready = 1;
            }
        } else if (total == 0 && t->c2s.len >= 5) {
            /* Header fully present but invalid (bad version/length): no
             * amount of waiting fixes it; decide opaquely now. */
            ready = 1;
        }
    }

    if (!ready) {
        cap = t->core->cfg.initial_buf_max;
        if (cap == 0 || cap > DPI_MAX_INITIAL_BUF) {
            cap = DPI_MAX_INITIAL_BUF;
        }
        if (t->c2s.len >= cap) {
            ready = 1;
        }
    }
    if (!ready && (force || t->c_eof)) {
        ready = 1;
    }
    if (!ready) {
        return 0;
    }

    if (source_len == 0) {
        source_len = t->c2s.len;
    }
    if (!have_tls && (t->flags & DPI_TUNNEL_PLAIN_HTTP) != 0) {
        /* Apply the same authority/body gates to pipelined requests that
         * arrived in the initial flight (listener prebuf) as relay applies
         * to later flights, before anything is staged. Shrinkage is
         * reflected in c2s.len; tunnel_decide clamps source_len. */
        tunnel_http_rewrite_pending(t);
    }
    {
        int drc = tunnel_decide(t, have_tls ? &tls : NULL, source_len);
        return drc == 0 ? 1 : drc;
    }
}

static void tunnel_staged_timer_cb(void *user) {
    struct tunnel *t = (struct tunnel *)user;

    t->timer = NULL;
    if (t->state != T_STAGED) {
        return;
    }
    t->delay_satisfied = 1;
    tunnel_staged_next(t);
}

static void tunnel_restore_ttl(struct tunnel *t) {
    if (t->ttl_low_active) {
        if (t->ttl_saved) {
            int rc = dpi_sock_restore_ttl(t->sfd, t->ttl_orig, t->ttl_level,
                                          t->ttl_opt);
            if (rc != 0) {
                /* Keep the low TTL marked active so a later segment (or
                 * staged finish) retries the restore instead of silently
                 * relaying the rest of the connection at TTL 1-6. */
                DPI_LOG(t->core, DPI_LOG_WARN,
                        "tunnel %s:%u TTL restore failed: %s", t->host,
                        (unsigned)t->port, strerror(-rc));
                return;
            }
        }
        t->ttl_low_active = 0;
        t->ttl_saved = 0;
    }
}

static int tunnel_finish_staged(struct tunnel *t) {
    tunnel_restore_ttl(t);
    if (t->plan_valid) {
        if ((t->core->cfg.flags & DPI_STRAT_TCP_SPLIT) != 0 &&
            t->plan.nseg > 1) {
            DPI_STAT_INC(t->core, tcp_split_applied);
        }
        dpi_desync_plan_free(&t->plan);
        t->plan_valid = 0;
    }

    /* Consume only the source bytes represented by the staged plan. */
    if (t->staged_source_len > t->c2s.len) {
        tunnel_fail(t, "staged source length exceeded buffered data");
        return -1;
    }
    dpi_buf_consume(&t->c2s, t->staged_source_len);
    t->staged_source_len = 0;
    t->sent_c2s = 0;
    t->seg = 0;
    t->seg_sent = 0;

    t->state = T_RELAY;
    if (dpi_loop_add(t->loop, t->cfd, DPI_EV_READ, tunnel_on_client_io, t) != 0) {
        tunnel_fail(t, "loop add failed");
        return -1;
    }
    if (dpi_loop_add(t->loop, t->sfd, DPI_EV_READ, tunnel_on_server_io, t) != 0) {
        tunnel_fail(t, "loop add failed");
        return -1;
    }
    tunnel_touch(t);
    tunnel_update_interest(t);
    return 1;
}

static int tunnel_staged_next(struct tunnel *t) {
    for (;;) {
        size_t off;
        size_t remain;
        int sflags;

        if (t->state == T_DONE) {
            return -1;
        }
        if (!t->plan_valid || t->seg >= (int)t->plan.nseg) {
            return tunnel_finish_staged(t);
        }

        if (t->seg_sent == 0) {
            uint16_t delay = t->plan.seg_delay_ms[t->seg];

            if (delay > 0 && !t->delay_satisfied) {
                if (t->timer != NULL) {
                    return 1; /* delay timer already pending */
                }
                /* Drop WRITE interest while waiting so a writable event
                 * cannot re-enter here and overwrite t->timer (the old
                 * timer would leak and could fire on a freed tunnel). */
                (void)dpi_loop_mod(t->loop, t->sfd, 0);
                t->timer = dpi_timer_add(t->loop, delay, tunnel_staged_timer_cb, t);
                if (t->timer != NULL) {
                    return 1;
                }
            }
            t->delay_satisfied = 1;

            if (t->plan.seg_low_ttl[t->seg]) {
                if (!t->ttl_low_active) {
                    int orig = 0;
                    int level = 0;
                    int opt = 0;
                    int rc;
                    rc = dpi_sock_set_low_ttl(t->sfd, t->plan.low_ttl, &orig,
                                              &level, &opt);
                    if (rc == 0) {
                        t->ttl_saved = 1;
                        t->ttl_orig = orig;
                        t->ttl_level = level;
                        t->ttl_opt = opt;
                        t->ttl_low_active = 1;
                        DPI_STAT_INC(t->core, ttl_disorder_applied);
                    } else {
                        DPI_LOG(t->core, DPI_LOG_DEBUG,
                                "tunnel %s:%u low TTL set failed: %s", t->host,
                                (unsigned)t->port, strerror(-rc));
                    }
                }
            } else if (t->ttl_low_active) {
                tunnel_restore_ttl(t);
            }

            if (t->plan.use_oob && t->seg == 0) {
#ifdef MSG_OOB
                char b = 0;
                ssize_t n = send(t->sfd, &b, 1, MSG_OOB | tunnel_send_flags());

                if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                    DPI_LOG(t->core, DPI_LOG_DEBUG,
                            "tunnel %s:%u MSG_OOB inject failed: %s", t->host,
                            (unsigned)t->port, strerror(errno));
                }
#endif
            }
        }

        off = t->plan.seg_off[t->seg] + t->seg_sent;
        remain = t->plan.seg_len[t->seg] - t->seg_sent;
        sflags = tunnel_send_flags();

        while (remain > 0) {
            ssize_t n;

            n = send(t->sfd, t->plan.app_buf + off, remain, sflags);
            if (n > 0) {
                t->seg_sent += (size_t)n;
                off += (size_t)n;
                remain -= (size_t)n;
                tunnel_touch(t);
                continue;
            }
            if (n < 0 && errno == EINTR) {
                continue;
            }
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                if (dpi_loop_add(t->loop, t->sfd, DPI_EV_WRITE,
                                 tunnel_on_staged_writable, t) != 0) {
                    tunnel_fail(t, "loop add failed");
                    return -1;
                }
                return 1;
            }
            tunnel_fail(t, strerror(errno));
            return -1;
        }

        t->seg++;
        t->seg_sent = 0;
        t->delay_satisfied = 0;
    }
    return 1; /* unreachable: the loop above returns on every path */
}

static void tunnel_on_staged_writable(dpi_loop_t *loop, int fd, uint32_t events,
                                      void *user) {
    struct tunnel *t = (struct tunnel *)user;

    (void)loop;
    (void)fd;
    (void)events;
    if (t->state == T_DONE) {
        return;
    }
    tunnel_staged_next(t);
}

int dpi_tunnel_start(struct dpicore *core, int client_fd, const char *host,
                     uint16_t port, const uint8_t *prebuf, size_t prebuf_len,
                     uint32_t flags) {
    struct tunnel *t;
    int rc;

    if (core == NULL || core->loop == NULL || core->dns == NULL ||
        client_fd < 0 || host == NULL || host[0] == '\0' || port == 0) {
        return -EINVAL;
    }
    if (strlen(host) >= sizeof(((struct tunnel *)0)->host)) {
        return -EINVAL;
    }

    t = (struct tunnel *)calloc(1, sizeof(*t));
    if (t == NULL) {
        return -ENOMEM;
    }
    t->core = core;
    t->loop = core->loop;
    t->cfd = client_fd;
    t->sfd = -1;
    {
        size_t ai;

        for (ai = 0; ai < DPI_MAX_RESOLVED_ADDRS; ai++) {
            t->attempts[ai].fd = -1;
            t->attempts[ai].pending = 0;
            t->attempts[ai].tunnel = t;
        }
    }
    t->port = port;
    t->flags = flags;
    t->state = T_RESOLVE;
    snprintf(t->host, sizeof(t->host), "%s", host);
    dpi_buf_init(&t->c2s);
    dpi_buf_init(&t->s2c);

    if (tunnel_setup_fd(t, client_fd, 0) != 0) {
        dpi_buf_free(&t->c2s);
        dpi_buf_free(&t->s2c);
        free(t);
        return -EIO;
    }
    if (prebuf != NULL && prebuf_len != 0) {
        if (dpi_buf_append(&t->c2s, prebuf, prebuf_len) != 0) {
            dpi_buf_free(&t->c2s);
            dpi_buf_free(&t->s2c);
            free(t);
            return -ENOMEM;
        }
    }

    DPI_STAT_INC(core, connections_total);
    DPI_STAT_INC(core, connections_active);
    t->active = 1;
    dpi_core_track_active(core, &t->registry, t, tunnel_force_close);

    if (atomic_load(&core->verbose)) {
        t->trace_start_ms = dpi_now_ms();
    }
    rc = dpi_dns_resolve(core->dns, t->host, port, tunnel_on_resolved, t);
    if (rc != 0) {
        DPI_STAT_INC(core, connections_failed);
        DPI_STAT_ADD(core, connections_active, (uint64_t)-1);
        t->active = 0;
        dpi_core_untrack_active(core, &t->registry);
        dpi_buf_free(&t->c2s);
        dpi_buf_free(&t->s2c);
        free(t);
        return rc;
    }

    DPI_LOG(core, DPI_LOG_DEBUG, "tunnel start %s:%u (prebuf=%zu flags=0x%x)",
            t->host, (unsigned)port, prebuf_len, (unsigned)flags);
    return 0;
}

static int tunnel_recv_client(struct tunnel *t, size_t limit) {
    uint8_t tmp[16384];

    for (;;) {
        size_t want = sizeof(tmp);
        size_t pending;

        if (limit != 0 && t->c2s.len >= limit) {
            break;
        }
        if (limit != 0 && want > limit - t->c2s.len) {
            want = limit - t->c2s.len;
        }
        pending = t->c2s.len - t->sent_c2s;
        if (pending >= TUNNEL_HIGH_WATER) {
            t->c_read_paused = 1;
            break;
        }
        if (want == 0) {
            break;
        }

        {
            ssize_t n = recv(t->cfd, tmp, want, 0);

            if (n > 0) {
                if (dpi_buf_append(&t->c2s, tmp, (size_t)n) != 0) {
                    return -ENOMEM;
                }
                t->bytes_up += (uint64_t)n;
                tunnel_touch(t);
                continue;
            }
            if (n == 0) {
                t->c_eof = 1;
                break;
            }
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            if (errno == ECONNRESET) {
                /* Abrupt peer reset is EOF for relay purposes: buffered
                 * bytes in the other direction still flush. */
                t->c_eof = 1;
                break;
            }
            return -errno;
        }
    }
    return 0;
}

static int tunnel_recv_server(struct tunnel *t) {
    uint8_t tmp[16384];

    for (;;) {
        size_t pending = t->s2c.len - t->sent_s2c;
        ssize_t n;

        if (pending >= TUNNEL_HIGH_WATER) {
            t->s_read_paused = 1;
            break;
        }
        n = recv(t->sfd, tmp, sizeof(tmp), 0);
        if (n > 0) {
            if (dpi_buf_append(&t->s2c, tmp, (size_t)n) != 0) {
                return -ENOMEM;
            }
            if (t->bytes_down == 0) {
                tunnel_trace_opening(t, "first_reply");
            }
            t->bytes_down += (uint64_t)n;
            tunnel_touch(t);
            continue;
        }
        if (n == 0) {
            t->s_eof = 1;
            break;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            break;
        }
        if (errno == ECONNRESET) {
            /* See tunnel_recv_client: reset is EOF, keep buffered bytes. */
            t->s_eof = 1;
            break;
        }
        return -errno;
    }
    return 0;
}

static int tunnel_flush_c2s(struct tunnel *t) {
    int sflags = tunnel_send_flags();

    while (t->sent_c2s < t->c2s.len) {
        size_t remain = t->c2s.len - t->sent_c2s;
        ssize_t n = send(t->sfd, t->c2s.p + t->sent_c2s, remain, sflags);

        if (n > 0) {
            t->sent_c2s += (size_t)n;
            tunnel_touch(t);
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            break;
        }
        return n == 0 ? -EIO : -errno;
    }

    if (t->sent_c2s == t->c2s.len) {
        dpi_buf_consume(&t->c2s, t->c2s.len);
        t->sent_c2s = 0;
    }
    if (t->c2s.len - t->sent_c2s < TUNNEL_LOW_WATER) {
        t->c_read_paused = 0;
    }
    return 0;
}

static int tunnel_flush_s2c(struct tunnel *t) {
    int sflags = tunnel_send_flags();

    while (t->sent_s2c < t->s2c.len) {
        size_t remain = t->s2c.len - t->sent_s2c;
        ssize_t n = send(t->cfd, t->s2c.p + t->sent_s2c, remain, sflags);

        if (n > 0) {
            t->sent_s2c += (size_t)n;
            tunnel_touch(t);
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            break;
        }
        return n == 0 ? -EIO : -errno;
    }

    if (t->sent_s2c == t->s2c.len) {
        dpi_buf_consume(&t->s2c, t->s2c.len);
        t->sent_s2c = 0;
    }
    if (t->s2c.len - t->sent_s2c < TUNNEL_LOW_WATER) {
        t->s_read_paused = 0;
    }
    return 0;
}

static void tunnel_update_interest(struct tunnel *t) {
    uint32_t cev = 0;
    uint32_t sev = 0;
    size_t cpend;
    size_t spend;

    if (t->state != T_RELAY && t->state != T_DRAIN) {
        return;
    }
    cpend = t->c2s.len - t->sent_c2s;
    spend = t->s2c.len - t->sent_s2c;

    if (!t->c_eof && !t->c_read_paused && cpend < TUNNEL_HIGH_WATER) {
        cev |= DPI_EV_READ;
    }
    if (spend > 0) {
        cev |= DPI_EV_WRITE;
    }
    if (!t->s_eof && !t->s_read_paused && spend < TUNNEL_HIGH_WATER) {
        sev |= DPI_EV_READ;
    }
    if (cpend > 0) {
        sev |= DPI_EV_WRITE;
    }

    if (t->c_eof && cpend == 0 && !t->c_shutdown_done) {
        (void)shutdown(t->sfd, SHUT_WR);
        t->c_shutdown_done = 1;
    }
    if (t->s_eof && spend == 0 && !t->s_shutdown_done) {
        (void)shutdown(t->cfd, SHUT_WR);
        t->s_shutdown_done = 1;
    }

    if (t->c_shutdown_done && t->s_shutdown_done) {
        tunnel_close(t);
        return;
    }

    if (t->state == T_DONE) {
        return;
    }
    (void)dpi_loop_mod(t->loop, t->cfd, cev);
    (void)dpi_loop_mod(t->loop, t->sfd, sev);
}

static size_t tunnel_find_crlf(const uint8_t *p, size_t len, size_t from) {
    size_t i;

    for (i = from; i + 1 < len; i++) {
        if (p[i] == '\r' && p[i + 1] == '\n') {
            return i;
        }
    }
    return SIZE_MAX;
}

static size_t tunnel_find_crlfcrlf(const uint8_t *p, size_t len, size_t from) {
    size_t i;

    for (i = from; i + 3 < len; i++) {
        if (p[i] == '\r' && p[i + 1] == '\n' && p[i + 2] == '\r' &&
            p[i + 3] == '\n') {
            return i;
        }
    }
    return SIZE_MAX;
}

static int ascii_lower(int c) {
    return (c >= 'A' && c <= 'Z') ? c + 32 : c;
}

static int tunnel_case_eq(const uint8_t *p, const char *lit, size_t n) {
    size_t i;

    for (i = 0; i < n; i++) {
        if (ascii_lower(p[i]) != ascii_lower((unsigned char)lit[i])) {
            return 0;
        }
    }
    return 1;
}

/*
 * Rewrite one absolute-URI request line to origin-form, in place.
 * Returns 0 on rewrite, -1 when the line is not an absolute-URI request.
 */
static int tunnel_rewrite_line(uint8_t *p, size_t len, size_t start,
                               size_t line_end, const char *expect_host,
                               uint16_t expect_port, size_t *new_line_len,
                               size_t *new_total) {
    char tmp[DPI_MAX_PATH_LEN + 64];
    size_t mlen;
    size_t ustart;
    size_t uend;
    size_t vstart;
    size_t vlen;
    size_t astart;
    size_t aend;
    size_t pos;
    size_t old_len;
    size_t delta;
    size_t i;

    mlen = 0;
    while (start + mlen < line_end && p[start + mlen] != ' ') {
        unsigned char c = p[start + mlen];
        if (c < 0x21 || c > 0x7e) {
            return -1;
        }
        mlen++;
    }
    if (mlen == 0 || mlen >= 16 || start + mlen >= line_end) {
        return -1;
    }

    ustart = start + mlen + 1;
    uend = ustart;
    while (uend < line_end && p[uend] != ' ') {
        uend++;
    }
    if (uend == ustart || uend >= line_end) {
        return -1;
    }

    vstart = uend + 1;
    vlen = line_end - vstart;
    if (vlen != 8 || memcmp(p + vstart, "HTTP/1.", 7) != 0 ||
        p[vstart + 7] < '0' || p[vstart + 7] > '9') {
        return -1;
    }

    if (uend - ustart <= 7 || !tunnel_case_eq(p + ustart, "http://", 7)) {
        return -1;
    }
    astart = ustart + 7;
    aend = astart;
    while (aend < uend && p[aend] != '/' && p[aend] != '?') {
        aend++;
    }
    if (aend == astart) {
        return -1;
    }
    for (i = astart; i < aend; i++) {
        if (p[i] == '@') {
            return -1;
        }
    }
    if (expect_host != NULL) {
        /* Only rewrite requests addressed to this tunnel's own origin;
         * anything else must not be silently served by the first origin. */
        const uint8_t *hstart = p + astart;
        size_t hlen = aend - astart;
        size_t after = aend;
        uint32_t aport = 80;

        if (hlen > 0 && hstart[0] == '[') {
            size_t j = 1;

            while (j < hlen && hstart[j] != ']') {
                j++;
            }
            if (j >= hlen) {
                return -1;
            }
            hstart += 1;
            hlen = j - 1;
            after = astart + j + 1;
            if (after < aend && p[after] != ':') {
                return -1;
            }
        } else {
            size_t j = 0;

            while (j < hlen && hstart[j] != ':') {
                j++;
            }
            hlen = j;
            after = astart + j;
        }
        if (after < aend) {
            size_t j = after + 1;
            uint32_t v = 0;

            if (j >= aend) {
                return -1;
            }
            for (; j < aend; j++) {
                if (p[j] < '0' || p[j] > '9') {
                    return -1;
                }
                v = v * 10u + (uint32_t)(p[j] - '0');
                if (v > 65535u) {
                    return -1;
                }
            }
            aport = v;
        }
        if (aport != (uint32_t)expect_port ||
            hlen != strlen(expect_host) ||
            !tunnel_case_eq(hstart, expect_host, hlen)) {
            return -1;
        }
    }

    pos = 0;
    memcpy(tmp + pos, p + start, mlen);
    pos += mlen;
    tmp[pos++] = ' ';

    if (aend < uend && p[aend] == '/') {
        size_t n = uend - aend;
        if (n > DPI_MAX_PATH_LEN || pos + n + 1 + vlen > sizeof(tmp)) {
            return -1;
        }
        memcpy(tmp + pos, p + aend, n);
        pos += n;
    } else if (aend < uend && p[aend] == '?') {
        size_t n = uend - aend;
        if (n + 1 > DPI_MAX_PATH_LEN || pos + n + 1 + 1 + vlen > sizeof(tmp)) {
            return -1;
        }
        tmp[pos++] = '/';
        memcpy(tmp + pos, p + aend, n);
        pos += n;
    } else {
        tmp[pos++] = '/';
    }

    tmp[pos++] = ' ';
    memcpy(tmp + pos, p + vstart, vlen);
    pos += vlen;

    old_len = line_end - start;
    if (pos > old_len) {
        return -1;
    }
    delta = old_len - pos;
    if (line_end + 2 > len) {
        return -1;
    }
    memmove(p + start + pos + 2, p + line_end + 2, len - line_end - 2);
    memcpy(p + start, tmp, pos);
    p[start + pos] = '\r';
    p[start + pos + 1] = '\n';

    *new_line_len = pos;
    *new_total = len - delta;
    return 0;
}

/* True when the header block in [from, to) advertises a body
 * (Content-Length > 0 or Transfer-Encoding). The pending rewriter has no
 * body-framing state, so it must never scan past a body-bearing request:
 * what follows its headers is body bytes, not a request line. */
static int tunnel_header_has_body(const uint8_t *p, size_t from, size_t to) {
    size_t pos = from;

    while (pos < to) {
        size_t le = tunnel_find_crlf(p, to, pos);
        size_t colon;
        size_t nlen;

        if (le == SIZE_MAX || le == pos) {
            break;
        }
        if (p[pos] == ' ' || p[pos] == '\t') {
            pos = le + 2;
            continue;
        }
        colon = pos;
        while (colon < le && p[colon] != ':') {
            colon++;
        }
        if (colon < le) {
            size_t name_end = colon;

            while (name_end > pos &&
                   (p[name_end - 1] == ' ' || p[name_end - 1] == '\t')) {
                name_end--;
            }
            nlen = name_end - pos;
            if (nlen == 17 && tunnel_case_eq(p + pos, "transfer-encoding", 17)) {
                return 1;
            }
            if (nlen == 14 && tunnel_case_eq(p + pos, "content-length", 14)) {
                size_t v = colon + 1;
                long val = 0;
                int any = 0;

                while (v < le && (p[v] == ' ' || p[v] == '\t')) {
                    v++;
                }
                while (v < le && p[v] >= '0' && p[v] <= '9') {
                    /* Saturate far above any real length; only the
                     * zero/non-zero distinction matters here. */
                    if (val <= 100000000L) {
                        val = val * 10 + (p[v] - '0');
                    }
                    any = 1;
                    v++;
                }
                if (any && val > 0) {
                    return 1;
                }
            }
        }
        pos = le + 2;
    }
    return 0;
}

static void tunnel_http_rewrite_pending(struct tunnel *t) {
    size_t pos = 0;

    while (pos < t->c2s.len) {
        size_t le = tunnel_find_crlf(t->c2s.p, t->c2s.len, pos);
        size_t line_len;
        size_t hdr;

        if (le == SIZE_MAX) {
            break;
        }
        line_len = le - pos;
        {
            size_t nl = 0;
            size_t total = 0;
            if (tunnel_rewrite_line(t->c2s.p, t->c2s.len, pos, le, t->host,
                                    t->port, &nl, &total) == 0) {
                t->c2s.len = total;
                line_len = nl;
            }
        }
        hdr = tunnel_find_crlfcrlf(t->c2s.p, t->c2s.len, pos + line_len + 2);
        if (hdr == SIZE_MAX) {
            break;
        }
        if (tunnel_header_has_body(t->c2s.p, pos + line_len + 2, hdr)) {
            break;
        }
        pos = hdr + 4;
    }
}

static void tunnel_on_client_io(dpi_loop_t *loop, int fd, uint32_t events,
                                void *user) {
    struct tunnel *t = (struct tunnel *)user;

    (void)loop;
    (void)fd;

    if (t->state == T_DONE) {
        return;
    }

    if (t->state == T_WAIT_INITIAL) {
        if (events & DPI_EV_READ) {
            size_t limit = t->core->cfg.initial_buf_max;
            int rc;

            if (limit == 0 || limit > DPI_MAX_INITIAL_BUF) {
                limit = DPI_MAX_INITIAL_BUF;
            }
            rc = tunnel_recv_client(t, limit);
            if (rc != 0) {
                tunnel_fail(t, strerror(-rc));
                return;
            }
            if (t->c_eof && t->c2s.len == 0) {
                tunnel_close(t);
                return;
            }
            tunnel_try_decide(t, t->c_eof);
        }
        return;
    }

    if (t->state == T_RELAY || t->state == T_DRAIN) {
        if (events & DPI_EV_READ) {
            int rc = tunnel_recv_client(t, 0);

            if (rc != 0) {
                tunnel_fail(t, strerror(-rc));
                return;
            }
            if ((t->flags & DPI_TUNNEL_PLAIN_HTTP) != 0 && t->sent_c2s == 0 &&
                t->c2s.len != 0) {
                tunnel_http_rewrite_pending(t);
            }
            if (tunnel_flush_c2s(t) != 0) {
                tunnel_close(t);
                return;
            }
        }
        if (events & DPI_EV_WRITE) {
            if (tunnel_flush_s2c(t) != 0) {
                tunnel_close(t);
                return;
            }
        }
        tunnel_update_interest(t);
    }
}

static void tunnel_on_server_io(dpi_loop_t *loop, int fd, uint32_t events,
                                void *user) {
    struct tunnel *t = (struct tunnel *)user;

    (void)loop;
    (void)fd;

    if (t->state == T_DONE) {
        return;
    }

    if (t->state == T_WAIT_INITIAL) {
        if (events & DPI_EV_READ) {
            int rc = tunnel_recv_server(t);

            if (rc != 0) {
                tunnel_fail(t, strerror(-rc));
                return;
            }
            if (t->s_eof) {
                /* Server-first protocols (banner/greeting then FIN) must
                 * not lose buffered response bytes. Enter relay directly
                 * (no staged send to a peer that has already gone away):
                 * relay flushes s2c, sends any buffered c2s raw, then
                 * half-closes the client once drained. */
                if (t->c2s.len > 0 || t->s2c.len > 0) {
                    tunnel_decide(t, NULL, 0);
                } else {
                    tunnel_close(t);
                }
            }
        }
        return;
    }

    if (t->state == T_RELAY || t->state == T_DRAIN) {
        if (events & DPI_EV_READ) {
            int rc = tunnel_recv_server(t);

            if (rc != 0) {
                tunnel_fail(t, strerror(-rc));
                return;
            }
            if (tunnel_flush_s2c(t) != 0) {
                tunnel_close(t);
                return;
            }
        }
        if (events & DPI_EV_WRITE) {
            if (tunnel_flush_c2s(t) != 0) {
                tunnel_close(t);
                return;
            }
        }
        tunnel_update_interest(t);
    }
}

void dpi_tunnel_http_error(struct dpicore *core, int fd, int status,
                           const char *reason) {
    char buf[256];
    int n;

    (void)core;
    n = snprintf(buf, sizeof(buf),
                 "HTTP/1.1 %d %s\r\nContent-Length: 0\r\n"
                 "Connection: close\r\n\r\n",
                 status, reason != NULL ? reason : "Error");
    if (n > 0) {
        size_t off = 0;
        size_t len = (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1;
        int sflags = tunnel_send_flags();

        while (off < len) {
            ssize_t w = send(fd, buf + off, len - off, sflags);
            if (w > 0) {
                off += (size_t)w;
                continue;
            }
            if (w < 0 && errno == EINTR) {
                continue;
            }
            break;
        }
    }
    dpi_close(fd);
}

