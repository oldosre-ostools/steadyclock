/* Console tests for the scheduling logic. Every case passes in its own clock
 * and time zone, so results do not depend on the machine running them. */
#include "../src/core.h"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

static int failed, checks;
#define CHECK(x) do { checks++; if (!(x)) { failed++; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

static DYNAMIC_TIME_ZONE_INFORMATION NY;

/* New York local time -> UTC, with the offset given explicitly. */
static Utc ny(int y, int mo, int d, int h, int mi, int s, int offset)
{
    SYSTEMTIME st = {0};
    st.wYear = (WORD)y; st.wMonth = (WORD)mo; st.wDay = (WORD)d;
    st.wHour = (WORD)h; st.wMinute = (WORD)mi; st.wSecond = (WORD)s;
    return utc_from_st(&st) + (Utc)offset * UTC_HOUR;
}

static Config C;
static Due D[MAX_ALARMS];
static Alarm *add(int h, int m, unsigned days)
{
    Alarm *a = &C.alarms[C.count++];
    ZeroMemory(a, sizeof *a);
    a->id = C.count; a->hour = h; a->minute = m; a->days = days; a->on = TRUE;
    return a;
}
static void reset(void) { ZeroMemory(&C, sizeof C); }

static void test_days(void)
{
    /* 2026-12-24 is a Thursday; New York is on EST (UTC-5). */
    Alarm *a;
    Utc now = ny(2026, 12, 24, 8, 0, 0, 5);
    int i;
    for (i = 0; i < 7; i++) {
        int ahead = (i - 4 + 7) % 7;
        reset(); a = add(9, 30, 1u << i);
        CHECK(alarm_next(a, now, &NY) == ny(2026, 12, 24 + ahead, 9, 30, 0, 5));
        a->hour = 7;            /* already gone by today */
        CHECK(alarm_next(a, now, &NY) == ny(2026, 12, 24, 7, 30, 0, 5) + (Utc)(ahead ? ahead : 7) * 24 * UTC_HOUR);
    }
    reset(); a = add(7, 0, (1 << 1) | (1 << 3) | (1 << 5));           /* Mon Wed Fri */
    CHECK(alarm_next(a, now, &NY) == ny(2026, 12, 25, 7, 0, 0, 5));
    CHECK(alarm_next(a, ny(2026, 12, 25, 7, 0, 0, 5), &NY) == ny(2026, 12, 28, 7, 0, 0, 5));
    a->days = 0;                                                      /* once: tomorrow */
    CHECK(alarm_next(a, now, &NY) == ny(2026, 12, 25, 7, 0, 0, 5));
    a->days = ALL_DAYS;                                               /* across new year */
    CHECK(alarm_next(a, ny(2026, 12, 31, 12, 0, 0, 5), &NY) == ny(2027, 1, 1, 7, 0, 0, 5));
}

static void test_dst(void)
{
    /* 2026: clocks go forward 8 March 02:00, back 1 November 02:00. */
    Alarm *a;
    Utc t, u;
    int rings = 0;
    reset(); a = add(7, 0, ALL_DAYS);
    t = alarm_next(a, ny(2026, 3, 7, 7, 0, 0, 5), &NY);
    CHECK(t == ny(2026, 3, 8, 7, 0, 0, 4));                           /* 23 h later */
    t = alarm_next(a, ny(2026, 10, 31, 7, 0, 0, 4), &NY);
    CHECK(t == ny(2026, 11, 1, 7, 0, 0, 5));                          /* 25 h later */

    /* 02:30 does not exist on 8 March: still ring exactly once that night. */
    a->hour = 2; a->minute = 30;
    t = ny(2026, 3, 8, 0, 0, 0, 5);
    u = ny(2026, 3, 8, 23, 0, 0, 4);
    while ((t = alarm_next(a, t, &NY)) != 0 && t < u) rings++;
    CHECK(rings == 1);
    /* 01:30 happens twice on 1 November: also ring exactly once. */
    a->hour = 1; rings = 0;
    t = ny(2026, 11, 1, 0, 0, 0, 4);
    u = ny(2026, 11, 1, 23, 0, 0, 5);
    while ((t = alarm_next(a, t, &NY)) != 0 && t < u) rings++;
    CHECK(rings == 1);
}

static void test_update(void)
{
    Alarm *a, *b;
    Utc base = ny(2026, 12, 24, 6, 59, 59, 5), due = base + UTC_SEC;

    reset(); a = add(7, 0, ALL_DAYS); b = add(7, 0, 0);
    CHECK(alarms_update(&C, base, &NY, D, MAX_ALARMS) == 0);
    CHECK(a->next == due && b->next == due);
    CHECK(alarms_update(&C, due, &NY, D, MAX_ALARMS) == 2);           /* both at once */
    CHECK(D[0].id == 1 && D[1].id == 2 && D[0].due == due);
    CHECK(a->on && a->next == due + 24 * UTC_HOUR);
    CHECK(!b->on && !b->next);                                        /* one-time is done */
    CHECK(alarms_update(&C, due + UTC_SEC, &NY, D, MAX_ALARMS) == 0);

    /* Clock sync steps back 2 s after ringing: no second ring. */
    CHECK(alarms_update(&C, due - 2 * UTC_SEC, &NY, D, MAX_ALARMS) == 0);
    CHECK(a->next == due + 24 * UTC_HOUR);
    CHECK(alarms_update(&C, due + UTC_SEC, &NY, D, MAX_ALARMS) == 0);

    /* Asleep for three days: reported once, then scheduled for the future. */
    CHECK(alarms_update(&C, due + 72 * UTC_HOUR + UTC_MIN, &NY, D, MAX_ALARMS) == 1);
    CHECK(D[0].due == due + 24 * UTC_HOUR);
    CHECK(a->next == due + 96 * UTC_HOUR);

    /* Snooze works even for a one-time alarm that has switched itself off. */
    b->snooze = due + 100 * UTC_HOUR;
    a->on = FALSE;
    CHECK(alarms_update(&C, due + 99 * UTC_HOUR, &NY, D, MAX_ALARMS) == 0);
    CHECK(next_event(&C, NULL) == due + 100 * UTC_HOUR);
    CHECK(alarms_update(&C, due + 100 * UTC_HOUR, &NY, D, MAX_ALARMS) == 1 && D[0].id == 2);
    CHECK(next_event(&C, NULL) == 0);

    reset(); a = add(7, 0, ALL_DAYS); a->on = FALSE;                  /* off never rings */
    CHECK(alarms_update(&C, base, &NY, D, MAX_ALARMS) == 0 && !a->next);
    CHECK(alarms_update(&C, due + UTC_HOUR, &NY, D, MAX_ALARMS) == 0);

    C.timerEnd = 50; a->next = 60;
    CHECK(next_event(&C, NULL) == 50);
}

static void test_config(void)
{
    wchar_t dir[MAX_PATH], path[MAX_PATH], big[LABEL_LEN];
    static Config r;
    int i;
    GetTempPathW(MAX_PATH, dir);
    GetTempFileNameW(dir, L"sc", 0, path);
    reset();
    add(6, 45, WEEKDAYS); add(23, 59, 0);
    lstrcpyW(C.alarms[0].label, L"  \"Caf\x00E9\" \x65E5\x672C; a=b [x] ");
    C.alarms[0].next = 134000000000000000ULL;
    C.alarms[1].on = FALSE; C.alarms[1].snooze = 1234567890123ULL;
    C.timerSeconds = 90; C.timerEnd = 42; C.timerPausedMs = 777; C.timerSnooze = 9; lstrcpyW(C.sound, L"windows10");
    C.watchStart = 11; C.watchTotalMs = 5000000000ULL; C.alarms[0].lastDue = 7; C.nextId = 40; C.alarms[1].id = 25;
    C.onlyPinned = C.askedAutostart = TRUE;
    lstrcpyW(C.pins[C.pinCount++], L"Tokyo Standard Time");
    CHECK(config_save(&C, path));
    config_load(&r, path);
    CHECK(r.count == 2 && r.alarms[0].hour == 6 && r.alarms[0].minute == 45);
    CHECK(r.alarms[0].days == WEEKDAYS && r.alarms[0].on && !r.alarms[1].on);
    CHECK(r.alarms[0].next == C.alarms[0].next && r.alarms[1].snooze == C.alarms[1].snooze);
    CHECK(!lstrcmpW(r.alarms[0].label, C.alarms[0].label));
    CHECK(r.timerSeconds == 90 && r.timerEnd == 42 && r.timerPausedMs == 777 && r.timerSnooze == 9);
    CHECK(r.onlyPinned && r.askedAutostart);
    CHECK(!lstrcmpW(r.sound, L"windows10"));
    CHECK(r.watchStart == 11 && r.watchTotalMs == 5000000000ULL && r.alarms[0].lastDue == 7);
    CHECK(r.nextId == 40 && r.alarms[0].id == 1 && r.alarms[1].id == 25);
    CHECK(r.pinCount == 1 && !lstrcmpW(r.pins[0], L"Tokyo Standard Time"));

    /* The largest possible settings file must fit in the save buffer. */
    reset();
    for (i = 0; i < LABEL_LEN - 1; i++) big[i] = 'W';
    big[i] = 0;
    for (i = 0; i < MAX_ALARMS; i++) lstrcpyW(add(1, 2, ALL_DAYS)->label, big);
    for (i = 0; i < MAX_PINS; i++) wsprintfW(C.pins[C.pinCount++], L"%s%s", big, big);
    CHECK(config_save(&C, path));
    config_load(&r, path);
    CHECK(r.count == MAX_ALARMS && !lstrcmpW(r.alarms[MAX_ALARMS - 1].label, big));
    CHECK(r.pinCount == MAX_PINS && !lstrcmpW(r.pins[MAX_PINS - 1], C.pins[MAX_PINS - 1]));

    DeleteFileW(path);
    config_load(&r, path);                                            /* first run */
    CHECK(r.count == 0 && r.timerSeconds == 300 && r.pinCount == 0);
    /* Damaged file: bad alarms are skipped, good ones kept. */
    WritePrivateProfileStringW(L"general", L"alarms", L"2", path);
    WritePrivateProfileStringW(L"alarm0", L"hour", L"99", path);
    WritePrivateProfileStringW(L"alarm1", L"hour", L"5", path);
    WritePrivateProfileStringW(L"alarm1", L"minute", L"5", path);
    config_load(&r, path);
    CHECK(r.count == 1 && r.alarms[0].hour == 5);
    DeleteFileW(path);
}

/* Two copies of the settings, as the agent and the interface hold them. The
 * second "program" is played by writing the file directly. */
static void test_store(void)
{
    wchar_t dir[MAX_PATH], path[MAX_PATH];
    static Config mine, other;
    HANDLE h;
    GetTempPathW(MAX_PATH, dir);
    GetTempFileNameW(dir, L"sc", 0, path);
    DeleteFileW(path);
    store_init(path);
    CHECK(store_begin(&mine) && mine.timerSeconds == 300);            /* first run */
    mine.timerSeconds = 10;
    CHECK(store_end(&mine, TRUE));

    config_load(&other, path);                                        /* other adds an alarm */
    other.alarms[0].id = other.nextId++; other.alarms[0].hour = 8; other.count = 1;
    CHECK(config_save(&other, path));
    CHECK(store_begin(&mine) && mine.count == 1);                     /* seen before editing */
    mine.timerSeconds = 20;
    CHECK(store_end(&mine, TRUE));
    config_load(&other, path);
    CHECK(other.count == 1 && other.alarms[0].hour == 8 && other.timerSeconds == 20);

    mine.timerSeconds = 99;                                           /* unchanged file: memory kept */
    CHECK(store_begin(&mine) && mine.timerSeconds == 99);
    CHECK(store_end(&mine, FALSE));

    h = CreateFileW(path, GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL); /* locked by, say, a virus scanner */
    CHECK(h != INVALID_HANDLE_VALUE && !store_begin(&mine) && mine.count == 1);
    CloseHandle(h);
    CHECK(store_begin(&mine) && mine.count == 1);
    CHECK(store_end(&mine, FALSE));
    DeleteFileW(path);
}

/* Every built-in sound must be a valid WAV that is loud, does not clip, and starts and
 * ends at silence so that repeats join up. With a folder name on the command
 * line the sounds are also written there, to listen to. */
static void test_sounds(const wchar_t *dir)
{
    wchar_t key[SOUND_LEN], name[40], path[MAX_PATH];
    int i;
    for (i = 0; sound_choice(i, key, SOUND_LEN, name, 40); i++) {
        DWORD size = 0, k, frames, wrote;
        UINT ms = 0;
        ULONGLONG t = GetTickCount64();
        BYTE *w = sound_load(key, &size, &ms);
        const short *s = (const short *)(w + 44);
        int peak = 0;
        double sum = 0;
        t = GetTickCount64() - t;
        CHECK(w && ms >= 200 && size > 44);
        if (!w) continue;
        if (!wcsncmp(key, L"windows", 7)) { HeapFree(GetProcessHeap(), 0, w); continue; }   /* not ours to judge */
        CHECK(ms > 2000 && ms < 10000);
        frames = (size - 44) / 4;
        CHECK(frames * 1000.0 / 44100 - ms < 2);
        for (k = 0; k < 2 * frames; k++) { peak = max(peak, abs(s[k])); sum += (double)s[k] * s[k]; }
        CHECK(peak > 18000 && peak < 32000);
        CHECK(abs(s[0]) < 100 && abs(s[2 * frames - 1]) < 100);
        printf("  %-12ls %5u ms, peak %5d, average level %5.0f, made in %d ms\n", name, ms, peak, sqrt(sum / (2.0 * frames)), (int)t);
        if (dir) {
            HANDLE f;
            wsprintfW(path, L"%s\\%s.wav", dir, name);
            f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
            CHECK(f != INVALID_HANDLE_VALUE && WriteFile(f, w, size, &wrote, NULL));
            CloseHandle(f);
        }
        HeapFree(GetProcessHeap(), 0, w);
    }
    CHECK(i >= 6);
    {   /* unknown or missing sounds fall back to the default */
        DWORD a, b, c;
        UINT ms;
        BYTE *x = sound_load(L"harp", &a, &ms), *y = sound_load(L"nonsense", &b, &ms);
        CHECK(x && y && a == b && !memcmp(x, y, a));
        y = sound_load(L"windows99", &c, &ms);
        CHECK(y && a == c && !memcmp(x, y, a));
    }
}

static const Zone *find(const Zone *z, int n, const wchar_t *key)
{
    int i;
    for (i = 0; i < n; i++) if (!lstrcmpW(z[i].tz.TimeZoneKeyName, key)) return &z[i];
    return NULL;
}

static BOOL shows(const Zone *z, Utc t, int day, int h, int m)
{
    SYSTEMTIME l;
    return z && utc_to_local(t, &z->tz, &l) && l.wDay == day && l.wHour == h && l.wMinute == m;
}

static void test_zones(const Zone *z, int n)
{
    Utc winter = ny(2026, 1, 15, 12, 0, 0, 0), summer = ny(2026, 7, 15, 12, 0, 0, 0);
    const Zone *t;
    CHECK(n > 100);
    CHECK(shows(find(z, n, L"Tokyo Standard Time"), winter, 15, 21, 0));
    CHECK(shows(find(z, n, L"India Standard Time"), winter, 15, 17, 30));
    CHECK(shows(find(z, n, L"Nepal Standard Time"), winter, 15, 17, 45));
    CHECK(shows(find(z, n, L"GMT Standard Time"), winter, 15, 12, 0));
    CHECK(shows(find(z, n, L"GMT Standard Time"), summer, 15, 13, 0));
    CHECK(shows(find(z, n, L"Pacific Standard Time"), summer, 15, 5, 0));
    CHECK(shows(find(z, n, L"New Zealand Standard Time"), winter, 16, 1, 0)); /* southern DST */
    CHECK(shows(find(z, n, L"New Zealand Standard Time"), summer, 16, 0, 0));
    t = find(z, n, L"Pacific Standard Time");
    CHECK(t && zone_matches(t, L"seattle") && zone_matches(t, L"PACIFIC") && zone_matches(t, L""));
    CHECK(t && !zone_matches(t, L"tokyo"));
}

int main(int argc, char **argv)
{
    Zone *z;
    int n = zones_load(&z);
    const Zone *e = find(z, n, L"Eastern Standard Time");
    if (!e) { printf("FAIL: Eastern Standard Time not found among %d zones\n", n); return 1; }
    NY = e->tz;
    test_days(); test_dst(); test_update(); test_config(); test_store(); test_zones(z, n);
    {
        wchar_t dir[MAX_PATH - 50];
        if (argc > 1) MultiByteToWideChar(CP_ACP, 0, argv[1], -1, dir, ARRAYSIZE(dir));
        test_sounds(argc > 1 ? dir : NULL);
    }
    printf("%d checks, %d failed (%d time zones)\n", checks, failed, n);
    return failed != 0;
}
