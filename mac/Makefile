# mac/Makefile - the macOS port (docs/macos-port.md).
#   make -C mac              sidecar-mac, the engine; needs the engines first: make -C core engines (the core is compiled here)
#   make -C mac test         the fake-Rytm self-test (no hardware)
#   make -C mac probes       the Overbridge probes (docs/macos-port.md section 6); ob_probe needs libusb (brew install libusb)
# sidecar-mac needs only the SDK.
CC ?= cc
CXX ?= c++
LIBUSB_CFLAGS ?= $(shell pkg-config --cflags libusb-1.0 2>/dev/null || echo -I$$(brew --prefix libusb)/include/libusb-1.0)
LIBUSB_LIBS ?= $(shell pkg-config --libs libusb-1.0 2>/dev/null || echo -L$$(brew --prefix libusb)/lib -lusb-1.0)
CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -Wall -Wextra
FRAMEWORKS = -framework CoreMIDI -framework CoreFoundation -lpthread

# ---- sidecar-mac: the core compiled here in the Pi's configuration, not core/build/libcore.dylib. That library is the
# core's test build (CORE_UI_TOOLS: the text-fit checks on every frame; SIDECAR_LOOPER and SIDECAR_MORPH forced on);
# the Pi's kernel builds the core with CORE_POLY and CORE_MSAMP only (pi/engine/Makefile HOSTED_FLAGS) and takes the
# feature switches from core/sidecar_features.h (0.5.2: the looper off, the morph on). The core's source list and its
# other flags come from core/Makefile (make -pn: as it expands them); the engines are core/build/libengines.a as built.
CORE    := ../core
ENG     := $(CORE)/build/engines
include $(CORE)/engines/engines.mk
CORE_DEFS := -DCORE_POLY=1 -DCORE_MSAMP=1
CORE_SRC_LIST := $(shell $(MAKE) -s -C $(CORE) -pn lib 2>/dev/null | sed -n 's/^CORE_SRC := //p')
CORE_CXXFLAGS := $(CORE_DEFS) $(filter-out -D%,$(shell $(MAKE) -s -C $(CORE) -pn lib 2>/dev/null | sed -n 's/^CXXFLAGS := //p')) $(ENG_FLAGS)
CORE_OBJ_DIR  := build/core
CORE_OBJS     := $(addprefix $(CORE_OBJ_DIR)/,$(patsubst %.cpp,%.o,$(subst ../,_up/,$(CORE_SRC_LIST))))
CORE_HDRS     := $(wildcard $(CORE)/*.h $(CORE)/*/*.h $(CORE)/host/*.h)
RMPSRC  := ../teensy/libraries/RytmPlugins/src
CXXFLAGS_MAC := -std=c++17 -O2 -g -Wall -Wextra -Wno-unused-parameter -ffp-contract=fast $(CORE_DEFS) $(ENG_FLAGS) \
                -I. -I$(CORE) -I$(CORE)/host -I$(RMPSRC) -I../sdk $(ENG_INC) -I../pi/engine -I../teensy/libraries/RytmHost -Ishim
MAC_SRC := sidecar_mac.cpp engine_mac.cpp ob_iokit.cpp midi_coremidi.cpp fake_rytm.cpp ../pi/engine/output.cpp ../pi/engine/midi_in.cpp ../pi/engine/sendfx_pi.cpp ../pi/engine/masterfx_pi.cpp ../pi/engine/spectrum_pi.cpp \
           rec_mac.cpp ../pi/engine/recorder.cpp ../pi/engine/rec_play.cpp ../pi/engine/rec_pi.cpp ../pi/engine/stor_vol.cpp build/pi/lib_pi.cpp build/pi/bundle_pi.cpp \
           build/pi/bridge.cpp build/pi/morph_pi.cpp build/pi/loopview_pi.cpp build/pi/xypad_pi.cpp build/pi/song_pi.cpp \
           shim/shim_mac.cpp shim/ff_posix.cpp shim/dir_posix.cpp
# One object a source, with its header dependencies (-MMD): a changed header anywhere (pi/engine's, the core's, mac's)
# rebuilds what includes it, so an upstream merge never leaves a stale sidecar-mac.
MAC_OBJ_DIR := build/mac
MAC_OBJS    := $(addprefix $(MAC_OBJ_DIR)/,$(patsubst %.cpp,%.o,$(subst ../,_up/,$(MAC_SRC))))

all: sidecar-mac
probes: ob_probe ob_probe_iokit

ob_probe: ob_probe.c ob_common.h
	$(CC) $(CFLAGS) $(LIBUSB_CFLAGS) -o $@ $< $(LIBUSB_LIBS) $(FRAMEWORKS)

ob_probe_iokit: ob_probe_iokit.c ob_common.h
	$(CC) $(CFLAGS) -o $@ $< -framework IOKit $(FRAMEWORKS)

sidecar-mac: $(MAC_OBJS) $(CORE_OBJS) $(CORE)/build/libengines.a
	$(CXX) $(CXXFLAGS_MAC) -o $@ $(MAC_OBJS) $(CORE_OBJS) $(CORE)/build/libengines.a -framework IOKit $(FRAMEWORKS)

$(MAC_OBJ_DIR)/_up/%.o: ../%.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS_MAC) -MMD -MP -c -o $@ $<
$(MAC_OBJ_DIR)/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS_MAC) -MMD -MP -c -o $@ $<
-include $(MAC_OBJS:.o=.d)

# Pi files compiled with the core (hosted): byte copies in build/pi, so their #include "core_port.h" finds the core's
# Mac port (core/host) through the include path, as on the Pi it finds pi/engine's (pi/engine/tests/Makefile does the same)
build/pi/%.cpp: ../pi/engine/%.cpp
	@mkdir -p $(dir $@)
	cp $< $@

# the core's objects (one per source, linked as a list: modules register in static constructors, core/Makefile CORE_O),
# compiled in core/ as core/Makefile does (its relative include paths)
$(CORE_OBJ_DIR)/_up/%.o: ../%.cpp $(CORE_HDRS)
	@mkdir -p $(dir $@)
	cd $(CORE) && $(CXX) $(CORE_CXXFLAGS) -c -o $(abspath $@) $(abspath $<)
$(CORE_OBJ_DIR)/%.o: $(CORE)/%.cpp $(CORE_HDRS)
	@mkdir -p $(dir $@)
	cd $(CORE) && $(CXX) $(CORE_CXXFLAGS) -c -o $(abspath $@) $*.cpp

$(CORE)/build/libengines.a:
	@echo "sidecar-mac needs the engines: make -C core engines"; exit 1

clean:
	rm -f ob_probe ob_probe_iokit sidecar-mac
	rm -rf build
	rm -rf *.dSYM

.PHONY: all probes clean

# The fake-Rytm self-test (no hardware): mac/tests/test_fake.sh
test: sidecar-mac
	tests/test_fake.sh
.PHONY: test
