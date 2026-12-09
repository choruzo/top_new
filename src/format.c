/*
 * format.c - number formatters.
 */
#include "format.h"

#include <stdio.h>

#include "util.h"

void fmt_mem(char *b, size_t n, unsigned long long bytes)
{
    double kb = (double)bytes / 1024.0;

    if (kb >= 1024.0 * 1024.0)
        snprintf(b, n, "%.1fg", kb / 1024.0 / 1024.0);
    else if (kb >= 1024.0)
        snprintf(b, n, "%.0fm", kb / 1024.0);
    else
        snprintf(b, n, "%.0fk", kb);
}

void fmt_size(char *b, size_t n, unsigned long long bytes)
{
    double v = (double)bytes;

    if (v >= 1024.0 * 1024.0 * 1024.0 * 1024.0)
        snprintf(b, n, "%.1fT", v / (1024.0 * 1024.0 * 1024.0 * 1024.0));
    else if (v >= 1024.0 * 1024.0 * 1024.0)
        snprintf(b, n, "%.1fG", v / (1024.0 * 1024.0 * 1024.0));
    else if (v >= 1024.0 * 1024.0)
        snprintf(b, n, "%.0fM", v / (1024.0 * 1024.0));
    else
        snprintf(b, n, "%.0fK", v / 1024.0);
}

void fmt_rate(char *b, size_t n, double v)
{
    static const char units[] = "BKMGT";
    int u = 0;

    if (v < 0.0) {
        snprintf(b, n, "-");
        return;
    }
    if (v < 0.5) {
        snprintf(b, n, "0");
        return;
    }
    /* switch units at 1000, not 1024, so "1023K" never takes 5+ columns */
    while (v >= 999.5 && u < 4) {
        v /= 1024.0;
        u++;
    }
    if (u > 0 && v < 9.95)
        snprintf(b, n, "%.1f%c", v, units[u]);
    else
        snprintf(b, n, "%.0f%c", v, units[u]);
}

void fmt_time_ticks(char *b, size_t n, unsigned long long ticks)
{
    unsigned long long hz = (unsigned long long)sysconst()->hz;
    unsigned long long cs, sec, m, h;

    if (hz == 0)
        hz = 100;
    cs = ticks * 100ULL / hz;
    sec = cs / 100ULL;
    cs %= 100ULL;
    m = sec / 60ULL;
    sec %= 60ULL;
    h = m / 60ULL;
    m %= 60ULL;

    if (h > 0)
        snprintf(b, n, "%llu:%02llu:%02llu", h, m, sec);
    else
        snprintf(b, n, "%llu:%02llu.%02llu", m, sec, cs);
}

void fmt_uptime(char *b, size_t n, double up)
{
    long s = (long)up;
    long days = s / 86400, h = (s % 86400) / 3600, m = (s % 3600) / 60;

    if (days > 0)
        snprintf(b, n, "%ld day%s, %2ld:%02ld", days, days == 1 ? "" : "s", h, m);
    else
        snprintf(b, n, "%2ld:%02ld", h, m);
}

void fmt_uptime_short(char *b, size_t n, double up)
{
    long s = (long)up;
    long days = s / 86400, h = (s % 86400) / 3600, m = (s % 3600) / 60;

    if (days > 0)
        snprintf(b, n, "%ldd %ld:%02ld", days, h, m);
    else
        snprintf(b, n, "%ld:%02ld", h, m);
}
