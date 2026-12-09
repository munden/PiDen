/* PiDen UI: starting a game and always getting back (see "The UI and a running game" in docs/ARCHITECTURE.md). */
#include "app.h"
#include "evwatch.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

int gamepage_is_top(const char *id);

static void nop(int s) { (void)s; }

static void read_tail(const char *path, int lines, char *out, size_t outsz) {
    out[0] = 0;
    FILE *f = fopen(path, "r");
    if (!f) return;
    char buf[8192];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    /* only the tail of a big file matters: restart at a line boundary */
    str_tail_lines(buf, lines, out, outsz);
}

void launch_start(const char *id) {
    int gi = -1;
    for (int i = 0; i < g_ngames; i++) if (!strcmp(g_games[i].id, id)) gi = i;
    if (gi < 0) { toast("Unknown game: %s", id); return; }
    if (g_games[gi].status != ST_READY) { toast("%s is not ready to play", g_games[gi].name); return; }
    char name[96];
    SCPY(name, g_games[gi].name);

    if (!gamepage_is_top(id)) { goto_home(); gamepage_open(gi); }
    dlg_close_all();

    /* leave rules from the config, read before the screen is given up */
    int hold_ms = 1500;
    unsigned combos = EVC_GUIDE | EVC_STARTBACK;
    char v[160], err[200];
    if (ctl_text(v, sizeof v, err, sizeof err, "config", "get", "home_hold_ms", NULL) == 0) {
        int h = atoi(v);
        if (h >= 300 && h <= 10000) hold_ms = h;
    }
    if (ctl_text(v, sizeof v, err, sizeof err, "config", "get", "home_combo", NULL) == 0) combos = evcombo_parse(v);

    remote_stop();
    g_sig_usr1 = 0;
    app_sdl_down();

    sigset_t block, orig;
    sigemptyset(&block);
    sigaddset(&block, SIGCHLD);
    sigaddset(&block, SIGUSR1);
    sigaddset(&block, SIGTERM);
    sigaddset(&block, SIGINT);
    sigaddset(&block, SIGHUP);
    sigprocmask(SIG_BLOCK, &block, &orig);
    struct sigaction sa, old_chld;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = nop;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGCHLD, &sa, &old_chld);

    int64_t t0 = now_ms();
    fflush(NULL);
    pid_t pid = fork();
    int status = 0, leave = 0, quit_after = 0, spawned = pid > 0;
    if (pid == 0) {
        setsid();
        sigprocmask(SIG_SETMASK, &orig, NULL);
        signal(SIGCHLD, SIG_DFL);
        signal(SIGUSR1, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGHUP, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);
        int dn = open("/dev/null", O_RDONLY);
        if (dn >= 0) { dup2(dn, 0); if (dn > 2) close(dn); }
        execl(g_ctl, g_ctl, "run", id, (char *)NULL);
        dprintf(2, "cannot run %s: %s\n", g_ctl, strerror(errno));
        _exit(127);
    }
    if (pid > 0) {
        setpgid(pid, pid); /* also done by setsid in the child; whichever wins */
        write_state("game %s %d\n", id, (int)pid);
        Evw *w = evw_new(hold_ms, combos);
        int termed = 0, killed = 0;
        int64_t t_term = 0;
        for (;;) {
            pid_t r = waitpid(pid, &status, WNOHANG);
            if (r == pid) break;
            if (r < 0 && errno != EINTR) { status = 0; break; }
            if (g_sig_usr1) { g_sig_usr1 = 0; leave = 1; }
            if (g_sig_term) { leave = 1; quit_after = 1; }
            int64_t now = now_ms();
            if (leave && !termed) { kill(-pid, SIGTERM); kill(pid, SIGTERM); termed = 1; t_term = now; }
            if (termed && !killed && now - t_term >= 1500) { kill(-pid, SIGKILL); kill(pid, SIGKILL); killed = 1; }
            int hit;
            int to = termed && !killed ? 100 : 250;
            if (w) hit = evw_wait(w, to, &orig);
            else {
                struct timespec ts = {0, (long)to * 1000000L};
                pselect(0, NULL, NULL, NULL, &ts, &orig);
                hit = 0;
            }
            if (hit) leave = 1;
        }
        kill(-pid, SIGKILL); /* stragglers of the game's group */
        evw_free(w);
    }
    sigaction(SIGCHLD, &old_chld, NULL);
    sigprocmask(SIG_SETMASK, &orig, NULL);
    int dur = (int)(now_ms() - t0);
    int code = !spawned ? -1 : WIFEXITED(status) ? WEXITSTATUS(status) : WIFSIGNALED(status) ? 128 + WTERMSIG(status) : 0;

    if (app_sdl_up() != 0) {
        fprintf(stderr, "piden-ui: cannot re-initialise the display after the game\n");
        app_set_exit_code(1);
        app_request_quit();
        return;
    }
    remote_start();
    write_state("menu\n");
    combo_reload();
    status_poll_now();
    ui_dirty();
    if (quit_after) { app_request_quit(); return; }
    if (!leave && dur < 3000 && code != 0) {
        char path[700], tail[1500], msg[1700];
        snprintf(path, sizeof path, "%s/games/%.60s/run.log", g_data, id);
        read_tail(path, 10, tail, sizeof tail);
        if (tail[0]) snprintf(msg, sizeof msg, "%s", tail);
        else snprintf(msg, sizeof msg, "It exited with code %d and left no log (%s).", code, path);
        char title[160];
        snprintf(title, sizeof title, "%.60s stopped right away", name);
        dlg_message(title, msg);
    }
}
