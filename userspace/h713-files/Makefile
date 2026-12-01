# SPDX-License-Identifier: GPL-2.0
#
# h713-files -- a file navigator for USB drives (README.md). One C file of its own; the wall (page.c), the remote (input.c) and
# the tools (backend.c) are h713-settings' files, compiled in from there, and libh713osd draws and writes. Nothing of
# h713-settings or libh713osd is changed for it.
#
#   make host           h713-files for the host (in the container h713-build), with the test sink
#   make test           the host tests (tests/test_files.py)
#   make cross          the board's binary, with clang against the board root (SYSROOT), FreeType (FT) linked in
#   make clean
CFLAGS  ?= -O2 -g
CFLAGS  += -std=gnu11 -Wall -Wextra -Wshadow -Wvla
OSD      = ../libh713osd
SET      = ../h713-settings
SRC      = main.c $(SET)/input.c $(SET)/page.c $(SET)/backend.c $(OSD)/osd.c $(OSD)/text.c
HDR      = $(SET)/settings.h $(OSD)/osd.h
INC      = -I$(SET) -I$(OSD)
HOST_CC ?= cc
FT_CFLAGS ?= $(shell pkg-config --cflags freetype2)
FT_LIBS   ?= $(shell pkg-config --libs freetype2)
SYSROOT ?= /srv/h713-rootfs
FT      ?= $(SYSROOT)
TARGET  ?= aarch64-linux-gnu
CROSS_CC ?= clang
CROSS_LD ?= -Wl,--fix-cortex-a53-843419
REPRO_CFLAGS = -ffile-prefix-map=$(abspath .)=. -ffile-prefix-map=$(abspath ..)=.. \
               -ffile-prefix-map=$(abspath $(SYSROOT))=/sysroot
STATIC  = -Wl,-Bstatic -lfreetype -lpng16 -lbz2 -lbrotlidec -lbrotlicommon -lz -Wl,-Bdynamic

cross: h713-files.$(TARGET)

h713-files.$(TARGET): $(SRC) $(HDR)
	$(CROSS_CC) --target=$(TARGET) --sysroot=$(SYSROOT) -fuse-ld=lld $(CROSS_LD) $(CFLAGS) $(REPRO_CFLAGS) $(INC) \
	    -isystem $(FT)/usr/include/freetype2 -o $@ $(SRC) -L$(FT)/usr/lib/$(TARGET) $(STATIC) -lm

host: h713-files

h713-files: $(SRC) $(HDR)
	$(HOST_CC) $(CFLAGS) -DH713_TEST $(INC) $(FT_CFLAGS) -o $@ $(SRC) $(FT_LIBS) -lm

test: h713-files
	python3 -m unittest discover -s tests -v

clean:
	rm -f h713-files h713-files.aarch64-linux-gnu

.PHONY: host cross test clean
