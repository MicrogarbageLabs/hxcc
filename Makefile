# hxcc -- the command panel, for now. The daemon will build like hxci
# (build.sh, build.ps1); the panel is an hxui program, built like hxui's
# own examples, from the sibling checkout ../hxui.
#
#   make             the panel on X11 + GLES2 (./build/panel), after its self-test
#   make test        the panel's self-test and a screenshot, offscreen (no display:
#                    Mesa's surfaceless EGL), and src/ built as strict C99
#   make shot        build/panel.ppm, offscreen
#   make win         build/panel.exe for Windows (MinGW-w64; from Linux it cross-compiles,
#                    under MSYS2 use: make win WIN_CC=gcc)

CC     ?= cc
CFLAGS ?= -O2
HXUI   ?= ../hxui
WIN_CC ?= x86_64-w64-mingw32-gcc
B      := build

WARN   := -std=c11 -Wall -Wextra -Wshadow -Werror
C99    := -std=c99 -Wall -Wextra -Wpedantic -Werror
INC    := -Isrc -I$(HXUI)/include
HXCORE := $(HXUI)/src/hxu_core.c $(HXUI)/src/hxu_record.c $(HXUI)/src/hxu_text.c $(HXUI)/src/hxu_path.c
X11    := $(HXUI)/src/plat_x11.c $(HXUI)/src/gfx_gles2.c
HEADLESS := $(HXUI)/src/plat_headless.c $(HXUI)/src/gfx_gles2.c
WINP   := $(HXUI)/src/plat_win32.c $(HXUI)/src/gfx_gles2.c
PANEL  := panel/panel.c src/sim.c

all: test panel

$(B):
	mkdir -p $(B)

# hxui's own sources are its business: its warnings aren't ours to fail on
panel: | $(B)
	$(CC) $(WARN) $(CFLAGS) $(INC) -c panel/panel.c -o $(B)/panel.o
	$(CC) $(C99) $(CFLAGS) -Isrc -c src/sim.c -o $(B)/sim.o
	$(CC) -std=c11 $(CFLAGS) -I$(HXUI)/include -I$(HXUI)/src $(B)/panel.o $(B)/sim.o $(HXCORE) $(X11) -ldl -lpthread -lm -o $(B)/panel

$(B)/panel_headless: $(PANEL) src/client.h | $(B)
	$(CC) $(WARN) $(CFLAGS) $(INC) -c panel/panel.c -o $(B)/panel_h.o
	$(CC) $(C99) $(CFLAGS) -Isrc -c src/sim.c -o $(B)/sim_h.o
	$(CC) -std=c11 $(CFLAGS) -I$(HXUI)/include -I$(HXUI)/src $(B)/panel_h.o $(B)/sim_h.o $(HXCORE) $(HEADLESS) -ldl -lpthread -lm -o $@

test: $(B)/panel_headless
	$(B)/panel_headless --selftest $(B)/selftest.ppm

shot: $(B)/panel_headless
	$(B)/panel_headless --shot $(B)/panel.ppm

win: | $(B)
	$(WIN_CC) $(WARN) $(CFLAGS) $(INC) -c panel/panel.c -o $(B)/panel_w.o
	$(WIN_CC) $(C99) $(CFLAGS) -Isrc -c src/sim.c -o $(B)/sim_w.o
	$(WIN_CC) -std=c11 $(CFLAGS) -I$(HXUI)/include -I$(HXUI)/src $(B)/panel_w.o $(B)/sim_w.o $(HXCORE) $(WINP) -static -lgdi32 -luser32 -lm -o $(B)/panel.exe

clean:
	rm -rf $(B)

.PHONY: all panel test shot win clean
