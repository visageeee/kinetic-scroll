CC ?= gcc

PREFIX ?= /usr/local

BINDIR := $(PREFIX)/bin
DATADIR := $(PREFIX)/share
APPLICATIONSDIR := $(DATADIR)/applications
ICONDIR := $(DATADIR)/icons/hicolor/scalable/apps

CFLAGS ?= -O2 -Wall -Wextra

GTK_CFLAGS := $(shell pkg-config --cflags gtk+-3.0)
GTK_LIBS := $(shell pkg-config --libs gtk+-3.0)

DAEMON_SRC := kinetic-scroll.c
DAEMON_BIN := kinetic-scroll

UI_SRC := kinetic-scroll-ui.c
UI_BIN := kinetic-scroll-ui

DESKTOP_FILE := kinetic-scroll-settings.desktop
ICON_FILE := kinetic-scroll.svg


.PHONY: all clean install uninstall

all: $(DAEMON_BIN) $(UI_BIN)


$(DAEMON_BIN): $(DAEMON_SRC)
	$(CC) $(CFLAGS) \
		$(DAEMON_SRC) \
		-o $(DAEMON_BIN) \
		-lX11 -lm


$(UI_BIN): $(UI_SRC)
	$(CC) $(CFLAGS) \
		$(GTK_CFLAGS) \
		$(UI_SRC) \
		-o $(UI_BIN) \
		$(GTK_LIBS) \
		-lX11


clean:
	rm -f $(DAEMON_BIN) $(UI_BIN)


install: all
	install -d $(DESTDIR)$(BINDIR)
	install -m 0755 $(DAEMON_BIN) $(DESTDIR)$(BINDIR)/$(DAEMON_BIN)
	install -m 0755 $(UI_BIN) $(DESTDIR)$(BINDIR)/$(UI_BIN)

ifneq ($(wildcard $(DESKTOP_FILE)),)
	install -d $(DESTDIR)$(APPLICATIONSDIR)
	install -m 0644 $(DESKTOP_FILE) \
		$(DESTDIR)$(APPLICATIONSDIR)/$(DESKTOP_FILE)
endif

ifneq ($(wildcard $(ICON_FILE)),)
	install -d $(DESTDIR)$(ICONDIR)
	install -m 0644 $(ICON_FILE) \
		$(DESTDIR)$(ICONDIR)/$(ICON_FILE)
endif

	@echo
	@echo "Installed Kinetic Scroll to $(PREFIX)"
	@echo


uninstall:
	rm -f $(DESTDIR)$(BINDIR)/$(DAEMON_BIN)
	rm -f $(DESTDIR)$(BINDIR)/$(UI_BIN)
	rm -f $(DESTDIR)$(APPLICATIONSDIR)/$(DESKTOP_FILE)
	rm -f $(DESTDIR)$(ICONDIR)/$(ICON_FILE)

	@echo
	@echo "Uninstalled Kinetic Scroll from $(PREFIX)"
	@echo
