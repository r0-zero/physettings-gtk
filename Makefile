VERSION = 0.1.0
PREFIX ?= /usr
CC ?= cc
CFLAGS ?= -O2 -g
XCFLAGS = -std=c11 -D_GNU_SOURCE -Wall -Wextra -Wno-unused-parameter \
	  -DPS_VERSION=\"$(VERSION)\"
PKGS = gtk4 libadwaita-1 fontconfig
INC = $(shell pkg-config --cflags $(PKGS)) -Isrc -Ibuild
LIBS = $(shell pkg-config --libs $(PKGS)) $(LDFLAGS)

BIN = physettings-gtk
OBJ = build/main.o build/window.o build/page_bar.o build/page_keys.o build/page_picom.o \
      build/page_appearance.o build/page_fonts.o build/page_plymouth.o build/page_ardai.o build/page_automation.o \
      build/page_about.o build/page_boot.o build/page_grub.o \
      build/ardai.o build/bar.o build/keys.o build/picom.o build/appearance.o build/fonts.o build/fontlist.o build/barfont.o build/plymouth.o build/grub.o \
      build/ardai_status.o build/ardai_watch.o build/ardai_jobs.o build/conffile.o build/powermenu_conf.o \
      build/pdwm_build.o build/rules.o build/page_rules.o \
      build/resources.o
RES_XML = data/physettings-gtk.gresource.xml
RES_DEPS = $(shell glib-compile-resources --sourcedir=data --generate-dependencies $(RES_XML))

# GTK-free parts, tested without a display
TESTS = tests/bin/test_bar tests/bin/test_keys tests/bin/test_picom tests/bin/test_appearance \
	tests/bin/test_plymouth tests/bin/test_grub tests/bin/test_ardai_status tests/bin/test_ardai_watch \
	tests/bin/test_ardai_jobs tests/bin/test_fonts tests/bin/test_barfont tests/bin/test_powermenu_conf
TESTS += tests/bin/test_rules

all: $(BIN)

$(BIN): $(OBJ)
	$(CC) -o $@ $(OBJ) $(LIBS)

build/resources.c: $(RES_XML) $(RES_DEPS)
	@mkdir -p build
	glib-compile-resources --sourcedir=data --generate-source --target=$@ $(RES_XML)

build/%.o: src/%.c src/*.h
	@mkdir -p build
	$(CC) $(CFLAGS) $(XCFLAGS) $(INC) -c -o $@ $<

build/resources.o: build/resources.c
	$(CC) $(CFLAGS) $(INC) -c -o $@ $<

tests/bin/test_bar: tests/test_bar.c src/bar.c src/bar.h
	@mkdir -p tests/bin
	$(CC) $(CFLAGS) $(XCFLAGS) -Isrc -o $@ tests/test_bar.c src/bar.c

tests/bin/test_keys: tests/test_keys.c src/keys.c src/keys.h
	@mkdir -p tests/bin
	$(CC) $(CFLAGS) $(XCFLAGS) -Isrc -o $@ tests/test_keys.c src/keys.c

tests/bin/test_ardai_status: tests/test_ardai_status.c src/ardai_status.c src/ardai_status.h
	@mkdir -p tests/bin
	$(CC) $(CFLAGS) $(XCFLAGS) -Isrc -o $@ tests/test_ardai_status.c src/ardai_status.c

tests/bin/test_picom: tests/test_picom.c src/picom.c src/picom.h
	@mkdir -p tests/bin
	$(CC) $(CFLAGS) $(XCFLAGS) -Isrc -o $@ tests/test_picom.c src/picom.c

tests/bin/test_appearance: tests/test_appearance.c src/appearance.c src/appearance.h
	@mkdir -p tests/bin
	$(CC) $(CFLAGS) $(XCFLAGS) -Isrc -o $@ tests/test_appearance.c src/appearance.c

tests/bin/test_plymouth: tests/test_plymouth.c src/plymouth.c src/plymouth.h
	@mkdir -p tests/bin
	$(CC) $(CFLAGS) $(XCFLAGS) -Isrc -o $@ tests/test_plymouth.c src/plymouth.c

tests/bin/test_grub: tests/test_grub.c src/grub.c src/grub.h
	@mkdir -p tests/bin
	$(CC) $(CFLAGS) $(XCFLAGS) -Isrc -o $@ tests/test_grub.c src/grub.c

tests/bin/test_ardai_watch: tests/test_ardai_watch.c src/ardai_watch.c src/ardai_watch.h \
		src/conffile.c src/conffile.h
	@mkdir -p tests/bin
	$(CC) $(CFLAGS) $(XCFLAGS) -Isrc -o $@ tests/test_ardai_watch.c src/ardai_watch.c \
		src/conffile.c

tests/bin/test_ardai_jobs: tests/test_ardai_jobs.c src/ardai_jobs.c src/ardai_jobs.h \
		src/conffile.c src/conffile.h
	@mkdir -p tests/bin
	$(CC) $(CFLAGS) $(XCFLAGS) -Isrc -o $@ tests/test_ardai_jobs.c src/ardai_jobs.c \
		src/conffile.c

tests/bin/test_fonts: tests/test_fonts.c src/fonts.c src/fonts.h src/conffile.c src/conffile.h
	@mkdir -p tests/bin
	$(CC) $(CFLAGS) $(XCFLAGS) -Isrc -o $@ tests/test_fonts.c src/fonts.c src/conffile.c

tests/bin/test_barfont: tests/test_barfont.c src/barfont.c src/barfont.h src/fonts.c src/fonts.h \
		src/conffile.c src/conffile.h
	@mkdir -p tests/bin
	$(CC) $(CFLAGS) $(XCFLAGS) -Isrc -o $@ tests/test_barfont.c src/barfont.c src/fonts.c \
		src/conffile.c

tests/bin/test_powermenu_conf: tests/test_powermenu_conf.c src/powermenu_conf.c src/powermenu_conf.h \
		src/conffile.c src/conffile.h
	@mkdir -p tests/bin
	$(CC) $(CFLAGS) $(XCFLAGS) -Isrc -o $@ tests/test_powermenu_conf.c src/powermenu_conf.c \
		src/conffile.c

tests/bin/test_rules: tests/test_rules.c src/rules.c src/rules.h src/conffile.c src/conffile.h
	@mkdir -p tests/bin
	$(CC) $(CFLAGS) $(XCFLAGS) -Isrc -o $@ tests/test_rules.c src/rules.c src/conffile.c

test: $(TESTS)
	@for t in $(TESTS); do ./$$t || exit 1; done

install: $(BIN)
	install -Dm755 $(BIN) $(DESTDIR)$(PREFIX)/bin/$(BIN)
	install -Dm644 data/org.phyos.settings.desktop \
		$(DESTDIR)$(PREFIX)/share/applications/org.phyos.settings.desktop

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/$(BIN)
	rm -f $(DESTDIR)$(PREFIX)/share/applications/org.phyos.settings.desktop

clean:
	rm -rf build tests/bin $(BIN)

.PHONY: all test install uninstall clean
