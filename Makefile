VERSION = 0.1.0

PREFIX  ?= /usr/local
BINDIR  ?= $(PREFIX)/bin
# where Window Maker installs WINGs, if pkg-config does not search there
WMPREFIX ?= /usr/local

export PKG_CONFIG_PATH := $(WMPREFIX)/lib/pkgconfig:$(PKG_CONFIG_PATH)

PKGS    = WINGs gio-2.0 cairo cairo-xlib x11 xext xinerama
CFLAGS  ?= -O2 -g
CFLAGS  += -Wall -Wextra -Wno-unused-parameter
CPPFLAGS += -D_GNU_SOURCE -DVERSION=\"$(VERSION)\" $(shell pkg-config --cflags $(PKGS))
LDLIBS  += $(shell pkg-config --libs $(PKGS)) -lm
LDFLAGS += -Wl,-rpath,$(WMPREFIX)/lib

SRCS    = $(wildcard src/*.c)
OBJS    = $(SRCS:.c=.o)
BIN     = wmnm-manager

all: $(BIN)

$(BIN): $(OBJS)
	$(CC) $(LDFLAGS) -o $@ $(OBJS) $(LDLIBS)

$(OBJS): $(wildcard src/*.h)

# runs against a fake NetworkManager on private buses and a virtual X server
check: $(BIN)
	python3 tests/test.py

install: $(BIN)
	install -Dm755 $(BIN) $(DESTDIR)$(BINDIR)/$(BIN)

uninstall:
	rm -f $(DESTDIR)$(BINDIR)/$(BIN)

clean:
	rm -f $(OBJS) $(BIN)

.PHONY: all check install uninstall clean
