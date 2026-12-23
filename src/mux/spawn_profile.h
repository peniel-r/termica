/*
 * termica - what a pane was started with, beyond the configured shell
 * (IP-005).
 *
 * A pane opened from Lua or IPC can run its own program (`wsl -d Ubuntu`,
 * an agent CLI) with extra environment variables. The session keeps a copy
 * so "duplicate tab" and "reopen closed tab" start the same thing. No
 * program means "the configured shell". The folder is not kept here: the
 * terminal's reported directory already starts as the spawn folder.
 *
 * Strict C23.
 */
#ifndef TERMICA_SPAWN_PROFILE_H
#define TERMICA_SPAWN_PROFILE_H

#include <stdbool.h>

#include "settings.h"
#include "serial.h"

typedef struct SpawnProfile {
    char       **argv;       /* owned; NULL when argc == 0               */
    int          argc;       /* 0..SETTINGS_MAX_ARGS                     */
    SettingsEnv *env;        /* owned; NULL when env_count == 0          */
    int          env_count;  /* 0..SETTINGS_MAX_ENV                      */
    bool         is_serial;  /* a serial console: no program at all      */
    SerialConfig serial;
} SpawnProfile;

/* Replace `profile` with copies of argv and env (either may be absent).
 * Out-of-range counts are refused. On failure the profile is left empty and
 * false is returned. */
bool spawn_profile_set(SpawnProfile *profile, const char *const *argv,
                       int argc, const SettingsEnv *env, int env_count);

/* Make `profile` a serial console with these settings. */
void spawn_profile_set_serial(SpawnProfile *profile, const SerialConfig *serial);

/* Deep copy; `dst` is replaced. A NULL `src` empties `dst`. */
bool spawn_profile_copy(SpawnProfile *dst, const SpawnProfile *src);

/* Free and zero; safe on a zeroed profile. */
void spawn_profile_free(SpawnProfile *profile);

/* Self tests; returns the failure count. */
int spawn_profile_selftest(void);

#endif /* TERMICA_SPAWN_PROFILE_H */
