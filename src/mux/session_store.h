/* termica - named local layout snapshots. */
#ifndef TERMICA_SESSION_STORE_H
#define TERMICA_SESSION_STORE_H

#include "layout.h"

#define SESSION_STORE_NAME_MAX 63

typedef struct SavedPane {
    char *cwd;   /* Owned; NULL when the shell did not report a directory. */
    char *title; /* Owned terminal title; separate from Pane.title_override. */
} SavedPane;

typedef struct SavedSession {
    Layout    layout;                  /* No panes have a live Session yet. */
    SavedPane panes[LAYOUT_MAX_PANES];  /* Indexed like layout.panes. */
} SavedSession;

/* Names use ASCII letters, digits, '-' and '_'; NULL or empty means "default".
 * A NULL/empty directory uses the app's config directory + /sessions. A
 * directory override is a trusted local directory, not a session-provided path.
 * Saves atomically replace a single file. No terminal output, commands, or
 * sidecar files are saved or loaded. */
bool session_store_save(const Layout *layout, const char *dir_override,
                        const char *name);

/* IP-204: a hash of the bytes a save would write, without writing them.
 * False when the layout cannot be saved. */
bool session_store_fingerprint(const Layout *layout, uint64_t *out);

/* Deletes a saved snapshot; true when it is gone (or never existed). */
bool session_store_remove(const char *dir_override, const char *name);

/* `out` must not already own a snapshot. Success transfers validated metadata
 * and layout ownership to the caller. Failure leaves `out` empty. */
bool session_store_load(const char *dir_override, const char *name,
                        SavedSession *out);

/* Free the metadata and any unhydrated layout still owned by `saved`. To use
 * the layout in a live app, move it out and clear the donor layout first. */
void session_store_free(SavedSession *saved);

#endif /* TERMICA_SESSION_STORE_H */
