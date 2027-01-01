CC ?= cc
CFLAGS ?= -O2 -std=c99 -Wall -Wextra -Icore/include
# ASan 构建：make ASAN=1 test PAK=/path/to/SCR.pak
ifdef ASAN
CFLAGS += -O1 -g -fsanitize=address,undefined
LDFLAGS += -fsanitize=address,undefined
endif

CORE_SRCS = core/common/version.c \
            core/common/pak/lzss.c \
            core/gswin2/pak/pak.c \
            core/common/pak/inflate.c \
            core/gswin2/scw/scw.c \
            core/common/render/render.c \
            core/gswin2/vm/vm.c \
            core/common/text/text.c \
            core/common/audio/audio.c \
            core/gswin2/engine/engine.c \
            core/common/backend/backend.c \
            core/common/launcher/launcher.c \
            core/gswin2/backend/backend.c \
            core/gswin5/backend/backend.c \
            core/gswin5/pak/pak5.c \
            core/gswin5/scw/scw5.c \
            core/gswin5/render/img5.c \
            core/gswin5/vm/opcodes.c \
            core/gswin5/vm/vm5.c \
            core/gswin5/save/save5.c
CORE_OBJS = $(CORE_SRCS:%.c=build/%.o)

all: libopengswin2.a

build/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

libopengswin2.a: $(CORE_OBJS)
	ar rcs $@ $^

build/headless_test: tests/headless_test.c libopengswin2.a
	@mkdir -p build
	$(CC) $(CFLAGS) $< -L. -lopengswin2 $(LDFLAGS) -lm -o $@

build/render_test: tests/render_test.c libopengswin2.a
	@mkdir -p build
	$(CC) $(CFLAGS) $< -L. -lopengswin2 $(LDFLAGS) -lm -o $@

build/vm_test: tests/vm_test.c libopengswin2.a
	@mkdir -p build
	$(CC) $(CFLAGS) $< -L. -lopengswin2 $(LDFLAGS) -lm -o $@

build/engine_test: tests/engine_test.c libopengswin2.a
	@mkdir -p build
	$(CC) $(CFLAGS) $< -L. -lopengswin2 $(LDFLAGS) -lm -o $@

build/audio_test: tests/audio_test.c libopengswin2.a
	@mkdir -p build
	$(CC) $(CFLAGS) $< -L. -lopengswin2 $(LDFLAGS) -lm -o $@

build/save_test: tests/save_test.c libopengswin2.a
	@mkdir -p build
	$(CC) $(CFLAGS) $< -L. -lopengswin2 $(LDFLAGS) -lm -o $@

build/orig_save_test: tests/orig_save_test.c libopengswin2.a
	@mkdir -p build
	$(CC) $(CFLAGS) $< -L. -lopengswin2 $(LDFLAGS) -lm -o $@

build/arch_test: tests/arch_test.c libopengswin2.a
	@mkdir -p build
	$(CC) $(CFLAGS) $< -L. -lopengswin2 $(LDFLAGS) -lm -o $@

build/launcher_test: tests/launcher_test.c libopengswin2.a
	@mkdir -p build
	$(CC) $(CFLAGS) $< -L. -lopengswin2 $(LDFLAGS) -lm -o $@

build/shell_cfg_test: tests/shell_cfg_test.c platform/linux/font_menu_cjk.h
	@mkdir -p build
	$(CC) $(CFLAGS) $< $(LDFLAGS) -lm -o $@

build/gswin5_test: tests/gswin5_test.c libopengswin2.a
	@mkdir -p build
	$(CC) $(CFLAGS) $< -L. -lopengswin2 $(LDFLAGS) -lm -o $@

# 用法：make test PAK=/path/to/SCR.pak（PAK 可省略，只跑合成测试）
test: build/arch_test build/gswin5_test build/launcher_test build/shell_cfg_test build/render_test build/headless_test build/vm_test build/engine_test build/audio_test build/save_test build/orig_save_test
	./build/arch_test
	./build/launcher_test
	./build/shell_cfg_test
	./build/gswin5_test $(PAK5)
	./build/render_test
	./build/audio_test
	./build/save_test $(PAK)
	./build/orig_save_test
	./build/engine_test $(PAK)
	@if [ -n "$(PAK)" ]; then ./build/headless_test $(PAK) && ./build/vm_test $(PAK); fi

# Linux / PortMaster SDL2 壳（动态链接系统 SDL2）
SDL_CFLAGS ?= $(shell pkg-config --cflags sdl2 2>/dev/null || sdl2-config --cflags)
SDL_LIBS ?= $(shell pkg-config --libs sdl2 2>/dev/null || sdl2-config --libs)
build/opengswin: platform/linux/main.c libopengswin2.a
	@mkdir -p build
	$(CC) $(CFLAGS) $(SDL_CFLAGS) $< -L. -lopengswin2 $(SDL_LIBS) $(LDFLAGS) -lm -o $@

linux: build/opengswin

# 基准：make bench [PAK=/path/to/SCR.pak]（--wrap 统计分配次数，glibc）
build/bench: tests/bench.c libopengswin2.a
	@mkdir -p build
	$(CC) $(CFLAGS) $< -L. -lopengswin2 $(LDFLAGS) -lm -Wl,--wrap,malloc -Wl,--wrap,calloc -o $@

bench: build/bench
	./build/bench $(PAK)

clean:
	rm -rf build libopengswin2.a

.PHONY: all test clean linux bench
