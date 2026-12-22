/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Radio safety tests (Linux): the real program and serial code talk to a
 * simulated FT-891 on a pseudo terminal. No radio or display needed.
 *   make test
 */
#define _GNU_SOURCE
#define main app_main
#include "../swrnext.c"
#undef main
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/wait.h>

/* ---- simulated FT-891: mode and power are stored per band (by MHz) ---- */
typedef struct {
    long fa;
    int  pc[60], tx, ignore_tx0;      /* ignore_tx0: how many TX0 to lose */
    char md[60];
} Radio;
static Radio *rad;

static void radio_cmd(int fd, const char *c)
{
    char r[32] = "";
    int b = rad->fa / 1000000;
    if      (!strcmp(c, "FA;"))  sprintf(r, "FA%09ld;", rad->fa);
    else if (!strcmp(c, "PC;"))  sprintf(r, "PC%03d;", rad->pc[b]);
    else if (!strcmp(c, "MD0;")) sprintf(r, "MD0%c;", rad->md[b]);
    else if (!strcmp(c, "TX;"))  sprintf(r, "TX%d;", rad->tx);
    else if (!strcmp(c, "AC;"))  strcpy(r, "AC000;");
    else if (!strcmp(c, "OS0;")) strcpy(r, "OS00;");
    else if (!strcmp(c, "RM5;")) strcpy(r, "RM5056;");
    else if (!strcmp(c, "RM6;")) strcpy(r, "RM6052;");
    else if (!strncmp(c, "FA", 2))  rad->fa = atol(c + 2);
    else if (!strncmp(c, "PC", 2))  rad->pc[b] = atoi(c + 2);
    else if (!strncmp(c, "MD0", 3)) rad->md[b] = c[3];
    else if (!strcmp(c, "TX1;")) rad->tx = 1;
    else if (!strcmp(c, "TX0;")) { if (rad->ignore_tx0 > 0) rad->ignore_tx0--; else rad->tx = 0; }
    if (r[0] && write(fd, r, strlen(r)) < 0) _exit(1);
}

static void radio_start(void)
{
    rad = mmap(NULL, sizeof *rad, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    int fd = posix_openpt(O_RDWR | O_NOCTTY);
    if (fd < 0 || grantpt(fd) || unlockpt(fd)) { perror("pty"); exit(2); }
    snprintf(cfg.port, sizeof cfg.port, "%s", ptsname(fd));
    char err[100];
    if (ser_open(cfg.port, 38400, err, sizeof err) < 0) { fprintf(stderr, "%s\n", err); exit(2); }
    if (fork() == 0) {
        char c, line[64]; size_t n = 0;
        ser_close();
        while (read(fd, &c, 1) == 1) {
            if (n < sizeof line - 1) line[n++] = c;
            if (c == ';') { line[n] = 0; radio_cmd(fd, line); n = 0; }
        }
        _exit(0);
    }
}

/* ---- helpers ---- */
static int failures;
#define CHECK(cond, what) do { \
    printf("%s  %s\n", (cond) ? "ok  " : "FAIL", what); if (!(cond)) failures++; } while (0)

static void reset(void)
{
    memset(rad, 0, sizeof *rad);
    for (int i = 0; i < 60; i++) { rad->pc[i] = 100; rad->md[i] = '2'; }
    rad->fa = 14100000;
    cfg.points = 2; cfg.demo = 0; cfg.lang = 1;
    st = S_IDLE; tx_on = 0;
    cal_defaults();
    nbands = 1; bands[0] = (Band){ "40", 7000000, 7200000 }; cur_band = 0;
}

/* wait without running the main loop: what a dragged window does on Windows */
static void stall(int ms) { long end = now_ms() + ms; while (now_ms() < end) usleep(5000); }

static void finish_run(void)
{
    for (long end = now_ms() + 20000; st != S_IDLE && now_ms() < end; ) { step_run(); usleep(2000); }
}

/* ---- tests ---- */
static void test_stalled_main_loop(void)
{
    reset();
    start_sweep(0);
    for (int i = 0; i < 1000 && !tx_on; i++) { step_run(); usleep(2000); }
    stall(TX_WATCHDOG_MS + 600);
    CHECK(rad->tx == 0, "stalled main loop: TX is switched off within the time limit");
    step_run();
    CHECK(st == S_IDLE, "stalled main loop: the sweep is stopped afterwards");
}

static void test_lost_tx0(void)
{
    reset();
    radio_ptt(1);
    rad->ignore_tx0 = 1;
    radio_ptt(0);
    usleep(100000);
    CHECK(rad->tx == 0, "one lost TX0: it is repeated and the radio stops transmitting");

    reset();
    rad->ignore_tx0 = 1000000;
    start_sweep(0);
    finish_run();
    CHECK(st == S_IDLE && cur[0].measured < 2, "radio stuck in TX: the sweep is stopped");
    CHECK(tx_on && !strcmp(status, T(T_TXSTUCK)), "radio stuck in TX: TX lamp stays on and a warning is shown");
    rad->ignore_tx0 = 0;
}

static char *slurp(const char *path)
{
    static char buf[8192];
    FILE *f = fopen(path, "r");
    size_t n = f ? fread(buf, 1, sizeof buf - 1, f) : 0;
    if (f) fclose(f);
    buf[n] = 0;
    return buf;
}

static void test_demo_keeps_calibration(void)
{
    reset();
    char path[600];
    config_path(path, sizeof path);
    const char *mine = "cal=0,1.00\ncal=100,2.00\ncal=255,9.00\n";
    FILE *f = fopen(path, "w");
    fputs(mine, f);
    fclose(f);

    cfg.demo = 1; ncpts = 0;
    start_cal(2);
    finish_run();
    save_calibration();
    CHECK(!strcmp(slurp(path), mine), "demo mode: saving a calibration leaves the config alone");
    reset_calibration();
    CHECK(!strcmp(slurp(path), mine), "demo mode: restoring defaults leaves the config alone");
}

static void test_two_segments_restore(void)
{
    reset();
    nbands = 2;                        /* two band= lines on 40 m */
    bands[0] = (Band){ "40cw", 7000000, 7040000 };
    bands[1] = (Band){ "40ph", 7060000, 7200000 };
    start_sweep(1);
    finish_run();
    usleep(100000);
    CHECK(rad->pc[7] == 100 && rad->md[7] == '2', "two segments of one band: its power and mode are restored");
}

int main(void)
{
    /* a temporary HOME, so the tests never touch the real settings */
    char home[] = "/tmp/swrnext-test-XXXXXX";
    if (!mkdtemp(home) || setenv("HOME", home, 1)) { perror("mkdtemp"); return 2; }
    radio_start();
    test_stalled_main_loop();
    test_lost_tx0();
    test_demo_keeps_calibration();
    test_two_segments_restore();
    ser_close();
    wait(NULL);
    return failures != 0;
}
