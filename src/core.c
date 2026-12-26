#include "core.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <shlobj.h>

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

/* now = 0 leaves out the "(in ...)" part. */
void format_when(Utc t, Utc now, wchar_t *out, size_t n)
{
    SYSTEMTIME st;
    wchar_t d[64], c[64], span[40];
    if (!t || !utc_to_local(t, NULL, &st)) { out[0] = 0; return; }
    GetDateFormatW(LOCALE_USER_DEFAULT, 0, &st, L"ddd, MMM d", d, 64);
    format_time(&st, c, 64);
    str_fmt(out, n, L"%ls, %ls", d, c);
    if (!now) return;
    format_span(t > now ? t - now : 0, span, 40);
    str_fmt(out, n, L"%ls, %ls (in %ls)", d, c, span);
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
    c->timerSeconds   = get_int(L"general", L"timer", 300, 1, 359999, path);
    c->timerEnd       = get_utc(L"general", L"timerEnd", path);
    c->timerPausedMs  = get_int(L"general", L"timerPausedMs", 0, 0, 359999999, path);
    c->timerSnooze    = get_utc(L"general", L"timerSnooze", path);
    c->watchStart     = get_utc(L"general", L"watchStart", path);
    c->watchTotalMs   = get_utc(L"general", L"watchTotalMs", path);
    get_text(L"general", L"sound", c->sound, SOUND_LEN, path);
    if (!c->sound[0]) str_copy(c->sound, SOUND_LEN, L"harp");
    c->onlyPinned     = get_int(L"general", L"onlyPinned", 0, 0, 1, path);
    c->askedAutostart = get_int(L"general", L"askedAutostart", 0, 0, 1, path);
    c->nextId         = get_int(L"general", L"nextId", 1, 1, 0x7FFFFFFF, path);

    n = get_int(L"general", L"alarms", 0, 0, MAX_ALARMS, path);
    for (i = 0; i < n; i++) {
        Alarm *a = &c->alarms[c->count];
        str_fmt(sec, 32, L"alarm%d", i);
        a->hour = get_int(sec, L"hour", -1, 0, 23, path);
        a->minute = get_int(sec, L"minute", -1, 0, 59, path);
        if (a->hour < 0 || a->minute < 0) { ZeroMemory(a, sizeof *a); continue; }
        a->id = get_int(sec, L"id", 0, 1, 0x7FFFFFFE, path);
        if (!a->id || alarm_by_id(c, a->id) != NULL) a->id = c->nextId;
        if (a->id >= c->nextId) c->nextId = a->id + 1;
        a->days = (unsigned)get_int(sec, L"days", 0, 0, ALL_DAYS, path);
        a->on = get_int(sec, L"on", 1, 0, 1, path);
        a->next = get_utc(sec, L"next", path);
        a->snooze = get_utc(sec, L"snooze", path);
        a->lastDue = get_utc(sec, L"lastDue", path);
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
    PUT(L"watchStart=%I64u\r\nwatchTotalMs=%I64u\r\n", c->watchStart, c->watchTotalMs);
    PUT(L"sound=%ls\r\n", c->sound);
    PUT(L"onlyPinned=%d\r\naskedAutostart=%d\r\nnextId=%d\r\nalarms=%d\r\n",
        c->onlyPinned, c->askedAutostart, c->nextId, c->count);
    for (i = 0; i < c->count; i++) {
        const Alarm *a = &c->alarms[i];
        PUT(L"[alarm%d]\r\nid=%d\r\nhour=%d\r\nminute=%d\r\ndays=%u\r\non=%d\r\nnext=%I64u\r\nsnooze=%I64u\r\nlastDue=%I64u\r\nlabel=\"%ls\"\r\n",
            i, a->id, a->hour, a->minute, a->days, a->on, a->next, a->snooze, a->lastDue, a->label);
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

/* ---- sharing the settings between the two programs ------------------- */

static wchar_t s_path[MAX_PATH];
static HANDLE s_lock;
static BOOL s_loaded;
static FILETIME s_time;
static ULONGLONG s_index;

void store_init(const wchar_t *path)
{
    wchar_t dir[MAX_PATH];
    s_loaded = FALSE;
    if (!s_lock) s_lock = CreateMutexW(NULL, FALSE, L"Local\\SteadyClockSettings");
    if (path) { str_copy(s_path, MAX_PATH, path); return; }
    if (SHGetFolderPathW(NULL, CSIDL_APPDATA | CSIDL_FLAG_CREATE, NULL, 0, dir) != S_OK)
        GetTempPathW(MAX_PATH, dir);
    str_cat(dir, MAX_PATH, L"\\SteadyClock");
    CreateDirectoryW(dir, NULL);
    str_fmt(s_path, MAX_PATH, L"%ls\\settings.ini", dir);
}

/* Reads the file if it is not the one last seen. Every save makes a new file,
 * so its index changes even when two saves share a time stamp. */
static BOOL store_load(Config *c, BOOL seenOnly)
{
    BY_HANDLE_FILE_INFORMATION fi;
    ULONGLONG index;
    BOOL ok;
    HANDLE f = CreateFileW(s_path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, 0, NULL);
    if (f == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        if (e != ERROR_FILE_NOT_FOUND && e != ERROR_PATH_NOT_FOUND) return FALSE;
        if (!s_loaded && !seenOnly) config_load(c, s_path);     /* defaults */
        s_loaded = TRUE;
        return TRUE;
    }
    ok = GetFileInformationByHandle(f, &fi);
    if (ok) {
        index = ((ULONGLONG)fi.nFileIndexHigh << 32) | fi.nFileIndexLow;
        if (!seenOnly && (!s_loaded || index != s_index || CompareFileTime(&fi.ftLastWriteTime, &s_time)))
            config_load(c, s_path);
        s_index = index;
        s_time = fi.ftLastWriteTime;
        s_loaded = TRUE;
    }
    CloseHandle(f);
    return ok;
}

BOOL store_begin(Config *c)
{
    DWORD r = WaitForSingleObject(s_lock, 3000);
    if (r != WAIT_OBJECT_0 && r != WAIT_ABANDONED) return FALSE;
    /* An unreadable file must not be mistaken for an empty one, or the next
     * save would wipe every alarm. */
    if (store_load(c, FALSE)) return TRUE;
    ReleaseMutex(s_lock);
    return FALSE;
}

BOOL store_end(Config *c, BOOL save)
{
    BOOL ok = TRUE;
    if (save) {
        ok = config_save(c, s_path);
        if (ok) store_load(c, TRUE);
    }
    ReleaseMutex(s_lock);
    return ok;
}

void notify(const wchar_t *windowClass)
{
    HWND h = FindWindowW(windowClass, NULL);
    if (h) PostMessageW(h, WM_SETTINGS_CHANGED, 0, 0);
}

void sibling_path(const wchar_t *file, wchar_t *out, size_t n)
{
    wchar_t *p;
    GetModuleFileNameW(NULL, out, (DWORD)n);
    out[n - 1] = 0;
    for (p = out + lstrlenW(out); p > out && p[-1] != '\\'; p--) {}
    *p = 0;
    str_cat(out, n, file);
}

BOOL launch(const wchar_t *file)
{
    wchar_t exe[MAX_PATH], cmd[MAX_PATH + 3];
    STARTUPINFOW si = { sizeof si };
    PROCESS_INFORMATION pi;
    sibling_path(file, exe, MAX_PATH);
    str_fmt(cmd, MAX_PATH + 3, L"\"%ls\"", exe);
    if (!CreateProcessW(exe, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) return FALSE;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return TRUE;
}

LONGLONG now_ms(void)
{
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return c.QuadPart / f.QuadPart * 1000 + c.QuadPart % f.QuadPart * 1000 / f.QuadPart;
}
