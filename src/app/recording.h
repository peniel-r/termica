/* termica - record a pane as an asciinema v2 cast (IP-205). */
#ifndef TERMICA_RECORDING_H
#define TERMICA_RECORDING_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "cast.h"

typedef struct App App;

typedef struct RecordFile {
    void  *io;                 /* SDL_IOStream */
    size_t used;
    char   buffer[65536];
} RecordFile;

typedef struct Recording {
    bool        active;
    uint32_t    pane_id;
    RecordFile *file;
    CastWriter  cast;
    char        path[1024];    /* the working file in <config>/recordings */
    uint64_t    started_ms;
    int         shown_second;  /* the badge's clock, to redraw once a second */
} Recording;

/* toggle_recording: start on the active pane, or stop and save. */
void recording_toggle(App *app);

/* Stops; then offers redaction and a save dialog. */
void recording_stop(App *app);

/* Once per loop: stops when the pane closed, flushes, ticks the badge. */
void recording_tick(App *app);

/* The REC badge on the recorded pane. */
void recording_draw(App *app);

/* At exit: finishes the file and keeps it in the recordings folder. */
void recording_free(App *app);

#endif /* TERMICA_RECORDING_H */
