/*
 * termica - live audio spectrum provider backed by cava.
 *
 * Spawns `cava -p <temp.ini>` in raw ASCII stdout mode on a background thread
 * and streams bar heights into a lock-protected snapshot. A callback notifies
 * the UI loop only when the bar values actually change, so silence costs no
 * redraws.
 *
 * Strict C99.
 */

#ifndef TERMICA_CAVA_H
#define TERMICA_CAVA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CAVA_MIN_BARS 2
#define CAVA_MAX_BARS 64
#define CAVA_MIN_FPS  5
#define CAVA_MAX_FPS  120

typedef struct Cava Cava;

typedef void (*CavaFrameCallback)(void *userdata);

/* Start a background cava subprocess producing `bars` columns (clamped to
 * CAVA_MIN_BARS..CAVA_MAX_BARS) with values in `0..max_level` (clamped to
 * 1..31) at `framerate` FPS. `cava_path` may be NULL/empty to search PATH.
 * `on_frame` is invoked from the worker thread whenever a new frame differs
 * from the previous one. Returns NULL only on allocation failure; if `cava`
 * is not installed, the worker exits quietly and snapshots stay unavailable. */
Cava *cava_open(int bars, int framerate, int max_level, const char *cava_path,
                CavaFrameCallback on_frame, void *userdata);

/* Stop the cava subprocess, join the worker thread, remove the temporary
 * config file, and free all resources. Safe to call with NULL. */
void cava_close(Cava *cava);

/* Copy the latest bar levels into `out_levels` (up to `max_bars`). Returns
 * true once at least one frame has been received from cava. `out_silent` is
 * set to true when every bar in the snapshot is 0. */
bool cava_snapshot(Cava *cava, uint8_t *out_levels, int max_bars,
                   int *out_count, bool *out_silent);

/* Pure parser exposed for the self test: parse one semicolon-delimited raw
 * ASCII cava frame (e.g. "0;3;7;2;") into `out_levels`, clamping values to
 * `0..max_level`. Returns the number of bars parsed (0 if invalid). */
int cava_parse_frame(const char *line, size_t length, int max_level,
                     uint8_t *out_levels, int max_bars);

#endif /* TERMICA_CAVA_H */
