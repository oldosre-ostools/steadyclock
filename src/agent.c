/* SteadyClockAgent: runs in the background, rings alarms and timers, wakes the
 * PC for them and shows the tray icon. Everything else is in the interface
 * (ui.c), which need not be running.
 *
 * To stay light it does nothing until the next alarm is due, apart from one
 * quick check a minute, and only creates the ringing window and the sound
 * when it needs them. */
#include "core.h"
#include "resource.h"
#include <windowsx.h>
#include <shellapi.h>

#ifdef __WINE__                         /* missing from Wine's headers */
HRESULT WINAPI RegisterApplicationRestart(PCWSTR, DWORD);
#endif

#define APP        L"SteadyClock"
#define RING_CLASS L"SteadyClockRing"
#define WM_TRAY    (WM_APP + 1)

enum { T_TICK = 1, T_SOUND };
enum { ID_RTEXT = 100, ID_RSTOP, ID_RSNOOZE5, ID_RSNOOZE10, ID_MOPEN = 200, ID_MEXIT };

#define TIMER_ID 0                      /* alarms are numbered from 1 */
#define RING_IF_LATE_BY UTC_HOUR        /* older than this: show, don't ring */
#define SOUND_LIMIT_MS (10 * 60 * 1000)
#define WAKE_EARLY (30 * UTC_SEC)       /* lets audio devices come back first */
#define CHECK_MS 60000

static HINSTANCE g_inst;
static HWND g_main, g_ring;
static Config g_cfg;
static BOOL g_unsaved;
static UINT g_taskbarCreated;
static BOOL g_trayAdded;
static HANDLE g_wake;
static Utc g_wakeFor;

/* The timer's end by the steady counter, so that changing the PC's clock does
 * not disturb a running timer. The file only holds the clock time. */
static LONGLONG g_timerEndMs;
static Utc g_timerSeen;                 /* the file's value it was made from */

typedef struct { int id; BOOL late; wchar_t text[LABEL_LEN + 80]; } RingItem;
static RingItem g_items[MAX_ALARMS + 1];
static int g_nitems;
static BOOL g_sounding;
static LONGLONG g_soundUntil;
static UINT g_dpi = 96;
static HFONT g_ringFont, g_buttonFont;

static void tick(void);

static int S(int v) { return MulDiv(v, (int)g_dpi, 96); }

/* ---- ringing window -------------------------------------------------- */

static void stop_sound(void)
{
    if (!g_sounding) return;
    g_sounding = FALSE;
    KillTimer(g_main, T_SOUND);
    sound_stop();
    SetThreadExecutionState(ES_CONTINUOUS);
}

static void ring_layout(void)
{
    RECT rc;
    int w, h, bw, bh = S(44), m = S(16);
    HWND s5 = GetDlgItem(g_ring, ID_RSNOOZE5), s10 = GetDlgItem(g_ring, ID_RSNOOZE10);
    BOOL snooze = (GetWindowLongPtrW(s5, GWL_STYLE) & WS_VISIBLE) != 0;
    GetClientRect(g_ring, &rc);
    w = rc.right; h = rc.bottom;
    MoveWindow(GetDlgItem(g_ring, ID_RTEXT), m, m, w - 2 * m, h - bh - 3 * m, TRUE);
    bw = (w - 4 * m) / 3;
    MoveWindow(s5, m, h - bh - m, bw, bh, TRUE);
    MoveWindow(s10, 2 * m + bw, h - bh - m, bw, bh, TRUE);
    MoveWindow(GetDlgItem(g_ring, ID_RSTOP), snooze ? 3 * m + 2 * bw : (w - bw) / 2,
               h - bh - m, bw, bh, TRUE);
}

static void ring_fonts(void)
{
    HFONT a = g_ringFont, b = g_buttonFont;
    int i;
    g_ringFont = CreateFontW(-S(24), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_buttonFont = CreateFontW(-S(16), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    SendDlgItemMessageW(g_ring, ID_RTEXT, WM_SETFONT, (WPARAM)g_ringFont, TRUE);
    for (i = ID_RSTOP; i <= ID_RSNOOZE10; i++)
        SendDlgItemMessageW(g_ring, i, WM_SETFONT, (WPARAM)g_buttonFont, TRUE);
    if (a) DeleteObject(a);
    if (b) DeleteObject(b);
}

static void ring_close(int snoozeMinutes)
{
    int i;
    HWND w = g_ring;
    if (!w) return;
    stop_sound();
    if (snoozeMinutes) {
        Utc t = utc_now() + (Utc)snoozeMinutes * UTC_MIN;
        BOOL locked = store_begin(&g_cfg);
        for (i = 0; i < g_nitems; i++) {
            Alarm *a = alarm_by_id(&g_cfg, g_items[i].id);
            if (g_items[i].late) continue;
            if (g_items[i].id == TIMER_ID) g_cfg.timerSnooze = t;
            else if (a) a->snooze = t;
        }
        g_unsaved = !locked || !store_end(&g_cfg, TRUE);
        notify(UI_CLASS);
    }
    g_nitems = 0;
    g_ring = NULL;
    DestroyWindow(w);
    DeleteObject(g_ringFont);
    DeleteObject(g_buttonFont);
    g_ringFont = g_buttonFont = NULL;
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
    case WM_DPICHANGED: {
        const RECT *r = (const RECT *)l;
        if (!g_ring) return 0;
        g_dpi = HIWORD(w);
        ring_fonts();
        SetWindowPos(h, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        ring_layout();
        return 0;
    }
    case WM_CTLCOLORSTATIC:
        SetBkColor((HDC)w, GetSysColor(COLOR_WINDOW));
        SetTextColor((HDC)w, GetSysColor(COLOR_WINDOWTEXT));
        return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
    }
    return DefWindowProcW(h, m, w, l);
}

static void ring_create(int x, int y)
{
    static const struct { int id; const wchar_t *text; } b[] = {
        { ID_RSNOOZE5, L"Snooze &5 min" }, { ID_RSNOOZE10, L"Snooze &10 min" }, { ID_RSTOP, L"&Stop" } };
    static BOOL registered;
    HWND h;
    int i;
    if (!registered) {
        WNDCLASSEXW wc = { sizeof wc };
        LoadLibraryW(L"comctl32.dll");  /* modern-looking buttons */
        wc.hInstance = g_inst;
        wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
        wc.hIcon = LoadIconW(g_inst, MAKEINTRESOURCEW(IDI_APP));
        wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
        wc.lpfnWndProc = ring_proc;
        wc.lpszClassName = RING_CLASS;
        registered = RegisterClassExW(&wc) != 0;
    }
    h = CreateWindowExW(WS_EX_TOPMOST, RING_CLASS, APP, WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_CLIPCHILDREN,
                        x, y, 100, 100, NULL, NULL, g_inst, NULL);
    CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_CENTER | SS_NOPREFIX,
                    0, 0, 0, 0, h, (HMENU)(INT_PTR)ID_RTEXT, g_inst, NULL);
    for (i = 0; i < 3; i++)
        CreateWindowExW(0, L"BUTTON", b[i].text, WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                        0, 0, 0, 0, h, (HMENU)(INT_PTR)b[i].id, g_inst, NULL);
    g_dpi = GetDpiForWindow(h);
    g_ring = h;
    ring_fonts();
}

static void ring_refresh(void)
{
    wchar_t text[1024] = L"", more[40];
    int i, shown = 0, lines, w, h;
    BOOL any = FALSE;
    POINT pt = { 0, 0 };
    MONITORINFO mi = { sizeof mi };
    RECT rc;

    GetCursorPos(&pt);
    GetMonitorInfoW(MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY), &mi);
    if (!g_ring) ring_create(mi.rcWork.left, mi.rcWork.top);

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

    SetRect(&rc, 0, 0, S(500), S(120 + 58 * max(lines, 1)));
    AdjustWindowRectExForDpi(&rc, (DWORD)GetWindowLongPtrW(g_ring, GWL_STYLE), FALSE, WS_EX_TOPMOST, g_dpi);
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
    if (i < g_nitems || g_nitems == ARRAYSIZE(g_items)) {   /* replace, as newest */
        if (i == g_nitems) i = 0;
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
            SetTimer(g_main, T_SOUND, sound_play(g_cfg.sound), NULL);
        }
    }
    ring_refresh();
    if (!r->late) {
        FLASHWINFO f = { sizeof f, g_ring, FLASHW_ALL | FLASHW_TIMERNOFG, 0, 0 };
        FlashWindowEx(&f);
    }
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

static void tray_refresh(void)
{
    const Alarm *a;
    wchar_t w[100], tip[128];
    Utc t = next_event(&g_cfg, &a);
    if (t) {
        format_when(t, 0, w, 100);
        str_fmt(tip, 128, APP L"\n%ls: %ls", w, a ? (a->label[0] ? a->label : L"Alarm") : L"Timer");
    } else str_copy(tip, 128, APP L"\nNo alarms set");
    tray(g_trayAdded ? NIM_MODIFY : NIM_ADD, tip);
}

static void open_ui(void)
{
    if (!launch(UI_EXE))
        MessageBoxW(NULL, L"SteadyClock.exe could not be opened. It should be in the same folder as SteadyClockAgent.exe.",
                    APP, MB_ICONWARNING | MB_SETFOREGROUND);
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
    if (cmd == ID_MOPEN) open_ui();
    if (cmd == ID_MEXIT &&
        (!next_event(&g_cfg, NULL) ||
         MessageBoxW(NULL, L"Alarms and timers will not ring until you open " APP L" again.\n\nExit anyway?",
                     APP, MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2 | MB_SETFOREGROUND) == IDYES))
        DestroyWindow(g_main);
}

/* ---- the one thing it does ------------------------------------------- */

static void arm(Utc now)
{
    Utc t = next_event(&g_cfg, NULL), left;
    LARGE_INTEGER due;
    UINT ms = g_trayAdded ? CHECK_MS : 5000;

    /* A window timer for precision. It also works while a menu is open. */
    if (t) {
        left = t > now ? (t - now) / 10000 + 1 : 1;
        if (left < ms) ms = (UINT)left;
    }
    SetTimer(g_main, T_TICK, ms, NULL);

    /* A waitable timer, set to an absolute time, which can wake the PC and is
     * already due when the PC has slept through it. */
    if (!g_wake) return;
    if (t > now + WAKE_EARLY) t -= WAKE_EARLY;
    if (t == g_wakeFor) return;
    g_wakeFor = t;
    if (!t) { CancelWaitableTimer(g_wake); return; }
    due.QuadPart = (LONGLONG)t;
    SetWaitableTimer(g_wake, &due, 0, NULL, NULL, TRUE);
}

/* Compares due times with the clock and rings whatever has come due. Safe to
 * call at any moment, so every event that might matter simply calls it. */
static void tick(void)
{
    static Due due[MAX_ALARMS + 1];
    static Config before;
    BOOL locked = store_begin(&g_cfg);
    Utc now = utc_now();
    LONGLONG left;
    int i, n;

    CopyMemory(&before, &g_cfg, sizeof before);
    n = alarms_update(&g_cfg, now, NULL, due, MAX_ALARMS);
    for (i = 0; i < n; i++) if (!due[i].label[0]) str_copy(due[i].label, LABEL_LEN, L"Alarm");

    if (g_cfg.timerEnd != g_timerSeen) {        /* started or stopped by the user */
        g_timerSeen = g_cfg.timerEnd;
        g_timerEndMs = now_ms() + (LONGLONG)(g_cfg.timerEnd - now) / 10000;
    }
    due[n].id = -1;
    if (g_cfg.timerEnd) {
        Utc end;
        left = g_timerEndMs - now_ms();
        end = now + (Utc)(left * 10000);
        if (left <= 0) {
            due[n].id = TIMER_ID;
            due[n].due = end;
            g_cfg.timerEnd = 0;
        } else if (end > g_cfg.timerEnd + UTC_SEC || end + UTC_SEC < g_cfg.timerEnd)
            g_cfg.timerEnd = end;               /* the PC's clock was changed */
        g_timerSeen = g_cfg.timerEnd;
    }
    if (g_cfg.timerSnooze && g_cfg.timerSnooze <= now) {
        due[n].id = TIMER_ID;
        due[n].due = g_cfg.timerSnooze;
        g_cfg.timerSnooze = 0;
    }
    if (due[n].id == TIMER_ID) str_copy(due[n++].label, LABEL_LEN, L"Timer finished");

    if (memcmp(&before, &g_cfg, sizeof before)) g_unsaved = TRUE;
    if (locked) {
        BOOL changed = g_unsaved;
        g_unsaved = !store_end(&g_cfg, g_unsaved);
        if (changed) notify(UI_CLASS);
    }
    for (i = 0; i < n; i++) ring_add(due[i].id, due[i].label, due[i].due, now);
    tray_refresh();
    arm(utc_now());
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
        else if (g_sounding && now_ms() < g_soundUntil) SetTimer(h, T_SOUND, sound_play(g_cfg.sound), NULL);
        else stop_sound();              /* the window stays until answered */
        return 0;
    case WM_SETTINGS_CHANGED: tick(); return 0;
    case WM_POWERBROADCAST:
        if (w == PBT_APMRESUMEAUTOMATIC || w == PBT_APMRESUMESUSPEND) { g_wakeFor = 0; tick(); }
        return TRUE;
    case WM_TIMECHANGE: g_wakeFor = 0; tick(); return 0;
    case WM_TRAY:
        if (LOWORD(l) == NIN_SELECT || LOWORD(l) == NIN_KEYSELECT) open_ui();
        else if (LOWORD(l) == WM_CONTEXTMENU) tray_menu(GET_X_LPARAM(w), GET_Y_LPARAM(w));
        return 0;
    case WM_DESTROY:
        stop_sound();
        tray(NIM_DELETE, NULL);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, LPWSTR args, int show)
{
    WNDCLASSEXW wc = { sizeof wc };
    MSG msg;
    (void)prev; (void)args; (void)show;

    CreateMutexW(NULL, FALSE, L"Local\\SteadyClockAgentRunning");
    if (GetLastError() == ERROR_ALREADY_EXISTS) return 0;
    g_inst = inst;
    store_init(NULL);
    g_wake = CreateWaitableTimerW(NULL, FALSE, NULL);
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    wc.hInstance = inst;
    wc.lpfnWndProc = main_proc;
    wc.lpszClassName = AGENT_CLASS;
    RegisterClassExW(&wc);
    /* Never shown, but a normal window: message-only windows are not told
     * about clock changes, waking up or Explorer restarting. */
    g_main = CreateWindowExW(0, AGENT_CLASS, APP, WS_POPUP, 0, 0, 0, 0, NULL, NULL, inst, NULL);
    if (!g_main) return 1;
    /* Windows restarts the agent if it crashes or an update reboots the PC. */
    RegisterApplicationRestart(NULL, 0);
    tick();

    for (;;) {
        DWORD r = MsgWaitForMultipleObjectsEx(g_wake != NULL, &g_wake, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (g_wake && r == WAIT_OBJECT_0) {
            g_wakeFor = 0;              /* it has fired, so it must be set again */
            tick();
        }
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) return (int)msg.wParam;
            if (g_ring && IsDialogMessageW(g_ring, &msg)) continue;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
}
