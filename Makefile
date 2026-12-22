# SWR Next
VERSION  = 0.5.1-beta
CC      ?= gcc
CFLAGS  ?= -O2 -Wall -Wextra
SRC      = swrnext.c
HDR      = platform.h

# ---- Linux ----------------------------------------------------------
LIBS     = -lX11 -lm
# Hamlib támogatás:  make HAMLIB=1   (kell hozzá: sudo apt install libhamlib-dev)
ifeq ($(HAMLIB),1)
CFLAGS  += -DUSE_HAMLIB
LIBS    += -lhamlib
endif

swrnext: $(SRC) plat_x11.c $(HDR)
	$(CC) $(CFLAGS) -o $@ $(SRC) plat_x11.c $(LIBS)

# ---- Windows (keresztfordítás Ubuntun: sudo apt install mingw-w64) ----
WINCC    = x86_64-w64-mingw32-gcc
WINDRES  = x86_64-w64-mingw32-windres
WINFLAGS = -O2 -Wall -Wextra -static -mwindows
WINLIBS  = -lgdi32 -luser32

windows: swrnext.exe

swrnext_res.o: swrnext.rc swrnext.ico
	$(WINDRES) swrnext.rc -O coff -o $@

swrnext.exe: $(SRC) plat_win32.c $(HDR) swrnext_res.o
	$(WINCC) $(WINFLAGS) -o $@ $(SRC) plat_win32.c swrnext_res.o $(WINLIBS)

# ---- kiadási csomagok ------------------------------------------------
DOCS = README.md CHANGELOG.md LICENSE
DIST = dist

dist-linux: swrnext
	rm -rf $(DIST)/swrnext-$(VERSION)-linux-x86_64
	mkdir -p $(DIST)/swrnext-$(VERSION)-linux-x86_64
	cp swrnext swrnext.desktop swrnext.png $(DOCS) $(DIST)/swrnext-$(VERSION)-linux-x86_64/
	cd $(DIST) && tar czf swrnext-$(VERSION)-linux-x86_64.tar.gz swrnext-$(VERSION)-linux-x86_64

dist-windows: swrnext.exe
	rm -rf $(DIST)/swrnext-$(VERSION)-windows-x64
	mkdir -p $(DIST)/swrnext-$(VERSION)-windows-x64
	cp swrnext.exe $(DOCS) $(DIST)/swrnext-$(VERSION)-windows-x64/
	cd $(DIST) && zip -qr swrnext-$(VERSION)-windows-x64.zip swrnext-$(VERSION)-windows-x64

dist-src:
	mkdir -p $(DIST)
	tar czf $(DIST)/swrnext-$(VERSION)-src.tar.gz --transform 's,^,swrnext-$(VERSION)/,' \
	    $(SRC) $(HDR) plat_x11.c plat_win32.c swrnext.rc swrnext.ico swrnext.png swrnext.desktop \
	    Makefile $(DOCS) tests/test_radio.c docs/screenshot-graph.png docs/screenshot-summary.png .gitignore

dist: dist-linux dist-windows dist-src
	cd $(DIST) && sha256sum *.tar.gz *.zip > SHA256SUMS.txt

# ---- tesztek (Linux, rádió és kijelző nélkül) -------------------------
tests/test_radio: tests/test_radio.c $(SRC) plat_x11.c $(HDR)
	$(CC) $(CFLAGS) -Wno-unused-function -I. -o $@ tests/test_radio.c plat_x11.c $(LIBS)

test: tests/test_radio
	./tests/test_radio

demo: swrnext
	./swrnext --demo

clean:
	rm -rf swrnext swrnext.exe swrnext_res.o tests/test_radio $(DIST)

.PHONY: windows test dist dist-linux dist-windows dist-src demo clean
