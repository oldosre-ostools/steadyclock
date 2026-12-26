# Builds on Linux. Run "make help" for the targets.
CROSS   ?= x86_64-w64-mingw32-
CFLAGS  ?= -O2
WARN     = -Wall -Wextra -Wno-missing-field-initializers
DEFS     = -DUNICODE -D_UNICODE -D_WIN32_WINNT=0x0A00
OPT      = -ffunction-sections -Wl,--gc-sections
AGENT    = src/agent.c src/core.c src/sound.c
UI       = src/ui.c src/core.c src/sound.c src/zones.c
ALIBS    = -lshell32 -lwinmm -lgdi32 -luser32
ULIBS    = -lcomctl32 -lshell32 -lshlwapi -lwinmm -ladvapi32 -lgdi32 -luser32
HDR      = src/core.h src/resource.h
RES      = src/common.rc src/app.manifest src/app.ico src/resource.h
TEST     = tests/test_core.c src/core.c src/zones.c src/sound.c
B        = build
L        = build/linux
WINE    ?= wine
WINBUILD = $(CROSS)gcc $(CFLAGS) $(OPT) $(WARN) $(DEFS) -municode -mwindows -static -s
LINBUILD = winegcc $(CFLAGS) $(WARN) $(DEFS) -mno-cygwin -municode -mwindows

.PHONY: all windows linux test test-linux run clean help
all: windows

help:
	@echo "make windows     build/SteadyClock.exe and SteadyClockAgent.exe (needs mingw-w64)"
	@echo "make linux       the same two programs for Linux, in build/linux (needs Wine's dev package)"
	@echo "make test        run the tests, Windows build, under Wine"
	@echo "make test-linux  run the tests, Linux build"
	@echo "make run         run the Windows build under Wine"

windows: $(B)/SteadyClock.exe $(B)/SteadyClockAgent.exe
linux: $(L)/steadyclock $(L)/steadyclock-agent

$(B)/%.res.o: src/%.rc $(RES)
	@mkdir -p $(B)
	$(CROSS)windres -I src -O coff -o $@ $<

$(B)/SteadyClock.exe: $(UI) $(HDR) $(B)/ui.res.o
	$(WINBUILD) -o $@ $(UI) $(B)/ui.res.o $(ULIBS)

$(B)/SteadyClockAgent.exe: $(AGENT) $(HDR) $(B)/agent.res.o
	$(WINBUILD) -o $@ $(AGENT) $(B)/agent.res.o $(ALIBS)

# Winelib: the same source compiled to native Linux libraries, which Wine's
# loader runs. The scripts without an extension start them.
$(L)/%.res: src/%.rc $(RES)
	@mkdir -p $(L)
	wrc -I src -o $@ $<

$(L)/steadyclock: $(UI) $(HDR) $(L)/ui.res
	$(LINBUILD) -o $@.exe $(UI) $(L)/ui.res $(ULIBS)
	mv $@.exe $@

$(L)/steadyclock-agent: $(AGENT) $(HDR) $(L)/agent.res
	$(LINBUILD) -o $@.exe $(AGENT) $(L)/agent.res $(ALIBS)
	mv $@.exe $@

$(B)/test_core.exe: $(TEST) src/core.h
	@mkdir -p $(B)
	$(CROSS)gcc $(CFLAGS) $(WARN) -static -o $@ $(TEST) -lshell32 -lwinmm

test: $(B)/test_core.exe
	$(WINE) $<

$(B)/linux/test_core.exe: $(TEST) src/core.h
	@mkdir -p $(B)/linux
	winegcc $(CFLAGS) $(WARN) -mno-cygwin -mconsole -o $@ $(TEST) -lshell32 -lwinmm -luser32 -ladvapi32

test-linux: $(B)/linux/test_core.exe
	$<

run: windows
	$(WINE) $(B)/SteadyClock.exe

clean:
	rm -rf $(B)
