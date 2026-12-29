CC ?= cc
CFLAGS ?= -O2 -std=c99 -Wall -Wextra -Icore/include
# ASan 构建：make ASAN=1 test PAK=/path/to/SCR.pak
ifdef ASAN
CFLAGS += -O1 -g -fsanitize=address,undefined
LDFLAGS += -fsanitize=address,undefined
endif

CORE_SRCS = core/src/version.c \
            core/src/pak/lzss.c \
            core/src/pak/pak.c \
            core/src/scw/scw.c \
            core/src/render/render.c \
            core/src/vm/vm.c \
            core/src/text/text.c \
            core/src/audio/audio.c \
            core/src/engine/engine.c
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

# 用法：make test PAK=/path/to/SCR.pak（PAK 可省略，只跑合成测试）
test: build/render_test build/headless_test build/vm_test build/engine_test build/audio_test build/save_test
	./build/render_test
	./build/audio_test
	./build/save_test $(PAK)
	./build/engine_test $(PAK)
	@if [ -n "$(PAK)" ]; then ./build/headless_test $(PAK) && ./build/vm_test $(PAK); fi

clean:
	rm -rf build libopengswin2.a

.PHONY: all test clean
