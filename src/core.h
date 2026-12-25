/* Scheduling, time-zone and settings logic. No windows are created here, so
 * all of it can be exercised by tests/test_core.c. */
#ifndef CORE_H
#define CORE_H

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>

typedef ULONGLONG Utc;              /* 100 ns units since 1601, like FILETIME */
#define UTC_SEC    10000000ULL
#define UTC_MIN    (60 * UTC_SEC)
#define UTC_HOUR   (60 * UTC_MIN)

#define MAX_ALARMS  64
#define MAX_PINS    64
#define LABEL_LEN   64
#define ZONE_LEN    128
#define ALL_DAYS    0x7F
#define WEEKDAYS    0x3E            /* bit 0 = Sunday ... bit 6 = Saturday */
#define WEEKENDS    0x41

typedef struct {
    int      id;                    /* unique while the program runs */
    int      hour, minute;
    unsigned days;                  /* 0 = ring once, then switch off */
    BOOL     on;
    wchar_t  label[LABEL_LEN];
    Utc      next;                  /* next ring, 0 if none */
    Utc      snooze;                /* snoozed ring, 0 if none */
    Utc      lastDue;               /* stops a re-ring if the clock steps back */
} Alarm;

typedef struct {
    Alarm    alarms[MAX_ALARMS];
    int      count, nextId;
    int      timerSeconds;          /* last duration used */
    Utc      timerEnd;              /* running timer's end, 0 if not running */
    int      timerPausedMs;         /* time left on a paused timer, else 0 */
    Utc      timerSnooze;
    BOOL     onlyPinned;
    BOOL     askedAutostart, explainedTray;
    int      pinCount;
    wchar_t  pins[MAX_PINS][ZONE_LEN]; /* registry key names of time zones */
} Config;

typedef struct { int id; Utc due; wchar_t label[LABEL_LEN]; } Due;

/* Bounded string helpers: always terminated, long text is cut. (Wine's headers
 * have no strsafe.h functions.) str_fmt returns the length written. */
void   str_copy(wchar_t *out, size_t n, const wchar_t *s);
void   str_cat(wchar_t *out, size_t n, const wchar_t *s);
size_t WINAPIV str_fmt(wchar_t *out, size_t n, const wchar_t *f, ...);

Utc  utc_now(void);
Utc  utc_from_st(const SYSTEMTIME *st);
void utc_to_st(Utc t, SYSTEMTIME *st);
/* tz may be NULL for the computer's current time zone. */
BOOL utc_to_local(Utc t, const DYNAMIC_TIME_ZONE_INFORMATION *tz, SYSTEMTIME *out);

Utc  alarm_next(const Alarm *a, Utc after, const DYNAMIC_TIME_ZONE_INFORMATION *tz);
/* Collects everything that has come due, advances those alarms, then
 * recomputes every future ring. Returns how many entries went in out[]. */
int  alarms_update(Config *c, Utc now, const DYNAMIC_TIME_ZONE_INFORMATION *tz,
                   Due *out, int max);
/* Earliest thing that will ring (alarm, snooze or timer), 0 if nothing. */
Utc  next_event(const Config *c, const Alarm **which);
Alarm *alarm_by_id(Config *c, int id);
void alarms_sort(Config *c);

void format_days(unsigned days, wchar_t *out, size_t n);
void format_time(const SYSTEMTIME *local, wchar_t *out, size_t n);
void format_span(Utc span, wchar_t *out, size_t n);          /* "2 h 5 min" */

void config_load(Config *c, const wchar_t *path);
BOOL config_save(const Config *c, const wchar_t *path);

typedef struct {
    DYNAMIC_TIME_ZONE_INFORMATION tz;
    wchar_t display[160];
    const wchar_t *places;          /* extra words the search box matches */
} Zone;
int  zones_load(Zone **out);        /* sorted west to east; free with HeapFree */
BOOL zone_matches(const Zone *z, const wchar_t *search);
#endif
