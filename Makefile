CC ?= gcc

PREFIX ?= /usr/local

BINDIR := $(PREFIX)/bin
DATADIR := $(PREFIX)/share
APPLICATIONSDIR := $(DATADIR)/applications

CFLAGS ?= -O2 -Wall -Wextra

GTK_CFLAGS := $(shell pkg-config --cflags gtk+-3.0)
GTK_LIBS := $(shell pkg-config --libs gtk+-3.0)

DAEMON_SRC := kinetic-scroll.c
DAEMON_BIN := kinetic-scroll

UI_SRC := kinetic-scroll-ui.c
UI_BIN := kinetic-scroll-ui

DESKTOP_FILE := kinetic-scroll-settings.desktop


.PHONY: all clean install uninstall

all: $(DAEMON_BIN) $(UI_BIN)


$(DAEMON_BIN): $(DAEMON_SRC)
	$(CC) $(CFLAGS) \
		$(DAEMON_SRC) \
		-o $(DAEMON_BIN) \
		-lX11 -lXcursor -lm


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

	install -m 0755 \
		$(DAEMON_BIN) \
		$(DESTDIR)$(BINDIR)/$(DAEMON_BIN)

	install -m 0755 \
		$(UI_BIN) \
		$(DESTDIR)$(BINDIR)/$(UI_BIN)

	install -d $(DESTDIR)$(APPLICATIONSDIR)

	install -m 0644 \
		$(DESKTOP_FILE) \
		$(DESTDIR)$(APPLICATIONSDIR)/$(DESKTOP_FILE)

	@echo
	@echo "Installed Kinetic Scroll to $(PREFIX)"
	@echo "  $(BINDIR)/$(DAEMON_BIN)"
	@echo "  $(BINDIR)/$(UI_BIN)"
	@echo "  $(APPLICATIONSDIR)/$(DESKTOP_FILE)"
	@echo


uninstall:
	rm -f \
		$(DESTDIR)$(BINDIR)/$(DAEMON_BIN)

	rm -f \
		$(DESTDIR)$(BINDIR)/$(UI_BIN)

	rm -f \
		$(DESTDIR)$(APPLICATIONSDIR)/$(DESKTOP_FILE)

	@echo
	@echo "Uninstalled Kinetic Scroll from $(PREFIX)"
	@echo
