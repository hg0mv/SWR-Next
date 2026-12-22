/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * SWR Next - SWR curve meter for the Yaesu FT-891 (optional Hamlib for other radios)
 *
 * Működés: a kiválasztott sávon lépésenként végigmegy, minden ponton
 * rövid, kis teljesítményű vivőt ad (CAT: TX1;), kiolvassa az SWR-mérőt
 * (CAT: RM6;), majd kikapcsolja az adást (TX0;). A végén visszaállítja
 * a rádió eredeti frekvenciáját, módját és teljesítményét.
 *
 * Fájlok:
 *   swrnext.c     - mérés, rádiókezelés, felület (platformfüggetlen)
 *   platform.h    - platformréteg
 *   plat_x11.c    - Linux: X11 + termios
 *   plat_win32.c  - Windows: Win32 GDI + COM port
 *
 * Copyright (C) 2026  SWR Next authors
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License as published by the
 * Free Software Foundation, either version 3 of the License, or (at your
 * option) any later version. It is distributed WITHOUT ANY WARRANTY; see
 * the LICENSE file for details.
 *
 * Fordítás Linuxra:   make
 * Windowsra (Ubuntun): make windows      (mingw-w64)
 */
#define _DEFAULT_SOURCE
#include "platform.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <math.h>
#include <signal.h>
#include <time.h>
#include <locale.h>
#ifndef _WIN32
#include <langinfo.h>
#endif
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#ifdef USE_HAMLIB
#include <hamlib/rig.h>
#endif

#define VERSION   "0.5.1-beta"
#define MAXPTS    401
#define MAXBANDS  20
#define MAXCAL    32
#define SWR_TOP   5.0       /* a grafikon teteje */
#define TX_WATCHDOG_MS 2000 /* ennyi ms után mindenképp TX0 */
#define PO_MIN    10        /* ez alatti PO = nem adott a rádió */

/* ------------------------------------------------------------------ */
/* Beállítások                                                         */
/* ------------------------------------------------------------------ */

typedef struct { char name[8]; long start, stop; } Band;

static struct {
    char port[256];
    int  baud;
    int  power;      /* W */
    char mode[8];    /* FM, AM, RTTY, CW */
    int  points;
    int  settle_ms;  /* TX1 után ennyit vár mérés előtt */
    int  off_ms;     /* TX0 után ennyit pihen a következő pontig */
    int  lang;       /* 0 = magyar, 1 = angol (alap) */
    int  demo;
    int  backend;    /* BK_NATIVE / BK_HAMLIB */
    int  rig_model;  /* Hamlib rádió modell (rigctl -l), FT-891 = 1036 */
    int  display;    /* DISP_AUTO / DISP_STEPS / DISP_LINE */
    int  meter_step; /* a mérő lépcsőmérete nyers egységben (FT-891: 13) */
} cfg = { "/dev/ttyUSB0", 38400, 5, "FM", 41, 200, 250, 1, 0, 0, 1036, 0, 13 };
enum { BK_NATIVE, BK_HAMLIB };
enum { DISP_AUTO, DISP_STEPS, DISP_LINE };

static const Band default_bands[] = {
    {"160",  1810000,  2000000}, {"80",  3500000,  3800000},
    {"60",   5351500,  5366500}, {"40",  7000000,  7200000},
    {"30",  10100000, 10150000}, {"20", 14000000, 14350000},
    {"17",  18068000, 18168000}, {"15", 21000000, 21450000},
    {"12",  24890000, 24990000}, {"10", 28000000, 29700000},
    {"6",   50000000, 52000000},
};
static Band bands[MAXBANDS];
static int  nbands;

/* Nyers mérőérték (0-255) -> SWR. Közelítő alapértékek; a kalibráló
 * varázsló vagy a konfig cal= sorai felülírják. */
static const int    def_cal_raw[] = { 0,   26,  52,  89,  126, 173, 236, 255 };
static const double def_cal_swr[] = { 1.0, 1.2, 1.5, 2.0, 3.0, 4.0, 5.0, 25.0 };
#define DEF_NCAL 8
static int    cal_raw[MAXCAL];
static double cal_swr[MAXCAL];
static int    ncal;
static int    cal_is_user;      /* 1 = a konfigból / varázslóból jön */

static void cal_defaults(void)
{
    memcpy(cal_raw, def_cal_raw, sizeof def_cal_raw);
    memcpy(cal_swr, def_cal_swr, sizeof def_cal_swr);
    ncal = DEF_NCAL;
    cal_is_user = 0;
}

/* ------------------------------------------------------------------ */
/* Szövegek (HU / EN)                                                  */
/* ------------------------------------------------------------------ */

enum { T_MEASURE, T_ALL, T_STOP, T_SUMMARY, T_GRAPH, T_CALIB, T_CSV,
       T_CLEARPREV, T_LANG, T_READY, T_NORADIO, T_NOPORT, T_MEASURING,
       T_DONE, T_ALLDONE, T_ABORTED, T_SAVED, T_SAVEFAIL, T_MIN, T_BW2,
       T_BW15, T_NODATA, T_NOTX, T_BAND, T_POWER, T_POINTS, T_PREV,
       T_CATERR, T_HINT,
       /* összesítő */
       T_SUM_TITLE, T_COL_BAND, T_COL_BEST, T_COL_FREQ, T_COL_BW2,
       T_COL_BW15, T_COL_TREND, T_TR_UP, T_TR_DOWN, T_TR_FLAT, T_TR_IN, T_SUM_HINT,
       T_SUM_NOTE,
       /* kalibráció */
       T_CAL_TITLE, T_CAL_I1, T_CAL_I2, T_CAL_I3, T_CAL_LOADS, T_CAL_DONE,
       T_CAL_SAVE, T_CAL_CLEAR, T_CAL_DEFAULT, T_CAL_TABLE, T_CAL_USER,
       T_CAL_DEF, T_CAL_SAVED, T_CAL_NEED, T_CAL_ORDER, T_CAL_NOPO,
       T_CAL_GOT, T_CAL_RESET, T_PAR, T_RAW, T_CAL_MEAS, T_PCERR,
       T_LIVE, T_BEST, T_POHIGH, T_HL_NOTBUILT, T_HL_MODEL, T_HL_OPEN, T_HL_NOSWR, T_CAL_HL, T_UNC,
       T_TXLIMIT, T_TXSTUCK, T_CAL_DEMO,
       T_COUNT };

static const char *txt[2][T_COUNT] = {
  { "Mérés", "Összes sáv", "Stop", "Összesítő", "Grafikon", "Kalibrálás",
    "CSV mentés", "Előző törlése", "English",
    "Kész. Válassz sávot, majd Mérés (szóköz) vagy Összes sáv (A).",
    "Nincs válasz a rádiótól – ellenőrizd a portot és a CAT sebességet.",
    "Nem nyitható meg a soros port",
    "Mérés folyamatban", "Mérés kész.", "Az összes sáv mérése kész.",
    "Mérés megszakítva, a rádió visszaállítva.",
    "Elmentve:", "Mentés sikertelen:",
    "Legkisebb SWR", "2:1 sáv", "1,5:1 sáv", "nincs adat",
    "nincs adás (TX tiltva?)", "Sáv", "teljesítmény", "pont",
    "szürke = előző mérés", "CAT hiba mérés közben – adás leállítva.",
    "Szóköz: mérés  A: összes sáv  Esc: stop  Q: kilépés",
    "Összesítő – sávonként a legutolsó mérés",
    "Sáv", "SWR", "Frekv. (MHz)", "2:1 sáv", "1,5:1 sáv", "Irány",
    "felfelé jobb", "lefelé jobb", "egyenletes", "rezonancia a sávban",
    "Kattints egy sorra a grafikonhoz.",
    "Irány: \"felfelé jobb\" = a rezonancia a sáv fölött van (az antenna rövid), \"lefelé jobb\" = alatta (hosszú).",
    "Kalibrálás ismert terheléssel",
    "1. Kapcsold ki a tunert, és tedd a rádió antennacsatlakozójára az alábbi terhelések egyikét.",
    "2. Kattints a terhelés gombjára: a program a kiválasztott sáv közepén rövid vivővel megméri.",
    "3. Legalább egy 1,0-tól eltérő SWR-ű terhelés kell. Minél több, annál pontosabb. Végül: Kalibráció mentése.",
    "Terhelések (legalább 5 W-os, induktivitásmentes ellenállás vagy műterhelés):",
    "Mért pontok:", "Kalibráció mentése", "Pontok törlése",
    "Alapértékek visszaállítása", "Jelenlegi táblázat", "saját kalibráció",
    "becsült alapértékek",
    "Kalibráció elmentve a konfigba, a grafikonok újraszámolva.",
    "Legalább egy 1,0-tól eltérő SWR-ű terhelést meg kell mérni.",
    "Hibás sorrend: nagyobb SWR-hez kisebb nyers érték jött. Mérd újra a pontokat.",
    "Nem volt kimenő teljesítmény – a pont nem került be.",
    "Pont rögzítve", "Visszaállítva a becsült alapértékekre.",
    "párh.", "nyers", "Kalibráló mérés",
    "A rádió nem fogadta el a teljesítmény beállítását – mérés leállítva, a rádió visszaállítva.",
    "ÉLŐ MÉRÉS", "LEGJOBB SWR",
    "Váratlanul nagy kimenő teljesítmény – mérés leállítva, a rádió visszaállítva. Ellenőrizd a teljesítményt!",
    "Ez a változat Hamlib nélkül készült. Fordítsd így: make HAMLIB=1",
    "Hamlib: ismeretlen rádió modell",
    "Hamlib: nem nyitható meg a rádió",
    "Ez a rádió a Hamlibben nem támogatja az SWR olvasását.",
    "Hamlib módban a rádió már kalibrált SWR-t ad, itt nincs mit kalibrálni.",
    "halvány sáv = a rádió mérőjének felbontása",
    "Az adás túllépte az időkorlátot – adás leállítva, mérés megszakítva.",
    "FIGYELEM: a rádió nem igazolta vissza az adás leállását. Kapcsold ki a rádiót!",
    "Demó mód: a konfigfájl nem változott." },
  { "Measure", "All bands", "Stop", "Summary", "Graph", "Calibrate",
    "Save CSV", "Clear previous", "Magyar",
    "Ready. Pick a band, then Measure (space) or All bands (A).",
    "No answer from the radio - check the port and CAT rate.",
    "Cannot open serial port",
    "Measuring", "Sweep finished.", "All bands measured.",
    "Sweep aborted, radio restored.",
    "Saved:", "Save failed:",
    "Lowest SWR", "2:1 bandwidth", "1.5:1 bandwidth", "no data",
    "no output (TX inhibited?)", "Band", "power", "points",
    "grey = previous sweep", "CAT error during sweep - TX stopped.",
    "Space: measure  A: all bands  Esc: stop  Q: quit",
    "Summary - latest sweep per band",
    "Band", "SWR", "Freq. (MHz)", "2:1 band", "1.5:1 band", "Trend",
    "better upward", "better downward", "flat", "resonant in band",
    "Click a row to open its graph.",
    "Trend: \"better upward\" = resonance above the band (antenna short), \"better downward\" = below (long).",
    "Calibration with known loads",
    "1. Switch the tuner off and connect one of the loads below to the antenna socket.",
    "2. Click the load's button: the program measures it with a short carrier in the middle of the selected band.",
    "3. At least one load with SWR other than 1.0 is needed. More loads = better. Finally: Save calibration.",
    "Loads (non-inductive resistor or dummy load, at least 5 W):",
    "Measured points:", "Save calibration", "Clear points",
    "Restore defaults", "Current table", "own calibration",
    "estimated defaults",
    "Calibration saved to config, graphs recalculated.",
    "Measure at least one load with SWR other than 1.0.",
    "Bad order: a higher SWR gave a lower raw value. Measure the points again.",
    "No output power - point not recorded.",
    "Point recorded", "Restored the estimated defaults.",
    "par.", "raw", "Calibration measurement",
    "The radio did not accept the power setting - sweep stopped, radio restored.",
    "LIVE", "BEST SWR",
    "Unexpectedly high output power - sweep stopped, radio restored. Check the power setting!",
    "This build has no Hamlib. Build with: make HAMLIB=1",
    "Hamlib: unknown rig model",
    "Hamlib: cannot open the radio",
    "This radio cannot read SWR through Hamlib.",
    "In Hamlib mode the radio gives calibrated SWR, nothing to calibrate here.",
    "shaded band = resolution of the radio's meter",
    "TX time limit reached - TX stopped, sweep aborted.",
    "WARNING: the radio did not confirm that TX is off. Switch the radio off!",
    "Demo mode: the config file was not changed." }
};
#define T(i) txt[cfg.lang][i]

/* Kalibráló terhelések */
typedef struct { const char *ohm; int npar; double swr; } Load;
static const Load loads[] = {
    { "50 ohm",   0, 1.0 },
    { "25 ohm",   2, 2.0 },   /* 2×50 ohm párhuzamosan */
    { "100 ohm",  0, 2.0 },
    { "16,7 ohm", 3, 3.0 },   /* 3×50 ohm párhuzamosan */
    { "150 ohm",  0, 3.0 },
    { "12,5 ohm", 4, 4.0 },   /* 4×50 ohm párhuzamosan */
    { "200 ohm",  0, 4.0 },
    { "250 ohm",  0, 5.0 },
};
#define NLOADS ((int)(sizeof loads / sizeof loads[0]))

static void load_label(int i, char *buf, size_t n)
{
    if (loads[i].npar)
        snprintf(buf, n, "%s (%d×50 ohm %s) – SWR %.1f", loads[i].ohm, loads[i].npar, T(T_PAR), loads[i].swr);
    else
        snprintf(buf, n, "%s – SWR %.1f", loads[i].ohm, loads[i].swr);
}

/* ------------------------------------------------------------------ */
/* Segédfüggvények                                                     */
/* ------------------------------------------------------------------ */

static long now_ms(void) { return plat_now_ms(); }
static void sleep_ms(int ms) { plat_sleep_ms(ms); }

static double raw_to_swr(int raw)
{
    if (raw <= cal_raw[0]) return cal_swr[0];
    for (int i = 1; i < ncal; i++) {
        if (raw <= cal_raw[i]) {
            double f = (double)(raw - cal_raw[i-1]) / (cal_raw[i] - cal_raw[i-1]);
            return cal_swr[i-1] + f * (cal_swr[i] - cal_swr[i-1]);
        }
    }
    return cal_swr[ncal-1];
}

/* csak a demó módhoz: SWR -> nyers, a becsült alaptáblával, 13-as lépcsőkkel */
static int demo_swr_to_raw(double swr)
{
    int r = 255;
    if (swr <= def_cal_swr[0]) r = 0;
    else {
        for (int i = 1; i < DEF_NCAL; i++) {
            if (swr <= def_cal_swr[i]) {
                double f = (swr - def_cal_swr[i-1]) / (def_cal_swr[i] - def_cal_swr[i-1]);
                r = (int)lround(def_cal_raw[i-1] + f * (def_cal_raw[i] - def_cal_raw[i-1]));
                break;
            }
        }
    }
    r = (r / 13) * 13;      /* az FT-891 is kb. 13-as lépcsőkben mér */
    return r > 255 ? 255 : r;
}

static int cmp_int(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }

/* ------------------------------------------------------------------ */
/* Konfigurációs fájl: ~/.config/swrnext/swrnext.conf                  */
/* ------------------------------------------------------------------ */

static void config_path(char *buf, size_t n)
{
    char dir[480];
    plat_config_dir(dir, sizeof dir);
    snprintf(buf, n, "%s" PATH_SEP "swrnext.conf", dir);
}

static void write_default_config(const char *path)
{
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f,
        "# SWR Next settings\n"
        "# FT-891: the Enhanced COM port (Linux: /dev/ttyUSB0, Windows: e.g. COM3)\n"
        "port=%s\n"
        "# CAT speed (FT-891 menu 05-06 CAT RATE): 4800, 9600, 19200, 38400\n"
        "baud=%d\n"
        "# Measuring power in watts (5 = minimum). Recommended: 5-10\n"
        "power=%d\n"
        "# Carrier mode: FM (default), AM, RTTY, CW\n"
        "mode=%s\n"
        "# Measuring points per band (2-%d)\n"
        "points=%d\n"
        "# Wait after keying TX before reading the meter (ms)\n"
        "settle_ms=%d\n"
        "# Pause between points, not transmitting (ms)\n"
        "off_ms=%d\n"
        "# Language: en or hu\n"
        "lang=en\n"
        "\n"
        "# Radio control: native = built-in FT-891 CAT, hamlib = Hamlib (other radios too)\n"
        "# hamlib only works in a 'make HAMLIB=1' build.\n"
        "backend=native\n"
        "# Hamlib rig model number (rigctl -l). FT-891 = 1036, IC-7300 = 3073,\n"
        "# rigctld over the network = 2 (then port=localhost:4532)\n"
        "rig_model=1036\n"
        "\n"
        "# Curve: auto (native = steps, hamlib = line), steps or line\n"
        "display=auto\n"
        "# Step size of the radio's SWR meter in raw units (FT-891: 13)\n"
        "meter_step=13\n"
        "\n"
        "# Custom band edges (if there is at least one band= line, these replace the defaults):\n"
        "# band=40,7000000,7200000\n"
        "\n"
        "# Calibration: raw meter value (0-255) and the matching SWR.\n"
        "# The program's Calibrate view writes the cal= lines here.\n",
        cfg.port, cfg.baud, cfg.power, cfg.mode, MAXPTS, cfg.points,
        cfg.settle_ms, cfg.off_ms);
    fclose(f);
}

static void load_config(void)
{
    char path[600];
    config_path(path, sizeof path);

    memcpy(bands, default_bands, sizeof default_bands);
    nbands = (int)(sizeof default_bands / sizeof default_bands[0]);
    cal_defaults();

    FILE *f = fopen(path, "r");
    if (!f) { write_default_config(path); return; }

    int user_bands = 0, user_cal = 0;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == '\n' || *p == 0) continue;
        p[strcspn(p, "\r\n")] = 0;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = 0;
        char *key = p, *val = eq + 1;

        if (!strcmp(key, "port")) snprintf(cfg.port, sizeof cfg.port, "%s", val);
        else if (!strcmp(key, "baud")) cfg.baud = atoi(val);
        else if (!strcmp(key, "power")) cfg.power = atoi(val);
        else if (!strcmp(key, "mode")) snprintf(cfg.mode, sizeof cfg.mode, "%s", val);
        else if (!strcmp(key, "points")) cfg.points = atoi(val);
        else if (!strcmp(key, "settle_ms")) cfg.settle_ms = atoi(val);
        else if (!strcmp(key, "off_ms")) cfg.off_ms = atoi(val);
        else if (!strcmp(key, "lang")) cfg.lang = strcmp(val, "hu") != 0;
        else if (!strcmp(key, "backend")) cfg.backend = !strcasecmp(val, "hamlib") ? BK_HAMLIB : BK_NATIVE;
        else if (!strcmp(key, "rig_model")) cfg.rig_model = atoi(val);
        else if (!strcmp(key, "display")) cfg.display = !strcasecmp(val, "steps") ? DISP_STEPS : !strcasecmp(val, "line") ? DISP_LINE : DISP_AUTO;
        else if (!strcmp(key, "meter_step")) cfg.meter_step = atoi(val);
        else if (!strcmp(key, "band")) {
            char name[8]; long a, b;
            if (sscanf(val, "%7[^,],%ld,%ld", name, &a, &b) == 3 && b > a) {
                if (!user_bands) { nbands = 0; user_bands = 1; }
                if (nbands < MAXBANDS) {
                    snprintf(bands[nbands].name, sizeof bands[nbands].name, "%s", name);
                    bands[nbands].start = a; bands[nbands].stop = b; nbands++;
                }
            }
        } else if (!strcmp(key, "cal")) {
            int r; double s;
            if (sscanf(val, "%d,%lf", &r, &s) == 2) {
                if (!user_cal) { ncal = 0; user_cal = 1; }
                if (ncal < MAXCAL && (ncal == 0 || r > cal_raw[ncal-1])) {
                    cal_raw[ncal] = r; cal_swr[ncal] = s; ncal++;
                }
            }
        }
    }
    fclose(f);
    if (user_cal) {
        if (ncal < 2) cal_defaults();
        else cal_is_user = 1;
    }
}

/* A konfig cal= sorainak cseréje (n == 0: törlés) */
static int write_cal_to_config(const int *r, const double *s, int n)
{
    char path[600], tmp[620];
    if (cfg.demo) return 0;       /* a demó értékei kitaláltak: nem írjuk ki */
    config_path(path, sizeof path);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);

    FILE *in = fopen(path, "r");
    if (!in) { write_default_config(path); in = fopen(path, "r"); }
    FILE *out = fopen(tmp, "w");
    if (!out) { if (in) fclose(in); return -1; }

    char line[512];
    while (in && fgets(line, sizeof line, in)) {
        const char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (!strncmp(p, "cal=", 4)) continue;
        if (!strncmp(p, "# SWR Next kalibráció", strlen("# SWR Next kalibráció")) ||
            !strncmp(p, "# SWR Next calibration", strlen("# SWR Next calibration"))) continue;
        fputs(line, out);
    }
    if (in) fclose(in);

    if (n > 0) {
        char ts[32];
        time_t tt = time(NULL);
        strftime(ts, sizeof ts, "%Y-%m-%d %H:%M", localtime(&tt));
        fprintf(out, "# SWR Next calibration %s\n", ts);
        for (int i = 0; i < n; i++) fprintf(out, "cal=%d,%.2f\n", r[i], s[i]);
    }
    fclose(out);
    return plat_replace_file(tmp, path);
}

static void clamp_config(void)
{
    if (cfg.power < 5) cfg.power = 5;
    if (cfg.power > 100) cfg.power = 100;
    if (cfg.points < 2) cfg.points = 2;
    if (cfg.points > MAXPTS) cfg.points = MAXPTS;
    if (cfg.settle_ms < 50) cfg.settle_ms = 50;
    if (cfg.settle_ms > 1000) cfg.settle_ms = 1000;
    if (cfg.off_ms < 50) cfg.off_ms = 50;
    if (cfg.meter_step < 1) cfg.meter_step = 1;
    if (cfg.meter_step > 64) cfg.meter_step = 64;
}

/* ------------------------------------------------------------------ */
/* Soros port és CAT                                                   */
/* ------------------------------------------------------------------ */

static volatile sig_atomic_t tx_on = 0;

/* ---- Demó rádió (rádió nélküli kipróbáláshoz) ---- */
static struct { long fa; int tx; char md; int pc; double cal_swr; int cal; int bpc[MAXBANDS]; } sim =
    { 7100000, 0, '2', 100, 1.0, 0, {0} };

static int sim_band(long f)
{
    for (int i = 0; i < nbands; i++) if (f >= bands[i].start && f <= bands[i].stop) return i;
    return -1;
}

static double sim_swr_at(long f)
{
    /* kitalált többsávos antenna: sávonként más rezonancia */
    for (int i = 0; i < nbands; i++) {
        Band *b = &bands[i];
        if (f >= b->start && f <= b->stop) {
            double span = b->stop - b->start;
            double f0 = b->start + span * (0.15 + 0.12 * (i % 7));
            double x = (f - f0) / span;
            double base = 1.1 + 0.25 * (i % 4);
            return base + 9.0 * x * x;
        }
    }
    return 10.0;
}

static void sim_set(const char *c)
{
    if (!strncmp(c, "FA", 2)) {       /* sávváltáskor a sáv saját teljesítménye jön elő */
        int ob = sim_band(sim.fa);
        if (ob >= 0) sim.bpc[ob] = sim.pc;
        sim.fa = atol(c + 2);
        int nb = sim_band(sim.fa);
        if (nb >= 0 && nb != ob) sim.pc = sim.bpc[nb] ? sim.bpc[nb] : 100;
    }
    else if (!strncmp(c, "TX", 2)) sim.tx = (c[2] == '1');
    else if (!strncmp(c, "MD0", 3)) sim.md = c[3];
    else if (!strncmp(c, "PC", 2)) sim.pc = atoi(c + 2);
}

static int sim_get(const char *c, char *r, size_t n)
{
    int edge = 0;
    for (int i = 0; i < nbands; i++) if (sim.fa == bands[i].stop) edge = 1;  /* sávszélen nem ad */

    if (!strcmp(c, "FA;")) snprintf(r, n, "FA%09ld;", sim.fa);
    else if (!strcmp(c, "MD0;")) snprintf(r, n, "MD0%c;", sim.md);
    else if (!strcmp(c, "PC;")) snprintf(r, n, "PC%03d;", sim.pc);
    else if (!strcmp(c, "AC;")) snprintf(r, n, "AC000;");
    else if (!strcmp(c, "TX;")) snprintf(r, n, "TX%d;", sim.tx);
    else if (!strcmp(c, "OS0;")) snprintf(r, n, "OS00;");
    else if (!strcmp(c, "RM5;")) snprintf(r, n, "RM5%03d;", sim.tx && !edge ? 56 : (sim.tx ? 1 : 0));
    else if (!strcmp(c, "RM6;")) {
        double swr = sim.cal ? sim.cal_swr : sim_swr_at(sim.fa);
        snprintf(r, n, "RM6%03d;", sim.tx && !edge ? demo_swr_to_raw(swr) : 0);
    } else return -1;
    return 0;
}

static int cat_set(const char *cmd)
{
    if (cfg.demo) { sim_set(cmd); return 0; }
    if (!ser_is_open()) return -1;
    int r = ser_write(cmd);
    sleep_ms(20);               /* a rádiónak idő kell a parancs feldolgozásához */
    return r;
}

/* Lekérdezés: a válasznak a parancs ';' nélküli részével kell kezdődnie */
static int cat_get(const char *cmd, char *resp, size_t n)
{
    if (cfg.demo) return sim_get(cmd, resp, n);
    if (!ser_is_open()) return -1;
    char prefix[16];
    snprintf(prefix, sizeof prefix, "%s", cmd);
    prefix[strcspn(prefix, ";")] = 0;
    size_t plen = strlen(prefix);

    for (int attempt = 0; attempt < 2; attempt++) {
        ser_flush_input();
        if (ser_write(cmd) < 0) return -1;
        for (int k = 0; k < 4; k++) {
            if (ser_read_resp(resp, n, 300) < 0) break;
            if (!strncmp(resp, prefix, plen)) return 0;
            if (!strcmp(resp, "?;")) break;
        }
    }
    return -1;
}

/* Vészleállítás: jelkezelőből is hívható (csak write) */
static void emergency_tx_off(void)
{
    if (tx_on && !cfg.demo) ser_write_emergency("TX0;");
    tx_on = 0;
}

/* ------------------------------------------------------------------ */
/* Mérési adatok                                                       */
/* ------------------------------------------------------------------ */

typedef struct {
    int  have, n, measured;
    int  rigswr;               /* 1 = a rádió (Hamlib) adja az SWR-t */
    long freq[MAXPTS];
    int  raw[MAXPTS], po[MAXPTS], valid[MAXPTS];
    double swr[MAXPTS];
} Sweep;

static Sweep cur[MAXBANDS], prev[MAXBANDS];

typedef struct {
    int    ok;
    double minswr; long minf;
    int    has2;  double lo2, hi2;
    int    has15; double lo15, hi15;
    int    trend;          /* T_TR_UP / T_TR_DOWN / T_TR_FLAT, 0 = nincs */
} Stats;

static double pt_swr(const Sweep *s, int i) { return s->rigswr ? s->swr[i] : raw_to_swr(s->raw[i]); }

/* lépcsős (kvantált) mérő-e: a natív FT-891 mérés igen */
static int sweep_steps(const Sweep *s)
{
    if (cfg.display == DISP_STEPS) return 1;
    if (cfg.display == DISP_LINE) return 0;
    return !s->rigswr;
}

/* reflexiós tényező: az SWR-nél egyenletesebb skála az összehasonlításhoz */
static double rho(double swr) { return swr <= 1.0 ? 0.0 : (swr - 1.0) / (swr + 1.0); }

/* SWR-határ alatti sáv a minimum körül, interpolálva */
static int find_bw(const Sweep *s, double limit, double *lo, double *hi)
{
    int imin = -1;
    for (int i = 0; i < s->measured; i++)
        if (s->valid[i] && (imin < 0 || pt_swr(s, i) < pt_swr(s, imin))) imin = i;
    if (imin < 0 || pt_swr(s, imin) > limit) return -1;

    int l = imin, h = imin;
    while (l > 0 && s->valid[l-1] && pt_swr(s, l-1) <= limit) l--;
    while (h < s->measured - 1 && s->valid[h+1] && pt_swr(s, h+1) <= limit) h++;

    *lo = s->freq[l];
    if (l > 0 && s->valid[l-1]) {
        double f = (limit - pt_swr(s, l)) / (pt_swr(s, l-1) - pt_swr(s, l));
        *lo = s->freq[l] - f * (s->freq[l] - s->freq[l-1]);
    }
    *hi = s->freq[h];
    if (h < s->measured - 1 && s->valid[h+1]) {
        double f = (limit - pt_swr(s, h)) / (pt_swr(s, h+1) - pt_swr(s, h));
        *hi = s->freq[h] + f * (s->freq[h+1] - s->freq[h]);
    }
    return 0;
}

static Stats get_stats(const Sweep *s)
{
    Stats st;
    memset(&st, 0, sizeof st);
    if (!s->have || s->measured == 0) return st;

    int imin = -1, nv = 0;
    for (int i = 0; i < s->measured; i++) {
        if (!s->valid[i]) continue;
        nv++;
        if (imin < 0 || pt_swr(s, i) < pt_swr(s, imin)) imin = i;
    }
    if (imin < 0) return st;
    st.ok = 1;
    st.minswr = pt_swr(s, imin);
    st.minf = s->freq[imin];
    /* ha a minimum több ponton azonos (lépcsős mérő), a közepüket adjuk */
    {
        int first = -1, last = -1;
        for (int i = 0; i < s->measured; i++)
            if (s->valid[i] && fabs(pt_swr(s, i) - pt_swr(s, imin)) < 1e-6) { if (first < 0) first = i; last = i; }
        if (first >= 0) st.minf = (s->freq[first] + s->freq[last]) / 2;
    }
    st.has2 = find_bw(s, 2.0, &st.lo2, &st.hi2) == 0;
    st.has15 = find_bw(s, 1.5, &st.lo15, &st.hi15) == 0;

    /* irány: az alsó és a felső harmad átlagos nyers értéke */
    if (nv >= 3) {
        int idx[MAXPTS], k = 0;
        for (int i = 0; i < s->measured; i++) if (s->valid[i]) idx[k++] = i;
        int third = k / 3; if (third < 1) third = 1;
        double a = 0, b = 0;
        for (int i = 0; i < third; i++) { a += rho(pt_swr(s, idx[i])); b += rho(pt_swr(s, idx[k - 1 - i])); }
        a /= third; b /= third;
        /* a minimum a sáv belsejében, mindkét széle rosszabb -> rezonál */
        int mi = 0;
        for (int i = 0; i < k; i++) if (s->freq[idx[i]] <= st.minf) mi = i;
        double mr = rho(st.minswr), th = 0.03;   /* kb. egy FT-891 lépcső */
        if (mi >= k / 6 && mi <= k - 1 - k / 6 && a - mr >= th && b - mr >= th) st.trend = T_TR_IN;
        else if (b - a <= -th) st.trend = T_TR_UP;
        else if (b - a >= th) st.trend = T_TR_DOWN;
        else st.trend = T_TR_FLAT;
    }
    return st;
}

/* ------------------------------------------------------------------ */
/* Mérésvezérlés                                                       */
/* ------------------------------------------------------------------ */

enum { S_IDLE, S_FREQ, S_TXON, S_MEAS };
enum { RUN_NONE, RUN_SWEEP, RUN_CAL };
enum { V_PLOT, V_SUMMARY, V_CAL };

static int  st = S_IDLE, run_kind = RUN_NONE, view = V_PLOT;
static int  cur_band = 3;            /* 40 m */
static int  queue[MAXBANDS], nqueue, qpos;
static int  sweep_band, cur_i;
static long t_next, t_txstart;
static long cal_freq;
static int  cal_load;                /* melyik terheléssel mérünk */

typedef struct { int load, raw, po; } CalPoint;
static CalPoint cpts[NLOADS];
static int ncpts;

static char status[800];
static int  need_redraw = 1, need_layout = 1;

static void set_status(const char *s) { snprintf(status, sizeof status, "%s", s); need_redraw = 1; }

/* ================================================================== */
/* Rádió réteg: saját FT-891 CAT (native) vagy Hamlib                 */
/* ================================================================== */

static int using_hamlib(void) { return cfg.backend == BK_HAMLIB && !cfg.demo; }

/* ---------------- native (FT-891 CAT) ---------------- */

static struct { int ok; char fa[32], md[32], pc[32], ac[32], os[32]; } saved;
/* Az FT-891 sávonként tárolja a módot és a teljesítményt, ezért minden sáv
 * eredeti beállítását külön elmentjük és visszaállítjuk. */
static struct { int have; long f; char md[32], pc[32]; } bsave[MAXBANDS];

static char mode_code(void)
{
    if (!strcasecmp(cfg.mode, "AM"))   return '5';
    if (!strcasecmp(cfg.mode, "RTTY")) return '6';
    if (!strcasecmp(cfg.mode, "CW"))   return '3';
    return '4';  /* FM */
}

static int nat_open(char *err, size_t n)
{
    char e[300];
    if (cfg.demo || ser_open(cfg.port, cfg.baud, e, sizeof e) == 0) return 0;
    snprintf(err, n, "%s: %s (%s)", T(T_NOPORT), cfg.port, e);
    return -1;
}

static int nat_begin(char *err, size_t n)
{
    char r[32];
    memset(&saved, 0, sizeof saved);
    memset(bsave, 0, sizeof bsave);
    if (cat_get("FA;", r, sizeof r) < 0) { snprintf(err, n, "%s", T(T_NORADIO)); return -1; }
    snprintf(saved.fa, sizeof saved.fa, "%s", r);
    if (cat_get("MD0;", r, sizeof r) == 0) snprintf(saved.md, sizeof saved.md, "%s", r);
    if (cat_get("PC;", r, sizeof r) == 0)  snprintf(saved.pc, sizeof saved.pc, "%s", r);
    if (cat_get("AC;", r, sizeof r) == 0)  snprintf(saved.ac, sizeof saved.ac, "%s", r);
    if (cat_get("OS0;", r, sizeof r) == 0) snprintf(saved.os, sizeof saved.os, "%s", r);
    saved.ok = 1;
    if (saved.ac[0] && saved.ac[4] == '1') cat_set("AC000;");  /* CAT-os külső tuner ki */
    return 0;
}

static int nat_set_freq(long f)
{
    char c[32];
    snprintf(c, sizeof c, "FA%09ld;", f);
    return cat_set(c);
}

static int nat_enter_band(int b, long f)
{
    char c[32], r[32];
    nat_set_freq(f);
    sleep_ms(80);
    if (b >= 0 && !bsave[b].have) {
        bsave[b].f = f;
        bsave[b].md[0] = bsave[b].pc[0] = 0;
        if (cat_get("MD0;", r, sizeof r) == 0) snprintf(bsave[b].md, sizeof bsave[b].md, "%s", r);
        if (cat_get("PC;", r, sizeof r) == 0)  snprintf(bsave[b].pc, sizeof bsave[b].pc, "%s", r);
        bsave[b].have = 1;
    }
    snprintf(c, sizeof c, "MD0%c;", mode_code());
    cat_set(c);
    sleep_ms(100);
    if (mode_code() == '4') cat_set("OS00;");            /* FM: nincs átjátszó-eltolás */
    /* teljesítmény csak a sávra lépés UTÁN, visszaolvasással */
    snprintf(c, sizeof c, "PC%03d;", cfg.power);
    for (int k = 0; k < 3; k++) {
        cat_set(c);
        sleep_ms(50);
        if (cat_get("PC;", r, sizeof r) == 0 && atoi(r + 2) == cfg.power) return 0;
    }
    return -1;
}

static int read_meter(const char *cmd, int *val)
{
    char r[32];
    if (cat_get(cmd, r, sizeof r) < 0 || strlen(r) < 7) return -1;
    *val = atoi(r + 3);
    return 0;
}

static int nat_read(int nr, int *raw, int *po)
{
    int v[5];
    for (int k = 0; k < nr; k++) {
        if (read_meter("RM6;", &v[k]) < 0) return -1;
        if (k < nr - 1) sleep_ms(25);
    }
    if (read_meter("RM5;", po) < 0) return -1;
    qsort(v, nr, sizeof v[0], cmp_int);
    *raw = v[nr / 2];
    return 0;
}

static void nat_restore(void)
{
    if (!saved.ok) return;
    char c[32];
    /* fordított sorrendben: ha két band= sor ugyanarra a rádiósávra esik,
     * az elsőként mentett (eredeti) beállítás íródik vissza utoljára */
    for (int b = MAXBANDS - 1; b >= 0; b--) {
        if (!bsave[b].have) continue;
        nat_set_freq(bsave[b].f);
        sleep_ms(80);
        if (bsave[b].md[0]) { cat_set(bsave[b].md); sleep_ms(80); }
        if (bsave[b].pc[0]) cat_set(bsave[b].pc);
        bsave[b].have = 0;
    }
    if (saved.fa[0]) { cat_set(saved.fa); sleep_ms(80); }
    if (saved.md[0]) { cat_set(saved.md); sleep_ms(80); }
    if (saved.pc[0]) cat_set(saved.pc);
    if (saved.os[0]) cat_set(saved.os);
    if (saved.ac[0] && saved.ac[4] == '1') cat_set(saved.ac);
    (void)c;
    saved.ok = 0;
}

/* ---------------- Hamlib ---------------- */
#ifdef USE_HAMLIB
static RIG *rig;
static struct {
    int ok; freq_t f; rmode_t mode; pbwidth_t width;
    int has_pw; float pw; int has_tuner, tuner; int has_shift; rptr_shift_t shift;
} hsaved;
static struct { int have; freq_t f; rmode_t mode; pbwidth_t width; int has_pw; float pw; } hbsave[MAXBANDS];

static rmode_t hl_mode(void)
{
    rmode_t m = rig_parse_mode(cfg.mode);
    return m == RIG_MODE_NONE ? RIG_MODE_FM : m;
}

static int hl_open(char *err, size_t n)
{
    if (rig) return 0;
    rig_set_debug(RIG_DEBUG_NONE);
    rig = rig_init(cfg.rig_model);
    if (!rig) { snprintf(err, n, "%s %d", T(T_HL_MODEL), cfg.rig_model); return -1; }
    char sp[16];
    snprintf(sp, sizeof sp, "%d", cfg.baud);
    rig_set_conf(rig, rig_token_lookup(rig, "rig_pathname"), cfg.port);
    rig_set_conf(rig, rig_token_lookup(rig, "serial_speed"), sp);
    int r = rig_open(rig);
    if (r != RIG_OK) {
        snprintf(err, n, "%s: %s (%s)", T(T_HL_OPEN), cfg.port, rigerror(r));
        rig_cleanup(rig);
        rig = NULL;
        return -1;
    }
    return 0;
}

static int hl_begin(char *err, size_t n)
{
    value_t v;
    memset(&hsaved, 0, sizeof hsaved);
    memset(hbsave, 0, sizeof hbsave);
    if (!rig_has_get_level(rig, RIG_LEVEL_SWR)) { snprintf(err, n, "%s", T(T_HL_NOSWR)); return -1; }
    if (rig_get_freq(rig, RIG_VFO_CURR, &hsaved.f) != RIG_OK) { snprintf(err, n, "%s", T(T_NORADIO)); return -1; }
    rig_get_mode(rig, RIG_VFO_CURR, &hsaved.mode, &hsaved.width);
    if (rig_has_get_level(rig, RIG_LEVEL_RFPOWER) &&
        rig_get_level(rig, RIG_VFO_CURR, RIG_LEVEL_RFPOWER, &v) == RIG_OK) { hsaved.has_pw = 1; hsaved.pw = v.f; }
    if (rig_has_get_func(rig, RIG_FUNC_TUNER) &&
        rig_get_func(rig, RIG_VFO_CURR, RIG_FUNC_TUNER, &hsaved.tuner) == RIG_OK) {
        hsaved.has_tuner = 1;
        if (hsaved.tuner) rig_set_func(rig, RIG_VFO_CURR, RIG_FUNC_TUNER, 0);
    }
    if (rig_get_rptr_shift(rig, RIG_VFO_CURR, &hsaved.shift) == RIG_OK) hsaved.has_shift = 1;
    hsaved.ok = 1;
    return 0;
}

static int hl_set_freq(long f) { return rig_set_freq(rig, RIG_VFO_CURR, (freq_t)f) == RIG_OK ? 0 : -1; }

static int hl_enter_band(int b, long f)
{
    value_t v;
    hl_set_freq(f);
    sleep_ms(80);
    if (b >= 0 && !hbsave[b].have) {
        hbsave[b].f = f;
        rig_get_mode(rig, RIG_VFO_CURR, &hbsave[b].mode, &hbsave[b].width);
        if (rig_has_get_level(rig, RIG_LEVEL_RFPOWER) &&
            rig_get_level(rig, RIG_VFO_CURR, RIG_LEVEL_RFPOWER, &v) == RIG_OK) { hbsave[b].has_pw = 1; hbsave[b].pw = v.f; }
        hbsave[b].have = 1;
    }
    rmode_t m = hl_mode();
    rig_set_mode(rig, RIG_VFO_CURR, m, RIG_PASSBAND_NORMAL);
    sleep_ms(100);
    if (m == RIG_MODE_FM) rig_set_rptr_shift(rig, RIG_VFO_CURR, RIG_RPT_SHIFT_NONE);

    float p = 0;
    if (rig_mW2power(rig, &p, (unsigned int)cfg.power * 1000, (freq_t)f, m) != RIG_OK || p <= 0) p = cfg.power / 100.0f;
    v.f = p;
    for (int k = 0; k < 3; k++) {
        rig_set_level(rig, RIG_VFO_CURR, RIG_LEVEL_RFPOWER, v);
        sleep_ms(50);
        if (!rig_has_get_level(rig, RIG_LEVEL_RFPOWER)) return 0;   /* nem ellenőrizhető */
        value_t r;
        if (rig_get_level(rig, RIG_VFO_CURR, RIG_LEVEL_RFPOWER, &r) == RIG_OK && fabsf(r.f - p) < 0.03f) return 0;
    }
    return -1;
}

static int cmp_float(const void *a, const void *b)
{
    float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

static int hl_read(int nr, double *swr, int *po)
{
    float sv[5];
    value_t v;
    for (int k = 0; k < nr; k++) {
        if (rig_get_level(rig, RIG_VFO_CURR, RIG_LEVEL_SWR, &v) != RIG_OK) return -1;
        sv[k] = v.f;
        if (k < nr - 1) sleep_ms(25);
    }
    qsort(sv, nr, sizeof sv[0], cmp_float);
    *swr = sv[nr / 2];
    *po = -1;
#ifdef RIG_LEVEL_RFPOWER_METER
    if (rig_has_get_level(rig, RIG_LEVEL_RFPOWER_METER) &&
        rig_get_level(rig, RIG_VFO_CURR, RIG_LEVEL_RFPOWER_METER, &v) == RIG_OK)
        *po = (int)lround(v.f * 255.0);
#endif
    return 0;
}

static void hl_restore(void)
{
    if (!hsaved.ok) return;
    value_t v;
    /* fordított sorrendben: ha két band= sor ugyanarra a rádiósávra esik,
     * az elsőként mentett (eredeti) beállítás íródik vissza utoljára */
    for (int b = MAXBANDS - 1; b >= 0; b--) {
        if (!hbsave[b].have) continue;
        rig_set_freq(rig, RIG_VFO_CURR, hbsave[b].f);
        sleep_ms(80);
        rig_set_mode(rig, RIG_VFO_CURR, hbsave[b].mode, hbsave[b].width);
        sleep_ms(80);
        if (hbsave[b].has_pw) { v.f = hbsave[b].pw; rig_set_level(rig, RIG_VFO_CURR, RIG_LEVEL_RFPOWER, v); }
        hbsave[b].have = 0;
    }
    rig_set_freq(rig, RIG_VFO_CURR, hsaved.f);
    sleep_ms(80);
    rig_set_mode(rig, RIG_VFO_CURR, hsaved.mode, hsaved.width);
    sleep_ms(80);
    if (hsaved.has_pw) { v.f = hsaved.pw; rig_set_level(rig, RIG_VFO_CURR, RIG_LEVEL_RFPOWER, v); }
    if (hsaved.has_shift) rig_set_rptr_shift(rig, RIG_VFO_CURR, hsaved.shift);
    if (hsaved.has_tuner && hsaved.tuner) rig_set_func(rig, RIG_VFO_CURR, RIG_FUNC_TUNER, 1);
    hsaved.ok = 0;
}
#endif

/* ---------------- közös felület ---------------- */

static int radio_open(char *err, size_t n)
{
    if (!using_hamlib()) return nat_open(err, n);
#ifdef USE_HAMLIB
    return hl_open(err, n);
#else
    snprintf(err, n, "%s", T(T_HL_NOTBUILT));
    return -1;
#endif
}

static int radio_begin(char *err, size_t n)
{
#ifdef USE_HAMLIB
    if (using_hamlib()) return hl_begin(err, n);
#endif
    return nat_begin(err, n);
}

static int radio_set_freq(long f)
{
#ifdef USE_HAMLIB
    if (using_hamlib()) return hl_set_freq(f);
#endif
    return nat_set_freq(f);
}

static int radio_enter_band(int b, long f)
{
#ifdef USE_HAMLIB
    if (using_hamlib()) return hl_enter_band(b, f);
#endif
    return nat_enter_band(b, f);
}

/* egy PTT parancs, visszaellenőrzés nélkül */
static int radio_key(int on)
{
#ifdef USE_HAMLIB
    if (using_hamlib())
        return rig_set_ptt(rig, RIG_VFO_CURR, on ? RIG_PTT_ON : RIG_PTT_OFF) == RIG_OK ? 0 : -1;
#endif
    return cat_set(on ? "TX1;" : "TX0;");
}

/* 1 = a rádió szerint (vagy válasz híján feltehetően) nem ad */
static int radio_is_rx(void)
{
#ifdef USE_HAMLIB
    if (using_hamlib()) {
        ptt_t p;                  /* ahol nem olvasható, nem tudjuk ellenőrizni */
        return rig_get_ptt(rig, RIG_VFO_CURR, &p) != RIG_OK || p == RIG_PTT_OFF;
    }
#endif
    char r[32];                   /* TX0 = vétel, TX1 = CAT adás, TX2 = rádió PTT */
    return cat_get("TX;", r, sizeof r) == 0 && !strcmp(r, "TX0;");
}

/* Bekapcsolás: egy parancs. Kikapcsolás: addig ismétli, amíg a rádió
 * vissza nem igazolja; ha nem sikerül, -1, és tx_on bekapcsolva marad. */
static int radio_ptt(int on)
{
    if (on) {
        /* a főciklustól független időkorlát (csak a saját soros portunkon) */
        if (!cfg.demo && !using_hamlib()) plat_tx_guard(TX_WATCHDOG_MS);
        int r = radio_key(1);
        if (r == 0) tx_on = 1;
        return r;
    }
    for (int k = 0; k < 5; k++) {
        radio_key(0);
        if (radio_is_rx()) {
            tx_on = 0;
            plat_tx_guard(0);
            return 0;
        }
        sleep_ms(50);
    }
    return -1;
}

/* Mérés: native -> raw (0-255), swr = -1;  Hamlib -> swr, raw = -1.
 * po: 0-255 skálán, -1 ha a rádió nem adja. */
static int radio_read(int nr, int *raw, double *swr, int *po)
{
#ifdef USE_HAMLIB
    if (using_hamlib()) { *raw = -1; return hl_read(nr, swr, po); }
#endif
    *swr = -1;
    return nat_read(nr, raw, po);
}

static void radio_restore(void)
{
    if (tx_on) radio_ptt(0);
#ifdef USE_HAMLIB
    if (using_hamlib()) { hl_restore(); return; }
#endif
    nat_restore();
}

static void radio_close(void)
{
#ifdef USE_HAMLIB
    if (rig) { rig_close(rig); rig_cleanup(rig); rig = NULL; }
#endif
    ser_close();
}

/* ================================================================== */
/* Mérésvezérlés                                                       */
/* ================================================================== */

static int po_ref;   /* az első érvényes pont PO-ja ebben a futásban */

static void end_run(int aborted, const char *msg)
{
    radio_restore();
    int was_multi = (run_kind == RUN_SWEEP && nqueue > 1);
    st = S_IDLE;
    run_kind = RUN_NONE;
    sim.cal = 0;
    if (tx_on) set_status(T(T_TXSTUCK));    /* minden más üzenetnél fontosabb */
    else if (msg) set_status(msg);
    else set_status(aborted ? T(T_ABORTED) : (was_multi ? T(T_ALLDONE) : T(T_DONE)));
    if (was_multi && !aborted) { view = V_SUMMARY; need_layout = 1; }
    need_redraw = 1;
}

static int begin_run(void)
{
    char err[600];
    if (radio_open(err, sizeof err) < 0 || radio_begin(err, sizeof err) < 0) { set_status(err); return -1; }
    po_ref = -1;
    return 0;
}

static int begin_band(int b)
{
    if (cur[b].have) prev[b] = cur[b];
    Sweep *s = &cur[b];
    memset(s, 0, sizeof *s);
    s->have = 1;
    s->rigswr = using_hamlib();
    s->n = cfg.points;
    for (int i = 0; i < s->n; i++) {
        double f = bands[b].start + (double)(bands[b].stop - bands[b].start) * i / (s->n - 1);
        s->freq[i] = lround(f / 100.0) * 100;
    }
    if (radio_enter_band(b, s->freq[0]) < 0) { end_run(1, T(T_PCERR)); return -1; }
    sweep_band = b;
    cur_band = b;
    cur_i = 0;
    st = S_FREQ;
    t_next = now_ms();
    need_redraw = 1;
    return 0;
}

static void start_sweep(int all)
{
    if (st != S_IDLE) return;
    if (begin_run() < 0) return;
    nqueue = 0;
    if (all) for (int i = 0; i < nbands; i++) queue[nqueue++] = i;
    else queue[nqueue++] = cur_band;
    qpos = 0;
    run_kind = RUN_SWEEP;
    if (view != V_PLOT) { view = V_PLOT; need_layout = 1; }
    begin_band(queue[0]);
}

static void start_cal(int load)
{
    if (st != S_IDLE || using_hamlib()) return;
    if (begin_run() < 0) return;
    run_kind = RUN_CAL;
    cal_load = load;
    cal_freq = lround((bands[cur_band].start + bands[cur_band].stop) / 2.0 / 1000.0) * 1000;
    if (radio_enter_band(cur_band, cal_freq) < 0) { end_run(1, T(T_PCERR)); return; }
    sim.cal = 1;
    sim.cal_swr = loads[load].swr;
    cur_i = 0;
    st = S_FREQ;
    t_next = now_ms();
    need_redraw = 1;
}

static void step_run(void)
{
    if (st == S_IDLE) return;
    long t = now_ms();

    /* biztonsági időkorlát */
    if (tx_on && (plat_tx_guard_fired() || t - t_txstart > TX_WATCHDOG_MS)) {
        radio_ptt(0);
        end_run(1, T(T_TXLIMIT));
        return;
    }
    if (t < t_next) return;

    switch (st) {
    case S_FREQ: {
        long f = run_kind == RUN_CAL ? cal_freq : cur[sweep_band].freq[cur_i];
        if (radio_set_freq(f) < 0) { end_run(1, T(T_CATERR)); return; }
        t_next = t + 60;
        st = S_TXON;
        need_redraw = 1;
        break;
    }
    case S_TXON:
        if (radio_ptt(1) < 0) { radio_ptt(0); end_run(1, T(T_CATERR)); return; }
        t_txstart = now_ms();
        t_next = t_txstart + cfg.settle_ms;
        st = S_MEAS;
        need_redraw = 1;
        break;

    case S_MEAS: {
        int raw = -1, po = -1;
        double sw = -1;
        int ok = radio_read(run_kind == RUN_CAL ? 5 : 3, &raw, &sw, &po) == 0;
        if (radio_ptt(0) < 0) { end_run(1, NULL); return; }
        if (!ok) { end_run(1, T(T_CATERR)); return; }

        /* biztonság: váratlanul nagy kimenő teljesítmény -> leállás */
        if (po >= PO_MIN) {
            if (po_ref < 0) po_ref = po;
            else if (po > 2 * po_ref + 10) { end_run(1, T(T_POHIGH)); return; }
        }

        if (run_kind == RUN_CAL) {
            char msg[300], lbl[120];
            if (po >= 0 && po < PO_MIN) { end_run(0, T(T_CAL_NOPO)); return; }
            int k;
            for (k = 0; k < ncpts; k++) if (cpts[k].load == cal_load) break;
            if (k == ncpts) ncpts++;
            cpts[k] = (CalPoint){ cal_load, raw, po };
            load_label(cal_load, lbl, sizeof lbl);
            snprintf(msg, sizeof msg, "%s: %s -> %s %d", T(T_CAL_GOT), lbl, T(T_RAW), raw);
            end_run(0, msg);
            return;
        }

        Sweep *s = &cur[sweep_band];
        s->raw[cur_i] = raw;
        s->swr[cur_i] = sw;
        s->po[cur_i] = po;
        s->valid[cur_i] = po >= 0 ? (po >= PO_MIN) : (sw > 0 || raw >= 0);
        s->measured = cur_i + 1;
        cur_i++;
        need_redraw = 1;

        if (cur_i >= s->n) {
            qpos++;
            if (qpos >= nqueue) { end_run(0, NULL); return; }
            if (begin_band(queue[qpos]) < 0) return;
            t_next = now_ms() + cfg.off_ms;
            return;
        }
        t_next = now_ms() + cfg.off_ms;
        st = S_FREQ;
        break;
    }
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Kalibráció mentése                                                  */
/* ------------------------------------------------------------------ */

static void save_calibration(void)
{
    /* SWR-értékenként átlagolt nyers érték */
    double sw[NLOADS]; double rs[NLOADS]; int cnt[NLOADS], ng = 0;
    for (int i = 0; i < ncpts; i++) {
        double s = loads[cpts[i].load].swr;
        int g;
        for (g = 0; g < ng; g++) if (sw[g] == s) break;
        if (g == ng) { sw[ng] = s; rs[ng] = 0; cnt[ng] = 0; ng++; }
        rs[g] += cpts[i].raw; cnt[g]++;
    }
    int has_mismatch = 0;
    for (int g = 0; g < ng; g++) { rs[g] /= cnt[g]; if (sw[g] > 1.0) has_mismatch = 1; }
    if (!has_mismatch) { set_status(T(T_CAL_NEED)); return; }

    /* rendezés SWR szerint */
    for (int a = 0; a < ng; a++)
        for (int b = a + 1; b < ng; b++)
            if (sw[b] < sw[a]) {
                double t1 = sw[a]; sw[a] = sw[b]; sw[b] = t1;
                double t2 = rs[a]; rs[a] = rs[b]; rs[b] = t2;
            }

    int r[MAXCAL]; double s[MAXCAL]; int n = 0;
    if (sw[0] > 1.0) { r[n] = 0; s[n] = 1.0; n++; }
    for (int g = 0; g < ng; g++) {
        int rv = (int)lround(rs[g]);
        if (n > 0 && rv <= r[n-1]) { set_status(T(T_CAL_ORDER)); return; }
        r[n] = rv; s[n] = sw[g]; n++;
    }
    if (r[n-1] < 255) {          /* felső vég: egyenes folytatás, legalább +0,5 */
        double slope = n >= 2 ? (s[n-1] - s[n-2]) / (double)(r[n-1] - r[n-2]) : 0.05;
        double top = s[n-1] + slope * (255 - r[n-1]);
        if (top < s[n-1] + 0.5) top = s[n-1] + 0.5;
        if (top > 50) top = 50;
        r[n] = 255; s[n] = top; n++;
    }

    memcpy(cal_raw, r, sizeof(int) * n);
    memcpy(cal_swr, s, sizeof(double) * n);
    ncal = n;
    cal_is_user = 1;
    if (write_cal_to_config(r, s, n) < 0) set_status(T(T_SAVEFAIL));
    else set_status(T(cfg.demo ? T_CAL_DEMO : T_CAL_SAVED));
    need_redraw = 1;
}

static void reset_calibration(void)
{
    cal_defaults();
    write_cal_to_config(NULL, NULL, 0);
    set_status(T(cfg.demo ? T_CAL_DEMO : T_CAL_RESET));
}

/* ------------------------------------------------------------------ */
/* CSV                                                                 */
/* ------------------------------------------------------------------ */

static void csv_write_band(FILE *f, int b)
{
    Sweep *s = &cur[b];
    for (int i = 0; i < s->measured; i++)
        fprintf(f, "%s,%ld,%.2f,%d,%d,%d\n", bands[b].name, s->freq[i],
                pt_swr(s, i), s->raw[i], s->po[i], s->valid[i]);
}

static void save_csv(void)
{
    char path[700], ts[32], msg[800];
    time_t tt = time(NULL);
    strftime(ts, sizeof ts, "%Y%m%d_%H%M%S", localtime(&tt));
    char home[500];
    plat_docs_dir(home, sizeof home);
    if (view == V_SUMMARY) snprintf(path, sizeof path, "%s" PATH_SEP "swrnext_all_%s.csv", home, ts);
    else snprintf(path, sizeof path, "%s" PATH_SEP "swrnext_%sm_%s.csv", home, bands[cur_band].name, ts);

    FILE *f = fopen(path, "w");
    if (!f) { snprintf(msg, sizeof msg, "%s %s", T(T_SAVEFAIL), path); set_status(msg); return; }
    fprintf(f, "band,freq_hz,swr,raw,po_raw,valid\n");
    if (view == V_SUMMARY) { for (int b = 0; b < nbands; b++) if (cur[b].have) csv_write_band(f, b); }
    else csv_write_band(f, cur_band);
    fclose(f);
    snprintf(msg, sizeof msg, "%s %s", T(T_SAVED), path);
    set_status(msg);
}

/* ------------------------------------------------------------------ */
/* Grafika – műszerfal stílus                                          */
/* ------------------------------------------------------------------ */

static int      ww = 1120, wh = 720;
static int      font_asc = 12, font_b_asc = 16;
static int      hover_x = -1;

enum { C_BG, C_PANEL, C_BEZ_HI, C_BEZ_LO, C_FG, C_DIM, C_SCOPE, C_GRID, C_GRID2,
       C_KEY, C_KEY_HI, C_KEY_LO, C_KEY_SEL, C_KEY_DIS, C_KEY_GO, C_KEY_STOP,
       C_GREEN, C_YELLOW, C_ORANGE, C_RED, C_AMBER, C_BLUE, C_PREV, C_ROWALT,
       C_UNC, C_SEGOFF, C_LEDOFF, C_NCOL };
static const char *colname[C_NCOL] = {
    "#111316", "#1a1e23", "#3a424b", "#08090b", "#d8dde3", "#7d8792",
    "#0b120e", "#18261d", "#22382a",
    "#2a3036", "#434c55", "#0e1013", "#3a4552", "#1d2125", "#1f4a2c", "#5a2224",
    "#3fdc6a", "#ffd23f", "#ff9a2e", "#ff4a3d", "#ffb000", "#4aa3ff", "#56616b", "#1f242a",
    "#16241c", "#1d2227", "#2a2f34" };

typedef struct { int x, y, w, h, id; } Button;
#define MAXBTN 64
static Button btn[MAXBTN];
static int    nbtn;
enum { B_MEASURE = 100, B_ALL, B_STOP, B_VIEW, B_CALIB, B_CSV, B_CLEAR, B_LANG,
       B_CAL_SAVE = 150, B_CAL_CLEAR, B_CAL_DEFAULT, B_LOAD = 200 };

/* elrendezés: felső sáv, bal sávválasztó, középső panel, jobb műszer, alsó gombsor */
static int sb_x, sb_y, sb_w, sb_h;    /* sávválasztó panel */
static int cx0, cy0, cx1, cy1;        /* középső panel */
static int rx0, ry0, rx1, ry1;        /* jobb műszerpanel */
static int px0, px1, py0, py1;        /* grafikon (szkóp) területe */
static int row_y0, row_h, row_x0, row_x1;   /* összesítő sorai */

static void draw_text(int x, int y, const char *s) { gfx_text(FONT_NORMAL, x, y, s); }
static int  text_w(const char *s) { return gfx_text_w(FONT_NORMAL, s); }
static void draw_bold(int x, int y, const char *s) { gfx_text(FONT_BOLD, x, y, s); }
static int  bold_w(const char *s) { return gfx_text_w(FONT_BOLD, s); }

static void fg(int c) { gfx_color(c); }
static void lw(int w) { gfx_lw(w); }

/* ---- alapelemek ---- */

/* panel bemélyedő kerettel és felirattal */
static void draw_panel(int x0, int y0, int x1, int y1, const char *title)
{
    fg(C_PANEL);
    gfx_fill_rect(x0, y0, x1 - x0, y1 - y0);
    lw(1);
    fg(C_BEZ_LO);
    gfx_line(x0, y0, x1 - 1, y0);
    gfx_line(x0, y0, x0, y1 - 1);
    fg(C_BEZ_HI);
    gfx_line(x0, y1 - 1, x1 - 1, y1 - 1);
    gfx_line(x1 - 1, y0, x1 - 1, y1 - 1);
    if (title && *title) {
        fg(C_DIM);
        draw_text(x0 + 12, y0 + font_asc + 8, title);
    }
}

/* kidomborodó gomb, opcionális LED-del */
static void draw_key(int x, int y, int w, int h, int face, int enabled, const char *lbl, int led, int center)
{
    fg(enabled ? face : C_KEY_DIS);
    gfx_fill_rect(x, y, w, h);
    lw(1);
    fg(enabled ? C_KEY_HI : C_KEY_DIS);
    gfx_line(x, y, x + w - 1, y);
    gfx_line(x, y, x, y + h - 1);
    fg(C_KEY_LO);
    gfx_line(x, y + h - 1, x + w - 1, y + h - 1);
    gfx_line(x + w - 1, y, x + w - 1, y + h - 1);
    gfx_line(x + 1, y + h, x + w, y + h);   /* árnyék */
    int tx = center ? x + (w - text_w(lbl)) / 2 : x + 12;
    if (led >= 0) {
        fg(led);
        gfx_fill_rect(x + 9, y + h / 2 - 2, 9, 5);
        if (center) tx += 8; else tx = x + 26;
    }
    fg(enabled ? C_FG : C_DIM);
    draw_text(tx, y + (h + font_asc) / 2 - 1, lbl);
}

/* LED-es állapotjelző a felső sávban */
static int draw_indicator(int x, int y, const char *lbl, int on, int color)
{
    fg(on ? color : C_LEDOFF);
    gfx_fill_ellipse(x, y - 9, 10, 10);
    fg(on ? C_FG : C_DIM);
    draw_text(x + 15, y, lbl);
    return 15 + text_w(lbl) + 18;
}

/* ---- 7-szegmenses kijelző ---- */

static void seg_rect(int x, int y, int w, int h) { gfx_fill_rect(x, y, w, h); }

/* egy számjegy; bits: a b c d e f g */
static void seg_digit(int x, int y, int w, int h, int bits, int color)
{
    int t = w / 5; if (t < 3) t = 3;
    int hh = h / 2;
    struct { int x, y, w, h; } sg[7] = {
        { x + t,     y,              w - 2 * t, t },          /* a */
        { x + w - t, y + t,          t,         hh - t - 1 }, /* b */
        { x + w - t, y + hh + 1,     t,         hh - t - 1 }, /* c */
        { x + t,     y + h - t,      w - 2 * t, t },          /* d */
        { x,         y + hh + 1,     t,         hh - t - 1 }, /* e */
        { x,         y + t,          t,         hh - t - 1 }, /* f */
        { x + t,     y + hh - t / 2, w - 2 * t, t },          /* g */
    };
    for (int i = 0; i < 7; i++) {
        fg((bits >> (6 - i)) & 1 ? color : C_SEGOFF);
        seg_rect(sg[i].x + 1, sg[i].y + 1, sg[i].w - 2 > 0 ? sg[i].w - 2 : 1, sg[i].h - 2 > 0 ? sg[i].h - 2 : 1);
    }
}

static int seg_bits(char c)
{
    static const int dig[10] = { 0x7E, 0x30, 0x6D, 0x79, 0x33, 0x5B, 0x5F, 0x70, 0x7F, 0x7B };
    if (c >= '0' && c <= '9') return dig[c - '0'];
    if (c == '-') return 0x01;
    return 0;
}

/* szöveg 7-szegmenssel; '.' kis pont; visszaadja a szélességet */
static int seg_string(int x, int y, int w, int h, const char *s, int color)
{
    int x0 = x;
    for (; *s; s++) {
        if (*s == '.') {
            fg(color);
            seg_rect(x, y + h - w / 5, w / 5, w / 5);
            x += w / 5 + w / 4;
        } else {
            seg_digit(x, y, w, h, seg_bits(*s), color);
            x += w + w / 4;
        }
    }
    return x - x0;
}

/* ---- mutatós SWR-mérő ---- */

static double meter_frac(double swr)
{
    if (swr < 1.0) swr = 1.0;
    double v = log(swr) / log(SWR_TOP);
    return v > 1.0 ? 1.0 : v;
}

static void meter_point(int cx, int cy, int r, double frac, int *x, int *y)
{
    double a = (150.0 - frac * 120.0) * M_PI / 180.0;
    *x = cx + (int)lround(r * cos(a));
    *y = cy - (int)lround(r * sin(a));
}

static void draw_meter(int cx, int cy, int r, double swr, int live)
{
    /* színes skálaív */
    static const double lim[] = { 1.0, 1.5, 2.0, 3.0, SWR_TOP };
    static const int    lc[]  = { C_GREEN, C_YELLOW, C_ORANGE, C_RED };
    gfx_lw(6);
    for (int i = 0; i < 4; i++) {
        double a0 = 150.0 - meter_frac(lim[i]) * 120.0;
        double a1 = 150.0 - meter_frac(lim[i + 1]) * 120.0;
        fg(lc[i]);
        gfx_arc(cx - r, cy - r, 2 * r, 2 * r, (int)(a1 * 64), (int)((a0 - a1) * 64));
    }
    /* osztások és feliratok */
    static const double tk[] = { 1.0, 1.5, 2.0, 3.0, 4.0, SWR_TOP };
    static const char *tl[]  = { "1", "1.5", "2", "3", "4", "5+" };
    lw(1);
    for (double m = 1.1; m < SWR_TOP; m += (m < 2.0 ? 0.1 : 0.5)) {   /* apró osztások */
        int x0, y0, x1, y1;
        meter_point(cx, cy, r - 7, meter_frac(m), &x0, &y0);
        meter_point(cx, cy, r - 3, meter_frac(m), &x1, &y1);
        fg(C_DIM);
        gfx_line(x0, y0, x1, y1);
    }
    lw(2);
    for (int i = 0; i < 6; i++) {
        int x0, y0, x1, y1, lx, ly;
        double f = meter_frac(tk[i]);
        meter_point(cx, cy, r - 12, f, &x0, &y0);
        meter_point(cx, cy, r - 3, f, &x1, &y1);
        fg(C_FG);
        gfx_line(x0, y0, x1, y1);
        meter_point(cx, cy, r - 26, f, &lx, &ly);
        fg(C_DIM);
        draw_text(lx - text_w(tl[i]) / 2, ly + font_asc / 2, tl[i]);
    }
    /* mutató */
    if (swr > 0) {
        int nx, ny;
        meter_point(cx, cy, r - 6, meter_frac(swr), &nx, &ny);
        gfx_lw_round(2);
        fg(live ? C_AMBER : C_FG);
        gfx_line(cx, cy, nx, ny);
    }
    fg(C_KEY_HI);
    gfx_fill_ellipse(cx - 6, cy - 6, 12, 12);
    lw(1);
}

/* ---- gombok ---- */

static const char *btn_label(int id, char *buf, size_t n)
{
    if (id < 100) { snprintf(buf, n, "%.7s m", bands[id].name); return buf; }
    if (id >= B_LOAD) { load_label(id - B_LOAD, buf, n); return buf; }
    switch (id) {
    case B_MEASURE: return T(T_MEASURE);
    case B_ALL:     return T(T_ALL);
    case B_STOP:    return T(T_STOP);
    case B_VIEW:    return view == V_SUMMARY ? T(T_GRAPH) : T(T_SUMMARY);
    case B_CALIB:   return view == V_CAL ? T(T_GRAPH) : T(T_CALIB);
    case B_CSV:     return T(T_CSV);
    case B_CLEAR:   return T(T_CLEARPREV);
    case B_LANG:    return T(T_LANG);
    case B_CAL_SAVE:    return T(T_CAL_SAVE);
    case B_CAL_CLEAR:   return T(T_CAL_CLEAR);
    case B_CAL_DEFAULT: return T(T_CAL_DEFAULT);
    }
    return "?";
}

static void add_btn(int x, int y, int w, int h, int id)
{
    if (nbtn < MAXBTN) btn[nbtn++] = (Button){ x, y, w, h, id };
}

#define TOP_H   46
#define SIDE_W  112
#define RIGHT_W 268
#define CTRL_H  36

static void layout(void)
{
    char buf[160];
    nbtn = 0;

    /* sávválasztó */
    sb_x = 12; sb_y = TOP_H + 10; sb_w = SIDE_W; sb_h = wh - TOP_H - CTRL_H - 54 - sb_y + TOP_H;
    int kh = 30, gap = 6;
    int avail = (wh - CTRL_H - 46) - (sb_y + 32);
    if (nbands * (kh + gap) > avail) { kh = avail / nbands - gap; if (kh < 20) kh = 20; }
    for (int i = 0; i < nbands; i++)
        add_btn(sb_x + 10, sb_y + 32 + i * (kh + gap), sb_w - 20, kh, i);

    /* paneleket */
    cx0 = sb_x + sb_w + 10; cx1 = ww - RIGHT_W - 22;
    cy0 = TOP_H + 10;       cy1 = wh - CTRL_H - 40;
    rx0 = cx1 + 10; rx1 = ww - 12; ry0 = cy0; ry1 = cy1;
    sb_h = cy1 - sb_y;
    px0 = cx0 + 60; px1 = cx1 - 16; py0 = cy0 + 54; py1 = cy1 - 42;

    /* alsó gombsor */
    int x = 12, y = wh - CTRL_H - 28;
    int ids[] = { B_MEASURE, B_ALL, B_STOP, 0, B_VIEW, B_CALIB, B_CSV, B_CLEAR };
    for (int i = 0; i < 8; i++) {
        if (!ids[i]) { x += 14; continue; }
        int w = text_w(btn_label(ids[i], buf, sizeof buf)) + 30;
        if (ids[i] == B_VIEW || ids[i] == B_CALIB) {
            int w2 = text_w(ids[i] == B_VIEW ? T(T_SUMMARY) : T(T_CALIB)) + 30, w3 = text_w(T(T_GRAPH)) + 30;
            w = w2 > w3 ? w2 : w3;
        }
        if (ids[i] == B_MEASURE && w < 110) w = 110;
        add_btn(x, y, w, CTRL_H, ids[i]);
        x += w + 8;
    }
    int lwid = text_w(T(T_LANG)) + 30;
    add_btn(ww - 12 - lwid, y, lwid, CTRL_H, B_LANG);

    /* kalibráló nézet gombjai a középső panelben */
    if (view == V_CAL) {
        int lh = font_asc + 10;
        int by = cy0 + 40 + 5 * lh;
        int bw = 0;
        for (int i = 0; i < NLOADS; i++) {
            int w = text_w(btn_label(B_LOAD + i, buf, sizeof buf)) + 46;
            if (w > bw) bw = w;
        }
        int bh = 26;
        if (by + NLOADS * (bh + 6) > cy1 - 50) bh = (cy1 - 50 - by) / NLOADS - 6;
        for (int i = 0; i < NLOADS; i++) add_btn(cx0 + 16, by + i * (bh + 6), bw, bh, B_LOAD + i);
        int yb = cy1 - 44; x = cx0 + 16;
        int cids[] = { B_CAL_SAVE, B_CAL_CLEAR, B_CAL_DEFAULT };
        for (int i = 0; i < 3; i++) {
            int w = text_w(btn_label(cids[i], buf, sizeof buf)) + 30;
            add_btn(x, yb, w, 30, cids[i]);
            x += w + 8;
        }
    }
}

static int any_data(void)
{
    for (int b = 0; b < nbands; b++) if (cur[b].have && cur[b].measured) return 1;
    return 0;
}

static int btn_enabled(int id)
{
    int running = (st != S_IDLE);
    if (id == B_STOP) return running;
    if (running) return 0;
    if (id == B_CSV) return view == V_SUMMARY ? any_data() : (cur[cur_band].have && cur[cur_band].measured > 0);
    if (id == B_CLEAR) return view == V_PLOT && prev[cur_band].have;
    if (id == B_CALIB) return view == V_CAL || !using_hamlib();
    if (id >= B_LOAD) return !using_hamlib();
    if (id == B_CAL_SAVE) return ncpts > 0;
    if (id == B_CAL_CLEAR) return ncpts > 0;
    if (id == B_CAL_DEFAULT) return cal_is_user;
    return 1;
}

static int fx(long f)
{
    Band *b = &bands[cur_band];
    return px0 + (int)((double)(f - b->start) / (b->stop - b->start) * (px1 - px0));
}

static int fy(double s)
{
    if (s < 1.0) s = 1.0;
    if (s > SWR_TOP) s = SWR_TOP;
    double frac = log(s) / log(SWR_TOP);
    return py1 - (int)(frac * (py1 - py0));
}

static int swr_col(double s)
{
    if (s < 1.5) return C_GREEN;
    if (s < 2.0) return C_YELLOW;
    if (s < 3.0) return C_ORANGE;
    return C_RED;
}

static void draw_button(Button *b)
{
    char buf[160];
    int en = btn_enabled(b->id);
    int face = C_KEY, led = -1, center = 1;
    const char *lbl = btn_label(b->id, buf, sizeof buf);

    if (b->id < 100) {                         /* sávgomb: LED = legjobb SWR színe */
        Stats sv = get_stats(&cur[b->id]);
        led = sv.ok ? swr_col(sv.minswr) : C_LEDOFF;
        if (b->id == cur_band) face = C_KEY_SEL;
        if (st != S_IDLE && run_kind == RUN_SWEEP && b->id == sweep_band) led = tx_on ? C_RED : C_AMBER;
        center = 0;
        en = en || b->id == cur_band;
    } else if (b->id == B_MEASURE || b->id == B_ALL) {
        face = C_KEY_GO;
    } else if (b->id == B_STOP) {
        face = C_KEY_STOP;
    } else if ((b->id == B_VIEW && view == V_SUMMARY) || (b->id == B_CALIB && view == V_CAL)) {
        face = C_KEY_SEL;
    } else if (b->id >= B_LOAD) {
        center = 0;
        led = C_LEDOFF;
        for (int i = 0; i < ncpts; i++) if (b->id == B_LOAD + cpts[i].load) led = C_GREEN;
        if (st != S_IDLE && run_kind == RUN_CAL && b->id == B_LOAD + cal_load) led = C_RED;
    }
    draw_key(b->x, b->y, b->w, b->h, face, en, lbl, led, center);
}

/* a mérő felbontása: a nyers érték ±½ lépcső tartománya SWR-ben */
static void step_range(int raw, double *lo, double *hi)
{
    int h = cfg.meter_step / 2;
    int r0 = raw - h < 0 ? 0 : raw - h, r1 = raw + h > 255 ? 255 : raw + h;
    *lo = raw_to_swr(r0);
    *hi = raw_to_swr(r1);
}

static void draw_curve_line(const Sweep *s, int is_prev)
{
    int lx = 0, ly = 0, have = 0;
    double lsw = 0;
    for (int i = 0; i < s->measured; i++) {
        if (!s->valid[i]) { have = 0; continue; }
        double sw = pt_swr(s, i);
        int x = fx(s->freq[i]), y = fy(sw);
        if (have) {
            fg(is_prev ? C_PREV : swr_col((sw + lsw) / 2));
            gfx_lw_round(is_prev ? 1 : 2);
            gfx_line(lx, ly, x, y);
        }
        if (!is_prev) {
            fg(swr_col(sw));
            gfx_fill_rect(x - 2, y - 2, 5, 5);
        }
        lx = x; ly = y; lsw = sw; have = 1;
    }
    lw(1);
}

static void draw_curve_steps(const Sweep *s, int is_prev)
{
    int n = s->measured;
    int xl[MAXPTS], xr[MAXPTS];
    for (int i = 0; i < n; i++) {
        int x = fx(s->freq[i]);
        xl[i] = (i > 0 && s->valid[i-1]) ? (fx(s->freq[i-1]) + x) / 2 : x - 3;
        xr[i] = (i < n - 1 && s->valid[i+1]) ? (fx(s->freq[i+1]) + x) / 2 : x + 3;
    }
    if (!is_prev && !s->rigswr) {
        fg(C_UNC);
        for (int i = 0; i < n; i++) {
            if (!s->valid[i]) continue;
            double lo, hi;
            step_range(s->raw[i], &lo, &hi);
            int y0 = fy(hi), y1 = fy(lo);
            gfx_fill_rect(xl[i], y0, xr[i] - xl[i] + 1, y1 - y0 + 1);
        }
    }
    lw(is_prev ? 1 : 2);
    int ly = 0, have = 0;
    for (int i = 0; i < n; i++) {
        if (!s->valid[i]) { have = 0; continue; }
        double sw = pt_swr(s, i);
        int y = fy(sw);
        fg(is_prev ? C_PREV : swr_col(sw));
        if (have && ly != y) gfx_line(xl[i], ly, xl[i], y);
        gfx_line(xl[i], y, xr[i], y);
        if (!is_prev) gfx_fill_rect(fx(s->freq[i]) - 2, y - 2, 5, 5);
        ly = y; have = 1;
    }
    lw(1);
}

static void draw_curve(const Sweep *s, int is_prev)
{
    if (sweep_steps(s)) draw_curve_steps(s, is_prev);
    else draw_curve_line(s, is_prev);
}

static void fmt_bw(char *buf, size_t n, int has, double lo, double hi)
{
    if (has) snprintf(buf, n, "%.3f–%.3f (%.0f kHz)", lo / 1e6, hi / 1e6, (hi - lo) / 1e3);
    else snprintf(buf, n, "–");
}

/* ---- középső panel: grafikon ---- */

static void draw_plot(void)
{
    char s[400];
    Band *b = &bands[cur_band];
    Sweep *cs = &cur[cur_band], *ps = &prev[cur_band];

    char bk[40];
    if (using_hamlib()) snprintf(bk, sizeof bk, "Hamlib #%d", cfg.rig_model);
    else snprintf(bk, sizeof bk, "FT-891 CAT");
    snprintf(s, sizeof s, "%.7s m   ·   %.3f–%.3f MHz   ·   %d W %s   ·   %d %s   ·   %s",
             b->name, b->start / 1e6, b->stop / 1e6, cfg.power, cfg.mode, cfg.points, T(T_POINTS), bk);
    draw_panel(cx0, cy0, cx1, cy1, NULL);
    fg(C_FG);
    draw_bold(cx0 + 14, cy0 + font_b_asc + 8, s);

    /* szkóp háttér, bemélyedő kerettel */
    fg(C_SCOPE);
    gfx_fill_rect(px0, py0, px1 - px0, py1 - py0);
    fg(C_BEZ_LO);
    gfx_rect(px0 - 1, py0 - 1, px1 - px0 + 1, py1 - py0 + 1);

    static const double gl[] = { 1.0, 1.2, 1.5, 2.0, 3.0, 4.0, 5.0 };
    for (int i = 0; i < 7; i++) {
        int y = fy(gl[i]);
        fg(gl[i] == 1.5 ? C_GREEN : gl[i] == 2.0 ? C_YELLOW : C_GRID);
        if (gl[i] == 1.5 || gl[i] == 2.0)
            gfx_dash();
        gfx_line(px0, y, px1, y);
        lw(1);
        fg(C_DIM);
        snprintf(s, sizeof s, gl[i] >= SWR_TOP ? "%.0f+" : "%.1f", gl[i]);
        draw_text(px0 - 10 - text_w(s), y + font_asc / 2 - 1, s);
    }

    long span = b->stop - b->start;
    static const long steps[] = { 1000, 2000, 2500, 5000, 10000, 20000, 25000,
                                  50000, 100000, 200000, 250000, 500000, 1000000 };
    long step = steps[12];
    for (int i = 0; i < 13; i++) if (span / steps[i] <= 10) { step = steps[i]; break; }
    long f0 = ((b->start + step - 1) / step) * step;
    for (long f = f0; f <= b->stop; f += step) {
        int x = fx(f);
        fg(C_GRID);
        gfx_line(x, py0, x, py1);
        fg(C_DIM);
        snprintf(s, sizeof s, step >= 100000 ? "%.1f" : (step >= 10000 ? "%.2f" : "%.3f"), f / 1e6);
        draw_text(x - text_w(s) / 2, py1 + font_asc + 8, s);
    }
    fg(C_DIM);
    draw_text(px1 - text_w("MHz"), py1 + 2 * font_asc + 14, "MHz");
    draw_text(px0 - 10 - text_w("SWR"), py0 - 12, "SWR");

    if (ps->have) {
        draw_curve(ps, 1);
        fg(C_PREV);
        draw_text(px1 - text_w(T(T_PREV)) - 8, py1 - 8, T(T_PREV));
    }
    if (cs->have) draw_curve(cs, 0);
    if (cs->have && sweep_steps(cs) && !cs->rigswr) {
        fg(C_DIM);
        draw_text(px0 + 8, py1 - 8, T(T_UNC));
    }

    /* mérési kurzor */
    if (st != S_IDLE && run_kind == RUN_SWEEP && sweep_band == cur_band && cur_i < cs->n) {
        int x = fx(cs->freq[cur_i]);
        fg(tx_on ? C_RED : C_AMBER);
        gfx_line(x, py0, x, py1);
    }

    /* egér alatti pont */
    if (hover_x >= px0 && hover_x <= px1 && cs->have && cs->measured > 0) {
        int best = -1, bd = 1 << 30;
        for (int i = 0; i < cs->measured; i++) {
            int d = abs(fx(cs->freq[i]) - hover_x);
            if (d < bd) { bd = d; best = i; }
        }
        if (best >= 0 && bd < 30) {
            int x = fx(cs->freq[best]);
            fg(C_DIM);
            gfx_dash();
            gfx_line(x, py0, x, py1);
            lw(1);
            double sw = pt_swr(cs, best);
            if (cs->valid[best] && cs->rigswr)
                snprintf(s, sizeof s, "%.4f MHz   SWR %s%.2f", cs->freq[best] / 1e6, sw >= SWR_TOP ? ">" : "", sw);
            else if (cs->valid[best]) {
                double lo, hi;
                step_range(cs->raw[best], &lo, &hi);
                snprintf(s, sizeof s, "%.4f MHz   SWR %s%.2f (%.2f–%.2f)   %s %d, PO %d", cs->freq[best] / 1e6,
                         sw >= SWR_TOP ? ">" : "", sw, lo, hi, T(T_RAW), cs->raw[best], cs->po[best]);
            } else snprintf(s, sizeof s, "%.4f MHz   %s", cs->freq[best] / 1e6, T(T_NOTX));
            int tw = text_w(s), tx = x + 10;
            if (tx + tw > px1 - 6) tx = x - 10 - tw;
            fg(C_PANEL);
            gfx_fill_rect(tx - 6, py0 + 6, tw + 12, font_asc + 10);
            fg(C_FG);
            draw_text(tx, py0 + font_asc + 10, s);
        }
    }
}

/* ---- középső panel: összesítő ---- */

static void draw_summary(void)
{
    static const int cols[] = { T_COL_BAND, T_COL_BEST, T_COL_FREQ, T_COL_BW2, T_COL_BW15, T_COL_TREND };
    char cell[MAXBANDS][6][80];
    Stats sv[MAXBANDS];
    int cw[6];
    int x0 = cx0 + 18;
    row_x0 = cx0 + 8; row_x1 = cx1 - 8;

    /* cellák és oszlopszélességek */
    for (int c = 0; c < 6; c++) cw[c] = text_w(T(cols[c]));
    for (int b = 0; b < nbands; b++) {
        sv[b] = get_stats(&cur[b]);
        snprintf(cell[b][0], 80, "%.7s m", bands[b].name);
        for (int c = 1; c < 6; c++) cell[b][c][0] = 0;
        if (!sv[b].ok) snprintf(cell[b][1], 80, "%s", cur[b].have ? T(T_NODATA) : "–");
        else {
            snprintf(cell[b][1], 80, "%s%.2f", sv[b].minswr >= SWR_TOP ? ">" : "", sv[b].minswr);
            snprintf(cell[b][2], 80, "%.3f", sv[b].minf / 1e6);
            fmt_bw(cell[b][3], 80, sv[b].has2, sv[b].lo2, sv[b].hi2);
            fmt_bw(cell[b][4], 80, sv[b].has15, sv[b].lo15, sv[b].hi15);
            snprintf(cell[b][5], 80, "%s", sv[b].trend ? T(sv[b].trend) : "–");
        }
        for (int c = 0; c < 6; c++) {
            int w = (c == 1 && sv[b].ok) ? bold_w(cell[b][c]) : text_w(cell[b][c]);
            if (c == 0) w += 16;
            if (w > cw[c]) cw[c] = w;
        }
    }
    int total = 0;
    for (int c = 0; c < 6; c++) total += cw[c];
    int gap = (cx1 - cx0 - 36 - total) / 5;
    if (gap > 40) gap = 40;
    if (gap < 8) gap = 8;
    int colx[6];
    colx[0] = x0;
    for (int c = 1; c < 6; c++) colx[c] = colx[c-1] + cw[c-1] + gap;

    draw_panel(cx0, cy0, cx1, cy1, NULL);
    fg(C_FG);
    draw_bold(cx0 + 14, cy0 + font_b_asc + 8, T(T_SUM_TITLE));
    fg(C_DIM);
    draw_text(cx1 - 14 - text_w(T(T_SUM_HINT)), cy0 + font_b_asc + 8, T(T_SUM_HINT));

    row_h = font_asc + 14;
    int y = cy0 + 40 + font_asc;
    fg(C_DIM);
    for (int c = 0; c < 6; c++) draw_text(colx[c], y, T(cols[c]));
    fg(C_BEZ_HI);
    gfx_line(row_x0, y + 8, row_x1, y + 8);
    row_y0 = y + 10;

    for (int b = 0; b < nbands; b++) {
        int ry = row_y0 + b * row_h;
        if (ry + row_h > cy1 - 40) break;
        if (b % 2) { fg(C_ROWALT); gfx_fill_rect(row_x0, ry, row_x1 - row_x0, row_h); }
        if (b == cur_band) { fg(C_AMBER); gfx_fill_rect(row_x0, ry, 3, row_h); }
        int ty = ry + row_h - 8;
        fg(sv[b].ok ? swr_col(sv[b].minswr) : C_LEDOFF);
        gfx_fill_rect(colx[0], ty - font_asc / 2 - 2, 8, 5);
        fg(C_FG);
        draw_text(colx[0] + 16, ty, cell[b][0]);
        if (!sv[b].ok) { fg(C_DIM); draw_text(colx[1], ty, cell[b][1]); continue; }
        fg(swr_col(sv[b].minswr));
        draw_bold(colx[1], ty, cell[b][1]);
        fg(C_FG);
        for (int c = 2; c < 5; c++) draw_text(colx[c], ty, cell[b][c]);
        fg(sv[b].trend == T_TR_FLAT ? C_DIM : sv[b].trend == T_TR_IN ? C_GREEN : C_AMBER);
        draw_text(colx[5], ty, cell[b][5]);
    }
    fg(C_DIM);
    draw_text(cx0 + 14, cy1 - 14, T(T_SUM_NOTE));
}

/* ---- középső panel: kalibrálás ---- */

static void draw_cal(void)
{
    char s[300];
    int lh = font_asc + 10;
    int x = cx0 + 16, y = cy0 + font_b_asc + 8;
    draw_panel(cx0, cy0, cx1, cy1, NULL);
    fg(C_FG);
    snprintf(s, sizeof s, "%s  ·  %.7s m, %.3f MHz, %d W %s", T(T_CAL_TITLE), bands[cur_band].name,
             lround((bands[cur_band].start + bands[cur_band].stop) / 2.0 / 1000.0) * 1000 / 1e6,
             cfg.power, cfg.mode);
    draw_bold(cx0 + 14, y, s);
    y = cy0 + 40 + font_asc;
    fg(C_DIM);
    draw_text(x, y,          T(T_CAL_I1));
    draw_text(x, y + lh,     T(T_CAL_I2));
    draw_text(x, y + 2 * lh, T(T_CAL_I3));
    fg(C_FG);
    draw_text(x, y + 3 * lh + 6, T(T_CAL_LOADS));

    int rxx = x;
    for (int i = 0; i < nbtn; i++) if (btn[i].id >= B_LOAD && btn[i].x + btn[i].w + 30 > rxx) rxx = btn[i].x + btn[i].w + 30;
    int ryy = cy0 + 40 + 5 * lh + font_asc;
    fg(C_FG);
    draw_text(rxx, ryy, T(T_CAL_DONE));
    for (int i = 0; i < ncpts; i++) {
        snprintf(s, sizeof s, "SWR %.1f  (%s)  ->  %s %d", loads[cpts[i].load].swr,
                 loads[cpts[i].load].ohm, T(T_RAW), cpts[i].raw);
        fg(C_GREEN);
        draw_text(rxx + 10, ryy + (i + 1) * lh, s);
    }
    int ty = ryy + (ncpts + 2) * lh;
    fg(C_FG);
    snprintf(s, sizeof s, "%s (%s):", T(T_CAL_TABLE), cal_is_user ? T(T_CAL_USER) : T(T_CAL_DEF));
    draw_text(rxx, ty, s);
    fg(C_DIM);
    for (int i = 0; i < ncal; i++) {
        snprintf(s, sizeof s, "%s %3d  ->  SWR %.2f", T(T_RAW), cal_raw[i], cal_swr[i]);
        int yy = ty + (i + 1) * (lh - 2);
        if (yy > cy1 - 54) break;
        draw_text(rxx + 10, yy, s);
    }
}

/* ---- jobb panel: digitális kijelző + mutatós mérő ---- */

static void draw_right(void)
{
    char s[120];
    draw_panel(rx0, ry0, rx1, ry1, NULL);
    int w = rx1 - rx0;

    /* mit mutatunk: mérés közben az utolsó pontot, egyébként a sáv legjobbját */
    Sweep *cs = &cur[cur_band];
    double val = -1; long vf = 0; int live = 0;
    if (st != S_IDLE && run_kind == RUN_SWEEP) {
        Sweep *ss = &cur[sweep_band];
        for (int i = ss->measured - 1; i >= 0; i--)
            if (ss->valid[i]) { val = pt_swr(ss, i); vf = ss->freq[i]; live = 1; break; }
    }
    Stats sv = get_stats(cs);
    if (!live && sv.ok) { val = sv.minswr; vf = sv.minf; }

    fg(C_DIM);
    draw_text(rx0 + 14, ry0 + font_asc + 10, live ? T(T_LIVE) : T(T_BEST));
    fg(C_DIM);
    snprintf(s, sizeof s, "%.7s m", bands[live ? sweep_band : cur_band].name);
    draw_text(rx1 - 14 - text_w(s), ry0 + font_asc + 10, s);

    /* 7-szegmenses kijelző ablak */
    int dx0 = rx0 + 14, dy0 = ry0 + 34, dw = w - 28, dh = 92;
    fg(C_SCOPE);
    gfx_fill_rect(dx0, dy0, dw, dh);
    fg(C_BEZ_LO);
    gfx_rect(dx0, dy0, dw - 1, dh - 1);
    int c = val > 0 ? swr_col(val) : C_SEGOFF;
    if (val > 0 && val < 10) snprintf(s, sizeof s, "%.2f", val);
    else if (val >= 10) snprintf(s, sizeof s, "-.--");
    else snprintf(s, sizeof s, "-.--");
    int sw_ = 32, sh_ = 58;
    int tw = (int)strlen(s) * (sw_ + sw_ / 4) - (sw_ + sw_ / 4) + sw_ / 5 + sw_ / 4;   /* közelítés */
    seg_string(dx0 + (dw - tw) / 2 - 6, dy0 + 14, sw_, sh_, s, c);
    fg(C_DIM);
    draw_text(dx0 + dw - 10 - text_w("SWR"), dy0 + dh - 8, "SWR");
    if (val >= SWR_TOP) { fg(C_RED); draw_text(dx0 + 10, dy0 + dh - 8, ">5"); }

    fg(C_FG);
    if (vf) snprintf(s, sizeof s, "@ %.4f MHz", vf / 1e6); else snprintf(s, sizeof s, " ");
    draw_text(rx0 + (w - text_w(s)) / 2, dy0 + dh + font_asc + 10, s);

    /* mutatós mérő */
    int mr = (w - 60) / 2; if (mr > 110) mr = 110;
    int mcx = rx0 + w / 2, mcy = dy0 + dh + 40 + mr;
    if (mcy + 20 < ry1 - 120) draw_meter(mcx, mcy, mr, val, live);
    else mcy = dy0 + dh + 30;

    /* adatsorok */
    int y = mcy + 34;
    char v2[80];
    struct { int lbl; } rows[3] = { { T_BW2 }, { T_BW15 }, { T_COL_TREND } };
    for (int i = 0; i < 3; i++) {
        if (y > ry1 - 10) break;
        fg(C_DIM);
        draw_text(rx0 + 14, y, T(rows[i].lbl));
        if (!sv.ok) snprintf(v2, sizeof v2, "–");
        else if (i == 0) fmt_bw(v2, sizeof v2, sv.has2, sv.lo2, sv.hi2);
        else if (i == 1) fmt_bw(v2, sizeof v2, sv.has15, sv.lo15, sv.hi15);
        else snprintf(v2, sizeof v2, "%s", sv.trend ? T(sv.trend) : "–");
        fg(i == 2 ? (sv.trend == T_TR_IN ? C_GREEN : sv.trend == T_TR_FLAT ? C_DIM : C_AMBER) : C_FG);
        draw_text(rx0 + 14, y + font_asc + 4, v2);
        y += 2 * font_asc + 14;
    }
}

/* ---- teljes kép ---- */

static void redraw(void)
{
    char s[400];
    if (need_layout) { layout(); need_layout = 0; }

    fg(C_BG);
    gfx_fill_rect(0, 0, ww, wh);

    /* felső sáv */
    fg(C_PANEL);
    gfx_fill_rect(0, 0, ww, TOP_H);
    fg(C_BEZ_LO);
    gfx_line(0, TOP_H, ww, TOP_H);
    fg(C_AMBER);
    gfx_fill_rect(14, 14, 4, TOP_H - 28);
    fg(C_FG);
    draw_bold(26, TOP_H / 2 + font_b_asc / 2 - 2, "SWR NEXT");
    fg(C_DIM);
    snprintf(s, sizeof s, "v%s", VERSION);
    draw_text(26 + bold_w("SWR NEXT") + 12, TOP_H / 2 + font_asc / 2 - 1, s);

    int connected = cfg.demo || ser_is_open();
#ifdef USE_HAMLIB
    connected = connected || rig;
#endif
    int ix = ww - 14, iy = TOP_H / 2 + font_asc / 2 - 1;
    const char *lbl_tx = "TX", *lbl_cat = using_hamlib() ? "HAMLIB" : "CAT";
    ix -= 15 + text_w(lbl_tx) + 18;
    draw_indicator(ix, iy, lbl_tx, tx_on, C_RED);
    ix -= 15 + text_w(lbl_cat) + 18;
    draw_indicator(ix, iy, lbl_cat, connected, C_GREEN);
    if (cfg.demo) {
        ix -= text_w("DEMO") + 22;
        fg(C_AMBER);
        gfx_rect(ix - 6, iy - font_asc - 2, text_w("DEMO") + 12, font_asc + 8);
        draw_text(ix, iy, "DEMO");
    }

    /* sávválasztó panel */
    draw_panel(sb_x, sb_y, sb_x + sb_w, cy1, T(T_BAND));

    if (view == V_PLOT) draw_plot();
    else if (view == V_SUMMARY) draw_summary();
    else draw_cal();
    draw_right();

    for (int i = 0; i < nbtn; i++) draw_button(&btn[i]);

    /* állapotsor */
    int sy = wh - 10;
    if (st != S_IDLE) {
        if (run_kind == RUN_CAL)
            snprintf(s, sizeof s, "%s: %.3f MHz%s", T(T_CAL_MEAS), cal_freq / 1e6, tx_on ? "   TX" : "");
        else {
            Sweep *cs = &cur[sweep_band];
            int ci = cur_i < cs->n ? cur_i : cs->n - 1;
            if (nqueue > 1)
                snprintf(s, sizeof s, "%s: %.7s m (%d/%d)  %d / %d  (%.3f MHz)", T(T_MEASURING),
                         bands[sweep_band].name, qpos + 1, nqueue, ci + 1, cs->n, cs->freq[ci] / 1e6);
            else
                snprintf(s, sizeof s, "%s: %d / %d  (%.3f MHz)", T(T_MEASURING), ci + 1, cs->n, cs->freq[ci] / 1e6);
            /* folyamatjelző */
            int tot = 0, done = 0;
            for (int q = 0; q < nqueue; q++) tot += cfg.points;
            done = qpos * cfg.points + ci;
            int bw = 180, bx = ww - 14 - bw;
            fg(C_KEY_LO);
            gfx_fill_rect(bx, sy - 9, bw, 8);
            fg(C_AMBER);
            if (tot > 0) gfx_fill_rect(bx, sy - 9, bw * done / tot, 8);
        }
        fg(tx_on ? C_RED : C_AMBER);
        draw_text(14, sy, s);
    } else {
        fg(C_DIM);
        draw_text(14, sy, status);
        if (14 + text_w(status) + 30 < ww - text_w(T(T_HINT)) - 14)
            draw_text(ww - text_w(T(T_HINT)) - 14, sy, T(T_HINT));
    }

    gfx_present();
}

static void set_view(int v) { view = v; need_layout = 1; need_redraw = 1; }

static void click(int x, int y)
{
    for (int i = 0; i < nbtn; i++) {
        Button *b = &btn[i];
        if (x < b->x || x >= b->x + b->w || y < b->y || y >= b->y + b->h) continue;
        if (!btn_enabled(b->id)) return;
        switch (b->id) {
        case B_MEASURE:     start_sweep(0); break;
        case B_ALL:         start_sweep(1); break;
        case B_STOP:        end_run(1, NULL); break;
        case B_VIEW:        set_view(view == V_SUMMARY ? V_PLOT : V_SUMMARY); break;
        case B_CALIB:       set_view(view == V_CAL ? V_PLOT : V_CAL); break;
        case B_CSV:         save_csv(); break;
        case B_CLEAR:       prev[cur_band].have = 0; break;
        case B_LANG:        cfg.lang = !cfg.lang; need_layout = 1; set_status(T(T_READY)); break;
        case B_CAL_SAVE:    save_calibration(); break;
        case B_CAL_CLEAR:   ncpts = 0; break;
        case B_CAL_DEFAULT: reset_calibration(); break;
        default:
            if (b->id >= B_LOAD) start_cal(b->id - B_LOAD);
            else cur_band = b->id;
            break;
        }
        need_redraw = 1;
        return;
    }
    if (view == V_SUMMARY && st == S_IDLE && y >= row_y0 && row_h > 0 && x >= row_x0 && x <= row_x1) {
        int r = (y - row_y0) / row_h;
        if (r >= 0 && r < nbands) { cur_band = r; set_view(V_PLOT); }
    }
}

/* ------------------------------------------------------------------ */
/* Jelkezelés, kilépés                                                 */
/* ------------------------------------------------------------------ */

static volatile sig_atomic_t quit_flag = 0;

static void on_signal(int sig)
{
    (void)sig;
    emergency_tx_off();
    quit_flag = 1;
}

/* ---- platform callbacks ---- */

void app_started(void)
{
    font_asc = gfx_font_ascent(FONT_NORMAL);
    font_b_asc = gfx_font_ascent(FONT_BOLD);
    need_layout = 1;
    need_redraw = 1;
#ifdef TEST_HOOK
    TEST_HOOK
#endif
}

void app_resize(int w, int h)
{
    ww = w; wh = h;
    need_layout = 1;
    need_redraw = 1;
}

void app_click(int x, int y)
{
    if (need_layout) { layout(); need_layout = 0; }
    click(x, y);
}

void app_motion(int x, int y)
{
    (void)y;
    if (view == V_PLOT) { hover_x = x; need_redraw = 1; }
}

void app_leave(void) { hover_x = -1; need_redraw = 1; }

void app_key(int k)
{
    if (k == KEY_SPACE) { if (st == S_IDLE) start_sweep(0); else end_run(1, NULL); }
    else if (k == KEY_A) { if (st == S_IDLE) start_sweep(1); }
    else if (k == KEY_ESC) { if (st != S_IDLE) end_run(1, NULL); }
    else if (k == KEY_Q) quit_flag = 1;
    need_redraw = 1;
}

void app_close_request(void) { quit_flag = 1; }

void app_tick(void)
{
    step_run();
    if (need_redraw) { redraw(); need_redraw = 0; }
}

int app_should_quit(void) { return quit_flag; }

void app_emergency(void)
{
    emergency_tx_off();
    radio_restore();
}

static void usage(const char *p)
{
    printf("SWR Next %s - SWR curve meter for the Yaesu FT-891\n\n"
           "Usage: %s [options]\n"
           "  -p PORT    serial port (default: from config, e.g. %s)\n"
           "  -b BAUD    CAT speed (4800/9600/19200/38400)\n"
           "  -w WATT    measuring power (5-100, default: 5)\n"
           "  -n POINTS  number of points per band\n"
           "  --demo     try it without a radio\n"
           "  -h         help\n\n"
           "Settings: %s\n", VERSION, p, plat_default_port, plat_config_hint());
}

int main(int argc, char **argv)
{
    setlocale(LC_ALL, "");
#ifndef _WIN32
    if (strcmp(nl_langinfo(CODESET), "UTF-8") != 0)       /* ékezetekhez UTF-8 kell */
        if (!setlocale(LC_CTYPE, "C.UTF-8")) setlocale(LC_CTYPE, "en_US.UTF-8");
#endif
    setlocale(LC_NUMERIC, "C");                             /* tizedespont a CSV-ben és a konfigban */
    snprintf(cfg.port, sizeof cfg.port, "%s", plat_default_port);
    load_config();

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-p") && i + 1 < argc) snprintf(cfg.port, sizeof cfg.port, "%s", argv[++i]);
        else if (!strcmp(argv[i], "-b") && i + 1 < argc) cfg.baud = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-w") && i + 1 < argc) cfg.power = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-n") && i + 1 < argc) cfg.points = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--demo")) cfg.demo = 1;
        else { usage(argv[0]); return !strcmp(argv[i], "-h") ? 0 : 1; }
    }
    clamp_config();
    if (cur_band >= nbands) cur_band = 0;

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
#ifdef SIGHUP
    signal(SIGHUP, on_signal);
#endif
    atexit(emergency_tx_off);
    srand((unsigned)time(NULL));
    set_status(T(T_READY));

    PlatWindow pw = { "SWR Next " VERSION, ww, wh, 1060, 680, colname, C_NCOL, C_BG };
    int rc = plat_run(&pw);

    if (st != S_IDLE) end_run(1, NULL);
    if (tx_on) { cat_set("TX0;"); tx_on = 0; }
    radio_close();
    return rc;
}
