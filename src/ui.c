/* SteadyClock: the interface for timer, alarms, stopwatch and world clock.
 * Ringing is the agent's job (agent.c); this program only edits the settings
 * the two share, and can be closed at any time. */
#include "core.h"
#include "resource.h"
#include <windowsx.h>
#include <commctrl.h>
#include <shlwapi.h>

#define APP        L"SteadyClock"
#define RUN_KEY    L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"


enum { T_TICK = 1, T_STOPWATCH, T_PREVIEW };
enum { P_TIMER, P_ALARM, P_WATCH, P_WORLD, P_COUNT, P_ALL };

enum {
    ID_TAB = 1000, ID_STATUS, ID_WARN,
    ID_TREAD, ID_TH, ID_TM, ID_TS, ID_THU, ID_TMU, ID_TSU, ID_THL, ID_TML, ID_TSL,
    ID_TSTART, ID_TRESET, ID_TPRESET0,
    ID_ALIST = 1050, ID_AADD, ID_AEDIT, ID_ADEL, ID_APLAY, ID_ASOUNDL, ID_ASOUND, ID_AAUTO,
    ID_SREAD, ID_SSTART, ID_SRESET,
    ID_WSEARCHL, ID_WSEARCH, ID_WONLY, ID_WLIST
};
static const int PRESETS[] = { 1, 5, 10, 15, 30, 60 };
#define NPRESETS 6


static HINSTANCE g_inst;
static HWND g_main, g_tab;
static Config g_cfg;
static BOOL g_noWake;
static LONGLONG g_agentTried;           /* when the agent was last started */
static BOOL g_agentFailed;
static UINT g_dpi = 96;
static HFONT g_font, g_bigFont;
static int g_page;
static BOOL g_filling;                  /* lists are being filled by code */
static struct { HWND h; int page; } g_ctl[64];
static int g_nctl;
static Zone *g_zones;
static int g_nzones;

/* The stopwatch runs on a steady counter, so changing the PC's clock does not
 * disturb it. The settings hold its state while this program is closed. */
static LONGLONG g_watchStart, g_watchTotal;
static BOOL g_watchOn;

static void refresh_all(void);

static int S(int v) { return MulDiv(v, (int)g_dpi, 96); }
static HWND ctl(int id) { return GetDlgItem(g_main, id); }

static void set_text(HWND h, const wchar_t *s)
{
    wchar_t old[512];
    GetWindowTextW(h, old, 512);
    if (lstrcmpW(old, s)) SetWindowTextW(h, s);
}

/* ---- the agent and the shared settings ------------------------------- */

static void ensure_agent(void)
{
    if (FindWindowW(AGENT_CLASS, NULL)) return;
    g_agentTried = now_ms();
    g_agentFailed = !launch(AGENT_EXE);
}

/* Every change goes between edit_begin and edit_end; see store_begin. */
static BOOL edit_begin(void)
{
    if (store_begin(&g_cfg)) return TRUE;
    MessageBoxW(g_main, L"The settings file could not be read, so nothing was changed. Please try again.", APP, MB_ICONWARNING);
    return FALSE;
}

static void edit_end(void)
{
    BOOL ok = store_end(&g_cfg, TRUE);
    notify(AGENT_CLASS);
    ensure_agent();
    refresh_all();
    if (!ok)
        MessageBoxW(g_main, L"The change could not be saved, so it will not take effect. Check that the disk is not full.", APP, MB_ICONWARNING);
}

/* ---- wake timers setting --------------------------------------------- */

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

/* ---- start with Windows ---------------------------------------------- */

static void run_command(wchar_t *out, size_t n)
{
    wchar_t exe[MAX_PATH];
    sibling_path(AGENT_EXE, exe, MAX_PATH);
    str_fmt(out, n, L"\"%ls\"", exe);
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

enum { TS_IDLE, TS_RUNNING, TS_PAUSED };

static int timer_state(void)
{
    return g_cfg.timerEnd ? TS_RUNNING : g_cfg.timerPausedMs ? TS_PAUSED : TS_IDLE;
}

static int g_timerShown = -1;           /* the state the buttons were drawn for */

static void timer_refresh(void)
{
    wchar_t s[32];
    int state = timer_state(), i;
    Utc now = utc_now();
    LONGLONG ms = state == TS_RUNNING ? (LONGLONG)(g_cfg.timerEnd > now ? g_cfg.timerEnd - now : 0) / 10000
                : state == TS_PAUSED ? g_cfg.timerPausedMs : (LONGLONG)timer_input() * 1000;
    hms((ms + 999) / 1000, s, 32);
    set_text(ctl(ID_TREAD), s);
    if (state == g_timerShown) return;
    g_timerShown = state;
    set_text(ctl(ID_TSTART), state == TS_RUNNING ? L"&Pause" : state == TS_PAUSED ? L"Re&sume" : L"&Start");
    EnableWindow(ctl(ID_TRESET), state != TS_IDLE);
    for (i = ID_TH; i <= ID_TSU; i++) EnableWindow(ctl(i), state == TS_IDLE);
    for (i = 0; i < NPRESETS; i++) EnableWindow(ctl(ID_TPRESET0 + i), state == TS_IDLE);
}

static void timer_startstop(void)
{
    int shown = g_timerShown, sec = timer_input();
    Utc now;
    if (shown == TS_IDLE && !sec) { MessageBeep(MB_OK); SetFocus(ctl(ID_TM)); return; }
    if (!edit_begin()) return;
    now = utc_now();
    /* If it finished just as Pause was clicked, do not start it again. */
    if (timer_state() == shown) switch (shown) {
    case TS_RUNNING:
        g_cfg.timerPausedMs = g_cfg.timerEnd > now ? (int)((g_cfg.timerEnd - now) / 10000) : 0;
        if (!g_cfg.timerPausedMs) g_cfg.timerPausedMs = 1;
        g_cfg.timerEnd = 0;
        break;
    case TS_PAUSED:
        g_cfg.timerEnd = now + (Utc)g_cfg.timerPausedMs * 10000;
        g_cfg.timerPausedMs = 0;
        break;
    default:
        g_cfg.timerSeconds = sec;
        g_cfg.timerEnd = now + (Utc)sec * UTC_SEC;
    }
    edit_end();
}

static void timer_reset(void)
{
    if (!edit_begin()) return;
    g_cfg.timerEnd = 0;
    g_cfg.timerPausedMs = 0;
    edit_end();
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

/* Remembered, so the stopwatch keeps counting while this window is closed. */
static void watch_save(void)
{
    if (!store_begin(&g_cfg)) return;
    g_cfg.watchTotalMs = (ULONGLONG)g_watchTotal;
    g_cfg.watchStart = g_watchOn ? utc_now() - (Utc)(now_ms() - g_watchStart) * 10000 : 0;
    store_end(&g_cfg, TRUE);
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
    watch_save();
}

/* ---- alarms page ----------------------------------------------------- */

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
            format_when(a->snooze, 0, w, 140);
            str_fmt(s, 160, L"Snoozed: %ls", w);
        } else if (a->next) format_when(a->next, 0, s, 160);
        else str_copy(s, 160, L"Off");
        list_set(lv, i, 3, s);
        if (!ListView_GetCheckState(lv, i) != !a->on) ListView_SetCheckState(lv, i, a->on);
    }
    g_filling = FALSE;
    alarm_buttons();
}

/* ---- choice of sound ------------------------------------------------- */

static BOOL g_previewing;

static void fill_sounds(HWND combo)
{
    wchar_t key[SOUND_LEN], name[40];
    int i;
    for (i = 0; sound_choice(i, key, SOUND_LEN, name, 40); i++) {
        SendMessageW(combo, CB_ADDSTRING, 0, (LPARAM)name);
        if (!i || !lstrcmpiW(key, g_cfg.sound)) SendMessageW(combo, CB_SETCURSEL, i, 0);
    }
}

static void preview_stop(void)
{
    KillTimer(g_main, T_PREVIEW);
    sound_stop();
    g_previewing = FALSE;
    set_text(ctl(ID_APLAY), L"&Play");
}

static void preview(void)
{
    SetTimer(g_main, T_PREVIEW, sound_play(g_cfg.sound), NULL);
    g_previewing = TRUE;
    set_text(ctl(ID_APLAY), L"Sto&p");
}

static void sound_pick(void)
{
    wchar_t key[SOUND_LEN], name[40];
    int i = (int)SendDlgItemMessageW(g_main, ID_ASOUND, CB_GETCURSEL, 0, 0);
    if (i < 0 || !sound_choice(i, key, SOUND_LEN, name, 40) || !edit_begin()) return;
    str_copy(g_cfg.sound, SOUND_LEN, key);
    edit_end();
    preview();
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

    if (!edit_begin()) return;
    /* The agent may have changed the alarm while the dialog was open. */
    a = id ? alarm_by_id(&g_cfg, id) : &g_cfg.alarms[g_cfg.count++];
    if (!a) { store_end(&g_cfg, FALSE); return; }
    if (!id) id = copy.id = g_cfg.nextId++;
    copy.on = TRUE;
    copy.snooze = copy.lastDue = 0;
    copy.next = alarm_next(&copy, utc_now(), NULL);
    *a = copy;
    alarms_sort(&g_cfg);
    edit_end();
    for (i = 0; i < g_cfg.count; i++)
        if (g_cfg.alarms[i].id == id) {
            ListView_SetItemState(ctl(ID_ALIST), i, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            ListView_EnsureVisible(ctl(ID_ALIST), i, FALSE);
        }
    if (!g_cfg.askedAutostart && edit_begin()) {
        g_cfg.askedAutostart = TRUE;
        edit_end();
        if (!autostart_get(NULL, 0) &&
            MessageBoxW(g_main, L"Alarms are rung by a small background program, SteadyClockAgent.\n\n"
                        L"Start it automatically when you sign in, so alarms still work after a restart?",
                        APP, MB_YESNO | MB_ICONQUESTION) == IDYES)
            CheckDlgButton(g_main, ID_AAUTO, autostart_set(TRUE));
    }
}

static void alarm_delete(void)
{
    int i, id = alarm_selected();
    Alarm *a;
    if (!id || MessageBoxW(g_main, L"Delete this alarm?", APP, MB_YESNO | MB_ICONQUESTION) != IDYES || !edit_begin()) return;
    a = alarm_by_id(&g_cfg, id);
    if (a) {
        i = (int)(a - g_cfg.alarms);
        MoveMemory(a, a + 1, (g_cfg.count - i - 1) * sizeof *a);
        g_cfg.count--;
    }
    edit_end();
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
    int i;
    if (!edit_begin()) return FALSE;
    i = pin_index(key);
    if (on && i < 0) {
        if (g_cfg.pinCount >= MAX_PINS) { store_end(&g_cfg, FALSE); return FALSE; }
        str_copy(g_cfg.pins[g_cfg.pinCount++], ZONE_LEN, key);
    } else if (!on && i >= 0) {
        g_cfg.pinCount--;
        MoveMemory(g_cfg.pins[i], g_cfg.pins[i + 1], (g_cfg.pinCount - i) * sizeof g_cfg.pins[0]);
    }
    edit_end();
    return TRUE;
}

/* ---- keeping the display current ------------------------------------- */

static void status_refresh(void)
{
    const Alarm *a;
    wchar_t s[300], w[140];
    Utc now = utc_now(), t = next_event(&g_cfg, &a);
    const wchar_t *warn = L"";
    if (t) {
        format_when(t, now, w, 140);
        str_fmt(s, 300, L"Next: %ls - %ls", a ? (a->label[0] ? a->label : L"Alarm") : L"Timer", w);
    } else str_copy(s, 300, L"No alarms set.");
    set_text(ctl(ID_STATUS), s);

    if (g_agentFailed)
        warn = L"Alarms will not ring: SteadyClockAgent.exe is missing from this program's folder, or was blocked.";
    else if (now_ms() - g_agentTried > 5000 && !FindWindowW(AGENT_CLASS, NULL))
        warn = L"Alarms will not ring: the agent was closed. Open " APP L" again to restart it.";
    else if (t && g_noWake)
        warn = L"If the PC sleeps, alarms ring late: \"Allow wake timers\" is off in the power plan.";
    set_text(ctl(ID_WARN), warn);
}

static void refresh_all(void)
{
    alarms_refresh();
    timer_refresh();
    status_refresh();
}

/* Runs four times a second while this window exists. */
static void tick(void)
{
    static Utc lastMinute;
    Utc minute = utc_now() / UTC_MIN;
    timer_refresh();
    status_refresh();
    if (minute != lastMinute) {
        lastMinute = minute;
        g_noWake = wake_blocked();
        world_times();
    }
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
    add(P_ALARM, L"STATIC", L"S&ound:", SS_LEFT, 0, ID_ASOUNDL);
    fill_sounds(add(P_ALARM, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 0, ID_ASOUND));
    add(P_ALARM, L"BUTTON", L"&Play", btn, 0, ID_APLAY);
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
    for (i = 0; i < 3; i++) place(ID_AADD + i, m + i * S(92), y, S(84), bh);
    place(ID_APLAY, w - m - S(64), y, S(64), bh);
    place(ID_ASOUND, w - m - S(230), y + S(2), S(158), S(320));     /* height of the open list */
    place(ID_ASOUNDL, w - m - S(280), y + S(6), S(48), S(20));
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
    HFONT old[2] = { g_font, g_bigFont };
    int i;
    g_font = make_font(14, FW_NORMAL);
    g_bigFont = make_font(84, FW_LIGHT);
    for (i = 0; i < g_nctl; i++) {
        int id = GetDlgCtrlID(g_ctl[i].h);
        SendMessageW(g_ctl[i].h, WM_SETFONT,
                     (WPARAM)(id == ID_TREAD || id == ID_SREAD ? g_bigFont : g_font), TRUE);
    }
    for (i = 0; i < 2; i++) if (old[i]) DeleteObject(old[i]);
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
    case ID_APLAY: if (g_previewing) preview_stop(); else preview(); break;
    case ID_ASOUND: if (code == CBN_SELCHANGE) sound_pick(); break;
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
        watch_save();
        break;
    case ID_WSEARCH: if (code == EN_CHANGE) world_fill(); break;
    case ID_WONLY:
        if (edit_begin()) {
            g_cfg.onlyPinned = IsDlgButtonChecked(g_main, ID_WONLY);
            edit_end();
        }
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
            if (check && edit_begin()) {
                Alarm *a = alarm_by_id(&g_cfg, (int)lv->lParam);
                if (a) {
                    a->on = on;
                    a->snooze = 0;
                    a->next = on ? alarm_next(a, utc_now(), NULL) : 0;
                }
                edit_end();
            }
            alarm_buttons();
        }
    }
    return 0;
}

static LRESULT CALLBACK main_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_TIMER:
        if (w == T_TICK) tick();
        else if (w == T_STOPWATCH) watch_refresh();
        else if (w == T_PREVIEW) preview_stop();
        return 0;
    case WM_SETTINGS_CHANGED:           /* the agent rang or moved something */
        if (store_begin(&g_cfg)) store_end(&g_cfg, FALSE);
        refresh_all();
        return 0;
    case WM_TIMECHANGE:
        world_times();
        refresh_all();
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
        return 0;
    }
    case WM_SHOW_MAIN: ensure_agent(); show_main(); return 0;
    case WM_DESTROY:
        if (g_watchOn) watch_save();
        sound_stop();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

/* ---- startup --------------------------------------------------------- */

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, LPWSTR args, int show)
{
    INITCOMMONCONTROLSEX icc = { sizeof icc, ICC_LISTVIEW_CLASSES | ICC_TAB_CLASSES | ICC_UPDOWN_CLASS | ICC_DATE_CLASSES | ICC_STANDARD_CLASSES };
    WNDCLASSEXW wc = { sizeof wc };
    wchar_t old[MAX_PATH + 16], cmd[MAX_PATH + 16];
    RECT r;
    MSG msg;
    (void)prev; (void)show;

    g_inst = inst;
    store_init(NULL);
    /* Until version 1.1 this program did the ringing itself and was started at
     * sign-in with /tray. Hand that over to the agent. */
    if (StrStrIW(args, L"/tray")) {
        if (autostart_get(old, sizeof old)) autostart_set(TRUE);
        ensure_agent();
        return 0;
    }
    CreateMutexW(NULL, FALSE, L"Local\\SteadyClockRunning");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND other = NULL;
        int i;
        for (i = 0; !other && i < 20; i++) {
            other = FindWindowW(UI_CLASS, NULL);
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
    if (!store_begin(&g_cfg)) {
        MessageBoxW(NULL, L"The settings file could not be read. Please try again in a moment.", APP, MB_ICONWARNING);
        return 1;
    }
    store_end(&g_cfg, FALSE);
    g_nzones = zones_load(&g_zones);

    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(IDI_APP));
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpfnWndProc = main_proc;
    wc.lpszClassName = UI_CLASS;
    RegisterClassExW(&wc);

    g_main = CreateWindowExW(0, UI_CLASS, APP, WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                             CW_USEDEFAULT, CW_USEDEFAULT, 100, 100, NULL, NULL, inst, NULL);
    if (!g_main) return 1;
    g_dpi = GetDpiForWindow(g_main);
    create_controls();
    set_fonts();
    timer_set_input(g_cfg.timerSeconds);
    CheckDlgButton(g_main, ID_WONLY, g_cfg.onlyPinned);
    world_fill();
    SetRect(&r, 0, 0, S(700), S(500));
    AdjustWindowRectEx(&r, WS_OVERLAPPEDWINDOW, FALSE, 0);
    SetWindowPos(g_main, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    show_page(P_TIMER);

    /* If the programs were moved since, point the sign-in entry at the new place. */
    if (autostart_get(old, sizeof old)) {
        run_command(cmd, ARRAYSIZE(cmd));
        if (lstrcmpiW(old, cmd)) autostart_set(TRUE);
        CheckDlgButton(g_main, ID_AAUTO, TRUE);
    }
    if (g_cfg.watchStart || g_cfg.watchTotalMs) {
        g_watchTotal = (LONGLONG)g_cfg.watchTotalMs;
        if (g_cfg.watchStart) {
            g_watchOn = TRUE;
            g_watchStart = now_ms() - (LONGLONG)(utc_now() - g_cfg.watchStart) / 10000;
            set_text(ctl(ID_SSTART), L"&Stop");
        }
        watch_refresh();
    }
    ensure_agent();
    show_main();
    SetTimer(g_main, T_TICK, 250, NULL);
    refresh_all();
    tick();
    SetFocus(ctl(ID_TSTART));

    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (IsDialogMessageW(g_main, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return (int)msg.wParam;
}
