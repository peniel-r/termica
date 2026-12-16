/*
 * termica - plugin manifests, lockfile and capability checks (IP-303).
 *
 * A plugin is a folder <config>/plugins/<name>/ holding plugin.toml and
 * its Lua files. plugins.lock in <config>/plugins records, per plugin, the
 * SHA-256 of its files and the capabilities the user granted; a plugin
 * runs only while its files still hash the same and it asks for nothing
 * that was not granted. `termica plugin` maintains both (plugin_cli.c);
 * the Lua engine loads plugins in a sandbox (assets/lua/plugin_host.lua).
 *
 * Capability strings: "terminal_read", "terminal_write", "process",
 * "clipboard", "notifications", "filesystem:<root>", "network:<host>".
 *
 * Strict C23.
 */
#ifndef TERMICA_PLUGIN_H
#define TERMICA_PLUGIN_H

#include <stdbool.h>
#include <stddef.h>

#define PLUGIN_NAME_MAX     33
#define PLUGIN_VERSION_MAX  33
#define PLUGIN_TEXT_MAX     256
#define PLUGIN_CAPS_MAX     24
#define PLUGIN_CAP_MAX      300
#define PLUGINS_MAX         32
#define PLUGIN_FILES_MAX    256
#define PLUGIN_BYTES_MAX    (4u * 1024u * 1024u)

typedef struct PluginManifest {
    char name[PLUGIN_NAME_MAX];
    char version[PLUGIN_VERSION_MAX];
    char min_termica[PLUGIN_VERSION_MAX];
    char entry[PLUGIN_TEXT_MAX];          /* relative, default "init.lua" */
    char description[PLUGIN_TEXT_MAX];
    int  cap_count;
    char caps[PLUGIN_CAPS_MAX][PLUGIN_CAP_MAX];
} PluginManifest;

typedef struct PluginLockEntry {
    char name[PLUGIN_NAME_MAX];
    char version[PLUGIN_VERSION_MAX];
    char source[PLUGIN_TEXT_MAX * 2];
    char sha256[65];
    bool enabled;
    int  granted_count;
    char granted[PLUGIN_CAPS_MAX][PLUGIN_CAP_MAX];
} PluginLockEntry;

typedef struct PluginLock {
    int             count;
    PluginLockEntry entries[PLUGINS_MAX];
} PluginLock;

bool plugin_name_valid(const char *name);

/* Parses plugin.toml text. Unknown capabilities, an entry outside the
 * folder or a bad name are errors. */
bool plugin_manifest_parse(const char *text, size_t length, PluginManifest *out,
                           char *error, size_t error_cap);

bool plugin_lock_parse(const char *text, size_t length, PluginLock *out,
                       char *error, size_t error_cap);
/* The lockfile text; malloc'd. */
char *plugin_lock_format(const PluginLock *lock);
PluginLockEntry *plugin_lock_find(PluginLock *lock, const char *name);
bool plugin_lock_remove(PluginLock *lock, const char *name);

/* The first capability the manifest asks for that `granted` lacks, or
 * NULL when all are granted. */
const char *plugin_missing_grant(const PluginManifest *m, const PluginLockEntry *granted);

/* Grants from a --grant list ("all", or names such as "terminal_read,
 * filesystem" where "filesystem" / "network" cover every root / host the
 * manifest lists). Returns false and names an unknown grant. */
bool plugin_grant(const PluginManifest *m, const char *list, PluginLockEntry *out,
                  char *error, size_t error_cap);

/* SHA-256 over the folder's files (sorted relative paths and contents),
 * as 64 hex digits. False past PLUGIN_FILES_MAX files or PLUGIN_BYTES_MAX. */
bool plugin_tree_hash(const char *dir, char out[65], char *error, size_t error_cap);

/* Whether `path` is inside `root` once both are made absolute and
 * normalised ("~" is the user's home). Case-insensitive on Windows. */
bool plugin_path_within(const char *path, const char *root);

typedef enum PluginState {
    PLUGIN_READY = 0,     /* may load */
    PLUGIN_DISABLED,      /* turned off with `termica plugin disable` */
    PLUGIN_BLOCKED,       /* refused: changed files, missing grant, ... */
    PLUGIN_LOADED,        /* the engine ran it */
    PLUGIN_FAILED,        /* its code raised an error while loading */
} PluginState;

const char *plugin_state_name(PluginState s);

/* Reads <plugins>/<entry->name>/plugin.toml and decides whether the plugin
 * may run: enabled, same files as when installed, every capability
 * granted, new enough termica. `reason` says why not. */
PluginState plugin_check(const PluginLockEntry *entry, const char *plugins_dir,
                         PluginManifest *manifest, char *reason, size_t reason_cap);

/* Reads the lockfile; a missing file is an empty lock. */
bool plugin_lock_load(PluginLock *lock, char *error, size_t error_cap);
bool plugin_lock_save(const PluginLock *lock, char *error, size_t error_cap);

/* <config>/plugins and <config>/plugins/plugins.lock. */
bool plugin_dir(char *out, size_t cap);
bool plugin_lock_path(char *out, size_t cap);

int plugin_selftest(void);

#endif /* TERMICA_PLUGIN_H */
