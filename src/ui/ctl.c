/* PiDen UI: environment, small string helpers, TSV parsing and pidenctl subprocesses. */
#include "app.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

char g_home[512], g_data[512], g_config[512], g_run[512], g_ctl[512];
int g_fake;

int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void scpy(char *d, size_t n, const char *s) {
    if (!n) return;
    if (!s) s = "";
    size_t l = strlen(s);
    if (l >= n) l = n - 1;
    memcpy(d, s, l);
    d[l] = 0;
}

void scat(char *d, size_t n, const char *s) {
    size_t l = strlen(d);
    if (l < n) scpy(d + l, n - l, s);
}

int path_join(char *d, size_t n, const char *a, const char *b) {
    int r = snprintf(d, n, "%s/%s", a, b);
    return (r < 0 || (size_t)r >= n) ? -1 : 0;
}

char *str_trim(char *s) {
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n') s++;
    size_t l = strlen(s);
    while (l && (s[l - 1] == ' ' || s[l - 1] == '\t' || s[l - 1] == '\r' || s[l - 1] == '\n')) s[--l] = 0;
    return s;
}

/* last n non-empty lines of text, joined with \n */
void str_tail_lines(const char *text, int n, char *out, size_t outsz) {
    out[0] = 0;
    if (!text) return;
    size_t len = strlen(text);
    while (len && (text[len - 1] == '\n' || text[len - 1] == '\r')) len--;
    size_t start = len;
    int lines = 0;
    while (start > 0) {
        if (text[start - 1] == '\n') { if (++lines >= n) break; }
        start--;
    }
    size_t l = len - start;
    if (l >= outsz) { start += l - (outsz - 1); l = outsz - 1; }
    memcpy(out, text + start, l);
    out[l] = 0;
}

void last_line(const char *text, char *out, size_t n) {
    char tmp[512];
    str_tail_lines(text, 1, tmp, sizeof tmp);
    scpy(out, n, str_trim(tmp));
}

void env_init(void) {
    const char *e;
    g_fake = (e = getenv("PIDEN_FAKE")) && *e && strcmp(e, "0") != 0;
    uid_t uid = getuid();
    const char *home = getenv("HOME");
    if (!home || !*home) { struct passwd *pw = getpwuid(uid); home = pw ? pw->pw_dir : "/tmp"; }

    if ((e = getenv("PIDEN_HOME")) && *e) scpy(g_home, sizeof g_home, e);
    else {
        char exe[512];
        ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
        g_home[0] = 0;
        if (n > 0) {
            exe[n] = 0;
            char *s = strrchr(exe, '/');
            if (s) { *s = 0; s = strrchr(exe, '/'); if (s) { *s = 0; scpy(g_home, sizeof g_home, exe); } }
        }
        if (!g_home[0]) scpy(g_home, sizeof g_home, ".");
    }
    if ((e = getenv("PIDEN_CONFIG")) && *e) scpy(g_config, sizeof g_config, e);
    else {
        const char *x = getenv("XDG_CONFIG_HOME");
        if (x && *x) snprintf(g_config, sizeof g_config, "%s/piden", x);
        else snprintf(g_config, sizeof g_config, "%s/.config/piden", home);
    }
    if ((e = getenv("PIDEN_DATA")) && *e) scpy(g_data, sizeof g_data, e);
    else {
        const char *x = getenv("XDG_DATA_HOME");
        if (x && *x) snprintf(g_data, sizeof g_data, "%s/piden", x);
        else snprintf(g_data, sizeof g_data, "%s/.local/share/piden", home);
    }
    if ((e = getenv("PIDEN_RUN")) && *e) scpy(g_run, sizeof g_run, e);
    else snprintf(g_run, sizeof g_run, "/dev/shm/piden-%u", (unsigned)uid);
    if ((e = getenv("PIDENCTL")) && *e) scpy(g_ctl, sizeof g_ctl, e);
    else { scpy(g_ctl, sizeof g_ctl, g_home); scat(g_ctl, sizeof g_ctl, "/bin/pidenctl"); }
    setenv("PIDEN_HOME", g_home, 1);
    setenv("PIDEN_CONFIG", g_config, 1);
    setenv("PIDEN_DATA", g_data, 1);
    setenv("PIDEN_RUN", g_run, 1);
}

int ctl_available(void) { return access(g_ctl, X_OK) == 0; }

/* ------------------------------------------------------------------ TSV */
void tsv_parse(Tsv *t, const char *text) {
    memset(t, 0, sizeof *t);
    t->buf = strdup(text ? text : "");
    if (!t->buf) return;
    int cap = 0;
    char *p = t->buf;
    while (*p) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = 0;
        size_t l = strlen(p);
        if (l && p[l - 1] == '\r') p[l - 1] = 0;
        if (*p) {
            if (t->n == cap) {
                int nc = cap ? cap * 2 : 16;
                Row *nr = realloc(t->r, (size_t)nc * sizeof *nr);
                if (!nr) break;
                t->r = nr; cap = nc;
            }
            Row *r = &t->r[t->n++];
            memset(r, 0, sizeof *r);
            char *q = p;
            for (;;) {
                if (r->n < 10) r->f[r->n++] = q;
                char *tab = (r->n < 10) ? strchr(q, '\t') : NULL;
                if (!tab) break;
                *tab = 0;
                q = tab + 1;
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
}

void tsv_free(Tsv *t) {
    free(t->buf);
    free(t->r);
    memset(t, 0, sizeof *t);
}

const char *rf(const Row *r, int i) { return (i >= 0 && i < r->n) ? r->f[i] : ""; }

/* ----------------------------------------------------------------- jobs */
struct Job {
    pid_t pid;
    int fout, ferr;
    char *out, *err;
    size_t olen, ocap, elen, ecap;
    int done, status;
};

#define JOB_CAP (256 * 1024)

static void job_append(char **buf, size_t *len, size_t *cap, const char *data, size_t n) {
    if (*len + n + 1 > *cap) {
        size_t nc = *cap ? *cap : 1024;
        while (nc < *len + n + 1) nc *= 2;
        char *nb = realloc(*buf, nc);
        if (!nb) return;
        *buf = nb; *cap = nc;
    }
    memcpy(*buf + *len, data, n);
    *len += n;
    (*buf)[*len] = 0;
    if (*len > JOB_CAP) { /* keep the tail */
        size_t drop = *len - JOB_CAP / 2;
        memmove(*buf, *buf + drop, *len - drop + 1);
        *len -= drop;
    }
}

Job *job_start(const char *stdin_data, const char *const *args) {
    Job *j = calloc(1, sizeof *j);
    if (!j) return NULL;
    int po[2], pe[2], pi[2] = {-1, -1};
    if (pipe(po) != 0) { free(j); return NULL; }
    if (pipe(pe) != 0) { close(po[0]); close(po[1]); free(j); return NULL; }
    if (stdin_data && pipe(pi) != 0) { pi[0] = pi[1] = -1; stdin_data = NULL; }
    int na = 0;
    while (args && args[na]) na++;
    const char **argv = calloc((size_t)na + 2, sizeof *argv);
    if (!argv) { close(po[0]); close(po[1]); close(pe[0]); close(pe[1]); free(j); return NULL; }
    argv[0] = g_ctl;
    for (int i = 0; i < na; i++) argv[i + 1] = args[i];
    fflush(NULL);
    pid_t pid = fork();
    if (pid < 0) {
        close(po[0]); close(po[1]); close(pe[0]); close(pe[1]);
        if (pi[0] >= 0) { close(pi[0]); close(pi[1]); }
        free(argv); free(j);
        return NULL;
    }
    if (pid == 0) {
        setpgid(0, 0);
        sigset_t all;
        sigemptyset(&all);
        sigprocmask(SIG_SETMASK, &all, NULL);
        signal(SIGPIPE, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        signal(SIGUSR1, SIG_DFL);
        dup2(po[1], 1);
        dup2(pe[1], 2);
        if (pi[0] >= 0) dup2(pi[0], 0);
        else { int dn = open("/dev/null", O_RDONLY); if (dn >= 0) { dup2(dn, 0); close(dn); } }
        for (int fd = 3; fd < 256; fd++) close(fd);
        execv(g_ctl, (char *const *)argv);
        dprintf(2, "cannot run %s: %s\n", g_ctl, strerror(errno));
        _exit(127);
    }
    free(argv);
    close(po[1]); close(pe[1]);
    if (pi[0] >= 0) {
        close(pi[0]);
        size_t l = strlen(stdin_data);
        if (write(pi[1], stdin_data, l) < 0) { /* child gone: ignore */ }
        if (write(pi[1], "\n", 1) < 0) { }
        close(pi[1]);
    }
    setpgid(pid, pid);
    fcntl(po[0], F_SETFL, O_NONBLOCK);
    fcntl(pe[0], F_SETFL, O_NONBLOCK);
    fcntl(po[0], F_SETFD, FD_CLOEXEC);
    fcntl(pe[0], F_SETFD, FD_CLOEXEC);
    j->pid = pid; j->fout = po[0]; j->ferr = pe[0]; j->status = -1;
    job_append(&j->out, &j->olen, &j->ocap, "", 0);
    job_append(&j->err, &j->elen, &j->ecap, "", 0);
    return j;
}

Job *job_startl(const char *stdin_data, ...) {
    const char *args[32];
    int n = 0;
    va_list ap;
    va_start(ap, stdin_data);
    const char *a;
    while (n < 31 && (a = va_arg(ap, const char *)) != NULL) args[n++] = a;
    va_end(ap);
    args[n] = NULL;
    return job_start(stdin_data, args);
}

static void drain(int *fd, char **buf, size_t *len, size_t *cap) {
    char tmp[4096];
    while (*fd >= 0) {
        ssize_t n = read(*fd, tmp, sizeof tmp);
        if (n > 0) { job_append(buf, len, cap, tmp, (size_t)n); continue; }
        if (n < 0 && (errno == EAGAIN || errno == EINTR)) break;
        close(*fd);
        *fd = -1;
    }
}

void job_pump(Job *j) {
    if (!j || j->done) return;
    drain(&j->fout, &j->out, &j->olen, &j->ocap);
    drain(&j->ferr, &j->err, &j->elen, &j->ecap);
    if (j->fout < 0 && j->ferr < 0) {
        int st = 0;
        pid_t r = waitpid(j->pid, &st, WNOHANG);
        if (r == j->pid) {
            j->done = 1;
            j->status = WIFEXITED(st) ? WEXITSTATUS(st) : WIFSIGNALED(st) ? 128 + WTERMSIG(st) : -1;
        } else if (r < 0 && errno != EINTR) {
            j->done = 1;
        }
    }
}

int job_done(const Job *j) { return !j || j->done; }
int job_status(const Job *j) { return j ? j->status : -1; }
const char *job_out(const Job *j) { return (j && j->out) ? j->out : ""; }
const char *job_err(const Job *j) { return (j && j->err) ? j->err : ""; }

void job_free(Job *j) {
    if (!j) return;
    if (!j->done) {
        kill(-j->pid, SIGTERM);
        kill(j->pid, SIGTERM);
        usleep(20000);
        kill(-j->pid, SIGKILL);
        kill(j->pid, SIGKILL);
        waitpid(j->pid, NULL, 0);
    }
    if (j->fout >= 0) close(j->fout);
    if (j->ferr >= 0) close(j->ferr);
    free(j->out);
    free(j->err);
    free(j);
}

static int ctl_wait(Job *j, int timeout_ms) {
    int64_t end = now_ms() + timeout_ms;
    while (!job_done(j)) {
        struct pollfd p[2];
        int n = 0;
        if (j->fout >= 0) { p[n].fd = j->fout; p[n].events = POLLIN; n++; }
        if (j->ferr >= 0) { p[n].fd = j->ferr; p[n].events = POLLIN; n++; }
        if (n) poll(p, (nfds_t)n, 100); else usleep(5000);
        job_pump(j);
        if (now_ms() > end) return -1;
    }
    return 0;
}

static int ctl_v(const char *stdin_data, Tsv *out, char *first, size_t fsz, char *err, size_t errsz, va_list ap) {
    const char *args[32];
    int n = 0;
    const char *a;
    while (n < 31 && (a = va_arg(ap, const char *)) != NULL) args[n++] = a;
    args[n] = NULL;
    if (out) memset(out, 0, sizeof *out);
    if (first && fsz) first[0] = 0;
    if (err && errsz) err[0] = 0;
    Job *j = job_start(stdin_data, args);
    if (!j) { if (err) scpy(err, errsz, "cannot start pidenctl"); return -1; }
    if (ctl_wait(j, 60000) != 0) {
        job_free(j);
        if (err) scpy(err, errsz, "pidenctl timed out");
        return -1;
    }
    int st = job_status(j);
    if (err && errsz) { char t[512]; last_line(job_err(j), t, sizeof t); scpy(err, errsz, t); }
    if (out) tsv_parse(out, job_out(j));
    if (first && fsz) {
        const char *o = job_out(j);
        size_t l = strcspn(o, "\r\n");
        if (l >= fsz) l = fsz - 1;
        memcpy(first, o, l);
        first[l] = 0;
    }
    job_free(j);
    return st;
}

int ctl(Tsv *out, char *err, size_t errsz, ...) {
    va_list ap;
    va_start(ap, errsz);
    int r = ctl_v(NULL, out, NULL, 0, err, errsz, ap);
    va_end(ap);
    return r;
}

int ctl_text(char *out, size_t outsz, char *err, size_t errsz, ...) {
    va_list ap;
    va_start(ap, errsz);
    int r = ctl_v(NULL, NULL, out, outsz, err, errsz, ap);
    va_end(ap);
    return r;
}
