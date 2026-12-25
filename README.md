# SteadyClock

A timer, alarms, stopwatch and world clock for Windows 10/11, in plain C and
Win32. One small .exe, nothing to install, no network access.

- **Timer**: counts down, then rings. Can be paused.
- **Alarms**: up to 64, each on any set of weekdays, or once if none is ticked.
- **Stopwatch**: start, stop, reset.
- **World clock**: every time zone Windows knows, searchable. Tick the ones you
  want to keep, then use "Only show ticked".

## Using it on Windows

Put `SteadyClock.exe` in a folder where it can stay, and run it. Closing the
window leaves it running in the notification area, because alarms can only ring
while it runs. To close it fully, right-click the icon and choose Exit.

- **After a restart**: leave "Start when I sign in" ticked on the Alarms page.
  Alarms cannot ring until someone has signed in.
- **Sleep**: it asks Windows to wake the PC 30 seconds before an alarm. This
  needs "Allow wake timers" set to Enable in the power plan's advanced settings,
  and some laptops ignore it on battery. A PC that is shut down is not woken.
- **Late alarms**: up to an hour late still rings. Later than that, a silent
  "Missed" window appears.
- **Volume**: it does not change the volume or unmute the PC. The alarm window
  appears either way. Sound stops after 10 minutes; the window stays.

Settings are in `%APPDATA%\SteadyClock\settings.ini`.

## Building on Linux

    sudo apt install make gcc-mingw-w64-x86-64      # for the Windows .exe
    sudo apt install wine wine64-tools libwine-dev  # for the Linux build and tests

    make windows      # build/SteadyClock.exe
    make linux        # build/linux/steadyclock
    make test         # tests, Windows build
    make test-linux   # tests, Linux build

The Linux build is compiled as Linux code but uses Wine's Win32 libraries, so
Wine must be installed to run it. "Start when I sign in" and waking from sleep
have no effect on Linux.

If Ubuntu 24.04's Wine stops with `free(): invalid pointer`, that is a packaging
bug: run `unset TMPDIR` first.

## Source

- `src/core.c`: when alarms are due, time zones, settings (tested)
- `src/main.c`: windows, sound, tray icon, wake timer
- `tests/test_core.c`: scheduling tests, including daylight saving changes
