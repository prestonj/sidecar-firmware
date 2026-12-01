# mac/Makefile - the macOS port (docs/macos-port.md).
#   make -C mac              the Phase 0 probes and sidecar-mac
#   make -C mac sidecar-mac  the engine; needs the core's library first: make -C core engines && make -C core lib
# ob_probe needs libusb (brew install libusb); everything else needs only the SDK.
CC ?= cc
CXX ?= c++
LIBUSB_CFLAGS ?= $(shell pkg-config --cflags libusb-1.0 2>/dev/null || echo -I$$(brew --prefix libusb)/include/libusb-1.0)
LIBUSB_LIBS ?= $(shell pkg-config --libs libusb-1.0 2>/dev/null || echo -L$$(brew --prefix libusb)/lib -lusb-1.0)
CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -Wall -Wextra
FRAMEWORKS = -framework CoreMIDI -framework CoreFoundation -lpthread

# ---- sidecar-mac: built against core/build/libcore.dylib, as tools/sidecar_emu.cpp is (core/Makefile sidecar-emu).
# The core's -D flags are read from core/Makefile so the headers here see the same configuration as the library.
CORE    := ../core
ENG     := $(CORE)/build/engines
include $(CORE)/engines/engines.mk
CORE_DEFS := $(filter -D%,$(shell sed -n 's/^CXXFLAGS *:= *//p' $(CORE)/Makefile))
RMPSRC  := ../teensy/libraries/RytmPlugins/src
CXXFLAGS_MAC := -std=c++17 -O2 -g -Wall -Wextra -Wno-unused-parameter -ffp-contract=fast $(CORE_DEFS) $(ENG_FLAGS) \
                -I. -I$(CORE) -I$(CORE)/host -I$(RMPSRC) -I../sdk $(ENG_INC) -I../pi/engine -Ishim
MAC_SRC := sidecar_mac.cpp engine_mac.cpp ob_iokit.cpp midi_coremidi.cpp fake_rytm.cpp ../pi/engine/output.cpp ../pi/engine/midi_in.cpp ../pi/engine/sendfx_pi.cpp ../pi/engine/masterfx_pi.cpp ../pi/engine/spectrum_pi.cpp \
           rec_mac.cpp ../pi/engine/recorder.cpp ../pi/engine/rec_play.cpp ../pi/engine/rec_pi.cpp ../pi/engine/stor_vol.cpp \
           shim/shim_mac.cpp shim/ff_posix.cpp shim/dir_posix.cpp
MAC_H   := $(wildcard *.h) $(wildcard shim/*.h shim/*/*.h shim/*/*/*.h) ../pi/engine/output.h ../pi/engine/midi_in.h \
           ../pi/engine/recorder.h ../pi/engine/rec_play.h ../pi/engine/rec_pi.h

all: ob_probe ob_probe_iokit sidecar-mac

ob_probe: ob_probe.c ob_common.h
	$(CC) $(CFLAGS) $(LIBUSB_CFLAGS) -o $@ $< $(LIBUSB_LIBS) $(FRAMEWORKS)

ob_probe_iokit: ob_probe_iokit.c ob_common.h
	$(CC) $(CFLAGS) -o $@ $< -framework IOKit $(FRAMEWORKS)

sidecar-mac: $(MAC_SRC) $(MAC_H) $(CORE)/build/libcore.dylib
	$(CXX) $(CXXFLAGS_MAC) -o $@ $(MAC_SRC) -L$(CORE)/build -lcore -Wl,-rpath,$(abspath $(CORE)/build) \
	  -framework IOKit $(FRAMEWORKS)

$(CORE)/build/libcore.dylib:
	@echo "sidecar-mac needs the core's library: make -C core engines && make -C core lib"; exit 1

clean:
	rm -f ob_probe ob_probe_iokit sidecar-mac
	rm -rf *.dSYM

.PHONY: all clean

# The fake-Rytm self-test (no hardware): mac/tests/test_fake.sh
test: sidecar-mac
	tests/test_fake.sh
.PHONY: test
