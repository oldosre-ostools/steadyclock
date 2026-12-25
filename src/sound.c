/* The alarm sound, made in memory so no sound file can go missing. */
#include "core.h"
#include <mmsystem.h>
#include <math.h>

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
void sound_play(void)
{
    if (!g_wav) make_sound();
    if (!g_wav || !waveOutGetNumDevs() ||
        !PlaySoundW((LPCWSTR)g_wav, NULL, SND_MEMORY | SND_ASYNC | SND_NODEFAULT))
        MessageBeep(MB_ICONHAND);
}

/* Also gives back the memory, so an idle agent does not hold it. */
void sound_stop(void)
{
    PlaySoundW(NULL, NULL, 0);
    if (g_wav) HeapFree(GetProcessHeap(), 0, g_wav);
    g_wav = NULL;
}
