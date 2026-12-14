# Builds the Play Pod card: a ShellUI worker embedded in its loader service.
PS5_PAYLOAD_SDK ?= /opt/ps5-payload-sdk
CXX_PS5 := $(PS5_PAYLOAD_SDK)/bin/prospero-clang++
CC_PS5 := $(PS5_PAYLOAD_SDK)/bin/prospero-clang
VENDOR := vendor/shellui-loader
SOURCES := $(sort $(wildcard src/app/* src/core/* ../src/*.h $(VENDOR)/*))
# Baked into both halves; the loader refuses a worker from another build.
BUILD_ID := $(shell cat $(SOURCES) | sha256sum | cut -c1-16)
HARDEN := -fstack-protector-strong -Wformat -Wformat-security
FLAGS := -O2 -march=znver2 -fPIC -std=c++20 -fno-exceptions -fno-rtti -fno-threadsafe-statics -Wall -Wextra -Werror \
 -Wformat -Wformat-security -fno-omit-frame-pointer -Isrc -Isrc/core -Isrc/app -I$(VENDOR) \
 -DOVERLAY_BUILD=0x$(BUILD_ID)ULL -DOVERLAY_APP_VINTENDO -DOVERLAY_VINTENDO_RUNTIME
SERVICE := build/vintendo-shellui-service.elf
OBJECTS := build/parent.o build/pt.o build/loader.o build/injector.o build/remote-call.o build/blob.o

all: $(SERVICE)
build:
	mkdir -p build
# The worker runs inside SceShellUI and must not gain imports, so no stack protector there.
build/worker.elf: $(SOURCES) Makefile | build
	$(CXX_PS5) $(FLAGS) -nostdlib++ -shared -Wl,-e,elf_main -Wl,-Bsymbolic -Wl,--hash-style=sysv src/core/worker.cpp -lkernel_sys -lSceLibcInternal -o $@
	python3 tools/check_elf.py $@
build/blob.c: build/worker.elf tools/embed.py
	python3 tools/embed.py $< $@
build/blob.o: build/blob.c
	$(CC_PS5) -O2 -fPIC -c $< -o $@
build/parent.o: src/core/parent.cpp $(SOURCES) Makefile | build
	$(CXX_PS5) $(FLAGS) -fstack-protector-strong -DOVERLAY_MODE=5 -c $< -o $@
build/pt.o: $(VENDOR)/pt.c $(SOURCES) | build
	$(CC_PS5) -O2 -fPIC -Wall -Wextra -Werror $(HARDEN) -I$(VENDOR) -c $< -o $@
build/loader.o: $(VENDOR)/stable_elfldr_bridge.c $(SOURCES) | build
	$(CC_PS5) -O2 -fPIC $(HARDEN) -I$(VENDOR) -c $< -o $@
build/injector.o: $(VENDOR)/stable_shellui_injector.cpp $(SOURCES) | build
	$(CXX_PS5) $(FLAGS) -fstack-protector-strong -c $< -o $@
build/remote-call.o: $(VENDOR)/remote_call.cpp $(SOURCES) | build
	$(CXX_PS5) $(FLAGS) -fstack-protector-strong -c $< -o $@
$(SERVICE): $(OBJECTS)
	$(CXX_PS5) $(FLAGS) -fstack-protector-strong $^ -o $@
clean:
	rm -rf build
.PHONY: all clean
