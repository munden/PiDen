/* PiDen UI: PIDEN_RUN directory, state files, signals and the remote fifo reader (a thread that wakes the SDL loop). */
#include "app.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

volatile sig_atomic_t g_sig_usr1, g_sig_term;
static int sigpipe[2] = {-1, -1};
static int fifo_fd = -1, stop_pipe[2] = {-1, -1};
static SDL_Thread *thr;

static void on_sig(int s) {
    int e = errno;
    if (s == SIGUSR1) g_sig_usr1 = 1; else g_sig_term = 1;
    char c = 1;
    if (sigpipe[1] >= 0) { ssize_t r = write(sigpipe[1], &c, 1); (void)r; }
    errno = e;
}

int signal_pipe_fd(void) { return sigpipe[0]; }

void signals_install(void) {
    if (pipe(sigpipe) == 0) {
        for (int i = 0; i < 2; i++) {
            fcntl(sigpipe[i], F_SETFL, O_NONBLOCK);
            fcntl(sigpipe[i], F_SETFD, FD_CLOEXEC);
        }
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_sig;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGUSR1, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
}

static int mkdir_p(const char *path, mode_t mode) {
    char tmp[600];
    scpy(tmp, sizeof tmp, path);
    for (char *p = tmp + 1; *p; p++)
        if (*p == '/') { *p = 0; mkdir(tmp, 0755); *p = '/'; }
    if (mkdir(tmp, mode) != 0 && errno != EEXIST) return -1;
    return 0;
}

static int run_file(char *d, size_t n, const char *name) { return path_join(d, n, g_run, name); }

static void atomic_write(const char *name, const char *data) {
    char p[640], t[660];
    if (run_file(p, sizeof p, name) != 0) return;
    snprintf(t, sizeof t, "%s.tmp%d", p, (int)getpid());
    FILE *f = fopen(t, "w");
    if (!f) return;
    fputs(data, f);
    if (fclose(f) != 0 || rename(t, p) != 0) remove(t);
}

void write_state(const char *fmt, ...) {
    char b[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    atomic_write("state", b);
}

void write_ui_pid(void) {
    char b[32];
    snprintf(b, sizeof b, "%d\n", (int)getpid());
    atomic_write("ui.pid", b);
}

int remote_prepare(void) {
    if (mkdir_p(g_run, 0700) != 0) return -1;
    chmod(g_run, 0700);
    char p[640];
    run_file(p, sizeof p, "in");
    struct stat st;
    if (stat(p, &st) != 0 || !S_ISFIFO(st.st_mode)) {
        unlink(p);
        if (mkfifo(p, 0600) != 0) return -1;
    }
    if (!g_fake) {
        char link[96];
        snprintf(link, sizeof link, "/dev/shm/pg-remote-%u", (unsigned)getuid());
        if (lstat(link, &st) != 0) { if (symlink(g_run, link) != 0) { /* not fatal */ } }
    }
    return 0;
}

void remote_info(const char *s) {
    char p[640];
    if (run_file(p, sizeof p, "info") != 0) return;
    if (!s) { unlink(p); return; }
    char b[96];
    snprintf(b, sizeof b, "%s\n", s);
    atomic_write("info", b);
}

static void push_line(const char *line) {
    SDL_Event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = g_ev_remote;
    ev.user.code = 1;
    ev.user.data1 = strdup(line);
    if (!ev.user.data1) return;
    if (SDL_PushEvent(&ev) <= 0) free(ev.user.data1);
}

static int reader(void *arg) {
    (void)arg;
    char buf[512];
    size_t len = 0;
    for (;;) {
        struct pollfd p[3];
        int n = 0;
        p[n].fd = stop_pipe[0]; p[n].events = POLLIN; n++;
        p[n].fd = sigpipe[0]; p[n].events = POLLIN; n++;
        p[n].fd = fifo_fd; p[n].events = POLLIN; n++;
        if (poll(p, (nfds_t)n, -1) < 0) { if (errno == EINTR) continue; break; }
        if (p[0].revents) break;
        if (p[1].revents & POLLIN) {
            char tmp[64];
            while (read(sigpipe[0], tmp, sizeof tmp) > 0) { }
            SDL_Event ev;
            memset(&ev, 0, sizeof ev);
            ev.type = g_ev_signal;
            SDL_PushEvent(&ev);
        }
        if (p[2].revents & POLLIN) {
            char tmp[1024];
            ssize_t r = read(fifo_fd, tmp, sizeof tmp);
            for (ssize_t i = 0; i < r; i++) {
                if (tmp[i] == '\n') { buf[len] = 0; if (len) push_line(buf); len = 0; }
                else if (len < sizeof buf - 1) buf[len++] = tmp[i];
                else len = 0; /* overlong line: drop */
            }
        }
    }
    return 0;
}

int remote_start(void) {
    if (thr) return 0;
    char p[640];
    run_file(p, sizeof p, "in");
    fifo_fd = open(p, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fifo_fd < 0) return -1;
    if (pipe(stop_pipe) != 0) { close(fifo_fd); fifo_fd = -1; return -1; }
    fcntl(stop_pipe[0], F_SETFD, FD_CLOEXEC);
    fcntl(stop_pipe[1], F_SETFD, FD_CLOEXEC);
    thr = SDL_CreateThread(reader, "piden-remote", NULL);
    if (!thr) { close(fifo_fd); close(stop_pipe[0]); close(stop_pipe[1]); fifo_fd = -1; return -1; }
    remote_info("menu");
    return 0;
}

void remote_stop(void) {
    if (!thr) return;
    char c = 1;
    if (write(stop_pipe[1], &c, 1) < 0) { }
    SDL_WaitThread(thr, NULL);
    thr = NULL;
    close(stop_pipe[0]); close(stop_pipe[1]);
    stop_pipe[0] = stop_pipe[1] = -1;
    close(fifo_fd);
    fifo_fd = -1;
    remote_info(NULL);
}

void remote_cleanup(void) {
    char p[640];
    if (run_file(p, sizeof p, "ui.pid") == 0) unlink(p);
    if (run_file(p, sizeof p, "state") == 0) unlink(p);
    remote_info(NULL);
}

void remote_handle_line(const char *line) {
    if (line[0] == 'p' && line[1] == ' ') {
        int n, held;
        float a[6];
        if (sscanf(line + 2, "%d %f %f %f %f %f %f %d", &n, &a[0], &a[1], &a[2], &a[3], &a[4], &a[5], &held) == 8) vpad_update(n, a, held);
    } else if (line[0] == 'P' && line[1] == ' ') {
        vpad_gone(atoi(line + 2));
    } else if (!strcmp(line, "q")) {
        goto_home();
    } else if (line[0] == 's' && line[1] == ' ') {
        int w = atoi(line + 2);
        if (w < 160 || w > 1920) w = 640;
        char p[640];
        run_file(p, sizeof p, "frame.bmp");
        take_shot_request(p, w);
    } else if (!strncmp(line, "launch ", 7)) {
        const char *id = line + 7;
        for (int i = 0; i < g_ngames; i++)
            if (!strcmp(g_games[i].id, id)) {
                if (g_games[i].status == ST_READY) launch_request(id);
                else toast("%s is not ready to play", g_games[i].name);
                return;
            }
        toast("Unknown game: %s", id);
    } else if (!strncmp(line, "goto ", 5)) {
        if (!strcmp(line + 5, "home")) goto_home();
        else if (!strcmp(line + 5, "settings")) goto_settings();
    } else if (!strcmp(line, "reload")) {
        reload_all();
    }
}
