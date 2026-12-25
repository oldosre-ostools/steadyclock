#include "core.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

/* ---- strings --------------------------------------------------------- */

void str_copy(wchar_t *out, size_t n, const wchar_t *s)
{
    size_t i;
    for (i = 0; i + 1 < n && s[i]; i++) out[i] = s[i];
    out[i] = 0;
}

void str_cat(wchar_t *out, size_t n, const wchar_t *s)
{
    size_t len = lstrlenW(out);
    str_copy(out + len, n - len, s);
}

#ifdef __WINE__         /* Linux passes "..." differently from Windows */
#define va_list  __builtin_ms_va_list
#undef  va_start
#define va_start __builtin_ms_va_start
#undef  va_end
#define va_end   __builtin_ms_va_end
#endif

size_t WINAPIV str_fmt(wchar_t *out, size_t n, const wchar_t *f, ...)
{
    va_list v;
    va_start(v, f);
    _vsnwprintf(out, n - 1, f, v);
    va_end(v);
    out[n - 1] = 0;
    return lstrlenW(out);
}

/* ---- time ------------------------------------------------------------ */

Utc utc_now(void)
{
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return ((Utc)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
}

Utc utc_from_st(const SYSTEMTIME *st)
{
    FILETIME ft;
    if (!SystemTimeToFileTime(st, &ft)) return 0;
    return ((Utc)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
}

void utc_to_st(Utc t, SYSTEMTIME *st)
{
    FILETIME ft;
    ft.dwLowDateTime = (DWORD)t;
    ft.dwHighDateTime = (DWORD)(t >> 32);
    if (!FileTimeToSystemTime(&ft, st)) ZeroMemory(st, sizeof *st);
}

/* The zone's rules for one year (daylight saving dates change over time).
 * The newer ...LocalTimeEx functions do this in one call, but Wine lacks them. */
static BOOL zone_rules(const DYNAMIC_TIME_ZONE_INFORMATION *tz, WORD year,
                       TIME_ZONE_INFORMATION *out)
{
    DYNAMIC_TIME_ZONE_INFORMATION cur;
    if (!tz) {
        if (GetDynamicTimeZoneInformation(&cur) == TIME_ZONE_ID_INVALID) return FALSE;
        tz = &cur;
    }
    if (!tz->DynamicDaylightTimeDisabled && tz->TimeZoneKeyName[0] &&
        GetTimeZoneInformationForYear(year, (DYNAMIC_TIME_ZONE_INFORMATION *)tz, out))
        return TRUE;
    /* The first part of the dynamic structure is a TIME_ZONE_INFORMATION. */
    CopyMemory(out, tz, sizeof *out);
    if (tz->DynamicDaylightTimeDisabled)        /* "adjust automatically" is off */
        out->StandardDate.wMonth = out->DaylightDate.wMonth = 0;
    return TRUE;
}

BOOL utc_to_local(Utc t, const DYNAMIC_TIME_ZONE_INFORMATION *tz, SYSTEMTIME *out)
{
    SYSTEMTIME st;
    TIME_ZONE_INFORMATION rules;
    utc_to_st(t, &st);
    return zone_rules(tz, st.wYear, &rules) &&
           SystemTimeToTzSpecificLocalTime(&rules, &st, out);
}

/* ---- alarms ---------------------------------------------------------- */

Utc alarm_next(const Alarm *a, Utc after, const DYNAMIC_TIME_ZONE_INFORMATION *tz)
{
    SYSTEMTIME local;
    TIME_ZONE_INFORMATION rules;
    Utc midnight;
    int d;

    if (!utc_to_local(after, tz, &local)) return 0;
    local.wHour = local.wMinute = local.wSecond = local.wMilliseconds = 0;
    /* A local date treated as if it were UTC, purely for calendar arithmetic. */
    midnight = utc_from_st(&local);

    for (d = 0; d <= 8; d++) {
        SYSTEMTIME day, utc;
        Utc t;
        utc_to_st(midnight + (Utc)d * 24 * UTC_HOUR, &day);
        if (a->days && !(a->days & (1u << day.wDayOfWeek))) continue;
        day.wHour = (WORD)a->hour;
        day.wMinute = (WORD)a->minute;
        if (!zone_rules(tz, day.wYear, &rules) ||
            !TzSpecificLocalTimeToSystemTime(&rules, &day, &utc)) continue;
        t = utc_from_st(&utc);
        if (t > after) return t;
    }
    return 0;
}

int alarms_update(Config *c, Utc now, const DYNAMIC_TIME_ZONE_INFORMATION *tz,
                  Due *out, int max)
{
    int i, n = 0;
    for (i = 0; i < c->count; i++) {
        Alarm *a = &c->alarms[i];
        Utc due = 0, after = now;

        if (a->snooze && a->snooze <= now) {
            due = a->snooze;
            a->snooze = 0;
        }
        if (a->on && a->next && a->next <= now) {
            due = a->next;
            a->lastDue = a->next;
            a->next = 0;
            if (!a->days) a->on = FALSE;
        }
        if (due && n < max) {
            out[n].id = a->id;
            out[n].due = due;
            str_copy(out[n].label, LABEL_LEN, a->label);
            n++;
        }
        /* Clock synchronisation can step back a few seconds just after an
         * alarm rang; that must not make the same alarm ring twice. */
        if (a->lastDue > now && a->lastDue - now < 5 * UTC_MIN) after = a->lastDue;
        a->next = a->on ? alarm_next(a, after, tz) : 0;
    }
    return n;
}

Utc next_event(const Config *c, const Alarm **which)
{
    Utc best = 0;
    int i;
    if (which) *which = NULL;
    for (i = 0; i < c->count; i++) {
        const Alarm *a = &c->alarms[i];
        if (a->next && (!best || a->next < best)) { best = a->next; if (which) *which = a; }
        if (a->snooze && (!best || a->snooze < best)) { best = a->snooze; if (which) *which = a; }
    }
    if (c->timerEnd && (!best || c->timerEnd < best)) { best = c->timerEnd; if (which) *which = NULL; }
    if (c->timerSnooze && (!best || c->timerSnooze < best)) { best = c->timerSnooze; if (which) *which = NULL; }
    return best;
}

Alarm *alarm_by_id(Config *c, int id)
{
    int i;
    for (i = 0; i < c->count; i++)
        if (c->alarms[i].id == id) return &c->alarms[i];
    return NULL;
}

static int __cdecl cmp_alarm(const void *x, const void *y)
{
    const Alarm *a = x, *b = y;
    int d = (a->hour * 60 + a->minute) - (b->hour * 60 + b->minute);
    return d ? d : a->id - b->id;
}

void alarms_sort(Config *c)
{
    qsort(c->alarms, c->count, sizeof(Alarm), cmp_alarm);
}

/* ---- text ------------------------------------------------------------ */

void format_days(unsigned days, wchar_t *out, size_t n)
{
    static const wchar_t *const names[7] =
        { L"Sun", L"Mon", L"Tue", L"Wed", L"Thu", L"Fri", L"Sat" };
    int i;
    out[0] = 0;
    if (!days)            { str_copy(out, n, L"Once"); return; }
    if (days == ALL_DAYS) { str_copy(out, n, L"Every day"); return; }
    if (days == WEEKDAYS) { str_copy(out, n, L"Weekdays"); return; }
    if (days == WEEKENDS) { str_copy(out, n, L"Weekends"); return; }
    for (i = 0; i < 7; i++)
        if (days & (1u << i)) {
            if (out[0]) str_cat(out, n, L", ");
            str_cat(out, n, names[i]);
        }
}

void format_time(const SYSTEMTIME *local, wchar_t *out, size_t n)
{
    if (!GetTimeFormatW(LOCALE_USER_DEFAULT, TIME_NOSECONDS, local, NULL, out, (int)n))
        str_fmt(out, n, L"%02d:%02d", local->wHour, local->wMinute);
}

void format_span(Utc span, wchar_t *out, size_t n)
{
    int m = (int)((span + UTC_MIN - 1) / UTC_MIN);
    int d = m / 1440, h = m / 60 % 24;
    m %= 60;
    if (d)      str_fmt(out, n, L"%d d %d h", d, h);
    else if (h) str_fmt(out, n, L"%d h %d min", h, m);
    else        str_fmt(out, n, L"%d min", m);
}

/* ---- settings -------------------------------------------------------- */

static int get_int(const wchar_t *sec, const wchar_t *key, int def, int lo, int hi,
                   const wchar_t *path)
{
    int v = (int)GetPrivateProfileIntW(sec, key, def, path);
    return v < lo || v > hi ? def : v;
}

static Utc get_utc(const wchar_t *sec, const wchar_t *key, const wchar_t *path)
{
    wchar_t s[32], *p;
    Utc v = 0;
    GetPrivateProfileStringW(sec, key, L"0", s, 32, path);
    for (p = s; *p >= '0' && *p <= '9'; p++) v = v * 10 + (*p - '0');
    return v;
}

/* Windows cuts the value to the buffer size before removing the quotes around
 * it, so read into a buffer with room to spare. */
static void get_text(const wchar_t *sec, const wchar_t *key, wchar_t *out, size_t n,
                     const wchar_t *path)
{
    wchar_t s[256];
    GetPrivateProfileStringW(sec, key, L"", s, 256, path);
    str_copy(out, n, s);
}

void config_load(Config *c, const wchar_t *path)
{
    int i, n;
    wchar_t sec[32];

    ZeroMemory(c, sizeof *c);
    c->nextId = 1;
    c->timerSeconds   = get_int(L"general", L"timer", 300, 1, 359999, path);
    c->timerEnd       = get_utc(L"general", L"timerEnd", path);
    c->timerPausedMs  = get_int(L"general", L"timerPausedMs", 0, 0, 359999999, path);
    c->timerSnooze    = get_utc(L"general", L"timerSnooze", path);
    c->onlyPinned     = get_int(L"general", L"onlyPinned", 0, 0, 1, path);
    c->askedAutostart = get_int(L"general", L"askedAutostart", 0, 0, 1, path);
    c->explainedTray  = get_int(L"general", L"explainedTray", 0, 0, 1, path);

    n = get_int(L"general", L"alarms", 0, 0, MAX_ALARMS, path);
    for (i = 0; i < n; i++) {
        Alarm *a = &c->alarms[c->count];
        str_fmt(sec, 32, L"alarm%d", i);
        a->hour = get_int(sec, L"hour", -1, 0, 23, path);
        a->minute = get_int(sec, L"minute", -1, 0, 59, path);
        if (a->hour < 0 || a->minute < 0) { ZeroMemory(a, sizeof *a); continue; }
        a->id = c->nextId++;
        a->days = (unsigned)get_int(sec, L"days", 0, 0, ALL_DAYS, path);
        a->on = get_int(sec, L"on", 1, 0, 1, path);
        a->next = get_utc(sec, L"next", path);
        a->snooze = get_utc(sec, L"snooze", path);
        get_text(sec, L"label", a->label, LABEL_LEN, path);
        c->count++;
    }
    n = get_int(L"zones", L"count", 0, 0, MAX_PINS, path);
    for (i = 0; i < n; i++) {
        str_fmt(sec, 32, L"zone%d", i);
        get_text(L"zones", sec, c->pins[c->pinCount], ZONE_LEN, path);
        if (c->pins[c->pinCount][0]) c->pinCount++;
    }
}

/* Writes a complete new file and swaps it in, so a crash or power cut leaves
 * either the old settings or the new ones, never half a file. */
BOOL config_save(const Config *c, const wchar_t *path)
{
    const size_t cap = 65536;
    wchar_t tmp[MAX_PATH + 8], *buf;
    size_t len = 0;
    HANDLE f;
    DWORD bytes, wrote = 0;
    BOOL ok;
    int i;

    buf = HeapAlloc(GetProcessHeap(), 0, cap * sizeof *buf);
    if (!buf) return FALSE;
#define PUT(...) (len += str_fmt(buf + len, cap - len, __VA_ARGS__))
    /* U+FEFF marks the file as UTF-16, which keeps any language's labels. */
    PUT(L"\xFEFF[general]\r\ntimer=%d\r\ntimerEnd=%I64u\r\ntimerPausedMs=%d\r\ntimerSnooze=%I64u\r\n",
        c->timerSeconds, c->timerEnd, c->timerPausedMs, c->timerSnooze);
    PUT(L"onlyPinned=%d\r\naskedAutostart=%d\r\nexplainedTray=%d\r\nalarms=%d\r\n",
        c->onlyPinned, c->askedAutostart, c->explainedTray, c->count);
    for (i = 0; i < c->count; i++) {
        const Alarm *a = &c->alarms[i];
        PUT(L"[alarm%d]\r\nhour=%d\r\nminute=%d\r\ndays=%u\r\non=%d\r\nnext=%I64u\r\nsnooze=%I64u\r\nlabel=\"%ls\"\r\n",
            i, a->hour, a->minute, a->days, a->on, a->next, a->snooze, a->label);
    }
    PUT(L"[zones]\r\ncount=%d\r\n", c->pinCount);
    for (i = 0; i < c->pinCount; i++) PUT(L"zone%d=\"%ls\"\r\n", i, c->pins[i]);
#undef PUT

    str_fmt(tmp, MAX_PATH + 8, L"%ls.new", path);
    f = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    bytes = (DWORD)(len * sizeof *buf);
    ok = f != INVALID_HANDLE_VALUE;
    if (ok) {
        ok = WriteFile(f, buf, bytes, &wrote, NULL) && wrote == bytes && FlushFileBuffers(f);
        CloseHandle(f);
    }
    HeapFree(GetProcessHeap(), 0, buf);
    return ok && MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}

/* ---- time zones ------------------------------------------------------ */

/* Windows names zones after only a few cities, so give the search box more. */
static const struct { const wchar_t *key, *places; } PLACES[] = {
    { L"Hawaiian Standard Time", L"Honolulu" },
    { L"Alaskan Standard Time", L"Anchorage Juneau" },
    { L"Pacific Standard Time", L"Los Angeles San Francisco San Diego Seattle Portland Las Vegas Vancouver California PST PDT" },
    { L"US Mountain Standard Time", L"Phoenix Tucson" },
    { L"Mountain Standard Time", L"Denver Salt Lake City Boise Calgary Edmonton Colorado MST MDT" },
    { L"Central Standard Time", L"Chicago Dallas Houston Austin Minneapolis New Orleans Winnipeg Texas CST CDT" },
    { L"Eastern Standard Time", L"New York Boston Washington Atlanta Miami Philadelphia Detroit Toronto Montreal Ottawa Florida EST EDT" },
    { L"Atlantic Standard Time", L"Halifax Bermuda" },
    { L"E. South America Standard Time", L"Sao Paulo Rio de Janeiro Brazil" },
    { L"Argentina Standard Time", L"Buenos Aires" },
    { L"GMT Standard Time", L"UK England Scotland Wales Ireland Portugal Britain BST" },
    { L"Romance Standard Time", L"France Spain Belgium Denmark Barcelona" },
    { L"W. Europe Standard Time", L"Germany Netherlands Italy Switzerland Austria Norway Sweden Zurich Frankfurt Munich Hamburg Milan Oslo Luxembourg" },
    { L"Central Europe Standard Time", L"Hungary Czech Slovakia Slovenia Serbia" },
    { L"Central European Standard Time", L"Poland Croatia Bosnia" },
    { L"FLE Standard Time", L"Finland Ukraine Estonia Latvia Lithuania Bulgaria Kiev" },
    { L"GTB Standard Time", L"Greece Romania" },
    { L"Turkey Standard Time", L"Ankara Turkiye" },
    { L"South Africa Standard Time", L"Johannesburg Cape Town Durban" },
    { L"W. Central Africa Standard Time", L"Lagos Nigeria" },
    { L"E. Africa Standard Time", L"Kenya Ethiopia Addis Ababa" },
    { L"Arabian Standard Time", L"Dubai UAE Emirates" },
    { L"Arab Standard Time", L"Saudi Arabia Qatar Doha" },
    { L"Pakistan Standard Time", L"Lahore" },
    { L"India Standard Time", L"Bangalore Bengaluru Hyderabad IST" },
    { L"Bangladesh Standard Time", L"Bangladesh" },
    { L"SE Asia Standard Time", L"Thailand Vietnam Indonesia Ho Chi Minh Saigon" },
    { L"China Standard Time", L"Shanghai Shenzhen Guangzhou" },
    { L"Singapore Standard Time", L"Malaysia Philippines Manila" },
    { L"Tokyo Standard Time", L"Japan Kyoto JST" },
    { L"Korea Standard Time", L"South Korea" },
    { L"AUS Eastern Standard Time", L"Australia Victoria New South Wales" },
    { L"W. Australia Standard Time", L"Australia" },
    { L"New Zealand Standard Time", L"NZ Christchurch" },
};

static int __cdecl cmp_zone(const void *x, const void *y)
{
    const Zone *a = x, *b = y;
    if (a->tz.Bias != b->tz.Bias) return a->tz.Bias > b->tz.Bias ? -1 : 1;
    return lstrcmpiW(a->display, b->display);
}

int zones_load(Zone **out)
{
    static const wchar_t root[] =
        L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Time Zones\\";
    DYNAMIC_TIME_ZONE_INFORMATION tz;
    Zone *z;
    DWORD i;
    int n = 0, cap = 256;
    size_t k;

    *out = NULL;
    z = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, cap * sizeof *z);
    if (!z) return 0;
    for (i = 0; n < cap && EnumDynamicTimeZoneInformation(i, &tz) == ERROR_SUCCESS; i++) {
        wchar_t path[256];
        HKEY key;
        z[n].tz = tz;
        str_fmt(path, 256, L"%ls%ls", root, tz.TimeZoneKeyName);
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, path, 0, KEY_READ, &key) == ERROR_SUCCESS) {
            DWORD size = sizeof z[n].display;
            if (RegLoadMUIStringW(key, L"MUI_Display", z[n].display, size, NULL, 0, NULL) != ERROR_SUCCESS
                || !z[n].display[0]) {
                size = sizeof z[n].display;
                if (RegGetValueW(key, NULL, L"Display", RRF_RT_REG_SZ, NULL,
                                 z[n].display, &size) != ERROR_SUCCESS)
                    z[n].display[0] = 0;
            }
            RegCloseKey(key);
        }
        if (!z[n].display[0]) str_copy(z[n].display, 160, tz.TimeZoneKeyName);
        z[n].places = L"";
        for (k = 0; k < sizeof PLACES / sizeof *PLACES; k++)
            if (!lstrcmpiW(PLACES[k].key, tz.TimeZoneKeyName)) z[n].places = PLACES[k].places;
        n++;
    }
    qsort(z, n, sizeof *z, cmp_zone);
    *out = z;
    return n;
}

static BOOL contains(const wchar_t *hay, const wchar_t *needle)
{
    return FindStringOrdinal(FIND_FROMSTART, hay, -1, needle, -1, TRUE) >= 0;
}

BOOL zone_matches(const Zone *z, const wchar_t *s)
{
    return !*s || contains(z->display, s) || contains(z->places, s) ||
           contains(z->tz.TimeZoneKeyName, s) || contains(z->tz.DaylightName, s);
}
