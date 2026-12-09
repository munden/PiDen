/* test_bridge.c - tests for piden_bridge.c. Runs headless: SDL_VIDEODRIVER=dummy, SDL virtual joysticks for
 * pads, synthesised key events for the keyboard, a temporary directory as $PIDEN_RUN. `make -C bridge test`. */
#define _DEFAULT_SOURCE 1
#define _POSIX_C_SOURCE 200809L
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "piden_bridge.h"

static int g_fail, g_checks;
#define CHECK(c) do { g_checks++; if (!(c)) { g_fail++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECK_EQ(a, b) do { long _a = (long)(a), _b = (long)(b); g_checks++; \
    if (_a != _b) { g_fail++; printf("FAIL %s:%d: %s == %s  (%ld vs %ld)\n", __FILE__, __LINE__, #a, #b, _a, _b); } } while (0)

static char g_tmp[128], g_bind[160], g_run[160];

static void write_file(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    if (!f) { perror(path); exit(2); }
    fputs(text, f);
    fclose(f);
}

static void key(SDL_Scancode sc, bool down) {
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = down ? SDL_KEYDOWN : SDL_KEYUP;
    e.key.keysym.scancode = sc;
    e.key.state = down ? SDL_PRESSED : SDL_RELEASED;
    pdb_handle_event(&e);
}

static pdb_pad rd(int p) { pdb_pad o; pdb_read(p, &o); return o; }

static void begin(const char *name) { printf("-- %s\n", name); }

/* ---------------------------------------------------------------------------------------- pure functions */
static void test_render_size(void) {
    int w = 0, h = 0;
    bool nearest = true;
    begin("render size");
    unsetenv("PIDEN_RES"); unsetenv("PG_RENDER_RES"); unsetenv("PIDEN_FILTER"); unsetenv("PG_RENDER_FILTER");
    CHECK(!pdb_render_size(1280, 720, &w, &h, &nearest));
    CHECK(!nearest);
    setenv("PIDEN_RES", "240", 1);
    CHECK(pdb_render_size(1280, 720, &w, &h, &nearest));
    CHECK_EQ(w, 426); CHECK_EQ(h, 240);
    setenv("PIDEN_RES", "320x240", 1);
    CHECK(pdb_render_size(1280, 720, &w, &h, &nearest));
    CHECK_EQ(w, 320); CHECK_EQ(h, 240);
    setenv("PIDEN_RES", "480", 1);
    CHECK(pdb_render_size(1920, 1080, &w, &h, &nearest));
    CHECK_EQ(w, 854); CHECK_EQ(h, 480);                           /* 853.3 -> next even */
    CHECK(pdb_render_size(1024, 768, &w, &h, &nearest));
    CHECK_EQ(w, 640); CHECK_EQ(h, 480);
    setenv("PIDEN_RES", "720", 1);
    CHECK(!pdb_render_size(1280, 720, &w, &h, &nearest));         /* not smaller: native */
    setenv("PIDEN_RES", "0", 1);
    CHECK(!pdb_render_size(1280, 720, &w, &h, &nearest));
    setenv("PIDEN_RES", "1280x720", 1);
    CHECK(!pdb_render_size(1280, 720, &w, &h, &nearest));
    setenv("PIDEN_RES", "banana", 1);
    CHECK(!pdb_render_size(1280, 720, &w, &h, &nearest));
    setenv("PIDEN_RES", "10", 1);
    CHECK(!pdb_render_size(1280, 720, &w, &h, &nearest));         /* silly sizes are refused */
    setenv("PIDEN_RES", "960x540x3", 1);
    CHECK(!pdb_render_size(1280, 720, &w, &h, &nearest));
    unsetenv("PIDEN_RES");
    setenv("PG_RENDER_RES", "360", 1);                            /* older names */
    setenv("PG_RENDER_FILTER", "nearest", 1);
    CHECK(pdb_render_size(1280, 720, &w, &h, &nearest));
    CHECK_EQ(w, 640); CHECK_EQ(h, 360); CHECK(nearest);
    setenv("PIDEN_RES", "240", 1);                                /* the new name wins */
    setenv("PIDEN_FILTER", "smooth", 1);
    CHECK(pdb_render_size(1280, 720, &w, &h, &nearest));
    CHECK_EQ(h, 240); CHECK(!nearest);
    unsetenv("PIDEN_RES"); unsetenv("PG_RENDER_RES"); unsetenv("PIDEN_FILTER"); unsetenv("PG_RENDER_FILTER");
}

static void test_fit(void) {
    int x, y, fw, fh;
    begin("fit rect");
    pdb_fit_rect(320, 240, 1280, 720, &x, &y, &fw, &fh);
    CHECK_EQ(x, 160); CHECK_EQ(y, 0); CHECK_EQ(fw, 960); CHECK_EQ(fh, 720);
    pdb_fit_rect(426, 240, 1280, 720, &x, &y, &fw, &fh);          /* 16:9 within 1%: fills */
    CHECK_EQ(x, 0); CHECK_EQ(y, 0); CHECK_EQ(fw, 1280); CHECK_EQ(fh, 720);
    pdb_fit_rect(640, 480, 1920, 1080, &x, &y, &fw, &fh);
    CHECK_EQ(x, 240); CHECK_EQ(fw, 1440); CHECK_EQ(fh, 1080);
    pdb_fit_rect(640, 360, 1024, 768, &x, &y, &fw, &fh);          /* wide picture on a 4:3 screen */
    CHECK_EQ(x, 0); CHECK_EQ(fw, 1024); CHECK_EQ(fh, 576); CHECK_EQ(y, 96);
    pdb_fit_rect(100, 100, 100, 100, &x, &y, &fw, &fh);
    CHECK_EQ(fw, 100); CHECK_EQ(fh, 100);
}

static void test_stick(void) {
    int8_t x, y;
    begin("stick shape");
    pdb_stick_shape(0, 0, 0.12f, &x, &y);                         CHECK_EQ(x, 0); CHECK_EQ(y, 0);
    pdb_stick_shape(0.08f, -0.08f, 0.12f, &x, &y);                CHECK_EQ(x, 0); CHECK_EQ(y, 0);   /* inside the dead zone */
    pdb_stick_shape(1, 0, 0.12f, &x, &y);                         CHECK_EQ(x, 80); CHECK_EQ(y, 0);
    pdb_stick_shape(0, -1, 0.12f, &x, &y);                        CHECK_EQ(x, 0); CHECK_EQ(y, -80);
    pdb_stick_shape(1, 1, 0.12f, &x, &y);                         CHECK_EQ(x, 70); CHECK_EQ(y, 70); /* a square-gated pad's corner */
    pdb_stick_shape(-0.7071f, 0.7071f, 0.12f, &x, &y);            CHECK_EQ(x, -70); CHECK_EQ(y, 70);/* a round gate on the diagonal */
    pdb_stick_shape(5, 5, 0.12f, &x, &y);                         CHECK_EQ(x, 70); CHECK_EQ(y, 70); /* over-range is clamped */
    pdb_stick_shape(0.56f, 0, 0.12f, &x, &y);                     CHECK_EQ(x, 40);                  /* (0.56-0.12)/0.88 = 0.5 of 80 */
    pdb_stick_shape(0.9239f, 0.3827f, 0.0f, &x, &y);              CHECK(x >= 79 && x <= 80); CHECK(y >= 32 && y <= 34);
    for (int i = 0; i < 360; i++) {                               /* never outside the octagon */
        float a = (float)i * 3.14159265f / 180.0f;
        pdb_stick_shape(cosf(a), sinf(a), 0.1f, &x, &y);
        CHECK(x >= -80 && x <= 80 && y >= -80 && y <= 80 && abs(x) + abs(y) <= 140);
    }
}

/* ---------------------------------------------------------------------------------------- defaults vs pidenctl */
/* "a = pad:x, pad:b" -> "a=pad:x,pad:b": compare text without spacing */
static void squash(const char *in, char *out, size_t n) {
    size_t k = 0;
    for (; *in && k + 1 < n; in++) if (*in != ' ' && *in != '\t' && *in != '\r' && *in != '\n') out[k++] = *in;
    out[k] = 0;
}

/* path: a file made from DEFAULTS in piden/bindings.py (the Makefile writes it); NULL = skip */
static void test_defaults_match_pidenctl(const char *path) {
    begin("built-in defaults match piden/bindings.py DEFAULTS");
    if (!path) { printf("skipped: no defaults file given (python3 not available)\n"); return; }
    FILE *f = fopen(path, "r");
    CHECK(f != NULL);
    if (!f) return;
    const char *mine = pdb_default_bindings();
    char line[256], a[256], b[256];
    int n = 0;
    while (fgets(line, sizeof line, f)) {
        squash(line, a, sizeof a);
        if (!a[0]) continue;
        while (*mine == '\n') mine++;
        const char *e = strchr(mine, '\n');
        if (*mine == '[') { mine = e ? e + 1 : mine + strlen(mine); while (*mine == '\n') mine++; e = strchr(mine, '\n'); }
        size_t len = e ? (size_t)(e - mine) : strlen(mine);
        char tmp[256];
        snprintf(tmp, sizeof tmp, "%.*s", (int)(len < 255 ? len : 255), mine);
        squash(tmp, b, sizeof b);
        if (strcmp(a, b)) { g_fail++; printf("FAIL defaults differ: pidenctl '%s' vs bridge '%s'\n", a, b); }
        g_checks++;
        mine += len;
        n++;
    }
    fclose(f);
    while (*mine == '\n') mine++;
    CHECK(*mine == 0);                         /* the bridge has no extra lines */
    CHECK(n >= 30);
    /* and the file is something the bridge parses completely */
    char dir[200];
    snprintf(dir, sizeof dir, "%s/defaults-as-file.ini", g_tmp);
    FILE *o = fopen(dir, "w");
    fputs("[default]\n", o);
    f = fopen(path, "r");
    while (f && fgets(line, sizeof line, f)) fputs(line, o);
    if (f) fclose(f);
    fclose(o);
    setenv("PIDEN_BINDINGS", dir, 1);
    unsetenv("PIDEN_RUN"); unsetenv("PG_REMOTE");
    CHECK_EQ(pdb_init("test"), 0);
    CHECK_EQ(pdb_reload_bindings(), 0);
    key(SDL_SCANCODE_X, true);
    CHECK_EQ(rd(0).buttons, PDB_A);
    key(SDL_SCANCODE_X, false); rd(0);
    pdb_shutdown();
    setenv("PIDEN_BINDINGS", "/nonexistent/bindings.ini", 1);
}

/* ---------------------------------------------------------------------------------------- keyboard + bindings */
static void test_keyboard_defaults(void) {
    pdb_pad p;
    begin("keyboard, default bindings, latching");
    unsetenv("PIDEN_RUN"); unsetenv("PG_REMOTE");
    setenv("PIDEN_BINDINGS", "/nonexistent/bindings.ini", 1);
    CHECK_EQ(pdb_init("test"), 0);
    CHECK(!pdb_remote_active());
    CHECK_EQ(pdb_frame_wanted(), 0);
    p = rd(0);
    CHECK(p.connected); CHECK_EQ(p.buttons, 0); CHECK_EQ(p.stick_x, 0);
    CHECK(!rd(1).connected);
    key(SDL_SCANCODE_X, true);
    CHECK_EQ(rd(0).buttons, PDB_A);
    CHECK_EQ(rd(0).buttons, PDB_A);                               /* still held */
    key(SDL_SCANCODE_X, false);
    CHECK_EQ(rd(0).buttons, 0);
    /* a press that starts and ends between two reads is not lost */
    key(SDL_SCANCODE_C, true); key(SDL_SCANCODE_C, false);
    CHECK_EQ(rd(0).buttons, PDB_B);
    CHECK_EQ(rd(0).buttons, 0);
    /* held, then released and pressed again between reads: a release for one read, then the press */
    key(SDL_SCANCODE_Z, true);
    CHECK_EQ(rd(0).buttons, PDB_Z);
    key(SDL_SCANCODE_Z, false); key(SDL_SCANCODE_Z, true);
    CHECK_EQ(rd(0).buttons, 0);
    CHECK_EQ(rd(0).buttons, PDB_Z);
    CHECK_EQ(rd(0).buttons, PDB_Z);
    key(SDL_SCANCODE_Z, false);
    CHECK_EQ(rd(0).buttons, 0);
    /* several keys, the whole layout */
    key(SDL_SCANCODE_RETURN, true); key(SDL_SCANCODE_I, true); key(SDL_SCANCODE_A, true); key(SDL_SCANCODE_T, true);
    CHECK_EQ(rd(0).buttons, PDB_START | PDB_CUP | PDB_L | PDB_DUP);
    key(SDL_SCANCODE_RETURN, false); key(SDL_SCANCODE_I, false); key(SDL_SCANCODE_A, false); key(SDL_SCANCODE_T, false);
    CHECK_EQ(rd(0).buttons, 0);
    /* stick from arrow keys */
    key(SDL_SCANCODE_UP, true);
    p = rd(0); CHECK_EQ(p.stick_x, 0); CHECK_EQ(p.stick_y, 80);
    key(SDL_SCANCODE_RIGHT, true);
    p = rd(0); CHECK_EQ(p.stick_x, 70); CHECK_EQ(p.stick_y, 70);
    key(SDL_SCANCODE_UP, false); key(SDL_SCANCODE_LEFT, true);   /* left and right cancel */
    p = rd(0); CHECK_EQ(p.stick_x, 0);
    key(SDL_SCANCODE_RIGHT, false);
    p = rd(0); CHECK_EQ(p.stick_x, -80);
    key(SDL_SCANCODE_LEFT, false);
    p = rd(0); CHECK_EQ(p.stick_x, 0); CHECK_EQ(p.stick_y, 0);
    CHECK_EQ(pdb_num_players(), 1);
    pdb_shutdown();
}

static void test_bindings_file(void) {
    int ignored;
    pdb_pad p;
    begin("bindings file: overrides, several sources, bad lines");
    snprintf(g_bind, sizeof g_bind, "%s/bindings.ini", g_tmp);
    write_file(g_bind,
        "# comment\n"
        "[default]\n"
        "key.a = key:Q, key:W      # two keys\n"
        "key.b = key:Bogus\n"                  /* bad: unknown key, line ignored, default C stays */
        "key.zzz = key:X\n"                    /* bad: unknown action */
        "this is not a binding\n"              /* bad: no = */
        "deadzone = banana\n"                  /* bad: not a number */
        "key.start = key:Return, key:Nope\n"   /* partly bad: Return stays */
        "key.z = key:Left Shift\n"             /* a key name with a space */
        "key.cup = key:#\n"                    /* '#' as a key is not a comment */
        "[othergame]\n"
        "key.a = key:E\n"
        "[test]\n"
        "key.a = key:R\n"                      /* the game's section replaces the default's list */
        "key.dup = key:1, key:2\n"
        "key.l =\n");                          /* empty: unbound */
    setenv("PIDEN_BINDINGS", g_bind, 1);
    CHECK_EQ(pdb_init("test"), 0);
    ignored = pdb_reload_bindings();
    CHECK_EQ(ignored, 4);
    key(SDL_SCANCODE_Q, true);   CHECK_EQ(rd(0).buttons, 0);       /* replaced by [test] */
    key(SDL_SCANCODE_Q, false);  rd(0);
    key(SDL_SCANCODE_E, true);   CHECK_EQ(rd(0).buttons, 0);       /* other game's section: never */
    key(SDL_SCANCODE_E, false);  rd(0);
    key(SDL_SCANCODE_R, true);   CHECK_EQ(rd(0).buttons, PDB_A);
    key(SDL_SCANCODE_R, false);  rd(0);
    key(SDL_SCANCODE_1, true);   CHECK_EQ(rd(0).buttons, PDB_DUP);
    key(SDL_SCANCODE_1, false);  rd(0);
    key(SDL_SCANCODE_2, true);   CHECK_EQ(rd(0).buttons, PDB_DUP);
    key(SDL_SCANCODE_2, false);  rd(0);
    key(SDL_SCANCODE_C, true);   CHECK_EQ(rd(0).buttons, PDB_B);   /* the bad line left the default */
    key(SDL_SCANCODE_C, false);  rd(0);
    key(SDL_SCANCODE_RETURN, true); CHECK_EQ(rd(0).buttons, PDB_START);
    key(SDL_SCANCODE_RETURN, false); rd(0);
    key(SDL_SCANCODE_LSHIFT, true); CHECK_EQ(rd(0).buttons, PDB_Z);
    key(SDL_SCANCODE_LSHIFT, false); rd(0);
    key(SDL_SCANCODE_A, true);   CHECK_EQ(rd(0).buttons, 0);       /* key.l emptied */
    key(SDL_SCANCODE_A, false);  rd(0);
    key(SDL_SCANCODE_BACKSLASH, true); key(SDL_SCANCODE_BACKSLASH, false); rd(0);
    pdb_shutdown();

    /* a different game id reads the default section only */
    CHECK_EQ(pdb_init("othergame"), 0);
    key(SDL_SCANCODE_E, true);   CHECK_EQ(rd(0).buttons, PDB_A);
    key(SDL_SCANCODE_E, false);  rd(0);
    key(SDL_SCANCODE_Q, true);   CHECK_EQ(rd(0).buttons, 0);       /* its own section replaced key.a, as above */
    key(SDL_SCANCODE_Q, false);  rd(0);
    p = rd(0); CHECK_EQ(p.buttons, 0);
    pdb_shutdown();
    setenv("PIDEN_BINDINGS", "/nonexistent/bindings.ini", 1);
}

/* ---------------------------------------------------------------------------------------- remote channel */
static void send_line(int fd, const char *s) { CHECK(write(fd, s, strlen(s)) == (ssize_t)strlen(s)); }

static void fill_rgba(uint8_t *px, int w, int h, int r, int g, int b) {
    for (int i = 0; i < w * h; i++) { px[4 * i] = (uint8_t)r; px[4 * i + 1] = (uint8_t)g; px[4 * i + 2] = (uint8_t)b; px[4 * i + 3] = 255; }
}

static unsigned le32(const uint8_t *p) { return (unsigned)p[0] | (unsigned)p[1] << 8 | (unsigned)p[2] << 16 | (unsigned)p[3] << 24; }

static void test_remote(void) {
    char path[220], buf[64];
    struct stat st;
    pdb_pad p;
    begin("remote channel");
    snprintf(g_run, sizeof g_run, "%s/run", g_tmp);
    mkdir(g_run, 0700);
    setenv("PIDEN_RUN", g_run, 1);
    CHECK_EQ(pdb_init("testgame"), 0);
    CHECK(pdb_remote_active());
    snprintf(path, sizeof path, "%s/info", g_run);
    { FILE *f = fopen(path, "r"); CHECK(f != NULL); if (f) { buf[0] = 0; if (!fgets(buf, sizeof buf, f)) buf[0] = 0; fclose(f); } CHECK(!strcmp(buf, "testgame\n")); }
    snprintf(path, sizeof path, "%s/in", g_run);
    CHECK(stat(path, &st) == 0 && S_ISFIFO(st.st_mode));
    int fd = open(path, O_RDWR | O_NONBLOCK);
    CHECK(fd >= 0);

    /* virtual controller 0: A, stick right, C-left from the right stick */
    send_line(fd, "p 0 1.0 0 0 0 0 0 1\n");
    pdb_poll();
    p = rd(0); CHECK_EQ(p.buttons, PDB_A); CHECK_EQ(p.stick_x, 80);
    send_line(fd, "p 0 0 0 -1 0 0 0 0\n");
    pdb_poll();
    p = rd(0); CHECK_EQ(p.buttons, PDB_CLEFT); CHECK_EQ(p.stick_x, 0); CHECK_EQ(p.ext_x, -80);
    /* a tap shorter than a frame: down and up in one poll */
    send_line(fd, "p 0 0 0 0 0 0 0 2\np 0 0 0 0 0 0 0 0\n");
    pdb_poll();
    CHECK_EQ(rd(0).buttons, PDB_B);
    CHECK_EQ(rd(0).buttons, 0);
    /* triggers and the pad layout: X = B, LT = Z, RB = R, START */
    send_line(fd, "p 0 0 0 0 0 0.5 0 4\n");
    pdb_poll();
    CHECK_EQ(rd(0).buttons, PDB_B | PDB_Z);
    send_line(fd, "p 0 0 0 0 0 0 0 160\n");                        /* RB (32) + START (128) */
    pdb_poll();
    CHECK_EQ(rd(0).buttons, PDB_R | PDB_START);
    send_line(fd, "p 0 0 0 0 0 0 0 256\n");
    pdb_poll();
    CHECK_EQ(rd(0).buttons, PDB_DUP);
    /* the web remote's stick: y is down on screen, up on the N64 */
    send_line(fd, "p 0 0 -1 0 0 0 0 0\n");
    pdb_poll();
    p = rd(0); CHECK_EQ(p.stick_y, 80);
    /* controller 1 */
    CHECK(!rd(1).connected);
    send_line(fd, "p 1 0 0 0 0 0 0 128\n");
    pdb_poll();
    p = rd(1); CHECK(p.connected); CHECK_EQ(p.buttons, PDB_START);
    CHECK_EQ(pdb_num_players(), 2);
    send_line(fd, "P 1\n");
    pdb_poll();
    CHECK(!rd(1).connected);
    send_line(fd, "p 0 0 0 0 0 0 0 0\n");
    pdb_poll();
    CHECK_EQ(rd(0).buttons, 0);
    /* junk lines do no harm */
    send_line(fd, "d 0 10 10\nm 0 11 11\nu 0\nlaunch sm64\nxyzzy\np 9 0 0 0 0 0 0 1\np 0 nonsense\n");
    pdb_poll();
    CHECK_EQ(rd(0).buttons, 0);
    CHECK(!pdb_should_quit());

    /* preview: `s 320` asks, the port answers with a picture */
    CHECK_EQ(pdb_frame_wanted(), 0);
    send_line(fd, "s 320\n");
    pdb_poll();
    CHECK_EQ(pdb_frame_wanted(), 320);
    CHECK_EQ(pdb_frame_wanted(), 0);                               /* cleared by asking */
    {
        enum { W = 64, H = 48 };
        static uint8_t px[W * H * 4];
        fill_rgba(px, W, H, 255, 0, 0);                            /* red, 4:3: bars left and right */
        for (int x = 0; x < W; x++) { px[(0 * W + x) * 4] = 0; px[(0 * W + x) * 4 + 1] = 255; px[(0 * W + x) * 4 + 2] = 0; }   /* memory row 0 = bottom: green */
        pdb_frame_put_rgba(px, W, H, true);
        snprintf(path, sizeof path, "%s/frame.bmp", g_run);
        FILE *f = fopen(path, "rb");
        CHECK(f != NULL);
        if (f) {
            static uint8_t bmp[54 + 960 * 540 * 3];
            size_t n = fread(bmp, 1, sizeof bmp, f);
            fclose(f);
            CHECK(n == 54u + 320u * 180u * 3u);
            CHECK(bmp[0] == 'B' && bmp[1] == 'M');
            CHECK_EQ(le32(bmp + 18), 320); CHECK_EQ(le32(bmp + 22), 180); CHECK_EQ(bmp[28], 24);
            CHECK_EQ(le32(bmp + 2), n);
            /* BMP rows run bottom-up: row 0 is the bottom of the picture. Centre is red (BGR 0,0,255); the left edge a black bar. */
            const uint8_t *mid = bmp + 54 + ((size_t)90 * 320 + 160) * 3;
            CHECK(mid[0] == 0 && mid[1] == 0 && mid[2] == 255);
            const uint8_t *bar = bmp + 54 + ((size_t)90 * 320 + 2) * 3;
            CHECK(bar[0] == 0 && bar[1] == 0 && bar[2] == 0);
            /* the bottom row of the game picture (green) is at the bottom of the BMP */
            const uint8_t *bot = bmp + 54 + ((size_t)0 * 320 + 160) * 3;
            CHECK(bot[0] == 0 && bot[1] == 255 && bot[2] == 0);
        }
        snprintf(path, sizeof path, "%s/frame.tmp", g_run);
        CHECK(stat(path, &st) != 0);                               /* written atomically: no temp left */
    }
    send_line(fd, "s 960\n");
    pdb_poll();
    CHECK_EQ(pdb_frame_wanted(), 960);
    {
        static uint8_t px[1280 * 720 * 4];
        fill_rgba(px, 1280, 720, 10, 20, 30);
        pdb_frame_put_rgba(px, 1280, 720, false);
        snprintf(path, sizeof path, "%s/frame.bmp", g_run);
        FILE *f = fopen(path, "rb");
        CHECK(f != NULL);
        if (f) { uint8_t hd[54]; CHECK(fread(hd, 1, 54, f) == 54); fclose(f); CHECK_EQ(le32(hd + 18), 960); CHECK_EQ(le32(hd + 22), 540); }
    }

    /* leave */
    send_line(fd, "q\n");
    pdb_poll();
    CHECK(pdb_should_quit());
    close(fd);
    pdb_shutdown();
    snprintf(path, sizeof path, "%s/info", g_run);
    CHECK(stat(path, &st) != 0);
    snprintf(path, sizeof path, "%s/frame.bmp", g_run);
    CHECK(stat(path, &st) != 0);
    CHECK(!pdb_should_quit());                                     /* a new run starts clean */

    /* the older channel: PG_REMOTE=1 without PIDEN_RUN */
    unsetenv("PIDEN_RUN");
    setenv("PG_REMOTE", "1", 1);
    CHECK_EQ(pdb_init("old"), 0);
    CHECK(pdb_remote_active());
    snprintf(path, sizeof path, "/dev/shm/pg-remote-%u/info", (unsigned)getuid());
    CHECK(stat(path, &st) == 0);
    pdb_shutdown();
    CHECK(stat(path, &st) != 0);
    unsetenv("PG_REMOTE");
}

/* ---------------------------------------------------------------------------------------- pads (SDL virtual joysticks) */
#if SDL_VERSION_ATLEAST(2, 0, 14)
static SDL_Joystick *attach(SDL_JoystickType type, int axes, int buttons) {
    int idx = SDL_JoystickAttachVirtual(type, axes, buttons, 0);
    if (idx < 0) { printf("cannot attach a virtual joystick: %s\n", SDL_GetError()); return NULL; }
    return SDL_JoystickOpen(idx);
}

static void test_pads(void) {
    pdb_pad p;
    begin("pads: hot-plug, mapping, axis-as-button, home combo");
    snprintf(g_bind, sizeof g_bind, "%s/pads.ini", g_tmp);
    write_file(g_bind,
        "[default]\n"
        "dup = pad:+righty\n"            /* axis as button (positive) */
        "dleft = pad:-righty, pad:dpleft\n"
        "[test]\n"
        "cdown = pad:lefttrigger\n"      /* a trigger as a button: above 30% */
        "deadzone = 20\n");
    setenv("PIDEN_BINDINGS", g_bind, 1);
    setenv("PIDEN_HOME_HOLD_MS", "300", 1);
    setenv("PIDEN_HOME_COMBO", "guide,start+back", 1);
    CHECK_EQ(pdb_init("test"), 0);
    CHECK(!rd(1).connected);

    SDL_Joystick *js = attach(SDL_JOYSTICK_TYPE_GAMECONTROLLER, 6, 15);
    if (!js) { pdb_shutdown(); return; }
    pdb_poll();                                                    /* the add event asks for a rescan */
    CHECK(rd(0).connected);
    CHECK_EQ(pdb_num_players(), 1);
    SDL_JoystickSetVirtualAxis(js, 4, -32768);                     /* triggers rest at the bottom of their range */
    SDL_JoystickSetVirtualAxis(js, 5, -32768);
    pdb_poll();
    CHECK_EQ(rd(0).buttons, 0);

    /* virtual game controller layout: buttons in SDL order (a b x y back guide start ls rs lb rb up down left right) */
    SDL_JoystickSetVirtualButton(js, 0, 1);                        /* A */
    pdb_poll();
    CHECK_EQ(rd(0).buttons, PDB_A);
    SDL_JoystickSetVirtualButton(js, 0, 0);
    SDL_JoystickSetVirtualButton(js, 2, 1);                        /* X -> B */
    SDL_JoystickSetVirtualButton(js, 6, 1);                        /* START */
    pdb_poll();
    CHECK_EQ(rd(0).buttons, PDB_B | PDB_START);
    SDL_JoystickSetVirtualButton(js, 2, 0);
    SDL_JoystickSetVirtualButton(js, 6, 0);
    pdb_poll();
    CHECK_EQ(rd(0).buttons, 0);
    /* a tap that ends before the game looks: kept */
    SDL_JoystickSetVirtualButton(js, 1, 1);
    pdb_poll();
    SDL_JoystickSetVirtualButton(js, 1, 0);
    pdb_poll();
    CHECK_EQ(rd(0).buttons, PDB_B);
    CHECK_EQ(rd(0).buttons, 0);
    SDL_JoystickSetVirtualButton(js, 9, 1);                        /* LB -> Z */
    SDL_JoystickSetVirtualButton(js, 10, 1);                       /* RB -> R */
    SDL_JoystickSetVirtualButton(js, 13, 1);                       /* dpad left */
    pdb_poll();
    CHECK_EQ(rd(0).buttons, PDB_Z | PDB_R | PDB_DLEFT);
    SDL_JoystickSetVirtualButton(js, 9, 0); SDL_JoystickSetVirtualButton(js, 10, 0); SDL_JoystickSetVirtualButton(js, 13, 0);
    pdb_poll();
    CHECK_EQ(rd(0).buttons, 0);

    /* sticks: axes leftx lefty rightx righty lefttrigger righttrigger */
    SDL_JoystickSetVirtualAxis(js, 0, 32767);
    SDL_JoystickSetVirtualAxis(js, 1, -32768);                     /* SDL up is negative */
    pdb_poll();
    p = rd(0); CHECK_EQ(p.stick_x, 70); CHECK_EQ(p.stick_y, 70);
    SDL_JoystickSetVirtualAxis(js, 0, 0); SDL_JoystickSetVirtualAxis(js, 1, 0);
    SDL_JoystickSetVirtualAxis(js, 0, 3000);                       /* 9%: inside the 20% dead zone of [test] */
    pdb_poll();
    p = rd(0); CHECK_EQ(p.stick_x, 0);
    SDL_JoystickSetVirtualAxis(js, 0, -32768);
    pdb_poll();
    p = rd(0); CHECK_EQ(p.stick_x, -80); CHECK_EQ(p.stick_y, 0);
    SDL_JoystickSetVirtualAxis(js, 0, 0);

    /* right stick: C buttons by default bindings (-righty = up) */
    SDL_JoystickSetVirtualAxis(js, 3, -32768);
    pdb_poll();
    p = rd(0); CHECK_EQ(p.buttons, PDB_CUP | PDB_DLEFT); CHECK_EQ(p.ext_y, 80);   /* dleft = pad:-righty from the fixture */
    pdb_free_right_stick(true);                                    /* analog camera: the stick no longer presses buttons */
    p = rd(0); CHECK_EQ(p.buttons, 0); CHECK_EQ(p.ext_y, 80);
    pdb_free_right_stick(false);
    SDL_JoystickSetVirtualAxis(js, 3, 32767);
    pdb_poll();
    p = rd(0); CHECK_EQ(p.buttons, PDB_DUP);                       /* +righty: dup (fixture); cdown was replaced by [test] */
    SDL_JoystickSetVirtualAxis(js, 3, 0);
    SDL_JoystickSetVirtualAxis(js, 3, 8000);                       /* 24%: under the 50% line */
    pdb_poll();
    CHECK_EQ(rd(0).buttons, 0);
    SDL_JoystickSetVirtualAxis(js, 3, 0);
    SDL_JoystickSetVirtualAxis(js, 4, -10000);                     /* lefttrigger 35%: above 30% -> cdown (fixture) and z (default) */
    pdb_poll();
    CHECK_EQ(rd(0).buttons, PDB_CDOWN | PDB_Z);
    SDL_JoystickSetVirtualAxis(js, 4, -20000);                     /* 20% */
    pdb_poll();
    CHECK_EQ(rd(0).buttons, 0);
    SDL_JoystickSetVirtualAxis(js, 4, -32768);

    /* keyboard and pad both feed player 0 */
    key(SDL_SCANCODE_X, true);
    SDL_JoystickSetVirtualButton(js, 6, 1);
    pdb_poll();
    CHECK_EQ(rd(0).buttons, PDB_A | PDB_START);
    key(SDL_SCANCODE_X, false);
    SDL_JoystickSetVirtualButton(js, 6, 0);
    pdb_poll();

    /* a second pad is player 1 */
    SDL_Joystick *js2 = attach(SDL_JOYSTICK_TYPE_GAMECONTROLLER, 6, 15);
    CHECK(js2 != NULL);
    SDL_JoystickSetVirtualAxis(js2, 4, -32768);
    SDL_JoystickSetVirtualAxis(js2, 5, -32768);
    pdb_poll();
    CHECK(rd(1).connected);
    CHECK_EQ(pdb_num_players(), 2);
    SDL_JoystickSetVirtualButton(js2, 0, 1);
    pdb_poll();
    CHECK_EQ(rd(1).buttons, PDB_A); CHECK_EQ(rd(0).buttons, 0);
    SDL_JoystickSetVirtualButton(js2, 0, 0);
    pdb_poll();

    /* home combo: nothing before the hold time, quit after it */
    CHECK(!pdb_should_quit());
    SDL_JoystickSetVirtualButton(js2, 5, 1);                       /* guide on player 1's pad */
    pdb_poll();
    CHECK(!pdb_should_quit());
    SDL_Delay(150); pdb_poll();
    CHECK(!pdb_should_quit());
    SDL_JoystickSetVirtualButton(js2, 5, 0);                       /* let go: the timer starts over */
    pdb_poll(); SDL_Delay(200); pdb_poll();
    SDL_JoystickSetVirtualButton(js2, 5, 1);
    pdb_poll(); SDL_Delay(200); pdb_poll();
    CHECK(!pdb_should_quit());
    SDL_Delay(200); pdb_poll();
    CHECK(pdb_should_quit());
    SDL_JoystickSetVirtualButton(js2, 5, 0);
    pdb_shutdown();
    CHECK(!pdb_should_quit());

    /* start+back as the home combo */
    CHECK_EQ(pdb_init("test"), 0);
    pdb_poll();
    SDL_JoystickSetVirtualButton(js, 4, 1);                        /* back alone does nothing */
    pdb_poll(); SDL_Delay(400); pdb_poll();
    CHECK(!pdb_should_quit());
    SDL_JoystickSetVirtualButton(js, 6, 1);                        /* + start */
    pdb_poll(); SDL_Delay(350); pdb_poll();
    CHECK(pdb_should_quit());
    SDL_JoystickSetVirtualButton(js, 4, 0); SDL_JoystickSetVirtualButton(js, 6, 0);
    pdb_shutdown();

    /* PIDEN_HOME_COMBO = l+r+start only: guide no longer leaves */
    setenv("PIDEN_HOME_COMBO", "l+r+start", 1);
    CHECK_EQ(pdb_init("test"), 0);
    pdb_poll();
    SDL_JoystickSetVirtualButton(js, 5, 1);
    pdb_poll(); SDL_Delay(400); pdb_poll();
    CHECK(!pdb_should_quit());
    SDL_JoystickSetVirtualButton(js, 5, 0);
    SDL_JoystickSetVirtualButton(js, 9, 1); SDL_JoystickSetVirtualButton(js, 10, 1); SDL_JoystickSetVirtualButton(js, 6, 1);
    pdb_poll(); SDL_Delay(350); pdb_poll();
    CHECK(pdb_should_quit());
    SDL_JoystickSetVirtualButton(js, 9, 0); SDL_JoystickSetVirtualButton(js, 10, 0); SDL_JoystickSetVirtualButton(js, 6, 0);
    pdb_shutdown();
    setenv("PIDEN_HOME_COMBO", "guide,start+back", 1);

    /* a pad SDL has no mapping for gets the generic layout */
    CHECK_EQ(pdb_init("test"), 0);
    SDL_Joystick *js3 = attach(SDL_JOYSTICK_TYPE_UNKNOWN, 6, 15);
    CHECK(js3 != NULL);
    pdb_poll();
    {
        int n = 0;
        for (int i = 0; i < 4; i++) if (rd(i).connected) n++;
        CHECK(n >= 1);
    }
    pdb_shutdown();

    SDL_JoystickClose(js2); SDL_JoystickClose(js3); SDL_JoystickClose(js);
}
#else
static void test_pads(void) { printf("-- pads: skipped (SDL < 2.0.14 has no virtual joysticks)\n"); }
#endif


/* Extension used by the GoldenEye port: raw pad state, analog triggers, game default bindings, keyboard off. */
static void test_extension(void) {
    char path[220], gpath[220];
    pdb_pad p;
    begin("extension: raw state, triggers, game defaults, keyboard switch");
    snprintf(g_run, sizeof g_run, "%s/run_ext", g_tmp);
    mkdir(g_run, 0700);
    setenv("PIDEN_RUN", g_run, 1);
    snprintf(gpath, sizeof gpath, "%s/game_defaults.ini", g_tmp);
    write_file(gpath, "[default]\nz = pad:righttrigger\nr = pad:lefttrigger\ncleft = pad:leftshoulder\ncright =\nb = pad:x\n");
    snprintf(g_bind, sizeof g_bind, "%s/bind_ext.ini", g_tmp);
    write_file(g_bind, "[default]\nb = pad:y\n[testgame]\nstart = pad:back\n");
    setenv("PIDEN_GAME_BINDINGS", gpath, 1);
    setenv("PIDEN_BINDINGS", g_bind, 1);
    CHECK_EQ(pdb_init("testgame"), 0);
    snprintf(path, sizeof path, "%s/in", g_run);
    int fd = open(path, O_RDWR | O_NONBLOCK);
    CHECK(fd >= 0);
    pdb_use_keyboard(false);
    key(SDL_SCANCODE_X, true);
    p = rd(0); CHECK_EQ(p.buttons, 0);
    key(SDL_SCANCODE_X, false);
    pdb_use_keyboard(true);
    key(SDL_SCANCODE_X, true);
    CHECK_EQ(rd(0).buttons, PDB_A);
    key(SDL_SCANCODE_X, false);
    CHECK_EQ(rd(0).buttons, 0);
    pdb_use_keyboard(false);
    /* right trigger fires Z under the game defaults; the raw trigger value and HELD bits come through */
    send_line(fd, "p 0 0 0 0 0 0 1 0\n");
    pdb_poll();
    p = rd(0); CHECK_EQ(p.buttons, PDB_Z); CHECK_EQ(p.rt, 255); CHECK_EQ(p.lt, 0); CHECK_EQ(p.held, 0); CHECK(p.connected);
    send_line(fd, "p 0 0 0 0 0 0.5 0 0\n");
    pdb_poll();
    p = rd(0); CHECK_EQ(p.buttons, PDB_R); CHECK_EQ(p.lt, 128); CHECK_EQ(p.rt, 0);
    /* LB is C-left in the game defaults; Y is B through the owner's override (X was the game default), BACK is Start */
    send_line(fd, "p 0 0 0 0 0 0 0 16\n");
    pdb_poll();
    p = rd(0); CHECK_EQ(p.buttons, PDB_CLEFT); CHECK_EQ(p.held, 16);
    send_line(fd, "p 0 0 0 0 0 0 0 8\n");
    pdb_poll();
    p = rd(0); CHECK_EQ(p.buttons, PDB_B); CHECK_EQ(p.held, 8);
    send_line(fd, "p 0 0 0 0 0 0 0 4\n");
    pdb_poll();
    p = rd(0); CHECK_EQ(p.buttons, 0); CHECK_EQ(p.held, 4);          /* X no longer does anything */
    send_line(fd, "p 0 0 0 0 0 0 0 64\n");
    pdb_poll();
    p = rd(0); CHECK_EQ(p.buttons, PDB_START | PDB_L); CHECK_EQ(p.held, 64);   /* L: the built-in default of BACK stays */
    /* the right stick as C-right is unbound by the game defaults but the raw stick is still there */
    send_line(fd, "p 0 0 0 1 0 0 0 0\n");
    pdb_poll();
    p = rd(0); CHECK_EQ(p.buttons, 0); CHECK_EQ(p.ext_x, 80);
    close(fd);
    pdb_shutdown();
    unsetenv("PIDEN_GAME_BINDINGS");
    unsetenv("PIDEN_RUN");
}

int main(int argc, char **argv) {
    setenv("SDL_VIDEODRIVER", "dummy", 1);
    setenv("SDL_AUDIODRIVER", "dummy", 1);
    snprintf(g_tmp, sizeof g_tmp, "/tmp/piden-bridge-test-%d", (int)getpid());
    mkdir(g_tmp, 0700);
    if (SDL_Init(SDL_INIT_EVENTS | SDL_INIT_JOYSTICK | SDL_INIT_GAMECONTROLLER) != 0) { printf("SDL_Init: %s\n", SDL_GetError()); return 2; }
    setenv("PIDEN_HOME_HOLD_MS", "300", 1);

    test_render_size();
    test_fit();
    test_stick();
    test_defaults_match_pidenctl(argc > 1 ? argv[1] : NULL);
    test_keyboard_defaults();
    test_bindings_file();
    test_remote();
    test_pads();
    test_extension();

    SDL_Quit();
    { char cmd[200]; snprintf(cmd, sizeof cmd, "rm -rf %s", g_tmp); if (system(cmd) != 0) { } }
    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
