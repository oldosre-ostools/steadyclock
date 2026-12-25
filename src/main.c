/* SteadyClock: timer, alarms, stopwatch and world clock on plain Win32. */
#include "core.h"
#include "resource.h"
#include <windowsx.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <mmsystem.h>
#include <math.h>

#ifdef __WINE__                         /* missing from Wine's headers */
HRESULT WINAPI RegisterApplicationRestart(PCWSTR, DWORD);
#endif

#define APP        L"SteadyClock"
#define MAIN_CLASS L"SteadyClockMain"
#define RING_CLASS L"SteadyClockRing"
#define RUN_KEY    L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"

#define WM_TRAY (WM_APP + 1)
#define WM_SHOW_MAIN (WM_APP + 2)

enum { T_TICK = 1, T_STOPWATCH, T_SOUND };
enum { P_TIMER, P_ALARM, P_WATCH, P_WORLD, P_COUNT, P_ALL };

enum {
    ID_TAB = 1000, ID_STATUS, ID_WARN,
    ID_TREAD, ID_TH, ID_TM, ID_TS, ID_THU, ID_TMU, ID_TSU, ID_THL, ID_TML, ID_TSL,
    ID_TSTART, ID_TRESET, ID_TPRESET0,
    ID_ALIST = 1050, ID_AADD, ID_AEDIT, ID_ADEL, ID_ATEST, ID_AAUTO,
    ID_SREAD, ID_SSTART, ID_SRESET,
    ID_WSEARCHL, ID_WSEARCH, ID_WONLY, ID_WLIST,
    ID_RTEXT, ID_RSTOP, ID_RSNOOZE5, ID_RSNOOZE10,
    ID_MOPEN = 1200, ID_MEXIT
};
static const int PRESETS[] = { 1, 5, 10, 15, 30, 60 };
#define NPRESETS 6

#define TIMER_ID 0                      /* alarms are numbered from 1 */
#define RING_IF_LATE_BY UTC_HOUR        /* older than this: show, don't ring */
#define SOUND_LIMIT_MS (10 * 60 * 1000)
#define WAKE_EARLY (30 * UTC_SEC)       /* lets audio devices come back first */

static HINSTANCE g_inst;
static HWND g_main, g_tab, g_ring;
static Config g_cfg;
static wchar_t g_path[MAX_PATH];
static BOOL g_saveFailed, g_noWake;
static UINT g_dpi = 96;
static HFONT g_font, g_bigFont, g_ringFont, g_ringBtnFont;
static int g_page;
static BOOL g_filling;                  /* lists are being filled by code */
static BOOL g_trayAdded;
static UINT g_taskbarCreated;
static HANDLE g_wake;
static Utc g_wakeFor;
static struct { HWND h; int page; } g_ctl[64];
static int g_nctl;
static Zone *g_zones;
static int g_nzones;

/* Timer and stopwatch run on a steady counter, so changing the PC's clock
 * does not disturb them. It keeps counting while the PC sleeps. */
static LONGLONG g_timerEndMs;           /* 0 when not running */
static LONGLONG g_watchStart, g_watchTotal;
static BOOL g_watchOn;

typedef struct { int id; BOOL late; wchar_t text[LABEL_LEN + 80]; } RingItem;
static RingItem g_items[MAX_ALARMS + 1];
static int g_nitems;
static BOOL g_sounding;
static LONGLONG g_soundUntil;

static void tick(void);

static int S(int v) { return MulDiv(v, (int)g_dpi, 96); }
static HWND ctl(int id) { return GetDlgItem(g_main, id); }

static LONGLONG now_ms(void)
{
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return c.QuadPart / f.QuadPart * 1000 + c.QuadPart % f.QuadPart * 1000 / f.QuadPart;
}

static void set_text(HWND h, const wchar_t *s)
{
    wchar_t old[512];
    GetWindowTextW(h, old, 512);
    if (lstrcmpW(old, s)) SetWindowTextW(h, s);
}

static void save(void) { g_saveFailed = !config_save(&g_cfg, g_path); }

/* ---- sound ----------------------------------------------------------- */

static BYTE *g_wav;

static void make_sound(void)
{
    enum { RATE = 44100, N = RATE * 32 / 10 };
    static const struct { DWORD riff, size, wave, fmt, fmtSize; WORD tag, ch;
        DWORD rate, bps; WORD align, bits; DWORD data, dataSize; } h = {
        0x46464952, 36 + N * 2, 0x45564157, 0x20746d66, 16, 1, 1,
        RATE, RATE * 2, 2, 16, 0x61746164, N * 2 };
    short *s;
    int i;
    g_wav = HeapAlloc(GetProcessHeap(), 0, sizeof h + N * 2);
    if (!g_wav) return;
    CopyMemory(g_wav, &h, sizeof h);
    s = (short *)(g_wav + sizeof h);
    for (i = 0; i < N; i++) {
        /* Two rounds of four short two-note beeps, each followed by a rest. */
        double t = (double)i / RATE, u = fmod(t, 1.6), b = fmod(u, 0.25), env = 0, f;
        if (u < 1.0 && b < 0.18) {
            env = b < 0.005 ? b / 0.005 : b > 0.15 ? (0.18 - b) / 0.03 : 1;
        }
        f = b < 0.09 ? 880 : 1174.66;
        s[i] = (short)(env * 14000 * (sin(6.283185307 * f * t) + 0.5 * sin(6.283185307 * 3 * f * t)));
    }
}

/* Called afresh every few seconds while ringing instead of looping once: if
 * the audio device was missing or changes (headphones, waking up), the next
 * round picks up whatever device is there by then. */
static void play_sound(void)
{
    if (!g_wav || !waveOutGetNumDevs() ||
        !PlaySoundW((LPCWSTR)g_wav, NULL, SND_MEMORY | SND_ASYNC | SND_NODEFAULT))
        MessageBeep(MB_ICONHAND);
}

static void stop_sound(void)
{
    if (!g_sounding) return;
    g_sounding = FALSE;
    KillTimer(g_main, T_SOUND);
    PlaySoundW(NULL, NULL, 0);
    SetThreadExecutionState(ES_CONTINUOUS);
}

/* ---- ringing window -------------------------------------------------- */

static void ring_layout(void)
{
    RECT rc;
    int w, h, bw, bh = S(44), m = S(16);
    HWND s5 = GetDlgItem(g_ring, ID_RSNOOZE5), s10 = GetDlgItem(g_ring, ID_RSNOOZE10);
    BOOL snooze = GetWindowLongPtrW(s5, GWL_STYLE) & WS_VISIBLE ? TRUE : FALSE;
    GetClientRect(g_ring, &rc);
    w = rc.right; h = rc.bottom;
    MoveWindow(GetDlgItem(g_ring, ID_RTEXT), m, m, w - 2 * m, h - bh - 3 * m, TRUE);
    bw = (w - 4 * m) / 3;
    MoveWindow(s5, m, h - bh - m, bw, bh, TRUE);
    MoveWindow(s10, 2 * m + bw, h - bh - m, bw, bh, TRUE);
    MoveWindow(GetDlgItem(g_ring, ID_RSTOP), snooze ? 3 * m + 2 * bw : (w - bw) / 2,
               h - bh - m, bw, bh, TRUE);
}

static void ring_refresh(void)
{
    wchar_t text[1024] = L"", more[40];
    int i, shown = 0, lines, w, h;
    BOOL any = FALSE;
    POINT pt;
    MONITORINFO mi = { sizeof mi };
    RECT rc;

    /* Newest first, so what is ringing now is always visible. */
    for (i = g_nitems - 1; i >= 0; i--) {
        if (!g_items[i].late) any = TRUE;
        if (shown == 5) continue;
        if (shown++) str_cat(text, 1024, L"\n");
        str_cat(text, 1024, g_items[i].text);
    }
    if (g_nitems > shown) {
        str_fmt(more, 40, L"\nand %d more", g_nitems - shown);
        str_cat(text, 1024, more);
    }
    lines = shown + (g_nitems > shown);
    SetWindowTextW(GetDlgItem(g_ring, ID_RTEXT), text);
    SetWindowTextW(g_ring, any ? APP : L"Missed alarm - " APP);
    SetWindowTextW(GetDlgItem(g_ring, ID_RSTOP), any ? L"&Stop" : L"&OK");
    ShowWindow(GetDlgItem(g_ring, ID_RSNOOZE5), any ? SW_SHOWNA : SW_HIDE);
    ShowWindow(GetDlgItem(g_ring, ID_RSNOOZE10), any ? SW_SHOWNA : SW_HIDE);

    GetCursorPos(&pt);
    GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY), &mi);
    SetRect(&rc, 0, 0, S(500), S(120 + 58 * max(lines, 1)));
    AdjustWindowRectEx(&rc, (DWORD)GetWindowLongPtrW(g_ring, GWL_STYLE), FALSE, WS_EX_TOPMOST);
    w = rc.right - rc.left; h = rc.bottom - rc.top;
    /* Shown on top without taking the keyboard, so typing in another program
     * cannot dismiss the alarm by accident. */
    SetWindowPos(g_ring, HWND_TOPMOST,
                 (mi.rcWork.left + mi.rcWork.right - w) / 2,
                 (mi.rcWork.top + mi.rcWork.bottom - h) / 2, w, h,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    ring_layout();
}

static void ring_add(int id, const wchar_t *label, Utc due, Utc now)
{
    SYSTEMTIME st;
    wchar_t t[64] = L"", d[64] = L"", span[40];
    RingItem *r;
    int i;
    Utc late = now > due ? now - due : 0;

    for (i = 0; i < g_nitems && g_items[i].id != id; i++) {}
    if (i < g_nitems) {                         /* replace, and move to newest */
        MoveMemory(&g_items[i], &g_items[i + 1], (g_nitems - i - 1) * sizeof *g_items);
        g_nitems--;
    }
    r = &g_items[g_nitems++];
    r->id = id;
    r->late = late > RING_IF_LATE_BY;
    if (utc_to_local(due, NULL, &st)) {
        format_time(&st, t, 64);
        GetDateFormatW(LOCALE_USER_DEFAULT, 0, &st, L"ddd, MMM d", d, 64);
    }
    if (r->late)
        str_fmt(r->text, ARRAYSIZE(r->text), L"Missed %ls: %ls %ls", label, d, t);
    else if (late > 2 * UTC_MIN) {
        format_span(late, span, 40);
        str_fmt(r->text, ARRAYSIZE(r->text), L"%ls: %ls (%ls ago)", label, t, span);
    } else
        str_fmt(r->text, ARRAYSIZE(r->text), L"%ls: %ls", label, t);

    if (!r->late) {
        g_soundUntil = now_ms() + SOUND_LIMIT_MS;
        if (!g_sounding) {
            g_sounding = TRUE;
            /* Keep the PC awake and turn the screen on until it is answered. */
            SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED);
            play_sound();
            SetTimer(g_main, T_SOUND, 3400, NULL);
        }
    }
    ring_refresh();
    if (!r->late) {
        FLASHWINFO f = { sizeof f, g_ring, FLASHW_ALL | FLASHW_TIMERNOFG, 0, 0 };
        FlashWindowEx(&f);
    }
}

static void ring_close(int snoozeMinutes)
{
    int i;
    stop_sound();
    ShowWindow(g_ring, SW_HIDE);
    for (i = 0; snoozeMinutes && i < g_nitems; i++) {
        Utc t = utc_now() + (Utc)snoozeMinutes * UTC_MIN;
        Alarm *a = alarm_by_id(&g_cfg, g_items[i].id);
        if (g_items[i].late) continue;
        if (g_items[i].id == TIMER_ID) g_cfg.timerSnooze = t;
        else if (a) a->snooze = t;
    }
    g_nitems = 0;
    if (snoozeMinutes) save();
    tick();
}

static LRESULT CALLBACK ring_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_COMMAND:
        switch (LOWORD(w)) {
        case ID_RSTOP: ring_close(0); return 0;
        case ID_RSNOOZE5: ring_close(5); return 0;
        case ID_RSNOOZE10: ring_close(10); return 0;
        }
        break;
    case WM_CLOSE: ring_close(0); return 0;
    case WM_SIZE: if (g_ring) ring_layout(); return 0;
    case WM_CTLCOLORSTATIC:
        SetBkColor((HDC)w, GetSysColor(COLOR_WINDOW));
        SetTextColor((HDC)w, GetSysColor(COLOR_WINDOWTEXT));
        return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
    }
    return DefWindowProcW(h, m, w, l);
}

static void ring_create(void)
{
    static const struct { int id; const wchar_t *text; } b[] = {
        { ID_RSNOOZE5, L"Snooze &5 min" }, { ID_RSNOOZE10, L"Snooze &10 min" }, { ID_RSTOP, L"&Stop" } };
    int i;
    g_ring = CreateWindowExW(WS_EX_TOPMOST, RING_CLASS, APP, WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN,
                             0, 0, 100, 100, NULL, NULL, g_inst, NULL);
    CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_CENTER | SS_NOPREFIX,
                    0, 0, 0, 0, g_ring, (HMENU)(INT_PTR)ID_RTEXT, g_inst, NULL);
    for (i = 0; i < 3; i++)
        CreateWindowExW(0, L"BUTTON", b[i].text, WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                        0, 0, 0, 0, g_ring, (HMENU)(INT_PTR)b[i].id, g_inst, NULL);
}

/* ---- waking the PC --------------------------------------------------- */

static void arm_wake(Utc now)
{
    Utc t = next_event(&g_cfg, NULL);
    LARGE_INTEGER due;
    if (!g_wake) return;
    if (t && t > now + WAKE_EARLY) t -= WAKE_EARLY;
    if (t == g_wakeFor) return;
    g_wakeFor = t;
    if (!t) { CancelWaitableTimer(g_wake); return; }
    due.QuadPart = (LONGLONG)t;         /* positive = absolute UTC time */
    SetWaitableTimer(g_wake, &due, 0, NULL, NULL, TRUE);
}

/* True if the current power plan is known to ignore wake timers. */
static BOOL wake_blocked(void)
{
    static const GUID sleepGroup = { 0x238C9FA8, 0x0AAD, 0x41ED, { 0x83, 0xF4, 0x97, 0xBE, 0x24, 0x2C, 0x8F, 0x20 } };
    static const GUID rtcWake = { 0xBD3B718A, 0x0680, 0x4D9D, { 0x8A, 0xB2, 0xE1, 0xD2, 0xB4, 0xAC, 0x80, 0x6D } };
    /* Looked up while running, because Wine does not have all of these. */
    typedef DWORD (WINAPI *GetPlan)(HKEY, GUID **);
    typedef DWORD (WINAPI *ReadIndex)(HKEY, const GUID *, const GUID *, const GUID *, DWORD *);
    static HMODULE dll;
    GetPlan getPlan;
    ReadIndex readIndex;
    GUID *plan = NULL;
    DWORD v = 1, e;
    SYSTEM_POWER_STATUS ps;
    BOOL battery = GetSystemPowerStatus(&ps) && ps.ACLineStatus == 0;
    if (!dll) dll = LoadLibraryExW(L"powrprof.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) return FALSE;
    getPlan = (GetPlan)(void *)GetProcAddress(dll, "PowerGetActiveScheme");
    readIndex = (ReadIndex)(void *)GetProcAddress(dll, battery ? "PowerReadDCValueIndex" : "PowerReadACValueIndex");
    if (!getPlan || !readIndex) return FALSE;
    if (getPlan(NULL, &plan) != ERROR_SUCCESS || !plan) return FALSE;
    e = readIndex(NULL, plan, &sleepGroup, &rtcWake, &v);
    LocalFree(plan);
    return e == ERROR_SUCCESS && v != 1;        /* 0 = off, 2 = "important" only */
}

/* ---- tray icon ------------------------------------------------------- */

static void tray(DWORD msg, const wchar_t *tip)
{
    static wchar_t last[128];
    NOTIFYICONDATAW n = { sizeof n };
    if (msg == NIM_MODIFY && !lstrcmpW(last, tip)) return;
    n.hWnd = g_main;
    n.uID = 1;
    n.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    n.uCallbackMessage = WM_TRAY;
    n.hIcon = LoadImageW(g_inst, MAKEINTRESOURCEW(IDI_APP), IMAGE_ICON,
                         GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED);
    if (tip) str_copy(n.szTip, ARRAYSIZE(n.szTip), tip);
    if (msg == NIM_ADD) {
        g_trayAdded = Shell_NotifyIconW(NIM_ADD, &n);
        n.uVersion = NOTIFYICON_VERSION_4;
        if (g_trayAdded) Shell_NotifyIconW(NIM_SETVERSION, &n);
    } else Shell_NotifyIconW(msg, &n);
    if (tip) str_copy(last, 128, tip);
}

/* ---- start with Windows ---------------------------------------------- */

static void run_command(wchar_t *out, size_t n)
{
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    str_fmt(out, n, L"\"%ls\" /tray", exe);
}

static BOOL autostart_get(wchar_t *cmd, DWORD bytes)
{
    return RegGetValueW(HKEY_CURRENT_USER, RUN_KEY, APP, RRF_RT_REG_SZ, NULL, cmd, &bytes) == ERROR_SUCCESS;
}

static BOOL autostart_set(BOOL on)
{
    wchar_t cmd[MAX_PATH + 16];
    if (!on) return RegDeleteKeyValueW(HKEY_CURRENT_USER, RUN_KEY, APP) == ERROR_SUCCESS;
    run_command(cmd, ARRAYSIZE(cmd));
    return RegSetKeyValueW(HKEY_CURRENT_USER, RUN_KEY, APP, REG_SZ, cmd,
                           (lstrlenW(cmd) + 1) * sizeof *cmd) == ERROR_SUCCESS;
}

/* ---- timer page ------------------------------------------------------ */

static void hms(LONGLONG sec, wchar_t *out, size_t n)
{
    str_fmt(out, n, L"%d:%02d:%02d", (int)(sec / 3600), (int)(sec / 60 % 60), (int)(sec % 60));
}

static int timer_input(void)
{
    LONGLONG t = (LONGLONG)GetDlgItemInt(g_main, ID_TH, NULL, FALSE) * 3600
               + (LONGLONG)GetDlgItemInt(g_main, ID_TM, NULL, FALSE) * 60
               + GetDlgItemInt(g_main, ID_TS, NULL, FALSE);
    return (int)min(t, 359999);
}

static void timer_set_input(int sec)
{
    SetDlgItemInt(g_main, ID_TH, sec / 3600, FALSE);
    SetDlgItemInt(g_main, ID_TM, sec / 60 % 60, FALSE);
    SetDlgItemInt(g_main, ID_TS, sec % 60, FALSE);
}

static void timer_refresh(void)
{
    static int lastState = -1;
    wchar_t s[32];
    int state = g_timerEndMs ? 1 : g_cfg.timerPausedMs ? 2 : 0, i;
    LONGLONG ms = state == 1 ? max(g_timerEndMs - now_ms(), 0)
                : state == 2 ? g_cfg.timerPausedMs : (LONGLONG)timer_input() * 1000;
    hms((ms + 999) / 1000, s, 32);
    set_text(ctl(ID_TREAD), s);
    if (state == lastState) return;
    lastState = state;
    set_text(ctl(ID_TSTART), state == 1 ? L"&Pause" : state == 2 ? L"Re&sume" : L"&Start");
    EnableWindow(ctl(ID_TRESET), state != 0);
    for (i = ID_TH; i <= ID_TSU; i++) EnableWindow(ctl(i), state == 0);
    for (i = 0; i < NPRESETS; i++) EnableWindow(ctl(ID_TPRESET0 + i), state == 0);
}

static void timer_run(LONGLONG ms)
{
    g_timerEndMs = now_ms() + ms;
    g_cfg.timerPausedMs = 0;
    g_cfg.timerEnd = utc_now() + (Utc)ms * 10000;
    save();
    tick();
}

static void timer_startstop(void)
{
    if (g_timerEndMs) {
        g_cfg.timerPausedMs = (int)max(g_timerEndMs - now_ms(), 1);
        g_timerEndMs = 0;
        g_cfg.timerEnd = 0;
        save();
        tick();
    } else if (g_cfg.timerPausedMs) {
        timer_run(g_cfg.timerPausedMs);
    } else {
        int sec = timer_input();
        if (!sec) { MessageBeep(MB_OK); SetFocus(ctl(ID_TM)); return; }
        g_cfg.timerSeconds = sec;
        timer_run((LONGLONG)sec * 1000);
    }
}

static void timer_reset(void)
{
    g_timerEndMs = 0;
    g_cfg.timerEnd = 0;
    g_cfg.timerPausedMs = 0;
    save();
    tick();
    SetFocus(ctl(ID_TSTART));
}

/* ---- stopwatch page -------------------------------------------------- */

static void watch_refresh(void)
{
    wchar_t s[32], t[40];
    LONGLONG ms = g_watchTotal + (g_watchOn ? now_ms() - g_watchStart : 0);
    hms(ms / 1000, s, 32);
    str_fmt(t, 40, L"%ls.%02d", s, (int)(ms % 1000 / 10));
    set_text(ctl(ID_SREAD), t);
}

/* Redraw quickly only while someone can see it. */
static void watch_timer(void)
{
    if (g_watchOn && g_page == P_WATCH && IsWindowVisible(g_main) && !IsIconic(g_main))
        SetTimer(g_main, T_STOPWATCH, 33, NULL);
    else
        KillTimer(g_main, T_STOPWATCH);
}

static void watch_startstop(void)
{
    LONGLONG t = now_ms();
    if (g_watchOn) g_watchTotal += t - g_watchStart;
    else g_watchStart = t;
    g_watchOn = !g_watchOn;
    set_text(ctl(ID_SSTART), g_watchOn ? L"&Stop" : L"&Start");
    watch_timer();
    watch_refresh();
}

/* ---- alarms page ----------------------------------------------------- */

/* now = 0 leaves out the "(in ...)" part. */
static void when_text(Utc t, Utc now, wchar_t *out, size_t n)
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

static void list_set(HWND lv, int row, int col, const wchar_t *s)
{
    wchar_t old[256];
    ListView_GetItemText(lv, row, col, old, 256);
    if (lstrcmpW(old, s)) ListView_SetItemText(lv, row, col, (wchar_t *)s);
}

static int alarm_selected(void)
{
    HWND lv = ctl(ID_ALIST);
    LVITEMW it = { 0 };
    it.iItem = ListView_GetNextItem(lv, -1, LVNI_SELECTED);
    it.mask = LVIF_PARAM;
    if (it.iItem < 0 || !ListView_GetItem(lv, &it)) return 0;
    return (int)it.lParam;
}

static void alarm_buttons(void)
{
    BOOL sel = alarm_selected() != 0;
    EnableWindow(ctl(ID_AEDIT), sel);
    EnableWindow(ctl(ID_ADEL), sel);
}

/* Updates the rows in place, so selection and scrolling are kept. */
static void alarms_refresh(void)
{
    HWND lv = ctl(ID_ALIST);
    int i;
    g_filling = TRUE;
    while (ListView_GetItemCount(lv) > g_cfg.count)
        ListView_DeleteItem(lv, ListView_GetItemCount(lv) - 1);
    for (i = 0; i < g_cfg.count; i++) {
        Alarm *a = &g_cfg.alarms[i];
        SYSTEMTIME st = { 2000, 1, 6, 1, 0, 0, 0, 0 };
        LVITEMW it = { 0 };
        wchar_t s[160], w[140];
        it.iItem = i;
        it.mask = LVIF_PARAM;
        it.lParam = a->id;
        if (i >= ListView_GetItemCount(lv)) ListView_InsertItem(lv, &it);
        else ListView_SetItem(lv, &it);
        st.wHour = (WORD)a->hour; st.wMinute = (WORD)a->minute;
        format_time(&st, s, 160);       list_set(lv, i, 0, s);
        format_days(a->days, s, 160);   list_set(lv, i, 1, s);
        list_set(lv, i, 2, a->label);
        if (a->snooze) {
            when_text(a->snooze, 0, w, 140);
            str_fmt(s, 160, L"Snoozed: %ls", w);
        } else if (a->next) when_text(a->next, 0, s, 160);
        else str_copy(s, 160, L"Off");
        list_set(lv, i, 3, s);
        if (!ListView_GetCheckState(lv, i) != !a->on) ListView_SetCheckState(lv, i, a->on);
    }
    g_filling = FALSE;
    alarm_buttons();
}

static unsigned dlg_days(HWND d)
{
    unsigned days = 0;
    int i;
    for (i = 0; i < 7; i++) if (IsDlgButtonChecked(d, IDC_DAY0 + i)) days |= 1u << i;
    return days;
}

static void dlg_set_days(HWND d, unsigned days)
{
    int i;
    for (i = 0; i < 7; i++) CheckDlgButton(d, IDC_DAY0 + i, days >> i & 1);
    SetDlgItemTextW(d, IDC_HINT, days ? L"Repeats every week on the days ticked."
        : L"No days ticked: rings once, at the next time the clock reads this, then switches itself off.");
}

static INT_PTR CALLBACK alarm_dlg(HWND d, UINT m, WPARAM w, LPARAM l)
{
    Alarm *a = (Alarm *)GetWindowLongPtrW(d, DWLP_USER);
    SYSTEMTIME st;
    switch (m) {
    case WM_INITDIALOG: {
        wchar_t f[80];
        a = (Alarm *)l;
        SetWindowLongPtrW(d, DWLP_USER, l);
        if (GetLocaleInfoW(LOCALE_USER_DEFAULT, LOCALE_SSHORTTIME, f, 80))
            SendDlgItemMessageW(d, IDC_TIME, DTM_SETFORMATW, 0, (LPARAM)f);
        GetLocalTime(&st);
        st.wHour = (WORD)a->hour; st.wMinute = (WORD)a->minute;
        st.wSecond = st.wMilliseconds = 0;
        SendDlgItemMessageW(d, IDC_TIME, DTM_SETSYSTEMTIME, GDT_VALID, (LPARAM)&st);
        SendDlgItemMessageW(d, IDC_LABEL, EM_LIMITTEXT, LABEL_LEN - 1, 0);
        SetDlgItemTextW(d, IDC_LABEL, a->label);
        dlg_set_days(d, a->days);
        SetWindowTextW(d, a->id ? L"Edit alarm" : L"New alarm");
        return TRUE;
    }
    case WM_COMMAND:
        switch (LOWORD(w)) {
        case IDC_EVERYDAY: dlg_set_days(d, ALL_DAYS); return TRUE;
        case IDC_WEEKDAYS: dlg_set_days(d, WEEKDAYS); return TRUE;
        case IDC_WEEKENDS: dlg_set_days(d, WEEKENDS); return TRUE;
        case IDOK:
            if (SendDlgItemMessageW(d, IDC_TIME, DTM_GETSYSTEMTIME, 0, (LPARAM)&st) != GDT_VALID) return TRUE;
            a->hour = st.wHour;
            a->minute = st.wMinute;
            a->days = dlg_days(d);
            GetDlgItemTextW(d, IDC_LABEL, a->label, LABEL_LEN);
            EndDialog(d, IDOK);
            return TRUE;
        case IDCANCEL: EndDialog(d, IDCANCEL); return TRUE;
        }
        if (LOWORD(w) >= IDC_DAY0 && LOWORD(w) < IDC_DAY0 + 7) dlg_set_days(d, dlg_days(d));
        return FALSE;
    }
    return FALSE;
}

static void alarm_edit(int id)
{
    Alarm copy, *a = id ? alarm_by_id(&g_cfg, id) : NULL;
    int i;
    if (id && !a) return;
    if (!id && g_cfg.count >= MAX_ALARMS) {
        MessageBoxW(g_main, L"There is room for 64 alarms. Delete one to add another.", APP, MB_ICONINFORMATION);
        return;
    }
    ZeroMemory(&copy, sizeof copy);
    copy.hour = 7;
    if (a) copy = *a;
    if (DialogBoxParamW(g_inst, MAKEINTRESOURCEW(IDD_ALARM), g_main, alarm_dlg, (LPARAM)&copy) != IDOK) return;

    /* The alarm may have rung while the dialog was open: look it up again. */
    a = id ? alarm_by_id(&g_cfg, id) : &g_cfg.alarms[g_cfg.count++];
    if (!a) return;
    if (!id) id = copy.id = g_cfg.nextId++;
    copy.on = TRUE;
    copy.next = copy.snooze = copy.lastDue = 0;
    *a = copy;
    alarms_sort(&g_cfg);
    tick();
    save();
    alarms_refresh();
    for (i = 0; i < g_cfg.count; i++)
        if (g_cfg.alarms[i].id == id) {
            ListView_SetItemState(ctl(ID_ALIST), i, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            ListView_EnsureVisible(ctl(ID_ALIST), i, FALSE);
        }
    if (!g_cfg.askedAutostart) {
        g_cfg.askedAutostart = TRUE;
        save();
        if (!autostart_get(NULL, 0) &&
            MessageBoxW(g_main, L"Alarms can only ring while " APP L" is running.\n\n"
                        L"Start it automatically when you sign in, so alarms still work after a restart?",
                        APP, MB_YESNO | MB_ICONQUESTION) == IDYES)
            CheckDlgButton(g_main, ID_AAUTO, autostart_set(TRUE));
    }
}

static void alarm_delete(void)
{
    Alarm *a = alarm_by_id(&g_cfg, alarm_selected());
    int i;
    if (!a || MessageBoxW(g_main, L"Delete this alarm?", APP, MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    i = (int)(a - g_cfg.alarms);
    MoveMemory(a, a + 1, (g_cfg.count - i - 1) * sizeof *a);
    g_cfg.count--;
    tick();
    save();
    alarms_refresh();
}

/* ---- world page ------------------------------------------------------ */

static int pin_index(const wchar_t *key)
{
    int i;
    for (i = 0; i < g_cfg.pinCount; i++) if (!lstrcmpiW(g_cfg.pins[i], key)) return i;
    return -1;
}

static void world_times(void)
{
    HWND lv = ctl(ID_WLIST);
    Utc now = utc_now();
    SYSTEMTIME here, there;
    int i, n = ListView_GetItemCount(lv);
    if (!utc_to_local(now, NULL, &here)) return;
    for (i = 0; i < n; i++) {
        LVITEMW it = { 0 };
        wchar_t s[64];
        int diff, m;
        it.iItem = i;
        it.mask = LVIF_PARAM;
        ListView_GetItem(lv, &it);
        if (!utc_to_local(now, &g_zones[it.lParam].tz, &there)) continue;
        format_time(&there, s, 64);
        list_set(lv, i, 1, s);
        GetDateFormatW(LOCALE_USER_DEFAULT, 0, &there, L"ddd, MMM d", s, 64);
        list_set(lv, i, 2, s);
        diff = (int)(((LONGLONG)utc_from_st(&there) - (LONGLONG)utc_from_st(&here)) / (LONGLONG)UTC_MIN);
        m = abs(diff);
        if (!diff) str_copy(s, 64, L"Same as here");
        else if (m % 60) str_fmt(s, 64, L"%d h %d min %ls", m / 60, m % 60, diff > 0 ? L"ahead" : L"behind");
        else str_fmt(s, 64, L"%d h %ls", m / 60, diff > 0 ? L"ahead" : L"behind");
        list_set(lv, i, 3, s);
    }
}

static void world_fill(void)
{
    HWND lv = ctl(ID_WLIST);
    wchar_t raw[80], *q = raw;
    int i, row = 0;
    GetDlgItemTextW(g_main, ID_WSEARCH, raw, 80);
    while (*q == ' ') q++;
    for (i = lstrlenW(q); i && q[i - 1] == ' '; i--) q[i - 1] = 0;
    g_filling = TRUE;
    SendMessageW(lv, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(lv);
    for (i = 0; i < g_nzones; i++) {
        LVITEMW it = { 0 };
        BOOL pinned = pin_index(g_zones[i].tz.TimeZoneKeyName) >= 0;
        if ((g_cfg.onlyPinned && !pinned) || !zone_matches(&g_zones[i], q)) continue;
        it.mask = LVIF_TEXT | LVIF_PARAM;
        it.iItem = row;
        it.pszText = g_zones[i].display;
        it.lParam = i;
        ListView_InsertItem(lv, &it);
        if (pinned) ListView_SetCheckState(lv, row, TRUE);
        row++;
    }
    world_times();
    SendMessageW(lv, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(lv, NULL, TRUE);
    g_filling = FALSE;
}

static BOOL world_pin(int zone, BOOL on)
{
    const wchar_t *key = g_zones[zone].tz.TimeZoneKeyName;
    int i = pin_index(key);
    if (on && i < 0) {
        if (g_cfg.pinCount >= MAX_PINS) return FALSE;
        str_copy(g_cfg.pins[g_cfg.pinCount++], ZONE_LEN, key);
    } else if (!on && i >= 0) {
        g_cfg.pinCount--;
        MoveMemory(g_cfg.pins[i], g_cfg.pins[i + 1], (g_cfg.pinCount - i) * sizeof g_cfg.pins[0]);
    }
    save();
    return TRUE;
}

/* ---- heartbeat ------------------------------------------------------- */

static void status_refresh(Utc now)
{
    const Alarm *a;
    wchar_t s[300], w[140], tip[128];
    Utc t = next_event(&g_cfg, &a);
    if (t) {
        when_text(t, now, w, 140);
        str_fmt(s, 300, L"Next: %ls%ls%ls", a ? (a->label[0] ? a->label : L"Alarm") : L"Timer", L" - ", w);
    } else str_copy(s, 300, L"No alarms set.");
    set_text(ctl(ID_STATUS), s);
    str_fmt(tip, 128, APP L"\n%ls", s);
    if (g_trayAdded) tray(NIM_MODIFY, tip);
    else tray(NIM_ADD, tip);            /* the taskbar may not have been ready */
    set_text(ctl(ID_WARN),
        g_saveFailed ? L"Settings could not be saved. Changes will be lost when " APP L" closes."
        : t && g_noWake ? L"If the PC sleeps, alarms ring late: \"Allow wake timers\" is off in the power plan." : L"");
}

/* Runs four times a second and after anything changes. It compares due times
 * with the clock instead of counting on a callback at the exact moment, so
 * nothing is lost to sleep, clock changes or a busy PC. */
static void tick(void)
{
    static Due due[MAX_ALARMS];
    static Utc lastMinute;
    static int lastCount = -1;
    static Utc lastNext;
    Utc now = utc_now(), minute;
    int i, n = alarms_update(&g_cfg, now, NULL, due, MAX_ALARMS);
    BOOL changed = n > 0;

    if (g_timerEndMs) {
        LONGLONG left = g_timerEndMs - now_ms();
        Utc end = left > 0 ? now + (Utc)left * 10000 : now;
        if (left <= 0) {
            g_timerEndMs = 0;
            g_cfg.timerEnd = 0;
            ring_add(TIMER_ID, L"Timer finished", now - (Utc)(-left) * 10000, now);
            changed = TRUE;
        } else if (end > g_cfg.timerEnd + UTC_SEC || end + UTC_SEC < g_cfg.timerEnd) {
            g_cfg.timerEnd = end;       /* the PC's clock was changed */
            changed = TRUE;
        }
    }
    if (g_cfg.timerSnooze && g_cfg.timerSnooze <= now) {
        Utc d = g_cfg.timerSnooze;
        g_cfg.timerSnooze = 0;
        ring_add(TIMER_ID, L"Timer finished", d, now);
        changed = TRUE;
    }
    for (i = 0; i < n; i++)
        ring_add(due[i].id, due[i].label[0] ? due[i].label : L"Alarm", due[i].due, now);

    arm_wake(now);
    minute = now / UTC_MIN;
    if (minute != lastMinute) {
        lastMinute = minute;
        g_noWake = wake_blocked();
        world_times();
        changed = TRUE;
    }
    if (g_cfg.count != lastCount || next_event(&g_cfg, NULL) != lastNext) {
        lastCount = g_cfg.count;
        lastNext = next_event(&g_cfg, NULL);
        changed = TRUE;
    }
    if (changed) {
        alarms_refresh();
        save();
    }
    timer_refresh();
    status_refresh(now);
}

/* ---- main window ----------------------------------------------------- */

static HWND add(int page, const wchar_t *cls, const wchar_t *text, DWORD style, DWORD ex, int id)
{
    HWND h = CreateWindowExW(ex, cls, text, WS_CHILD | style, 0, 0, 0, 0, g_main,
                             (HMENU)(INT_PTR)id, g_inst, NULL);
    g_ctl[g_nctl].h = h;
    g_ctl[g_nctl++].page = page;
    return h;
}

static void add_column(HWND lv, int i, const wchar_t *text)
{
    LVCOLUMNW c = { 0 };
    c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
    c.pszText = (wchar_t *)text;
    c.iSubItem = i;
    c.cx = 50;
    ListView_InsertColumn(lv, i, &c);
}

static HWND add_list(int page, int id, const wchar_t *const cols[4])
{
    HWND lv = add(page, WC_LISTVIEWW, L"", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOSORTHEADER | WS_TABSTOP,
                  WS_EX_CLIENTEDGE, id);
    int i;
    ListView_SetExtendedListViewStyle(lv, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    for (i = 0; i < 4; i++) add_column(lv, i, cols[i]);
    return lv;
}

static void create_controls(void)
{
    static const wchar_t *const tabs[P_COUNT] = { L"Timer", L"Alarms", L"Stopwatch", L"World clock" };
    static const wchar_t *const acols[4] = { L"Time", L"Days", L"Name", L"Rings next" };
    static const wchar_t *const wcols[4] = { L"Time zone", L"Time", L"Date", L"Compared with here" };
    static const wchar_t *const units[3] = { L"hours", L"minutes", L"seconds" };
    const DWORD btn = WS_TABSTOP;
    wchar_t s[32];
    int i;

    g_tab = add(P_ALL, WC_TABCONTROLW, L"", WS_TABSTOP | WS_CLIPSIBLINGS, 0, ID_TAB);
    for (i = 0; i < P_COUNT; i++) {
        TCITEMW t = { 0 };
        t.mask = TCIF_TEXT;
        t.pszText = (wchar_t *)tabs[i];
        SendMessageW(g_tab, TCM_INSERTITEMW, i, (LPARAM)&t);
    }

    add(P_TIMER, L"STATIC", L"", SS_OWNERDRAW, 0, ID_TREAD);
    for (i = 0; i < 3; i++) {
        HWND e = add(P_TIMER, L"EDIT", L"0", WS_TABSTOP | ES_NUMBER | ES_RIGHT, WS_EX_CLIENTEDGE, ID_TH + i);
        HWND u = add(P_TIMER, UPDOWN_CLASSW, L"", UDS_SETBUDDYINT | UDS_ARROWKEYS | UDS_NOTHOUSANDS, 0, ID_THU + i);
        SendMessageW(e, EM_LIMITTEXT, 3, 0);
        SendMessageW(u, UDM_SETBUDDY, (WPARAM)e, 0);
        SendMessageW(u, UDM_SETRANGE32, 0, i ? 999 : 99);
        add(P_TIMER, L"STATIC", units[i], SS_LEFT, 0, ID_THL + i);
    }
    for (i = 0; i < NPRESETS; i++) {
        str_fmt(s, 32, L"%d min", PRESETS[i]);
        add(P_TIMER, L"BUTTON", s, btn, 0, ID_TPRESET0 + i);
    }
    add(P_TIMER, L"BUTTON", L"&Start", btn, 0, ID_TSTART);
    add(P_TIMER, L"BUTTON", L"&Reset", btn, 0, ID_TRESET);

    add_list(P_ALARM, ID_ALIST, acols);
    add(P_ALARM, L"BUTTON", L"&Add...", btn, 0, ID_AADD);
    add(P_ALARM, L"BUTTON", L"&Edit...", btn, 0, ID_AEDIT);
    add(P_ALARM, L"BUTTON", L"&Delete", btn, 0, ID_ADEL);
    add(P_ALARM, L"BUTTON", L"&Test sound", btn, 0, ID_ATEST);
    add(P_ALARM, L"BUTTON", L"Start &when I sign in, so alarms work after a restart", btn | BS_AUTOCHECKBOX, 0, ID_AAUTO);

    add(P_WATCH, L"STATIC", L"", SS_OWNERDRAW, 0, ID_SREAD);
    add(P_WATCH, L"BUTTON", L"&Start", btn, 0, ID_SSTART);
    add(P_WATCH, L"BUTTON", L"&Reset", btn, 0, ID_SRESET);

    add(P_WORLD, L"STATIC", L"&Find a city or zone:", SS_LEFT, 0, ID_WSEARCHL);
    add(P_WORLD, L"EDIT", L"", WS_TABSTOP | ES_AUTOHSCROLL, WS_EX_CLIENTEDGE, ID_WSEARCH);
    add(P_WORLD, L"BUTTON", L"&Only show ticked", btn | BS_AUTOCHECKBOX, 0, ID_WONLY);
    add_list(P_WORLD, ID_WLIST, wcols);

    add(P_ALL, L"STATIC", L"", SS_LEFT | SS_NOPREFIX | SS_ENDELLIPSIS, 0, ID_STATUS);
    add(P_ALL, L"STATIC", L"", SS_LEFT | SS_NOPREFIX | SS_ENDELLIPSIS, 0, ID_WARN);
}

static void place(int id, int x, int y, int w, int h)
{
    SetWindowPos(ctl(id), NULL, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
}

static void fit_columns(int id, int w, int a, int b, int c, int d)
{
    /* Percentages of the list's width, leaving room for a scroll bar. */
    HWND lv = ctl(id);
    w -= GetSystemMetricsForDpi(SM_CXVSCROLL, g_dpi) + S(6);
    ListView_SetColumnWidth(lv, 0, w * a / 100);
    ListView_SetColumnWidth(lv, 1, w * b / 100);
    ListView_SetColumnWidth(lv, 2, w * c / 100);
    ListView_SetColumnWidth(lv, 3, w * d / 100);
}

static void layout(void)
{
    RECT rc;
    int w, h, m = S(14), top = S(34), bh = S(30), eh = S(26), bottom, x, y, i, u, cx;
    GetClientRect(g_main, &rc);
    w = rc.right; h = rc.bottom;
    if (!w || !h) return;
    cx = w / 2;
    place(ID_TAB, 0, S(4), w, S(28));
    place(ID_STATUS, m, h - S(48), w - 2 * m, S(20));
    place(ID_WARN, m, h - S(26), w - 2 * m, S(20));
    bottom = h - S(58);

    y = top + (bottom - top - S(260)) / 2;
    place(ID_TREAD, m, y, w - 2 * m, S(110));
    y += S(118);
    u = S(150);
    x = cx - (3 * u - S(20)) / 2;
    for (i = 0; i < 3; i++) {
        place(ID_TH + i, x + i * u, y, S(48), eh);
        place(ID_THU + i, x + i * u + S(48), y, S(18), eh);
        place(ID_THL + i, x + i * u + S(74), y + S(4), S(60), S(20));
    }
    y += S(42);
    u = S(78);
    x = cx - (NPRESETS * u - S(8)) / 2;
    for (i = 0; i < NPRESETS; i++) place(ID_TPRESET0 + i, x + i * u, y, u - S(8), bh);
    y += S(48);
    place(ID_TSTART, cx - S(158), y, S(150), S(44));
    place(ID_TRESET, cx + S(8), y, S(150), S(44));

    place(ID_ALIST, m, top + S(10), w - 2 * m, bottom - top - S(10) - S(82));
    fit_columns(ID_ALIST, w - 2 * m, 16, 25, 24, 35);
    y = bottom - S(72);
    for (i = 0; i < 4; i++)
        place(ID_AADD + i, i == 3 ? w - m - S(100) : m + i * S(98), y, i == 3 ? S(100) : S(90), bh);
    place(ID_AAUTO, m, y + S(40), w - 2 * m, S(22));

    y = top + (bottom - top - S(180)) / 2;
    place(ID_SREAD, m, y, w - 2 * m, S(110));
    place(ID_SSTART, cx - S(158), y + S(130), S(150), S(44));
    place(ID_SRESET, cx + S(8), y + S(130), S(150), S(44));

    place(ID_WSEARCHL, m, top + S(14), S(130), S(20));
    place(ID_WSEARCH, m + S(132), top + S(10), w - 2 * m - S(132) - S(150), eh);
    place(ID_WONLY, w - m - S(136), top + S(12), S(136), S(22));
    place(ID_WLIST, m, top + S(46), w - 2 * m, bottom - top - S(46));
    fit_columns(ID_WLIST, w - 2 * m, 48, 14, 16, 22);
    InvalidateRect(g_main, NULL, TRUE);
}

static HFONT make_font(int px, int weight)
{
    return CreateFontW(-S(px), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                       CLEARTYPE_QUALITY, 0, L"Segoe UI");
}

static void set_fonts(void)
{
    HFONT old[4] = { g_font, g_bigFont, g_ringFont, g_ringBtnFont };
    int i;
    g_font = make_font(14, FW_NORMAL);
    g_bigFont = make_font(84, FW_LIGHT);
    g_ringFont = make_font(24, FW_SEMIBOLD);
    g_ringBtnFont = make_font(16, FW_NORMAL);
    for (i = 0; i < g_nctl; i++) {
        int id = GetDlgCtrlID(g_ctl[i].h);
        SendMessageW(g_ctl[i].h, WM_SETFONT,
                     (WPARAM)(id == ID_TREAD || id == ID_SREAD ? g_bigFont : g_font), TRUE);
    }
    SendDlgItemMessageW(g_ring, ID_RTEXT, WM_SETFONT, (WPARAM)g_ringFont, TRUE);
    for (i = ID_RSTOP; i <= ID_RSNOOZE10; i++)
        SendDlgItemMessageW(g_ring, i, WM_SETFONT, (WPARAM)g_ringBtnFont, TRUE);
    for (i = 0; i < 4; i++) if (old[i]) DeleteObject(old[i]);
}

static void show_page(int page)
{
    int i;
    g_page = page;
    TabCtrl_SetCurSel(g_tab, page);
    for (i = 0; i < g_nctl; i++)
        ShowWindow(g_ctl[i].h, g_ctl[i].page == page || g_ctl[i].page == P_ALL ? SW_SHOWNA : SW_HIDE);
    watch_timer();
    watch_refresh();
}

static void show_main(void)
{
    ShowWindow(g_main, IsIconic(g_main) ? SW_RESTORE : SW_SHOW);
    SetForegroundWindow(g_main);
    watch_timer();
}

/* Digits are drawn off screen first, so they do not flicker. */
static void draw_readout(const DRAWITEMSTRUCT *d)
{
    wchar_t s[40];
    RECT r = d->rcItem;
    HDC mem = CreateCompatibleDC(d->hDC);
    HBITMAP bmp = CreateCompatibleBitmap(d->hDC, r.right, r.bottom);
    HGDIOBJ oldBmp = SelectObject(mem, bmp), oldFont = SelectObject(mem, g_bigFont);
    GetWindowTextW(d->hwndItem, s, 40);
    FillRect(mem, &r, GetSysColorBrush(COLOR_WINDOW));
    SetBkMode(mem, TRANSPARENT);
    SetTextColor(mem, GetSysColor(COLOR_WINDOWTEXT));
    DrawTextW(mem, s, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    BitBlt(d->hDC, 0, 0, r.right, r.bottom, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldFont);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
}

static void quit(void)
{
    if (next_event(&g_cfg, NULL) &&
        MessageBoxW(IsWindowVisible(g_main) ? g_main : NULL,
                    L"Alarms and timers will not ring while " APP L" is closed.\n\nExit anyway?",
                    APP, MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2 | MB_SETFOREGROUND) != IDYES)
        return;
    DestroyWindow(g_main);
}

static void tray_menu(int x, int y)
{
    HMENU m = CreatePopupMenu();
    int cmd;
    AppendMenuW(m, MF_STRING, ID_MOPEN, L"&Open " APP);
    AppendMenuW(m, MF_STRING, ID_MEXIT, L"E&xit");
    SetMenuDefaultItem(m, ID_MOPEN, FALSE);
    SetForegroundWindow(g_main);        /* or the menu would not close itself */
    cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, x, y, 0, g_main, NULL);
    DestroyMenu(m);
    if (cmd == ID_MOPEN) show_main();
    if (cmd == ID_MEXIT) quit();
}

static void on_command(int id, int code)
{
    HWND f;
    if (id >= ID_TPRESET0 && id < ID_TPRESET0 + NPRESETS) {
        timer_set_input(PRESETS[id - ID_TPRESET0] * 60);
        timer_startstop();
        return;
    }
    switch (id) {
    case IDOK:                          /* Enter */
        f = GetFocus();
        if (f && (SendMessageW(f, WM_GETDLGCODE, 0, 0) & DLGC_BUTTON)) SendMessageW(f, BM_CLICK, 0, 0);
        else if (f == ctl(ID_ALIST) && alarm_selected()) alarm_edit(alarm_selected());
        else if (g_page == P_TIMER && f != g_tab) timer_startstop();
        break;
    case ID_TH: case ID_TM: case ID_TS:
        if (code == EN_CHANGE && g_nctl > 20) timer_refresh();
        break;
    case ID_TSTART: timer_startstop(); break;
    case ID_TRESET: timer_reset(); break;
    case ID_AADD: alarm_edit(0); break;
    case ID_AEDIT: alarm_edit(alarm_selected()); break;
    case ID_ADEL: alarm_delete(); break;
    case ID_ATEST: if (!g_sounding) play_sound(); break;
    case ID_AAUTO:
        if (!autostart_set(IsDlgButtonChecked(g_main, ID_AAUTO)))
            MessageBoxW(g_main, L"Windows did not allow that setting to be changed.", APP, MB_ICONWARNING);
        CheckDlgButton(g_main, ID_AAUTO, autostart_get(NULL, 0));
        break;
    case ID_SSTART: watch_startstop(); break;
    case ID_SRESET:
        g_watchTotal = 0;
        g_watchStart = now_ms();
        watch_refresh();
        break;
    case ID_WSEARCH: if (code == EN_CHANGE) world_fill(); break;
    case ID_WONLY:
        g_cfg.onlyPinned = IsDlgButtonChecked(g_main, ID_WONLY);
        save();
        world_fill();
        break;
    }
}

static LRESULT on_notify(NMHDR *n)
{
    if (n->idFrom == ID_TAB && n->code == TCN_SELCHANGE) show_page(TabCtrl_GetCurSel(g_tab));
    if (n->idFrom == ID_ALIST && n->code == NM_DBLCLK) {
        LVHITTESTINFO ht = { 0 };
        ht.pt = ((NMITEMACTIVATE *)n)->ptAction;
        ListView_HitTest(n->hwndFrom, &ht);
        if (ht.iItem >= 0 && !(ht.flags & LVHT_ONITEMSTATEICON)) alarm_edit(alarm_selected());
    }
    if (n->idFrom == ID_ALIST && n->code == LVN_KEYDOWN && ((NMLVKEYDOWN *)n)->wVKey == VK_DELETE)
        alarm_delete();
    if (n->code == LVN_ITEMCHANGED && !g_filling) {
        NMLISTVIEW *lv = (NMLISTVIEW *)n;
        BOOL check = ((lv->uNewState ^ lv->uOldState) & LVIS_STATEIMAGEMASK) && (lv->uNewState & LVIS_STATEIMAGEMASK);
        BOOL on = (lv->uNewState & LVIS_STATEIMAGEMASK) == INDEXTOSTATEIMAGEMASK(2);
        if (n->idFrom == ID_WLIST && check && !world_pin((int)lv->lParam, on)) {
            g_filling = TRUE;
            ListView_SetCheckState(n->hwndFrom, lv->iItem, FALSE);
            g_filling = FALSE;
        }
        if (n->idFrom == ID_ALIST) {
            Alarm *a = alarm_by_id(&g_cfg, (int)lv->lParam);
            if (check && a) {
                a->on = on;
                a->next = a->snooze = 0;
                tick();
                save();
                alarms_refresh();
            }
            alarm_buttons();
        }
    }
    return 0;
}

static LRESULT CALLBACK main_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == g_taskbarCreated && m) {   /* Explorer restarted: put the icon back */
        g_trayAdded = FALSE;
        tick();
        return 0;
    }
    switch (m) {
    case WM_TIMER:
        if (w == T_TICK) tick();
        else if (w == T_STOPWATCH) watch_refresh();
        else if (w == T_SOUND) {
            if (now_ms() < g_soundUntil) play_sound();
            else stop_sound();          /* the window stays until answered */
        }
        return 0;
    case WM_POWERBROADCAST:
        if (w == PBT_APMRESUMEAUTOMATIC || w == PBT_APMRESUMESUSPEND) {
            g_wakeFor = 0;
            tick();
        }
        return TRUE;
    case WM_TIMECHANGE:
        g_wakeFor = 0;
        tick();
        world_times();
        alarms_refresh();
        return 0;
    case WM_COMMAND: on_command(LOWORD(w), HIWORD(w)); return 0;
    case WM_NOTIFY: return on_notify((NMHDR *)l);
    case WM_DRAWITEM: draw_readout((DRAWITEMSTRUCT *)l); return TRUE;
    case WM_CTLCOLORSTATIC:
        SetBkColor((HDC)w, GetSysColor(COLOR_WINDOW));
        SetTextColor((HDC)w, GetDlgCtrlID((HWND)l) == ID_WARN ? RGB(176, 32, 16) : GetSysColor(COLOR_WINDOWTEXT));
        return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
    case WM_SIZE:
        if (g_nctl) { layout(); watch_timer(); }
        return 0;
    case WM_GETMINMAXINFO: {
        RECT r = { 0, 0, S(620), S(430) };
        AdjustWindowRectEx(&r, WS_OVERLAPPEDWINDOW, FALSE, 0);
        ((MINMAXINFO *)l)->ptMinTrackSize.x = r.right - r.left;
        ((MINMAXINFO *)l)->ptMinTrackSize.y = r.bottom - r.top;
        return 0;
    }
    case WM_DPICHANGED: {
        const RECT *r = (const RECT *)l;
        g_dpi = HIWORD(w);
        set_fonts();
        SetWindowPos(h, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        layout();
        if (IsWindowVisible(g_ring)) ring_refresh();
        return 0;
    }
    case WM_TRAY:
        if (LOWORD(l) == NIN_SELECT || LOWORD(l) == NIN_KEYSELECT) show_main();
        else if (LOWORD(l) == WM_CONTEXTMENU) tray_menu(GET_X_LPARAM(w), GET_Y_LPARAM(w));
        return 0;
    case WM_SHOW_MAIN: show_main(); return 0;
    case WM_CLOSE:
        if (!g_cfg.explainedTray) {
            g_cfg.explainedTray = TRUE;
            save();
            MessageBoxW(h, APP L" keeps running so your alarms can ring. Its icon is near the clock on the taskbar "
                        L"(it may be behind the ^ arrow).\n\nTo close it completely, right-click the icon and choose Exit.",
                        APP, MB_ICONINFORMATION);
        }
        ShowWindow(h, SW_HIDE);
        watch_timer();
        return 0;
    case WM_ENDSESSION: if (w) save(); return 0;
    case WM_DESTROY:
        stop_sound();
        tray(NIM_DELETE, NULL);
        save();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

/* ---- startup --------------------------------------------------------- */

static void find_settings(void)
{
    wchar_t dir[MAX_PATH];
    if (SHGetFolderPathW(NULL, CSIDL_APPDATA | CSIDL_FLAG_CREATE, NULL, 0, dir) != S_OK)
        GetTempPathW(MAX_PATH, dir);
    str_cat(dir, MAX_PATH, L"\\" APP);
    CreateDirectoryW(dir, NULL);
    str_fmt(g_path, MAX_PATH, L"%ls\\settings.ini", dir);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, LPWSTR args, int show)
{
    INITCOMMONCONTROLSEX icc = { sizeof icc, ICC_LISTVIEW_CLASSES | ICC_TAB_CLASSES | ICC_UPDOWN_CLASS | ICC_DATE_CLASSES | ICC_STANDARD_CLASSES };
    WNDCLASSEXW wc = { sizeof wc };
    BOOL hidden = StrStrIW(args, L"/tray") != NULL;
    wchar_t old[MAX_PATH + 16], cmd[MAX_PATH + 16];
    RECT r;
    MSG msg;
    (void)prev; (void)show;

    g_inst = inst;
    CreateMutexW(NULL, FALSE, L"Local\\SteadyClockRunning");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND other = NULL;
        int i;
        for (i = 0; !hidden && !other && i < 20; i++) {
            other = FindWindowW(MAIN_CLASS, NULL);
            if (!other) Sleep(100);
        }
        if (other) {
            DWORD pid;
            GetWindowThreadProcessId(other, &pid);
            AllowSetForegroundWindow(pid);
            PostMessageW(other, WM_SHOW_MAIN, 0, 0);
        }
        return 0;
    }

    InitCommonControlsEx(&icc);
    find_settings();
    config_load(&g_cfg, g_path);
    g_nzones = zones_load(&g_zones);
    make_sound();
    g_wake = CreateWaitableTimerW(NULL, TRUE, NULL);
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpfnWndProc = main_proc;
    wc.lpszClassName = MAIN_CLASS;
    RegisterClassExW(&wc);
    wc.lpfnWndProc = ring_proc;
    wc.lpszClassName = RING_CLASS;
    RegisterClassExW(&wc);

    g_main = CreateWindowExW(0, MAIN_CLASS, APP, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                             CW_USEDEFAULT, CW_USEDEFAULT, 100, 100, NULL, NULL, inst, NULL);
    if (!g_main) return 1;
    g_dpi = GetDpiForWindow(g_main);
    ring_create();
    create_controls();
    set_fonts();
    timer_set_input(g_cfg.timerSeconds);
    CheckDlgButton(g_main, ID_WONLY, g_cfg.onlyPinned);
    world_fill();
    SetRect(&r, 0, 0, S(700), S(500));
    AdjustWindowRectEx(&r, WS_OVERLAPPEDWINDOW, FALSE, 0);
    SetWindowPos(g_main, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    show_page(P_TIMER);

    /* If the program was moved since, point the sign-in entry at its new home. */
    if (autostart_get(old, sizeof old)) {
        run_command(cmd, ARRAYSIZE(cmd));
        if (lstrcmpiW(old, cmd)) autostart_set(TRUE);
        CheckDlgButton(g_main, ID_AAUTO, TRUE);
    }
    /* Windows restarts the program if it crashes or an update reboots the PC. */
    RegisterApplicationRestart(L"/tray", 0);

    /* Pick up a timer that was running when the program last closed. */
    if (g_cfg.timerEnd) {
        LONGLONG left = ((LONGLONG)g_cfg.timerEnd - (LONGLONG)utc_now()) / 10000;
        g_timerEndMs = now_ms() + min(left, 359999999);
        if (!g_timerEndMs) g_timerEndMs = -1;
    }
    if (!hidden) show_main();
    SetTimer(g_main, T_TICK, 250, NULL);
    tick();
    SetFocus(ctl(ID_TSTART));

    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        HWND top = GetAncestor(msg.hwnd, GA_ROOT);
        if (top && (top == g_main || top == g_ring) && IsDialogMessageW(top, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return (int)msg.wParam;
}
