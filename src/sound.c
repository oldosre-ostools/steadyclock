/* Alarm sounds. The built-in ones are synthesised when needed, so there is no
 * sound file to go missing. Windows' own alarm sounds are played from the
 * user's Windows folder if they are there. */
#include "core.h"
#include <mmsystem.h>
#include <math.h>

#define RATE 44100
#define TAU  6.283185307179586
#define PATTERN(a) a, ARRAYSIZE(a)

enum { V_HARP, V_BELL, V_MARIMBA, V_BOX, V_PAD };

typedef struct { float at; BYTE voice, note, loud; } Note;  /* note: 60 = middle C */
typedef struct { float ratio, level, decay; } Partial;      /* decay: seconds to 1/e */

static const Partial VOICES[][5] = {
    { { 1, 1, 1.5f },     { 2, .45f, .9f },    { 3, .22f, .55f },   { 4, .10f, .35f },  { 5, .05f, .2f } },
    { { 1, 1, 2.2f },     { 2, .30f, 1.6f },   { 2.76f, .25f, .9f },{ 5.4f, .08f, .4f },{ .5f, .2f, 2.4f } },
    { { 1, 1, .45f },     { 3.93f, .22f, .13f },{ 9.2f, .05f, .05f },{ .5f, .1f, .4f }, { 2, .06f, .2f } },
    { { 1, 1, 1.0f },     { 2, .18f, .7f },    { 4, .20f, .45f },   { 6.3f, .07f, .2f },{ 3, .06f, .4f } },
    { { 1, 1, 0 },        { 1.004f, .8f, 0 },  { 2, .3f, 0 },       { 2.007f, .2f, 0 }, { 3, .08f, 0 } },
};

static const Note HARP[] = {
    { 0.0f, V_HARP, 67, 80 }, { 0.2f, V_HARP, 71, 80 }, { 0.4f, V_HARP, 74, 85 }, { 0.6f, V_HARP, 78, 90 },
    { 0.8f, V_HARP, 81, 90 }, { 1.0f, V_HARP, 86, 100 }, { 1.6f, V_HARP, 83, 85 }, { 1.9f, V_HARP, 78, 80 },
    { 2.2f, V_HARP, 74, 75 }, { 3.0f, V_HARP, 64, 80 }, { 3.2f, V_HARP, 71, 80 }, { 3.4f, V_HARP, 74, 85 },
    { 3.6f, V_HARP, 79, 90 }, { 3.8f, V_HARP, 83, 90 }, { 4.0f, V_HARP, 86, 95 }, { 4.6f, V_HARP, 88, 100 },
    { 4.9f, V_HARP, 83, 80 }, { 5.2f, V_HARP, 79, 75 } };
static const Note CHIMES[] = {
    { 0.0f, V_BELL, 84, 90 }, { 0.5f, V_BELL, 79, 80 }, { 1.0f, V_BELL, 76, 80 }, { 1.5f, V_BELL, 83, 95 },
    { 2.5f, V_BELL, 81, 90 }, { 3.0f, V_BELL, 77, 80 }, { 3.5f, V_BELL, 72, 80 }, { 4.0f, V_BELL, 79, 95 } };
static const Note MARIMBA[] = {
    { 0.0f, V_MARIMBA, 72, 100 }, { 0.3f, V_MARIMBA, 76, 80 }, { 0.6f, V_MARIMBA, 79, 90 }, { 0.75f, V_MARIMBA, 84, 100 },
    { 1.2f, V_MARIMBA, 81, 85 }, { 1.5f, V_MARIMBA, 79, 90 }, { 1.8f, V_MARIMBA, 76, 80 },
    { 2.4f, V_MARIMBA, 69, 100 }, { 2.7f, V_MARIMBA, 76, 80 }, { 3.0f, V_MARIMBA, 79, 90 }, { 3.15f, V_MARIMBA, 81, 100 },
    { 3.6f, V_MARIMBA, 79, 85 }, { 3.9f, V_MARIMBA, 74, 90 }, { 4.2f, V_MARIMBA, 76, 80 } };
static const Note MUSIC_BOX[] = {
    { 0.0f, V_BOX, 77, 90 }, { 0.35f, V_BOX, 81, 75 }, { 0.7f, V_BOX, 84, 80 }, { 1.05f, V_BOX, 89, 100 },
    { 1.4f, V_BOX, 88, 80 }, { 1.75f, V_BOX, 84, 80 }, { 2.1f, V_BOX, 74, 90 }, { 2.45f, V_BOX, 81, 75 },
    { 2.8f, V_BOX, 86, 95 }, { 3.15f, V_BOX, 84, 80 }, { 3.5f, V_BOX, 81, 75 }, { 3.85f, V_BOX, 79, 75 },
    { 4.2f, V_BOX, 77, 90 } };
static const Note DAYBREAK[] = {
    { 0.0f, V_PAD, 65, 45 }, { 0.0f, V_PAD, 69, 40 }, { 0.0f, V_PAD, 72, 40 }, { 0.0f, V_PAD, 76, 35 },
    { 3.6f, V_PAD, 67, 45 }, { 3.6f, V_PAD, 71, 40 }, { 3.6f, V_PAD, 74, 40 }, { 3.6f, V_PAD, 79, 35 },
    { 0.8f, V_HARP, 81, 70 }, { 1.2f, V_HARP, 84, 75 }, { 1.6f, V_HARP, 88, 85 }, { 2.6f, V_HARP, 84, 70 },
    { 4.4f, V_HARP, 83, 70 }, { 4.8f, V_HARP, 86, 75 }, { 5.2f, V_HARP, 91, 85 }, { 6.2f, V_HARP, 86, 70 } };

static const struct {
    const wchar_t *key, *name;
    const Note *notes;                  /* NULL: the plain beeps */
    int count;
    double seconds;
} SOUNDS[] = {
    { L"harp",     L"Harp",        PATTERN(HARP), 8.0 },        /* the default */
    { L"chimes",   L"Chimes",      PATTERN(CHIMES), 7.5 },
    { L"daybreak", L"Daybreak",    PATTERN(DAYBREAK), 9.0 },
    { L"musicbox", L"Music box",   PATTERN(MUSIC_BOX), 6.5 },
    { L"marimba",  L"Marimba",     PATTERN(MARIMBA), 4.8 },
    { L"beeps",    L"Plain beeps", NULL, 0, 3.2 },
};

/* ---- synthesis ------------------------------------------------------- */

static void add_note(float *mix, int frames, const Note *n)
{
    double base = 440 * pow(2, (n->note - 69) / 12.0);
    /* Spread from left (low notes) to right (high), as at a real harp. */
    float right = 0.5f + (n->note - 77) * 0.018f, left = 1 - right;
    int start = (int)(n->at * RATE), p, i;
    for (p = 0; p < 5; p++) {
        const Partial *v = &VOICES[n->voice][p];
        double w = TAU * base * v->ratio / RATE, k = 2 * cos(w), y1 = -sin(w), y2 = -sin(2 * w);
        double level = v->level * n->loud / 100.0, fade = v->decay ? exp(-1 / (v->decay * RATE)) : 1;
        int attack = n->voice == V_PAD ? RATE * 13 / 10 : RATE / 400;
        int length = n->voice == V_PAD ? RATE * 42 / 10 : (int)(v->decay * 7 * RATE);
        if (w > 2.8) continue;          /* above hearing: would alias */
        for (i = 0; i < length && start + i < frames; i++) {
            double y = k * y1 - y2, e = level;
            y2 = y1; y1 = y;
            if (i < attack) e *= 0.5 - 0.5 * cos(TAU / 2 * i / attack);
            if (n->voice == V_PAD && i > length - 2 * RATE) e *= 0.5 - 0.5 * cos(TAU / 2 * (length - i) / (2 * RATE));
            y *= e;
            level *= fade;
            mix[2 * (start + i)] += (float)(y * left);
            mix[2 * (start + i) + 1] += (float)(y * right);
        }
    }
}

/* A small hall: four echoes that die away and darken, slightly different on
 * each side. */
static void add_reverb(float *mix, int frames)
{
    static const int LENGTHS[4] = { 1557, 1789, 2053, 2311 };
    float *wet = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, frames * 2 * sizeof *wet);
    float *line = HeapAlloc(GetProcessHeap(), 0, 2400 * sizeof *line);
    int c, side, i, at;
    for (side = 0; wet && line && side < 2; side++)
        for (c = 0; c < 4; c++) {
            int n = LENGTHS[c] + side * 23;
            float dark = 0;
            ZeroMemory(line, 2400 * sizeof *line);
            for (i = at = 0; i < frames; i++) {
                float out = line[at];
                dark = out * 0.65f + dark * 0.35f;
                line[at] = mix[2 * i + side] + dark * 0.80f;
                if (++at == n) at = 0;
                wet[2 * i + side] += out;
            }
        }
    for (i = 0; wet && line && i < 2 * frames; i++) mix[i] += wet[i] * 0.09f;
    if (wet) HeapFree(GetProcessHeap(), 0, wet);
    if (line) HeapFree(GetProcessHeap(), 0, line);
}

static double beep(double t)
{
    /* Two rounds of four short two-note beeps, each followed by a rest. */
    double u = fmod(t, 1.6), b = fmod(u, 0.25), env, f = b < 0.09 ? 880 : 1174.66;
    if (u >= 1.0 || b >= 0.18) return 0;
    env = b < 0.005 ? b / 0.005 : b > 0.15 ? (0.18 - b) / 0.03 : 1;
    return env * (sin(TAU * f * t) + 0.5 * sin(TAU * 3 * f * t)) * 0.7;
}

static BYTE *synthesise(int which, DWORD *size)
{
    struct Header { DWORD riff, size, wave, fmt, fmtSize; WORD tag, ch; DWORD rate, bps; WORD align, bits; DWORD data, dataSize; }
        h = { 0x46464952, 0, 0x45564157, 0x20746d66, 16, 1, 2, RATE, RATE * 4, 4, 16, 0x61746164, 0 };
    int frames = (int)(SOUNDS[which].seconds * RATE), fade = RATE / 2, i;
    float *mix = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, frames * 2 * sizeof *mix), peak = 0;
    BYTE *wav;
    short *out;

    h.dataSize = frames * 4;
    h.size = 36 + h.dataSize;
    *size = sizeof h + h.dataSize;
    wav = HeapAlloc(GetProcessHeap(), 0, *size);
    if (!mix || !wav) {
        if (mix) HeapFree(GetProcessHeap(), 0, mix);
        if (wav) HeapFree(GetProcessHeap(), 0, wav);
        return NULL;
    }
    if (SOUNDS[which].notes) {
        for (i = 0; i < SOUNDS[which].count; i++) add_note(mix, frames, &SOUNDS[which].notes[i]);
        add_reverb(mix, frames);
        for (i = 0; i < 2 * frames; i++) if (fabsf(mix[i]) > peak) peak = fabsf(mix[i]);
        /* Loud enough to wake someone: push up the quiet parts and round off
         * the peaks, then fade the end so that repeats join without a click. */
        for (i = 0; i < 2 * frames; i++) {
            int left = frames - i / 2;
            mix[i] = tanhf(mix[i] / peak * 1.1f) * 1.1f * (left < fade ? (float)left / fade : 1);
        }
    } else
        for (i = 0; i < frames; i++) mix[2 * i] = mix[2 * i + 1] = (float)beep((double)i / RATE);

    CopyMemory(wav, &h, sizeof h);
    out = (short *)(wav + sizeof h);
    for (i = 0; i < 2 * frames; i++) out[i] = (short)(mix[i] * 32000);
    HeapFree(GetProcessHeap(), 0, mix);
    return wav;
}

/* ---- choosing and playing -------------------------------------------- */

/* Length of a WAV file in milliseconds, 0 if it is not a usable one. */
static UINT wav_ms(const BYTE *w, DWORD size)
{
    DWORD at = 12, rate = 0, id, len;
    if (size < 44 || memcmp(w, "RIFF", 4) || memcmp(w + 8, "WAVE", 4)) return 0;
    while (size - at >= 8) {
        CopyMemory(&id, w + at, 4);
        CopyMemory(&len, w + at + 4, 4);
        at += 8;
        if (id == 0x20746d66 && len >= 16 && size - at >= 16) CopyMemory(&rate, w + at + 8, 4);
        if (id == 0x61746164) return rate && len <= size - at ? (UINT)((ULONGLONG)len * 1000 / rate) : 0;
        if (len > size - at) return 0;
        at += len + (len & 1);
        if (at > size) return 0;
    }
    return 0;
}

/* Windows' alarm sounds are Media\Alarm01.wav to Alarm10.wav. */
static int windows_number(const wchar_t *key)
{
    int i;
    wchar_t k[16];
    for (i = 1; i <= 10; i++) {
        str_fmt(k, 16, L"windows%d", i);
        if (!lstrcmpiW(k, key)) return i;
    }
    return 0;
}

static void windows_path(int n, wchar_t *out)
{
    wchar_t dir[MAX_PATH - 24] = L"";
    GetSystemWindowsDirectoryW(dir, ARRAYSIZE(dir));
    str_fmt(out, MAX_PATH, L"%ls\\Media\\Alarm%02d.wav", dir, n);
}

BOOL sound_choice(int i, wchar_t *key, size_t nk, wchar_t *name, size_t nn)
{
    wchar_t path[MAX_PATH];
    int k, n = 0;
    if (i < (int)ARRAYSIZE(SOUNDS)) {
        str_copy(key, nk, SOUNDS[i].key);
        str_copy(name, nn, SOUNDS[i].name);
        return TRUE;
    }
    for (k = 1; k <= 10; k++) {
        windows_path(k, path);
        if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES) continue;
        if (n++ < i - (int)ARRAYSIZE(SOUNDS)) continue;
        str_fmt(key, nk, L"windows%d", k);
        str_fmt(name, nn, L"Windows alarm %d", k);
        return TRUE;
    }
    return FALSE;
}

BYTE *sound_load(const wchar_t *key, DWORD *size, UINT *ms)
{
    int n = windows_number(key), i;
    BYTE *w = NULL;
    if (n) {
        wchar_t path[MAX_PATH];
        LARGE_INTEGER len;
        DWORD got = 0;
        HANDLE f;
        windows_path(n, path);
        f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        if (f != INVALID_HANDLE_VALUE) {
            if (GetFileSizeEx(f, &len) && len.QuadPart <= 32 * 1024 * 1024 &&
                (w = HeapAlloc(GetProcessHeap(), 0, (SIZE_T)len.QuadPart + 1)) != NULL) {
                *size = (DWORD)len.QuadPart;
                *ms = ReadFile(f, w, *size, &got, NULL) && got == *size ? wav_ms(w, *size) : 0;
                if (*ms < 200) { HeapFree(GetProcessHeap(), 0, w); w = NULL; }
            }
            CloseHandle(f);
        }
        if (w) return w;
    }
    for (i = ARRAYSIZE(SOUNDS) - 1; i > 0 && lstrcmpiW(SOUNDS[i].key, key); i--) {}
    w = synthesise(i, size);            /* i = 0, the default, if not found */
    *ms = w ? wav_ms(w, *size) : 0;
    return w;
}

static BYTE *g_wav;
static UINT g_ms;
static wchar_t g_key[SOUND_LEN];

/* While ringing this is called afresh for each round instead of looping once:
 * if the audio device was missing or changes (headphones, waking up), the next
 * round picks up whatever device is there by then. */
UINT sound_play(const wchar_t *key)
{
    DWORD size;
    if (g_wav && lstrcmpW(key, g_key)) sound_stop();
    if (!g_wav) {
        g_wav = sound_load(key, &size, &g_ms);
        str_copy(g_key, SOUND_LEN, key);
    }
    if (g_wav && waveOutGetNumDevs()) {
        if (PlaySoundW((LPCWSTR)g_wav, NULL, SND_MEMORY | SND_ASYNC | SND_NODEFAULT)) return g_ms + 60;
        if (windows_number(key)) {      /* a format it cannot play */
            sound_stop();
            return sound_play(L"");
        }
    }
    MessageBeep(MB_ICONHAND);
    return 3000;
}

/* Also gives back the memory, so an idle agent does not hold it. */
void sound_stop(void)
{
    PlaySoundW(NULL, NULL, 0);
    if (g_wav) HeapFree(GetProcessHeap(), 0, g_wav);
    g_wav = NULL;
}
