/*
 * termica - spawn profile self tests (IP-005).
 */
#include "spawn_profile.h"

#include <stdio.h>
#include <string.h>

static int failures;

static void check_profile(bool ok, const char *name)
{
    printf("%s  %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok)
        failures++;
}

static bool is_empty(const SpawnProfile *p)
{
    return p->argc == 0 && !p->argv && p->env_count == 0 && !p->env &&
           !p->is_serial;
}

int spawn_profile_selftest(void)
{
    const char *argv[] = { "wsl", "-d", "Ubuntu" };
    const char *too_many[SETTINGS_MAX_ARGS + 1];
    SettingsEnv env[2] = { { "A", "1" }, { "B", "two words" } };
    SpawnProfile a = { 0 };
    SpawnProfile b = { 0 };
    char program[8] = "pwsh";

    failures = 0;

    check_profile(spawn_profile_set(&a, argv, 3, env, 2) && a.argc == 3 &&
                      strcmp(a.argv[0], "wsl") == 0 &&
                      strcmp(a.argv[2], "Ubuntu") == 0 && a.env_count == 2 &&
                      strcmp(a.env[1].value, "two words") == 0,
                  "profile: program, arguments and environment are kept");

    {
        const char *mine[] = { program };

        check_profile(spawn_profile_set(&b, mine, 1, nullptr, 0),
                      "profile: a program without environment is kept");
        program[0] = 'X';
        check_profile(strcmp(b.argv[0], "pwsh") == 0 && b.env_count == 0,
                      "profile: strings are copied, not borrowed");
    }

    check_profile(spawn_profile_copy(&b, &a) && b.argc == 3 &&
                      b.argv[1] != a.argv[1] &&
                      strcmp(b.argv[1], "-d") == 0 && b.env != a.env &&
                      strcmp(b.env[0].key, "A") == 0,
                  "profile: a copy is deep and replaces the old one");

    spawn_profile_free(&a);
    check_profile(is_empty(&a) && strcmp(b.argv[2], "Ubuntu") == 0,
                  "profile: freeing the source leaves the copy intact");

    check_profile(spawn_profile_copy(&b, &b) && b.argc == 3,
                  "profile: copying onto itself changes nothing");

    for (int i = 0; i <= SETTINGS_MAX_ARGS; i++)
        too_many[i] = "x";
    check_profile(!spawn_profile_set(&b, too_many, SETTINGS_MAX_ARGS + 1,
                                     nullptr, 0) && is_empty(&b),
                  "profile: too many arguments are refused and leave it empty");

    spawn_profile_set(&b, argv, 3, nullptr, 0);
    check_profile(!spawn_profile_set(&b, nullptr, 0, nullptr,
                                     SETTINGS_MAX_ENV + 1) && is_empty(&b) &&
                      !spawn_profile_set(&b, nullptr, 2, nullptr, 0),
                  "profile: bad environment counts and missing arrays are "
                  "refused");

    check_profile(spawn_profile_set(&b, nullptr, 0, nullptr, 0) && is_empty(&b) &&
                      spawn_profile_copy(&b, nullptr) && is_empty(&b),
                  "profile: an empty profile means the configured shell");

    {
        const char *with_null[] = { "a", nullptr };

        check_profile(!spawn_profile_set(&b, with_null, 2, nullptr, 0) &&
                          is_empty(&b),
                      "profile: a missing argument is refused without leaks");
    }

    {
        SerialConfig serial;

        serial_config_default(&serial);
        snprintf(serial.port, sizeof serial.port, "COM7");
        spawn_profile_set(&a, argv, 3, env, 2);
        spawn_profile_set_serial(&a, &serial);
        check_profile(a.is_serial && a.argc == 0 && spawn_profile_copy(&b, &a) &&
                          b.is_serial && strcmp(b.serial.port, "COM7") == 0 &&
                          b.serial.baud == 115200,
                      "profile: a serial console keeps its settings when copied");
        check_profile(spawn_profile_set(&b, argv, 1, nullptr, 0) && !b.is_serial,
                      "profile: a program replaces a serial console");
        spawn_profile_free(&a);
    }

    spawn_profile_free(&b);
    spawn_profile_free(&b);
    check_profile(is_empty(&b), "profile: freeing twice is safe");
    return failures;
}
