CC ?= cc
CFLAGS ?= -O2 -std=c99 -Wall -Wextra -Icore/include

core/src/%.o: core/src/%.c
	$(CC) $(CFLAGS) -c $< -o $@

libopengswin2.a: core/src/version.o
	ar rcs $@ $^

clean:
	rm -f core/src/*.o libopengswin2.a

.PHONY: clean
