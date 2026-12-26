# SteadyClock

A timer, alarms, stopwatch and world clock for Windows 10/11, in plain C and
Win32. Nothing to install, no network access. It is two small programs:

- **SteadyClockAgent.exe** runs in the background from sign-in. It rings alarms
  and timers, wakes the PC for them, and shows the icon near the taskbar clock.
  It sleeps until the next alarm is due, apart from one short check a minute.
- **SteadyClock.exe** is the window where you set things up. Close it whenever
  you like: alarms, timers and the stopwatch carry on without it.

## Features

- **Timer**: counts down, then rings. Can be paused.
- **Alarms**: up to 64, each on any set of weekdays, or once if none is ticked.
- **Sounds**: harp, chimes, daybreak, music box, marimba or plain beeps, plus the
  alarm sounds that come with Windows. Chosen on the Alarms page; used for
  timers too.
- **Stopwatch**: start, stop, reset.
- **World clock**: every time zone Windows knows, searchable. Tick the ones you
  want to keep, then use "Only show ticked".

## Using it on Windows

Put both programs in the same folder, somewhere they can stay, and run
`SteadyClock.exe`. It starts the agent for you. Click the agent's icon to open
the window again; right-click it and choose Exit to stop alarms altogether.

- **After a restart**: keep "Start when I sign in" ticked on the Alarms page.
  Alarms cannot ring until someone has signed in.
- **Sleep**: it asks Windows to wake the PC 30 seconds before an alarm. This
  needs "Allow wake timers" set to Enable in the power plan's advanced settings,
  and some laptops ignore it on battery. A PC that is shut down is not woken.
- **Late alarms**: up to an hour late still rings. Later than that, a silent
  "Missed" window appears.
- **Volume**: it does not change the volume or unmute the PC. The alarm window
  appears either way. Sound stops after 10 minutes; the window stays.

Settings are in `%APPDATA%\SteadyClock\settings.ini`, which both programs use.

**Updating from the single-program version:** choose Exit from the old one's
icon, replace it with the two new files, and open `SteadyClock.exe`. Alarms are
kept, and the sign-in entry is switched to the agent.

## Building on Linux

    sudo apt install make gcc-mingw-w64-x86-64      # for the Windows .exe
    sudo apt install wine wine64-tools libwine-dev  # for the Linux build and tests

    make windows      # build/SteadyClock.exe and SteadyClockAgent.exe
    make linux        # build/linux/steadyclock and steadyclock-agent
    make test         # tests, Windows build
    make test-linux   # tests, Linux build

The Linux build is compiled as Linux code but uses Wine's Win32 libraries, so
Wine must be installed to run it. "Start when I sign in" and waking from sleep
have no effect on Linux.

If Ubuntu 24.04's Wine stops with `free(): invalid pointer`, that is a packaging
bug: run `unset TMPDIR` first.

## Source

- `src/agent.c`: the agent: ringing, tray icon, wake timer
- `src/ui.c`: the interface
- `src/core.c`: shared: when alarms are due, the settings file and its locking
- `src/sound.c`, `src/zones.c`: the alarm sound; the list of time zones
- `tests/test_core.c`: tests for scheduling, daylight saving and settings
