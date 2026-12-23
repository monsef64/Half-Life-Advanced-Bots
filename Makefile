# HLAB - Half-Life Advanced Bots (Metamod plugin for HLDS Linux, pre-Anniversary builds 4554+)
#
# Default build: 32-bit shared object with the system g++ (needs a
# 32-bit toolchain: `apt install g++-multilib` on Debian/Ubuntu).
# Cross-build without multilib, e.g. with Zig:
#   make CXX="zig c++ -target x86-linux-gnu" M32=
# Native sanity build (won't run inside HLDS, just checks the code):
#   make M32= TARGET=build-test/hlab_x86_64.so

CXX      ?= g++
M32      ?= -m32
CXXFLAGS ?= -O2 -fPIC -fno-exceptions -fno-rtti -Wall -Wno-unused-parameter \
            -Wno-class-memaccess -Wno-nontrivial-memcall
INCLUDES := -Isrc \
            -Ithird_party/hlsdk/dlls \
            -Ithird_party/hlsdk/engine \
            -Ithird_party/hlsdk/common \
            -Ithird_party/hlsdk/public
SRCS     := src/h_export.cpp src/meta_api.cpp src/dllapi.cpp src/engine_bot.cpp \
            src/botbrain.cpp src/navgraph.cpp src/navbuilder.cpp src/skill.cpp
OBJS     := $(SRCS:%.cpp=build32/%.o)
TARGET   ?= packaging/addons/hlab/hlab_i386.so
LDFLAGS  := -shared -nostdlib

# Standalone-mod build (no Metamod): the same engine_bot core linked
# with shim_glue.cpp instead of the metamod glue.  Produces the game
# DLL for the "hlab" mod folder (see packaging/standalone/).
SHIM_SRCS := src/shim_glue.cpp src/engine_bot.cpp src/botbrain.cpp \
             src/navgraph.cpp src/navbuilder.cpp src/skill.cpp
SHIM_OBJS  := $(SHIM_SRCS:%.cpp=build32/%.o)
SHIM_TARGET ?= packaging/standalone/hlab/dlls/hl_i386.so

TEST_BIN := build-test/test_hlab
TEST_SRCS := tests/test_hlab.cpp src/skill.cpp src/navgraph.cpp src/navbuilder.cpp src/botbrain.cpp

.PHONY: all clean test install standalone install-standalone
all: $(TARGET) standalone

$(TARGET): $(OBJS)
	mkdir -p $(dir $@)
	$(CXX) $(M32) $(LDFLAGS) -o $@ $(OBJS) -lc -lm
	@echo "Built $@"
	@readelf -h $@ 2>/dev/null | grep -E "Class|Machine" || true

$(SHIM_TARGET): $(SHIM_OBJS)
	mkdir -p $(dir $@)
	$(CXX) $(M32) $(LDFLAGS) -o $@ $(SHIM_OBJS) -lc -lm -Wl,--no-as-needed -Wl,--version-script=src/shim.exports -ldl
	@echo "Built $@"
	@readelf -h $@ 2>/dev/null | grep -E "Class|Machine" || true

# Stage a complete standalone mod folder (game DLL + config assets)
# at packaging/standalone/hlab/, mirroring a valve/-style game dir.
standalone: $(SHIM_TARGET)
	@for f in hlab.cfg names.txt chat.txt; do \
		cp -f packaging/addons/hlab/$$f packaging/standalone/hlab/$$f; \
	done
	@echo "Standalone mod staged in packaging/standalone/hlab/ (run ./hlds_run -game hlab)"

build32/%.o: %.cpp
	mkdir -p $(dir $@)
	$(CXX) $(M32) $(CXXFLAGS) $(INCLUDES) -c $< -o $@

# Native unit tests for the engine-agnostic core (no -m32).
test: $(TEST_BIN)
	./$(TEST_BIN)

$(TEST_BIN): $(TEST_SRCS) $(wildcard src/*.h)
	mkdir -p build-test
	$(CXX) -std=c++14 -O2 -Wall -Wno-class-memaccess -Wno-unused-parameter \
		-Isrc $(TEST_SRCS) -o $@ -lm

# Install into a Half-Life dedicated server tree:
#   make install HLDS_DIR=/path/to/hlds GAME=valve
HLDS_DIR ?=
GAME     ?= valve
install: $(TARGET) standalone
	@test -n "$(HLDS_DIR)" || { echo "usage: make install HLDS_DIR=/path/to/hlds [GAME=valve]"; exit 1; }
	./packaging/install.sh "$(HLDS_DIR)" "$(GAME)"

# Install the standalone mod (no Metamod needed):
#   make install-standalone HLDS_DIR=/path/to/hlds
install-standalone: standalone
	@test -n "$(HLDS_DIR)" || { echo "usage: make install-standalone HLDS_DIR=/path/to/hlds"; exit 1; }
	./packaging/install_standalone.sh "$(HLDS_DIR)"

clean:
	rm -rf build32 build-test dist
