#ifndef MTOP_COMPARE_H
#define MTOP_COMPARE_H

/*
 * Compare two MTOPTM01/MTOPTM02 recordings: A is the baseline, B is the
 * later capture. Writes a text report or one JSON object to stdout.
 * Returns 0 on success and 2 on error (message on stderr).
 */
int compare_recordings(const char *a, const char *b, int json);

#endif /* MTOP_COMPARE_H */
