/* termica - plugin manifests, lockfile and capability checks (IP-303). */
#include "plugin.h"

#include "settings.h"
#include "sha256.h"
#include "tomlc17.h"
#include "update.h"

#include <SDL3/SDL.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#endif

static const char *const SIMPLE_CAPS[] = {
    "terminal_read", "terminal_write", "process", "clipboard", "notifications",
};

static void set_error(char *error, size_t cap, const char *fmt, const char *arg)
{
    if (error && cap)
        snprintf(error, cap, fmt, arg ? arg : "");
}

bool plugin_name_valid(const char *name)
{
    size_t n = name ? strlen(name) : 0;

    if (n == 0 || n >= PLUGIN_NAME_MAX || !islower((unsigned char)name[0]))
        return false;
    for (size_t i = 0; i < n; i++)
        if (!islower((unsigned char)name[i]) && !isdigit((unsigned char)name[i]) &&
            name[i] != '-' && name[i] != '_')
            return false;
    return true;
}

static bool version_valid(const char *v)
{
    size_t n = strlen(v);
    if (n == 0 || n >= PLUGIN_VERSION_MAX || !isdigit((unsigned char)v[0]))
        return false;
    for (size_t i = 0; i < n; i++)
        if (!isalnum((unsigned char)v[i]) && v[i] != '.' && v[i] != '-')
            return false;
    return true;
}

static bool relative_inside(const char *p)
{
    if (!p[0] || p[0] == '/' || p[0] == '\\' || strchr(p, ':'))
        return false;
    for (const char *s = p; *s;) {
        const char *e = s + strcspn(s, "/\\");
        if (e - s == 2 && s[0] == '.' && s[1] == '.')
            return false;
        s = *e ? e + 1 : e;
    }
    return true;
}

static bool copy_string(toml_datum_t d, char *out, size_t cap)
{
    if (d.type != TOML_STRING || strlen(d.u.s) >= cap)
        return false;
    snprintf(out, cap, "%s", d.u.s);
    return true;
}

static bool add_cap(char caps[][PLUGIN_CAP_MAX], int *count, const char *prefix, const char *value)
{
    if (*count >= PLUGIN_CAPS_MAX)
        return false;
    if (snprintf(caps[*count], PLUGIN_CAP_MAX, "%s%s", prefix, value) >= PLUGIN_CAP_MAX)
        return false;
    for (int i = 0; i < *count; i++)
        if (strcmp(caps[i], caps[*count]) == 0)
            return true;            /* listed twice */
    (*count)++;
    return true;
}

bool plugin_manifest_parse(const char *text, size_t length, PluginManifest *m,
                           char *error, size_t error_cap)
{
    toml_result_t doc;
    toml_datum_t caps;
    bool ok = false;

    memset(m, 0, sizeof *m);
    if (!text || length > 64 * 1024) {
        set_error(error, error_cap, "plugin.toml is missing or too large%s", "");
        return false;
    }
    doc = toml_parse(text, (int)length);
    if (!doc.ok) {
        set_error(error, error_cap, "plugin.toml: %s", doc.errmsg);
        toml_free(doc);
        return false;
    }
    if (!copy_string(toml_get(doc.toptab, "name"), m->name, sizeof m->name) ||
        !plugin_name_valid(m->name)) {
        set_error(error, error_cap, "plugin.toml: name must be lowercase letters, digits, - or _ (at most 32)%s", "");
        goto done;
    }
    if (!copy_string(toml_get(doc.toptab, "version"), m->version, sizeof m->version) ||
        !version_valid(m->version)) {
        set_error(error, error_cap, "plugin.toml: version must look like 1.0.0%s", "");
        goto done;
    }
    if (toml_get(doc.toptab, "min_termica").type != TOML_UNKNOWN &&
        (!copy_string(toml_get(doc.toptab, "min_termica"), m->min_termica, sizeof m->min_termica) ||
         !version_valid(m->min_termica))) {
        set_error(error, error_cap, "plugin.toml: min_termica must look like 0.6.0%s", "");
        goto done;
    }
    snprintf(m->entry, sizeof m->entry, "init.lua");
    if (toml_get(doc.toptab, "entry").type != TOML_UNKNOWN &&
        (!copy_string(toml_get(doc.toptab, "entry"), m->entry, sizeof m->entry) ||
         !relative_inside(m->entry))) {
        set_error(error, error_cap, "plugin.toml: entry must be a file inside the plugin folder%s", "");
        goto done;
    }
    (void)copy_string(toml_get(doc.toptab, "description"), m->description, sizeof m->description);

    caps = toml_get(doc.toptab, "capabilities");
    if (caps.type == TOML_TABLE) {
        for (int i = 0; i < caps.u.tab.size; i++) {
            const char *key = caps.u.tab.key[i];
            toml_datum_t v = caps.u.tab.value[i];
            bool simple = false;

            for (size_t k = 0; k < sizeof SIMPLE_CAPS / sizeof SIMPLE_CAPS[0]; k++)
                simple |= strcmp(key, SIMPLE_CAPS[k]) == 0;
            if (simple) {
                if (v.type != TOML_BOOLEAN) {
                    set_error(error, error_cap, "plugin.toml: capabilities.%s must be true or false", key);
                    goto done;
                }
                if (v.u.boolean && !add_cap(m->caps, &m->cap_count, "", key)) {
                    set_error(error, error_cap, "plugin.toml: too many capabilities%s", "");
                    goto done;
                }
            } else if (!strcmp(key, "filesystem") || !strcmp(key, "network")) {
                if (v.type != TOML_ARRAY) {
                    set_error(error, error_cap, "plugin.toml: capabilities.%s must be a list", key);
                    goto done;
                }
                for (int j = 0; j < v.u.arr.size; j++) {
                    toml_datum_t e = v.u.arr.elem[j];
                    char prefix[16];
                    snprintf(prefix, sizeof prefix, "%s:", key);
                    if (e.type != TOML_STRING || !e.u.s[0] || strchr(e.u.s, '\n') ||
                        !add_cap(m->caps, &m->cap_count, prefix, e.u.s)) {
                        set_error(error, error_cap, "plugin.toml: bad capabilities.%s entry", key);
                        goto done;
                    }
                }
            } else {
                set_error(error, error_cap, "plugin.toml: unknown capability '%s'", key);
                goto done;
            }
        }
    } else if (caps.type != TOML_UNKNOWN) {
        set_error(error, error_cap, "plugin.toml: [capabilities] must be a table%s", "");
        goto done;
    }
    ok = true;
done:
    toml_free(doc);
    return ok;
}

bool plugin_lock_parse(const char *text, size_t length, PluginLock *lock,
                       char *error, size_t error_cap)
{
    toml_result_t doc;
    toml_datum_t list;

    memset(lock, 0, sizeof *lock);
    if (!text || length == 0)
        return true;
    doc = toml_parse(text, (int)length);
    if (!doc.ok) {
        set_error(error, error_cap, "plugins.lock: %s", doc.errmsg);
        toml_free(doc);
        return false;
    }
    list = toml_get(doc.toptab, "plugin");
    for (int i = 0; list.type == TOML_ARRAY && i < list.u.arr.size && lock->count < PLUGINS_MAX; i++) {
        toml_datum_t t = list.u.arr.elem[i];
        PluginLockEntry *e = &lock->entries[lock->count];
        toml_datum_t g, en;

        if (t.type != TOML_TABLE)
            continue;
        memset(e, 0, sizeof *e);
        if (!copy_string(toml_get(t, "name"), e->name, sizeof e->name) || !plugin_name_valid(e->name) ||
            !copy_string(toml_get(t, "version"), e->version, sizeof e->version) ||
            !copy_string(toml_get(t, "sha256"), e->sha256, sizeof e->sha256) || strlen(e->sha256) != 64)
            continue;
        (void)copy_string(toml_get(t, "source"), e->source, sizeof e->source);
        en = toml_get(t, "enabled");
        e->enabled = en.type != TOML_BOOLEAN || en.u.boolean;
        g = toml_get(t, "granted");
        for (int j = 0; g.type == TOML_ARRAY && j < g.u.arr.size; j++)
            if (g.u.arr.elem[j].type == TOML_STRING)
                (void)add_cap(e->granted, &e->granted_count, "", g.u.arr.elem[j].u.s);
        lock->count++;
    }
    toml_free(doc);
    return true;
}

static void put_escaped(char **p, size_t *left, const char *s)
{
    for (; *s && *left > 3; s++) {
        if (*s == '"' || *s == '\\') {
            *(*p)++ = '\\';
            (*left)--;
        }
        *(*p)++ = *s;
        (*left)--;
    }
    **p = '\0';
}

char *plugin_lock_format(const PluginLock *lock)
{
    size_t cap = 512 + (size_t)lock->count * (PLUGIN_CAPS_MAX * PLUGIN_CAP_MAX * 2 + 2048);
    char *buf = malloc(cap), *p = buf;
    size_t left = cap;

    if (!buf)
        return NULL;
#define PUT(...) do { int n_ = snprintf(p, left, __VA_ARGS__); if (n_ < 0 || (size_t)n_ >= left) { free(buf); return NULL; } p += n_; left -= (size_t)n_; } while (0)
    PUT("# Managed by `termica plugin`. A plugin runs only while its files match sha256\n"
        "# and it asks for nothing beyond `granted`.\n");
    for (int i = 0; i < lock->count; i++) {
        const PluginLockEntry *e = &lock->entries[i];
        PUT("\n[[plugin]]\nname = \"%s\"\nversion = \"%s\"\nsource = \"", e->name, e->version);
        put_escaped(&p, &left, e->source);
        PUT("\"\nsha256 = \"%s\"\nenabled = %s\ngranted = [", e->sha256, e->enabled ? "true" : "false");
        for (int j = 0; j < e->granted_count; j++) {
            PUT("%s\"", j ? ", " : "");
            put_escaped(&p, &left, e->granted[j]);
            PUT("\"");
        }
        PUT("]\n");
    }
#undef PUT
    return buf;
}

PluginLockEntry *plugin_lock_find(PluginLock *lock, const char *name)
{
    for (int i = 0; i < lock->count; i++)
        if (strcmp(lock->entries[i].name, name) == 0)
            return &lock->entries[i];
    return NULL;
}

bool plugin_lock_remove(PluginLock *lock, const char *name)
{
    for (int i = 0; i < lock->count; i++) {
        if (strcmp(lock->entries[i].name, name) == 0) {
            memmove(&lock->entries[i], &lock->entries[i + 1],
                    (size_t)(lock->count - i - 1) * sizeof lock->entries[0]);
            lock->count--;
            return true;
        }
    }
    return false;
}

const char *plugin_missing_grant(const PluginManifest *m, const PluginLockEntry *g)
{
    for (int i = 0; i < m->cap_count; i++) {
        bool have = false;
        for (int j = 0; g && j < g->granted_count && !have; j++)
            have = strcmp(m->caps[i], g->granted[j]) == 0;
        if (!have)
            return m->caps[i];
    }
    return NULL;
}

bool plugin_grant(const PluginManifest *m, const char *list, PluginLockEntry *out,
                  char *error, size_t error_cap)
{
    char buf[512];
    char *next;

    out->granted_count = 0;
    if (!list || !list[0])
        return true;
    snprintf(buf, sizeof buf, "%s", list);
    for (char *tok = buf; *tok; tok = next) {
        size_t span = strcspn(tok, ", ");
        next = tok[span] ? tok + span + 1 : tok + span;
        tok[span] = '\0';
        if (!*tok)
            continue;
        bool all = strcmp(tok, "all") == 0, matched = false;
        size_t n = strlen(tok);
        for (int i = 0; i < m->cap_count; i++) {
            const char *c = m->caps[i];
            if (all || strcmp(c, tok) == 0 || (strncmp(c, tok, n) == 0 && c[n] == ':')) {
                (void)add_cap(out->granted, &out->granted_count, "", c);
                matched = true;
            }
        }
        if (!matched && !all) {
            set_error(error, error_cap, "the plugin does not ask for '%s'", tok);
            return false;
        }
    }
    return true;
}

static int compare_paths(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

bool plugin_tree_hash(const char *dir, char out[65], char *error, size_t error_cap)
{
    int count = 0;
    char **files = SDL_GlobDirectory(dir, NULL, 0, &count);
    char **paths = NULL;
    int n = 0;
    size_t total = 0;
    Sha256 h;
    uint8_t digest[32];
    bool ok = false;

    if (!files) {
        set_error(error, error_cap, "cannot read %s", dir);
        return false;
    }
    paths = calloc((size_t)count + 1, sizeof *paths);
    if (!paths)
        goto done;
    for (int i = 0; i < count; i++) {
        char full[1024];
        SDL_PathInfo info;
        snprintf(full, sizeof full, "%s/%s", dir, files[i]);
        if (SDL_GetPathInfo(full, &info) && info.type == SDL_PATHTYPE_FILE) {
            if (n >= PLUGIN_FILES_MAX) {
                set_error(error, error_cap, "the plugin has more than %s files", "256");
                goto done;
            }
            for (char *c = files[i]; *c; c++)
                if (*c == '\\')
                    *c = '/';
            paths[n++] = files[i];
        }
    }
    qsort(paths, (size_t)n, sizeof *paths, compare_paths);
    sha256_init(&h);
    for (int i = 0; i < n; i++) {
        char full[1024];
        size_t len = 0;
        void *data;
        uint8_t le[8];

        snprintf(full, sizeof full, "%s/%s", dir, paths[i]);
        data = SDL_LoadFile(full, &len);
        if (!data) {
            set_error(error, error_cap, "cannot read %s", full);
            goto done;
        }
        total += len;
        if (total > PLUGIN_BYTES_MAX) {
            SDL_free(data);
            set_error(error, error_cap, "the plugin is larger than %s", "4 MiB");
            goto done;
        }
        for (int b = 0; b < 8; b++)
            le[b] = (uint8_t)((uint64_t)len >> (8 * b));
        sha256_update(&h, paths[i], strlen(paths[i]) + 1);
        sha256_update(&h, le, sizeof le);
        sha256_update(&h, data, len);
        SDL_free(data);
    }
    sha256_final(&h, digest);
    for (int i = 0; i < 32; i++)
        snprintf(out + 2 * i, 3, "%02x", digest[i]);
    ok = true;
done:
    free(paths);
    SDL_free(files);
    return ok;
}

static bool expand_home(const char *in, char *out, size_t cap)
{
    if (in[0] == '~' && (in[1] == '\0' || in[1] == '/' || in[1] == '\\')) {
#ifdef _WIN32
        const char *home = SDL_getenv("USERPROFILE");
#else
        const char *home = SDL_getenv("HOME");
#endif
        if (!home)
            return false;
        return snprintf(out, cap, "%s%s", home, in + 1) < (int)cap;
    }
    return snprintf(out, cap, "%s", in) < (int)cap;
}

#ifdef _WIN32
static bool absolute(const char *in, wchar_t *out, size_t cap)
{
    char expanded[1024];
    wchar_t w[1024];

    if (!expand_home(in, expanded, sizeof expanded) ||
        !MultiByteToWideChar(CP_UTF8, 0, expanded, -1, w, 1024))
        return false;
    DWORD n = GetFullPathNameW(w, (DWORD)cap, out, NULL);
    if (n == 0 || n >= cap)
        return false;
    for (wchar_t *c = out; *c; c++)
        if (*c == L'/')
            *c = L'\\';
    n = (DWORD)wcslen(out);
    while (n > 3 && out[n - 1] == L'\\')
        out[--n] = 0;
    return true;
}

bool plugin_path_within(const char *path, const char *root)
{
    wchar_t p[1024], r[1024];
    int rn;

    if (!path || !root || !path[0] || !root[0] || !absolute(path, p, 1024) || !absolute(root, r, 1024))
        return false;
    rn = (int)wcslen(r);
    if ((int)wcslen(p) < rn || CompareStringOrdinal(p, rn, r, rn, TRUE) != CSTR_EQUAL)
        return false;
    return p[rn] == 0 || p[rn] == L'\\' || r[rn - 1] == L'\\';
}
#else
/* Lexical normalisation: "." and ".." resolved, no symlinks followed. */
static bool absolute(const char *in, char *out, size_t cap)
{
    char expanded[1024], joined[2048];
    char *parts[256];
    int n = 0;

    if (!expand_home(in, expanded, sizeof expanded))
        return false;
    if (expanded[0] == '/')
        snprintf(joined, sizeof joined, "%s", expanded);
    else {
        char *cwd = SDL_GetCurrentDirectory();
        snprintf(joined, sizeof joined, "%s/%s", cwd ? cwd : "/", expanded);
        SDL_free(cwd);
    }
    for (char *s = strtok(joined, "/"); s; s = strtok(NULL, "/")) {
        if (!strcmp(s, ".") || !s[0])
            continue;
        if (!strcmp(s, "..")) {
            if (n)
                n--;
            continue;
        }
        if (n < 256)
            parts[n++] = s;
    }
    out[0] = '\0';
    size_t used = 0;
    for (int i = 0; i < n; i++)
        used += (size_t)snprintf(out + used, cap > used ? cap - used : 0, "/%s", parts[i]);
    if (n == 0)
        snprintf(out, cap, "/");
    return used < cap;
}

bool plugin_path_within(const char *path, const char *root)
{
    char p[2048], r[2048];
    size_t rn;

    if (!path || !root || !path[0] || !root[0] || !absolute(path, p, sizeof p) ||
        !absolute(root, r, sizeof r))
        return false;
    rn = strlen(r);
    if (strncmp(p, r, rn) != 0)
        return false;
    return p[rn] == 0 || p[rn] == '/' || (rn == 1 && r[0] == '/');
}
#endif

bool plugin_dir(char *out, size_t cap)
{
    char dir[512];
    if (!config_directory(dir, sizeof dir))
        return false;
#ifdef _WIN32
    return snprintf(out, cap, "%s\\plugins", dir) < (int)cap;
#else
    return snprintf(out, cap, "%s/plugins", dir) < (int)cap;
#endif
}

bool plugin_lock_path(char *out, size_t cap)
{
    char dir[512];
    if (!plugin_dir(dir, sizeof dir))
        return false;
#ifdef _WIN32
    return snprintf(out, cap, "%s\\plugins.lock", dir) < (int)cap;
#else
    return snprintf(out, cap, "%s/plugins.lock", dir) < (int)cap;
#endif
}

const char *plugin_state_name(PluginState s)
{
    switch (s) {
    case PLUGIN_READY:    return "ready";
    case PLUGIN_DISABLED: return "disabled";
    case PLUGIN_BLOCKED:  return "blocked";
    case PLUGIN_LOADED:   return "loaded";
    case PLUGIN_FAILED:   return "failed";
    }
    return "unknown";
}

PluginState plugin_check(const PluginLockEntry *e, const char *plugins_dir,
                         PluginManifest *m, char *reason, size_t cap)
{
    char dir[1024], path[1100], hash[65], err[256] = "";
    size_t len = 0;
    char *text;
    const char *missing;

    if (reason && cap)
        reason[0] = '\0';
    memset(m, 0, sizeof *m);
    snprintf(dir, sizeof dir, "%s/%s", plugins_dir, e->name);
    snprintf(path, sizeof path, "%s/plugin.toml", dir);
    text = SDL_LoadFile(path, &len);
    if (!text) {
        set_error(reason, cap, "%s/plugin.toml is missing", e->name);
        return PLUGIN_BLOCKED;
    }
    if (!plugin_manifest_parse(text, len, m, err, sizeof err)) {
        SDL_free(text);
        set_error(reason, cap, "%s", err);
        return PLUGIN_BLOCKED;
    }
    SDL_free(text);
    if (strcmp(m->name, e->name) != 0) {
        set_error(reason, cap, "plugin.toml names a different plugin (%s)", m->name);
        return PLUGIN_BLOCKED;
    }
    if (!e->enabled) {
        set_error(reason, cap, "disabled%s", "");
        return PLUGIN_DISABLED;
    }
    if (!plugin_tree_hash(dir, hash, err, sizeof err)) {
        set_error(reason, cap, "%s", err);
        return PLUGIN_BLOCKED;
    }
    if (strcmp(hash, e->sha256) != 0) {
        set_error(reason, cap, "its files changed after install; reinstall it with "
                  "`termica plugin install` to review them (%s)", e->name);
        return PLUGIN_BLOCKED;
    }
    missing = plugin_missing_grant(m, e);
    if (missing) {
        if (reason && cap)
            snprintf(reason, cap, "it asks for '%s', which was not granted; run "
                     "`termica plugin grant %s all` to allow it", missing, e->name);
        return PLUGIN_BLOCKED;
    }
#ifdef TERMICA_VERSION
    if (m->min_termica[0] && update_version_compare(TERMICA_VERSION, m->min_termica) < 0) {
        set_error(reason, cap, "it needs termica %s or newer", m->min_termica);
        return PLUGIN_BLOCKED;
    }
#endif
    return PLUGIN_READY;
}

bool plugin_lock_load(PluginLock *lock, char *error, size_t cap)
{
    char path[600];
    size_t len = 0;
    char *text;
    bool ok;

    memset(lock, 0, sizeof *lock);
    if (!plugin_lock_path(path, sizeof path)) {
        set_error(error, cap, "cannot locate the configuration folder%s", "");
        return false;
    }
    text = SDL_LoadFile(path, &len);
    if (!text)
        return true;
    ok = plugin_lock_parse(text, len, lock, error, cap);
    SDL_free(text);
    return ok;
}

bool plugin_lock_save(const PluginLock *lock, char *error, size_t cap)
{
    char path[600], tmp[620], dir[600];
    char *text = plugin_lock_format(lock);
    bool ok;

    if (!text || !plugin_lock_path(path, sizeof path) || !plugin_dir(dir, sizeof dir)) {
        free(text);
        set_error(error, cap, "cannot write plugins.lock%s", "");
        return false;
    }
    SDL_CreateDirectory(dir);
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    ok = SDL_SaveFile(tmp, text, strlen(text));
    free(text);
#ifdef _WIN32
    if (ok) {
        wchar_t wt[620], wp[600];
        ok = MultiByteToWideChar(CP_UTF8, 0, tmp, -1, wt, 620) &&
             MultiByteToWideChar(CP_UTF8, 0, path, -1, wp, 600) &&
             MoveFileExW(wt, wp, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    }
#else
    ok = ok && SDL_RenamePath(tmp, path);
#endif
    if (!ok)
        set_error(error, cap, "cannot write %s", path);
    return ok;
}

/* ---- self-test ----------------------------------------------------------- */

static int failures;

static void check(bool ok, const char *what)
{
    printf("%s  plugin: %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        failures++;
}

int plugin_selftest(void)
{
    PluginManifest m;
    char err[256] = "";
    const char *good =
        "name = \"notes\"\nversion = \"1.2.0\"\nmin_termica = \"0.6.0\"\n"
        "description = \"Notes\"\n[capabilities]\nterminal_read = true\nprocess = false\n"
        "filesystem = [\"~/notes\", \"~/notes\"]\nnetwork = [\"api.example.com\"]\n";

    failures = 0;
    check(plugin_name_valid("my-plugin_2") && !plugin_name_valid("My") && !plugin_name_valid("../x") &&
          !plugin_name_valid("") && !plugin_name_valid("1abc"), "plugin names are lowercase identifiers");
    check(plugin_manifest_parse(good, strlen(good), &m, err, sizeof err) && m.cap_count == 3 &&
          !strcmp(m.caps[0], "terminal_read") && !strcmp(m.caps[1], "filesystem:~/notes") &&
          !strcmp(m.caps[2], "network:api.example.com") && !strcmp(m.entry, "init.lua"),
          "a manifest lists its capabilities (false and duplicates left out)");
    {
        const char *bad[] = {
            "name = \"x\"\nversion = \"1\"\n[capabilities]\nshell = true\n",
            "name = \"x\"\nversion = \"1\"\nentry = \"../evil.lua\"\n",
            "name = \"x\"\nversion = \"1\"\nentry = \"C:/evil.lua\"\n",
            "name = \"X\"\nversion = \"1\"\n",
            "name = \"x\"\nversion = \"one\"\n",
            "name = \"x\"\nversion = \"1\"\n[capabilities]\nprocess = \"yes\"\n",
        };
        bool all = true;
        for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++)
            all = all && !plugin_manifest_parse(bad[i], strlen(bad[i]), &m, err, sizeof err);
        check(all, "unknown capabilities, entries outside the folder and bad names are refused");
    }
    {
        PluginLockEntry g = { 0 };
        (void)plugin_manifest_parse(good, strlen(good), &m, err, sizeof err);
        check(plugin_missing_grant(&m, &g) && !strcmp(plugin_missing_grant(&m, &g), "terminal_read"),
              "nothing granted: the first capability is missing");
        check(plugin_grant(&m, "terminal_read, filesystem", &g, err, sizeof err) && g.granted_count == 2 &&
              plugin_missing_grant(&m, &g) && !strcmp(plugin_missing_grant(&m, &g), "network:api.example.com"),
              "--grant filesystem covers the listed roots, not the network");
        check(plugin_grant(&m, "all", &g, err, sizeof err) && !plugin_missing_grant(&m, &g),
              "--grant all grants exactly what is asked");
        check(!plugin_grant(&m, "clipboard", &g, err, sizeof err), "granting what is not asked is an error");
        {
            PluginManifest more = m;
            (void)plugin_grant(&m, "all", &g, err, sizeof err);
            snprintf(more.caps[more.cap_count++], PLUGIN_CAP_MAX, "process");
            check(plugin_missing_grant(&more, &g) && !strcmp(plugin_missing_grant(&more, &g), "process"),
                  "an update asking for more needs a new grant");
        }
    }
    {
        PluginLock lock = { 0 }, back;
        PluginLockEntry *e = &lock.entries[lock.count++];
        char *text;
        snprintf(e->name, sizeof e->name, "notes");
        snprintf(e->version, sizeof e->version, "1.2.0");
        snprintf(e->source, sizeof e->source, "C:\\Users\\me\\\"src\"");
        memset(e->sha256, 'a', 64);
        e->enabled = true;
        snprintf(e->granted[e->granted_count++], PLUGIN_CAP_MAX, "filesystem:C:\\notes");
        text = plugin_lock_format(&lock);
        check(text && plugin_lock_parse(text, strlen(text), &back, err, sizeof err) && back.count == 1 &&
              !strcmp(back.entries[0].source, e->source) && !strcmp(back.entries[0].granted[0], "filesystem:C:\\notes") &&
              back.entries[0].enabled, "the lockfile round-trips, quotes and backslashes included");
        free(text);
        check(plugin_lock_remove(&back, "notes") && back.count == 0 && !plugin_lock_find(&back, "notes"),
              "a lock entry is removed");
    }
#ifdef _WIN32
    check(plugin_path_within("C:\\Notes\\a.txt", "c:\\notes") && plugin_path_within("C:\\notes", "C:\\notes\\") &&
          !plugin_path_within("C:\\notes-evil\\a", "C:\\notes") &&
          !plugin_path_within("C:\\notes\\..\\secret.txt", "C:\\notes") &&
          plugin_path_within("C:/notes/sub/../b.txt", "C:\\notes"),
          "paths inside a root pass after normalising; siblings and .. escapes do not");
#else
    check(plugin_path_within("/home/a/notes/x", "/home/a/notes") && !plugin_path_within("/home/a/notes2", "/home/a/notes") &&
          !plugin_path_within("/home/a/notes/../.ssh/id", "/home/a/notes"),
          "paths inside a root pass after normalising; siblings and .. escapes do not");
#endif
    {
        char base[512], dir[600], h1[65], h2[65], h3[65];
        const char *tmp = SDL_GetBasePath();
        snprintf(base, sizeof base, "%s", SDL_getenv("TEMP") ? SDL_getenv("TEMP") : (tmp ? tmp : "."));
        snprintf(dir, sizeof dir, "%s/termica-plugin-hash-%u", base, (unsigned)SDL_GetTicks());
        SDL_CreateDirectory(dir);
        char f1[700], f2[700], sub[700];
        snprintf(f1, sizeof f1, "%s/init.lua", dir);
        snprintf(sub, sizeof sub, "%s/lib", dir);
        snprintf(f2, sizeof f2, "%s/lib/util.lua", dir);
        SDL_CreateDirectory(sub);
        SDL_SaveFile(f1, "return 1", 8);
        SDL_SaveFile(f2, "return 2", 8);
        bool a = plugin_tree_hash(dir, h1, err, sizeof err);
        bool b = plugin_tree_hash(dir, h2, err, sizeof err);
        SDL_SaveFile(f2, "return 3", 8);
        bool c = plugin_tree_hash(dir, h3, err, sizeof err);
        check(a && b && c && !strcmp(h1, h2) && strcmp(h1, h3) != 0,
              "the tree hash is stable and changes with any file");
        SDL_RemovePath(f1);
        SDL_RemovePath(f2);
        SDL_RemovePath(sub);
        SDL_RemovePath(dir);
    }
    return failures;
}
