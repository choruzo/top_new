/*
 * format.h - number formatters shared by panels, columns and batch output.
 */
#ifndef MTOP_FORMAT_H
#define MTOP_FORMAT_H

#include <stddef.h>

/* "47m", "1.2g", "800k" (bytes in, lowercase units, as top). */
void fmt_mem(char *b, size_t n, unsigned long long bytes);

/* Same with uppercase units and one decimal: "15.5G", "512M". */
void fmt_size(char *b, size_t n, unsigned long long bytes);

/* A rate in bytes/s, at most 5 columns: "0", "512B", "9.5K", "12M"; "-"
 * when negative (not known yet). No "/s": callers add it if they want. */
void fmt_rate(char *b, size_t n, double bps);

/* CPU time from clock ticks: "1:02:03" or "2:03.45". */
void fmt_time_ticks(char *b, size_t n, unsigned long long ticks);

/* Uptime as top prints it: "3 days, 4:05" or " 4:05". */
void fmt_uptime(char *b, size_t n, double up);

/* Short uptime: "3d 4:05" or "4:05". */
void fmt_uptime_short(char *b, size_t n, double up);

#endif /* MTOP_FORMAT_H */
