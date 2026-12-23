/*
 * termica - spawn profiles (IP-005). See spawn_profile.h.
 */
#include "spawn_profile.h"

#include <stdlib.h>
#include <string.h>

static char *copy_string(const char *text)
{
    size_t length = strlen(text);
    char *copy = malloc(length + 1);

    if (copy)
        memcpy(copy, text, length + 1);
    return copy;
}

void spawn_profile_free(SpawnProfile *profile)
{
    if (!profile)
        return;
    for (int i = 0; i < profile->argc; i++)
        free(profile->argv[i]);
    free(profile->argv);
    free(profile->env);
    memset(profile, 0, sizeof *profile);
}

bool spawn_profile_set(SpawnProfile *profile, const char *const *argv,
                       int argc, const SettingsEnv *env, int env_count)
{
    SpawnProfile next = { 0 };

    if (!profile)
        return false;
    if (argc < 0 || argc > SETTINGS_MAX_ARGS || env_count < 0 ||
        env_count > SETTINGS_MAX_ENV || (argc > 0 && !argv) ||
        (env_count > 0 && !env))
        goto fail;

    if (argc > 0) {
        next.argv = calloc((size_t)argc, sizeof *next.argv);
        if (!next.argv)
            goto fail;
        for (int i = 0; i < argc; i++) {
            if (!argv[i])
                goto fail;
            next.argv[i] = copy_string(argv[i]);
            if (!next.argv[i])
                goto fail;
            next.argc = i + 1;
        }
    }
    if (env_count > 0) {
        next.env = malloc((size_t)env_count * sizeof *next.env);
        if (!next.env)
            goto fail;
        memcpy(next.env, env, (size_t)env_count * sizeof *next.env);
        next.env_count = env_count;
    }

    spawn_profile_free(profile);
    *profile = next;
    return true;

fail:
    spawn_profile_free(&next);
    spawn_profile_free(profile);
    return false;
}

void spawn_profile_set_serial(SpawnProfile *profile, const SerialConfig *serial)
{
    SerialConfig copy = *serial;     /* may point into the profile */

    spawn_profile_free(profile);
    profile->is_serial = true;
    profile->serial = copy;
}

bool spawn_profile_copy(SpawnProfile *dst, const SpawnProfile *src)
{
    if (!dst)
        return false;
    if (dst == src)
        return true;
    if (!src) {
        spawn_profile_free(dst);
        return true;
    }
    if (src->is_serial) {
        spawn_profile_set_serial(dst, &src->serial);
        return true;
    }
    return spawn_profile_set(dst, (const char *const *)src->argv, src->argc,
                             src->env, src->env_count);
}
