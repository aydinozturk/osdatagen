# osdatagen - plain C99, no dependencies.
#   make                 optimized build
#   make debug           AddressSanitizer + UBSan build
#   make check           build, then run the synthetic test tree in host mode
# Windows (MSVC, not yet built or tested):  cl /O2 /Fe:osdatagen.exe src\*.c
# Windows (MinGW, not yet built or tested): x86_64-w64-mingw32-gcc -O2 -o osdatagen.exe src/*.c -lshell32
CC      ?= cc
CFLAGS  ?= -O2
WARN     = -std=c99 -Wall -Wextra -Wno-unused-parameter
SRC      = $(wildcard src/*.c)

osdatagen: $(SRC) src/osdg.h
	$(CC) $(WARN) $(CFLAGS) -o $@ $(SRC)

debug: $(SRC) src/osdg.h
	$(CC) $(WARN) -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -o osdatagen-debug $(SRC)

check: osdatagen
	sh test/check.sh ./osdatagen

clean:
	rm -rf osdatagen osdatagen-debug osdatagen-debug.dSYM test/out
.PHONY: debug check clean
