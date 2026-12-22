/*
 * output.h - machine-readable output of one snapshot (phase 7): --json and
 * --csv, for scripts. Same data and filters as the batch text output (the
 * view: user, text filter, kernel threads, -p), one record per process.
 */
#ifndef MTOP_OUTPUT_H
#define MTOP_OUTPUT_H

#include <stdio.h>

#include "snapshot.h"

/*
 * One JSON object per frame, on a single line (so -n N gives JSON Lines):
 *
 * {"time":1733780000.123,"uptime":...,"load":[..3],
 *  "cpu":{"us":..,"ni":..,"sy":..,"id":..,"wa":..,"hi":..,"si":..,"st":..},
 *  "mem":{"total":B,"free":B,"avail":B,"buffers":B,"cached":B,
 *         "swap_total":B,"swap_free":B},
 *  "tasks":{"total":N,"running":N,"sleeping":N,"stopped":N,"zombie":N},
 *  "procs":[{"pid":..,"ppid":..,"user":"..","uid":..,"state":"S",
 *            "pri":..,"nice":..,"threads":..,"virt":B,"res":B,
 *            "cpu":..,"mem":..,"time":seconds,"start":seconds since boot,
 *            "comm":"..","cmdline":".."|null, ...extra fields that were
 *            collected or omitted}]}
 *
 * Optional fields appear only when that frame collected them: "shr" (the
 * SHR column was active), "io_r"/"io_w" (I/O column), "net_rx"/"net_tx"
 * (TCP per-process rates), "fds", "pss"/"swap" (smaps) and "cgroup". A
 * field that was collected but is unknown is null.
 * The frame's needs live in snapshot_t.need; they are not re-derived from
 * the columns, which may have changed after collection.
 *
 * Bytes are integers (B), percentages are numbers with one decimal,
 * strings are escaped per RFC 8259 (control chars as \u00XX, invalid UTF-8
 * replaced by U+FFFD). Unknown values are null, never a made-up 0.
 *
 * For reproducible tests, the environment variable MTOP_FAKE_TIME (seconds
 * since the epoch) replaces the "time" field. It is documented in README.
 */
void output_json(FILE *f, const snapshot_t *s);

/*
 * Write one JSON string per RFC 8259: quotes and backslashes escaped,
 * control characters as \u00XX, invalid UTF-8 replaced by U+FFFD.
 * NULL is written as null. Shared by --compare so both outputs escape
 * untrusted names the same way.
 */
void output_json_string(FILE *f, const char *s);

/*
 * CSV (RFC 4180) of the active columns (--columns / config), header line
 * with the column ids on the first frame only, raw values without units
 * (bytes as integers, %CPU with one decimal, time in seconds, empty field
 * when unknown), fields quoted when they contain , " CR or LF.
 */
void output_csv(FILE *f, const snapshot_t *s, int first_frame);

#endif /* MTOP_OUTPUT_H */
