/* termica - opt-in layout autosave and attach on launch (IP-204). */
#ifndef TERMICA_AUTOSAVE_H
#define TERMICA_AUTOSAVE_H

#include <stdbool.h>
#include <stdint.h>

typedef struct App App;

/* The snapshot name in the sessions folder: session-autosave.bin. */
#define AUTOSAVE_NAME "autosave"

typedef struct AutosaveState {
    int      owner;          /* 1: this window saves, -1: another one does, 0: not yet asked */
    void    *lock;           /* Windows: the named mutex that makes this window the owner */
    uint64_t next_ms;        /* next periodic check */
    uint64_t last_hash;      /* fingerprint of the last snapshot written */
    bool     have_hash;
    bool     restored;       /* this launch restored the autosave */
    bool     attached;       /* this launch attached to terminal.attach */
    int      saves;
    int      failures;
} AutosaveState;

/* The mux session to attach to on launch: terminal.attach when its daemon is
 * running, else NULL. */
const char *autosave_launch_attach(const App *app);

/* When terminal.autosave is on and no other window owns the autosave,
 * restores it into the empty layout. False starts a fresh window. */
bool autosave_restore(App *app);

/* Saves every terminal.autosave_seconds when the layout changed. */
void autosave_tick(App *app);

/* On a normal exit: saves the layout, or removes the snapshot when the last
 * tab was closed, so the next launch starts fresh. */
void autosave_exit(App *app);

void autosave_free(App *app);

#endif /* TERMICA_AUTOSAVE_H */
