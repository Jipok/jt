CC ?= cc
.PHONY: all clean
all: build/st-observe.so
build:
	mkdir -p $@
build/st-observe.so: st/observe.c | build
	$(CC) -Wall -Wextra -O2 -fPIC -shared $< $$(pkg-config --cflags --libs x11 xtst xdamage) -o $@
clean:
	rm -f build/st-observe.so
