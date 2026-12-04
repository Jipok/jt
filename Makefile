# st - simple terminal
# See LICENSE file for copyright and license details.
.POSIX:

include config.mk

SRC = st.c x.c monitor.c reflow.c keyboard.c dnd.c
OBJ = $(SRC:.c=.o)

all: st

config.h:
	cp config.def.h config.h

.c.o:
	$(CC) $(STCFLAGS) -c $<

st.o: config.h st.h win.h reflow.h
reflow.o: st.h reflow.h
x.o: arg.h config.h st.h win.h monitor.h keyboard.h dnd.h
dnd.o: st.h dnd.h
keyboard.o: st.h win.h keyboard.h
monitor.o: monitor.h

$(OBJ): config.h config.mk

# Headless VT tests use the actual parser, selection and screen. The X11 entry
# point is renamed *only* in this test object; no display or PTY is needed.
bench/build/vt-x.o: x.c arg.h config.h st.h win.h monitor.h keyboard.h dnd.h config.mk
	mkdir -p bench/build
	$(CC) $(STCFLAGS) -Dmain=vt_unused_xmain -c x.c -o $@

bench/build/vt-screen: bench/st/vt_screen.c st.c st.h win.h reflow.h bench/build/vt-x.o monitor.o reflow.o keyboard.o dnd.o
	$(CC) $(STCFLAGS) -o $@ bench/st/vt_screen.c bench/build/vt-x.o monitor.o reflow.o keyboard.o dnd.o $(STLDFLAGS)

check-vt: bench/build/vt-screen
	bench/build/vt-screen

check-reflow: bench/build/vt-screen
	bench/build/vt-screen --reflow-only

# Bench-only link; production st does not contain the measurement hooks.
bench/build/st-flush-trace: $(OBJ) bench/st/flush_trace.c
	mkdir -p bench/build
	$(CC) $(STCFLAGS) -o $@ $(OBJ) bench/st/flush_trace.c \
		-Wl,--wrap=read,--wrap=XFlush $(STLDFLAGS)

st: $(OBJ)
	$(CC) -o $@ $(OBJ) $(STLDFLAGS)

clean:
	rm -f st $(OBJ) st-$(VERSION).tar.gz

dist: clean
	mkdir -p st-$(VERSION)
	cp -R FAQ LEGACY TODO LICENSE Makefile README config.mk\
		config.def.h themes st.desktop st.info st.1 arg.h st.h win.h monitor.h reflow.h keyboard.h dnd.h $(SRC)\
		st-$(VERSION)
	tar -cf - st-$(VERSION) | gzip > st-$(VERSION).tar.gz
	rm -rf st-$(VERSION)

install: st
	mkdir -p $(DESTDIR)$(PREFIX)/bin
	cp -f st $(DESTDIR)$(PREFIX)/bin
	chmod 755 $(DESTDIR)$(PREFIX)/bin/st
	mkdir -p $(DESTDIR)$(PREFIX)/share/applications
	cp st.desktop $(DESTDIR)$(PREFIX)/share/applications/
	mkdir -p $(DESTDIR)$(PREFIX)/share/st/themes
	cp themes/*.Xresources $(DESTDIR)$(PREFIX)/share/st/themes/
	mkdir -p $(DESTDIR)$(MANPREFIX)/man1
	sed "s/VERSION/$(VERSION)/g" < st.1 > $(DESTDIR)$(MANPREFIX)/man1/st.1
	chmod 644 $(DESTDIR)$(MANPREFIX)/man1/st.1
	if test -n "$(DESTDIR)"; then \
		mkdir -p "$(DESTDIR)$(PREFIX)/share/terminfo" && \
		tic -sx -o "$(DESTDIR)$(PREFIX)/share/terminfo" st.info; \
	else \
		tic -sx st.info; \
	fi
	@echo Please see the README file regarding the terminfo entry of st.

uninstall:
	rm -f $(DESTDIR)$(PREFIX)/share/applications/st.desktop
	rm -f $(DESTDIR)$(PREFIX)/share/st/themes/light.Xresources $(DESTDIR)$(PREFIX)/share/st/themes/dark.Xresources
	rm -f $(DESTDIR)$(PREFIX)/bin/st
	rm -f $(DESTDIR)$(MANPREFIX)/man1/st.1

.PHONY: all clean dist install uninstall
