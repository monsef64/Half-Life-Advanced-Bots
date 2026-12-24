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

TEST_BIN := build-test/test_hlab
TEST_SRCS := tests/test_hlab.cpp src/skill.cpp src/navgraph.cpp src/navbuilder.cpp src/botbrain.cpp

.PHONY: all clean test install
all: $(TARGET)

$(TARGET): $(OBJS)
	mkdir -p $(dir $@)
	$(CXX) $(M32) $(LDFLAGS) -o $@ $(OBJS) -lc -lm
	@echo "Built $@"
	@readelf -h $@ 2>/dev/null | grep -E "Class|Machine" || true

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
install: $(TARGET)
	@test -n "$(HLDS_DIR)" || { echo "usage: make install HLDS_DIR=/path/to/hlds [GAME=valve]"; exit 1; }
	./packaging/install.sh "$(HLDS_DIR)" "$(GAME)"

clean:
	rm -rf build32 build-test dist
