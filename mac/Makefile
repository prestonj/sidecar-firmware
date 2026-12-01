# mac/Makefile - the macOS port's tools (docs/macos-port.md). ob_probe needs libusb (brew install libusb);
# ob_probe_iokit needs only the SDK.
CC ?= cc
LIBUSB_CFLAGS ?= $(shell pkg-config --cflags libusb-1.0 2>/dev/null || echo -I$$(brew --prefix libusb)/include/libusb-1.0)
LIBUSB_LIBS ?= $(shell pkg-config --libs libusb-1.0 2>/dev/null || echo -L$$(brew --prefix libusb)/lib -lusb-1.0)
CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -Wall -Wextra
FRAMEWORKS = -framework CoreMIDI -framework CoreFoundation -lpthread

all: ob_probe ob_probe_iokit

ob_probe: ob_probe.c ob_common.h
	$(CC) $(CFLAGS) $(LIBUSB_CFLAGS) -o $@ $< $(LIBUSB_LIBS) $(FRAMEWORKS)

ob_probe_iokit: ob_probe_iokit.c ob_common.h
	$(CC) $(CFLAGS) -o $@ $< -framework IOKit $(FRAMEWORKS)

clean:
	rm -f ob_probe ob_probe_iokit
	rm -rf ob_probe.dSYM ob_probe_iokit.dSYM

.PHONY: all clean
