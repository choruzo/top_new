/*
 * capture.h - incident captures: write the history that is already in
 * memory to a recording, so a peak can be studied after it happened.
 */
#ifndef MTOP_CAPTURE_H
#define MTOP_CAPTURE_H

#include <stddef.h>

struct frame;

/* Seconds recorded after the last trigger, and the longest total tail. */
#define CAPTURE_AFTER 30.0
#define CAPTURE_TAIL_MAX 300.0
/* Automatic captures kept. The oldest go first; manual ones are never
 * deleted. */
#define CAPTURE_KEEP 20
#define CAPTURE_KEEP_BYTES (256LL * 1024 * 1024)

/*
 * Write every sample in memory to a new private file (0600) in
 * $XDG_STATE_HOME/mtop/incidents (default ~/.local/state). An automatic
 * capture stays open and also gets the samples of the next CAPTURE_AFTER
 * seconds; triggering again while it is open only extends it. Returns 0
 * with the path in path, or -1 with a message there.
 */
int capture_save(int automatic, double now, char *path, size_t cap);

/* A sample was added to the history. */
void capture_push(const struct frame *f, double now);

/* An automatic capture is still recording its tail. */
int capture_active(void);

/* Close the open capture. The file is complete at any moment. */
void capture_close(void);

#endif
