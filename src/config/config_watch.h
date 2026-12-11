/* Directory monitoring for termica.lua, required Lua modules, and bar TOMLs. */
#ifndef TERMICA_CONFIG_WATCH_H
#define TERMICA_CONFIG_WATCH_H

#include <stdbool.h>
#include <stddef.h>

enum {
    CONFIG_WATCH_SETTINGS  = 1u << 0,
    CONFIG_WATCH_STATUSBAR = 1u << 1,
    CONFIG_WATCH_TOP_BAR   = 1u << 2
};

typedef struct ConfigWatch ConfigWatch;

/* Start after SDL initialization. The directory is watched even if any file
 * does not yet exist. Poll on the main thread (e.g. on each timer wake), and
 * perform reloads/UI work there. Stop before SDL shutdown. */
ConfigWatch *config_watch_start(void);
unsigned config_watch_take(ConfigWatch *watch);
void config_watch_stop(ConfigWatch *watch);

/* Update the list of additional Lua module paths (required modules and
 * add_to_config_reload_watch_list entries) monitored for changes. */
void config_watch_set_extra_paths(ConfigWatch *watch,
                                  const char *const *paths, int count);

#endif /* TERMICA_CONFIG_WATCH_H */
