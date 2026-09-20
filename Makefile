# SlopCraft - Minecraft 1.12.2 client in C99.  GNU make (on OpenBSD: gmake, or just ./build.sh).
#   make                   build for the host (OpenBSD/other Unix: Xlib + GLX, sndio or ALSA audio)
#   make PLATFORM=win32    build for Windows with a MinGW/llvm-mingw toolchain (CC=x86_64-w64-mingw32-clang, ...)
#   make AUDIO=alsa        force the ALSA backend (default: sndio on OpenBSD/NetBSD, ALSA elsewhere)
#   make test              build and run the headless tests (needs the game files in this directory)

CC ?= cc
UNAME_S := $(shell uname -s 2>/dev/null)
PLATFORM ?= $(if $(filter Windows_NT,$(OS)),win32,x11)
CFLAGS ?= -O2 -g
CFLAGS += -std=c99 -Wall -Wextra -Wno-unused-parameter -Isrc
BUILD := build

COMMON := $(filter-out src/platform_%.c src/audio_%.c,$(wildcard src/*.c))

ifeq ($(PLATFORM),win32)
  SRCS := $(COMMON) src/platform_win32.c src/audio_win32.c
  LIBS := -lopengl32 -lgdi32 -luser32 -lwinmm -lws2_32
  EXE := $(BUILD)/slopcraft.exe
else
  # OpenBSD is the primary Xlib target: X11 lives in /usr/X11R6 and audio goes through sndio.
  AUDIO ?= $(if $(filter OpenBSD NetBSD,$(UNAME_S)),sndio,alsa)
  SRCS := $(COMMON) src/platform_x11.c src/audio_$(AUDIO).c
  LIBS := -lX11 -lGL -lm -lpthread
  ifeq ($(AUDIO),sndio)
    LIBS += -lsndio
  else
    LIBS += -lasound
  endif
  ifeq ($(UNAME_S),OpenBSD)
    # Xenocara headers/libraries, and ports install headers under /usr/local.
    CFLAGS += -I/usr/X11R6/include -I/usr/local/include
    LIBS += -L/usr/X11R6/lib -L/usr/local/lib
    # OpenBSD's libc exposes what we need by default; _POSIX_C_SOURCE would hide parts of it.
  else
    CFLAGS += -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE
  endif
  EXE := $(BUILD)/slopcraft
endif

OBJS := $(patsubst src/%.c,$(BUILD)/obj/%.o,$(SRCS))

all: $(EXE)

$(EXE): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(LIBS)

$(BUILD)/obj/%.o: src/%.c $(wildcard src/*.h src/*.inc)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -rf $(BUILD)/obj $(EXE)

.PHONY: all clean
