# Builds on Linux. Run "make help" for the targets.
CROSS   ?= x86_64-w64-mingw32-
CFLAGS  ?= -O2
WARN     = -Wall -Wextra -Wno-missing-field-initializers
DEFS     = -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00
LIBS     = -lcomctl32 -lshell32 -lshlwapi -lole32 -lwinmm -ladvapi32 -lgdi32 -luser32
SRC      = src/main.c src/core.c
HDR      = src/core.h src/resource.h
RES      = src/app.rc src/app.manifest src/app.ico src/resource.h
B        = build
WINE    ?= wine

.PHONY: all windows linux test test-linux run clean help
all: windows

help:
	@echo "make windows     build/SteadyClock.exe, for Windows 10/11 (needs mingw-w64)"
	@echo "make linux       build/linux/steadyclock, a Linux build (needs Wine and its dev package)"
	@echo "make test        run the scheduling tests, Windows build, under Wine"
	@echo "make test-linux  run the scheduling tests, Linux build"
	@echo "make run         run the Windows build under Wine"

windows: $(B)/SteadyClock.exe
linux: $(B)/linux/steadyclock

$(B)/SteadyClock.exe: $(SRC) $(HDR) $(B)/app.res.o
	$(CROSS)gcc $(CFLAGS) $(WARN) $(DEFS) -municode -mwindows -static -s -o $@ $(SRC) $(B)/app.res.o $(LIBS)

$(B)/app.res.o: $(RES)
	@mkdir -p $(B)
	$(CROSS)windres -I src -O coff -o $@ src/app.rc

# Winelib: the same source compiled to a native Linux library, which Wine's
# loader runs. The "steadyclock" script starts it.
$(B)/linux/steadyclock: $(SRC) $(HDR) $(RES)
	@mkdir -p $(B)/linux
	wrc -I src -o $(B)/linux/app.res src/app.rc
	winegcc $(CFLAGS) $(WARN) $(DEFS) -mno-cygwin -municode -mwindows -o $(B)/linux/steadyclock.exe $(SRC) $(B)/linux/app.res $(LIBS)
	mv $(B)/linux/steadyclock.exe $@

$(B)/test_core.exe: tests/test_core.c src/core.c src/core.h
	@mkdir -p $(B)
	$(CROSS)gcc $(CFLAGS) $(WARN) -static -o $@ tests/test_core.c src/core.c

test: $(B)/test_core.exe
	$(WINE) $<

$(B)/linux/test_core.exe: tests/test_core.c src/core.c src/core.h
	@mkdir -p $(B)/linux
	winegcc $(CFLAGS) $(WARN) -mno-cygwin -mconsole -o $@ tests/test_core.c src/core.c

test-linux: $(B)/linux/test_core.exe
	$<

run: windows
	$(WINE) $(B)/SteadyClock.exe

clean:
	rm -rf $(B)
