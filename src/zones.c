/* The world clock's list of zones. Only the interface uses this. */
#include "core.h"
#include <stdlib.h>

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
