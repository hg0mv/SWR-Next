# Changelog

## 0.5-beta – 2026-11-17

First public beta.

- **Windows version** (Win32, single static `swrnext.exe`, cross-compiled with mingw-w64)
- New platform layer: `plat_x11.c` (Linux) and `plat_win32.c` (Windows); the measuring and drawing code is shared
- English is the default language (`lang=hu` for Hungarian)
- Config file comments and command-line help in English
- Settings on Windows: `%APPDATA%\swrnext\swrnext.conf`, CSV files go to Documents
- Application icon, Windows version info, Linux `.desktop` file
- `make dist` builds the release packages and checksums
- Licensed under GPL-3.0-or-later

## 0.4

- New instrument-panel design: band keys with SWR-coloured LEDs, scope-style graph, 7-segment SWR readout, analogue meter, front-panel style buttons, progress bar
- Summary table columns size themselves to their contents

## 0.3

- Stepped curve with a shaded band showing the meter resolution; hover shows the SWR range of a step
- Optional Hamlib backend for other radios (`make HAMLIB=1`, `backend=hamlib`)
- Safety: sweep stops if the output power jumps unexpectedly

## 0.2.1

- **Fix:** power is now set after changing band and read back. 0.2 set it before the band change, so a band could be measured with its own stored power (seen on 6 m)
- Original mode and power of every band that was touched are restored

## 0.2

- All bands with one click and a summary table with trend
- Calibration wizard with known loads
- Every band keeps its own last and previous sweep

## 0.1.2

- Points where the radio did not transmit (PO below 10) are left out

## 0.1.1

- Decimal point in CSV and config regardless of locale
- Hover shows raw meter value and PO

## 0.1

- First version: single band SWR sweep for the FT-891 over CAT
