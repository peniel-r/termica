/*
 * termica - `termica plugin` (IP-303): install, review and remove plugins.
 *
 *   termica plugin list [--json]
 *   termica plugin install PATH [--grant LIST|all]
 *   termica plugin install --from https://.../x.zip --sha256 HEX [--grant LIST|all]
 *   termica plugin grant NAME LIST|all
 *   termica plugin revoke NAME [LIST]
 *   termica plugin enable|disable NAME
 *   termica plugin uninstall NAME
 *   termica plugin rollback NAME
 *
 * Every change rewrites plugins.lock, which a running termica watches, so
 * the change takes effect at once (a config reload rebuilds the Lua VM
 * and with it every plugin's callbacks, palette entries and watches).
 *
 * Strict C23.
 */
#include "plugin_cli.h"

#include "plugin.h"
#include "sha256.h"
#include "update.h"

#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#endif

#define PLUGIN_DOWNLOAD_MAX (8u * 1024u * 1024u)

static int fail(const char *fmt, const char *arg)
{
    fputs("termica plugin: ", stderr);
    fprintf(stderr, fmt, arg ? arg : "");
    fputc('\n', stderr);
    return 1;
}

static bool is_dir(const char *path)
{
    SDL_PathInfo info;
    return SDL_GetPathInfo(path, &info) && info.type == SDL_PATHTYPE_DIRECTORY;
}

static bool exists(const char *path)
{
    SDL_PathInfo info;
    return SDL_GetPathInfo(path, &info);
}

static bool is_link(const char *path)
{
#ifdef _WIN32
    wchar_t w[1024];
    DWORD attr;
    if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, w, 1024))
        return true;
    attr = GetFileAttributesW(w);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_REPARSE_POINT);
#else
    (void)path;
    return false;
#endif
}

/* ---- tree helpers --------------------------------------------------------- */

typedef struct TreeOp {
    const char *src_root;
    const char *dst_root;
    bool        ok;
} TreeOp;

static SDL_EnumerationResult SDLCALL remove_entry(void *userdata, const char *dirname,
                                                 const char *fname)
{
    char path[1024];
    TreeOp *op = userdata;

    snprintf(path, sizeof path, "%s%s", dirname, fname);
    if (is_dir(path) && !is_link(path))
        (void)SDL_EnumerateDirectory(path, remove_entry, op);
    if (!SDL_RemovePath(path))
        op->ok = false;
    return SDL_ENUM_CONTINUE;
}

/* Deletes a tree; links and junctions are removed, never followed. */
static bool remove_tree(const char *path)
{
    TreeOp op = { .ok = true };

    if (!exists(path))
        return true;
    if (is_dir(path) && !is_link(path))
        (void)SDL_EnumerateDirectory(path, remove_entry, &op);
    return SDL_RemovePath(path) && op.ok;
}

static bool copy_tree(const char *src, const char *dst);

static SDL_EnumerationResult SDLCALL copy_entry(void *userdata, const char *dirname,
                                               const char *fname)
{
    TreeOp *op = userdata;
    char from[1024], to[1024];

    (void)dirname;
    snprintf(from, sizeof from, "%s/%s", op->src_root, fname);
    snprintf(to, sizeof to, "%s/%s", op->dst_root, fname);
    if (is_link(from))
        return SDL_ENUM_CONTINUE;           /* never copied: hashes then differ */
    if (is_dir(from)) {
        if (!copy_tree(from, to))
            op->ok = false;
    } else if (!SDL_CopyFile(from, to)) {
        op->ok = false;
    }
    return op->ok ? SDL_ENUM_CONTINUE : SDL_ENUM_FAILURE;
}

static bool copy_tree(const char *src, const char *dst)
{
    TreeOp op = { src, dst, true };
    if (!SDL_CreateDirectory(dst))
        return false;
    (void)SDL_EnumerateDirectory(src, copy_entry, &op);
    return op.ok;
}

static bool move_path(const char *from, const char *to)
{
#ifdef _WIN32
    wchar_t wf[1024], wt[1024];
    return MultiByteToWideChar(CP_UTF8, 0, from, -1, wf, 1024) &&
           MultiByteToWideChar(CP_UTF8, 0, to, -1, wt, 1024) &&
           MoveFileExW(wf, wt, MOVEFILE_WRITE_THROUGH);
#else
    return SDL_RenamePath(from, to);
#endif
}

/* ---- lock helpers --------------------------------------------------------- */

typedef struct Ctx {
    char       dir[600];          /* <config>/plugins */
    PluginLock lock;
} Ctx;

static bool ctx_open(Ctx *c)
{
    char err[256] = "";
    if (!plugin_dir(c->dir, sizeof c->dir)) {
        fail("cannot locate the configuration folder%s", "");
        return false;
    }
    if (!plugin_lock_load(&c->lock, err, sizeof err)) {
        fail("%s", err);
        return false;
    }
    return true;
}

static bool ctx_save(Ctx *c)
{
    char err[256] = "";
    if (!plugin_lock_save(&c->lock, err, sizeof err)) {
        fail("%s", err);
        return false;
    }
    return true;
}

static void previous_paths(const Ctx *c, const char *name, char *dir, size_t dcap,
                           char *lock, size_t lcap)
{
    snprintf(dir, dcap, "%s/.previous/%s", c->dir, name);
    snprintf(lock, lcap, "%s/.previous/%s.lock", c->dir, name);
}

/* Moves the installed copy of `name` (and its lock entry) to .previous,
 * replacing an older one there. */
static bool keep_previous(Ctx *c, const char *name)
{
    char cur[700], prev[700], prev_lock[700], base[700];
    PluginLockEntry *e = plugin_lock_find(&c->lock, name);

    snprintf(cur, sizeof cur, "%s/%s", c->dir, name);
    previous_paths(c, name, prev, sizeof prev, prev_lock, sizeof prev_lock);
    snprintf(base, sizeof base, "%s/.previous", c->dir);
    SDL_CreateDirectory(base);
    if (!remove_tree(prev))
        return false;
    (void)SDL_RemovePath(prev_lock);
    if (exists(cur) && !move_path(cur, prev))
        return false;
    if (e) {
        PluginLock one = { .count = 1 };
        char *text;
        one.entries[0] = *e;
        text = plugin_lock_format(&one);
        if (!text || !SDL_SaveFile(prev_lock, text, strlen(text))) {
            free(text);
            return false;
        }
        free(text);
    }
    return true;
}

/* ---- commands ------------------------------------------------------------- */

static void json_str(const char *s)
{
    putchar('"');
    for (; *s; s++) {
        unsigned char ch = (unsigned char)*s;
        if (ch == '"' || ch == '\\')
            printf("\\%c", ch);
        else if (ch < 0x20)
            printf("\\u%04x", ch);
        else
            putchar(ch);
    }
    putchar('"');
}

static int cmd_list(Ctx *c, bool json)
{
    if (json)
        printf("{\"dir\":"), json_str(c->dir), printf(",\"plugins\":[");
    else if (c->lock.count == 0)
        printf("No plugins are installed (%s).\n", c->dir);
    for (int i = 0; i < c->lock.count; i++) {
        PluginLockEntry *e = &c->lock.entries[i];
        PluginManifest m;
        char reason[256];
        PluginState st = plugin_check(e, c->dir, &m, reason, sizeof reason);

        if (json) {
            printf("%s{\"name\":", i ? "," : "");
            json_str(e->name);
            printf(",\"version\":");
            json_str(m.version[0] ? m.version : e->version);
            printf(",\"state\":\"%s\",\"reason\":", st == PLUGIN_READY ? "ready" : plugin_state_name(st));
            json_str(st == PLUGIN_READY ? "" : reason);
            printf(",\"source\":");
            json_str(e->source);
            printf(",\"asks\":[");
            for (int k = 0; k < m.cap_count; k++)
                printf("%s", k ? "," : ""), json_str(m.caps[k]);
            printf("],\"granted\":[");
            for (int k = 0; k < e->granted_count; k++)
                printf("%s", k ? "," : ""), json_str(e->granted[k]);
            printf("]}");
            continue;
        }
        printf("%-20s %-10s %s\n", e->name, m.version[0] ? m.version : e->version,
               st == PLUGIN_READY ? "ready" : plugin_state_name(st));
        if (st != PLUGIN_READY && st != PLUGIN_DISABLED)
            printf("    %s\n", reason);
        printf("    asks for: ");
        for (int k = 0; k < m.cap_count; k++)
            printf("%s%s", k ? ", " : "", m.caps[k]);
        printf("%s\n    granted:  ", m.cap_count ? "" : "nothing");
        for (int k = 0; k < e->granted_count; k++)
            printf("%s%s", k ? ", " : "", e->granted[k]);
        printf("%s\n", e->granted_count ? "" : "nothing");
    }
    if (json)
        printf("]}\n");
    return 0;
}

static const char *describe(const char *cap)
{
    if (!strcmp(cap, "terminal_read"))  return "read terminal text, titles, folders and command blocks";
    if (!strcmp(cap, "terminal_write")) return "type into terminals and open, close or switch tabs";
    if (!strcmp(cap, "process"))        return "run programs (and so reach anything you can)";
    if (!strcmp(cap, "clipboard"))      return "read and replace the clipboard";
    if (!strcmp(cap, "notifications")) return "show toasts";
    if (!strncmp(cap, "filesystem:", 11)) return "read and write files under this folder";
    if (!strncmp(cap, "network:", 8))   return "reserved: termica has no network API for Lua yet";
    return "";
}

static void print_caps(const PluginManifest *m)
{
    printf("%s %s%s%s\n", m->name, m->version, m->description[0] ? " - " : "", m->description);
    if (m->cap_count == 0) {
        printf("  asks for no capabilities\n");
        return;
    }
    printf("  asks for:\n");
    for (int i = 0; i < m->cap_count; i++)
        printf("    %-32s %s\n", m->caps[i], describe(m->caps[i]));
}

static bool fetch_zip(Ctx *c, const char *url, const char *want, char *out_dir, size_t cap)
{
    char *data = NULL, err[256] = "", hex[65], zip[700], dl[700];
    size_t len = 0;

    if (strncmp(url, "https://", 8) != 0) {
        fail("--from needs an https:// URL%s", "");
        return false;
    }
    if (!want || strlen(want) != 64) {
        fail("--from needs --sha256 with the archive's 64-digit SHA-256%s", "");
        return false;
    }
    if (!update_download(url, PLUGIN_DOWNLOAD_MAX, &data, &len, err, sizeof err)) {
        fail("download failed: %s", err);
        return false;
    }
    sha256_hex(data, len, hex);
    if (SDL_strcasecmp(hex, want) != 0) {
        free(data);
        fail("the download's SHA-256 is %s, not the one pinned with --sha256", hex);
        return false;
    }
    snprintf(dl, sizeof dl, "%s/.download", c->dir);
    (void)remove_tree(dl);
    SDL_CreateDirectory(c->dir);
    SDL_CreateDirectory(dl);
    snprintf(zip, sizeof zip, "%s/plugin.zip", dl);
    snprintf(out_dir, cap, "%s/files", dl);
    SDL_CreateDirectory(out_dir);
    if (!SDL_SaveFile(zip, data, len) || !update_extract_zip(zip, out_dir)) {
        free(data);
        fail("cannot unpack %s", url);
        return false;
    }
    free(data);
    /* An archive may hold one folder with the plugin in it. */
    {
        char probe[800];
        snprintf(probe, sizeof probe, "%s/plugin.toml", out_dir);
        if (!exists(probe)) {
            int n = 0;
            char **items = SDL_GlobDirectory(out_dir, NULL, 0, &n);
            for (int i = 0; items && i < n; i++) {
                char sub[800];
                if (strchr(items[i], '/') || strchr(items[i], '\\'))
                    continue;
                snprintf(sub, sizeof sub, "%s/%s/plugin.toml", out_dir, items[i]);
                if (exists(sub)) {
                    char inner[800];
                    snprintf(inner, sizeof inner, "%s/%s", out_dir, items[i]);
                    snprintf(out_dir, cap, "%s", inner);
                    break;
                }
            }
            SDL_free(items);
        }
    }
    return true;
}

static int cmd_install(Ctx *c, const char *path, const char *from, const char *sha,
                       const char *grant)
{
    char src[800], manifest_path[900], hash[65], staged_hash[65], err[256] = "";
    char staged[700], dest[700], source[PLUGIN_TEXT_MAX * 2];
    PluginManifest m;
    PluginLockEntry entry = { 0 };
    PluginLockEntry *prev;
    size_t len = 0;
    char *text;
    int rc = 1;

    if (from) {
        if (!fetch_zip(c, from, sha, src, sizeof src))
            goto cleanup;
        snprintf(source, sizeof source, "%s#sha256=%s", from, sha);
    } else {
        char *base = NULL;
        if (!path || !is_dir(path))
            return fail("install needs a plugin folder (with plugin.toml) or --from URL%s", "");
        snprintf(src, sizeof src, "%s", path);
#ifdef _WIN32
        {
            wchar_t w[1024], full[1024];
            char narrow[1024];
            if (MultiByteToWideChar(CP_UTF8, 0, path, -1, w, 1024) &&
                GetFullPathNameW(w, 1024, full, NULL) &&
                WideCharToMultiByte(CP_UTF8, 0, full, -1, narrow, sizeof narrow, NULL, NULL))
                base = narrow, snprintf(source, sizeof source, "%s", base);
            else
                snprintf(source, sizeof source, "%s", path);
        }
#else
        (void)base;
        snprintf(source, sizeof source, "%s", path);
#endif
    }

    snprintf(manifest_path, sizeof manifest_path, "%s/plugin.toml", src);
    text = SDL_LoadFile(manifest_path, &len);
    if (!text) {
        fail("%s has no plugin.toml", src);
        goto cleanup;
    }
    if (!plugin_manifest_parse(text, len, &m, err, sizeof err)) {
        SDL_free(text);
        fail("%s", err);
        goto cleanup;
    }
    SDL_free(text);
    {
        char entry_path[1100];
        snprintf(entry_path, sizeof entry_path, "%s/%s", src, m.entry);
        if (!exists(entry_path)) {
            fail("the entry file %s is missing", m.entry);
            goto cleanup;
        }
    }
    if (!plugin_tree_hash(src, hash, err, sizeof err)) {
        fail("%s", err);
        goto cleanup;
    }

    print_caps(&m);
    prev = plugin_lock_find(&c->lock, m.name);
    snprintf(entry.name, sizeof entry.name, "%s", m.name);
    if (grant) {
        if (!plugin_grant(&m, grant, &entry, err, sizeof err)) {
            fail("%s", err);
            goto cleanup;
        }
    } else if (prev) {
        /* An update keeps the grants that still apply. */
        for (int i = 0; i < prev->granted_count; i++)
            for (int k = 0; k < m.cap_count; k++)
                if (!strcmp(prev->granted[i], m.caps[k]))
                    snprintf(entry.granted[entry.granted_count++], PLUGIN_CAP_MAX, "%s", m.caps[k]);
    }
    if (plugin_missing_grant(&m, &entry)) {
        fprintf(stderr, "\ntermica plugin: not installed: %s asks for '%s', which is not granted.\n"
                        "Review the list above, then run the command again with --grant all\n"
                        "(or --grant with only the capabilities you accept).\n",
                m.name, plugin_missing_grant(&m, &entry));
        goto cleanup;
    }

    SDL_CreateDirectory(c->dir);
    snprintf(staged, sizeof staged, "%s/.staged-%s", c->dir, m.name);
    snprintf(dest, sizeof dest, "%s/%s", c->dir, m.name);
    (void)remove_tree(staged);
    if (!copy_tree(src, staged) || !plugin_tree_hash(staged, staged_hash, err, sizeof err) ||
        strcmp(hash, staged_hash) != 0) {
        (void)remove_tree(staged);
        fail("copying the plugin failed or changed its files (links are not copied)%s", "");
        goto cleanup;
    }
    if (exists(dest) && !keep_previous(c, m.name)) {
        (void)remove_tree(staged);
        fail("cannot move the installed copy of %s aside", m.name);
        goto cleanup;
    }
    if (!move_path(staged, dest)) {
        (void)remove_tree(staged);
        fail("cannot move the plugin into %s", dest);
        goto cleanup;
    }

    snprintf(entry.version, sizeof entry.version, "%s", m.version);
    snprintf(entry.source, sizeof entry.source, "%s", source);
    snprintf(entry.sha256, sizeof entry.sha256, "%s", hash);
    entry.enabled = true;
    if (prev)
        *prev = entry;
    else if (c->lock.count < PLUGINS_MAX)
        c->lock.entries[c->lock.count++] = entry;
    else {
        fail("at most %s plugins can be installed", "32");
        goto cleanup;
    }
    if (!ctx_save(c))
        goto cleanup;
    printf("\nInstalled %s %s into %s.\nA running termica reloads its plugins now.\n", m.name, m.version, dest);
    rc = 0;
cleanup:
    if (from) {
        char dl[700];
        snprintf(dl, sizeof dl, "%s/.download", c->dir);
        (void)remove_tree(dl);
    }
    return rc;
}

static PluginLockEntry *need_entry(Ctx *c, const char *name)
{
    PluginLockEntry *e = name ? plugin_lock_find(&c->lock, name) : NULL;
    if (!e)
        fail("no installed plugin is called '%s'", name ? name : "");
    return e;
}

static bool read_manifest(Ctx *c, const char *name, PluginManifest *m)
{
    char path[800], err[256] = "";
    size_t len = 0;
    char *text;
    bool ok;

    snprintf(path, sizeof path, "%s/%s/plugin.toml", c->dir, name);
    text = SDL_LoadFile(path, &len);
    if (!text) {
        fail("%s is missing", path);
        return false;
    }
    ok = plugin_manifest_parse(text, len, m, err, sizeof err);
    SDL_free(text);
    if (!ok)
        fail("%s", err);
    return ok;
}

static int cmd_grant(Ctx *c, const char *name, const char *list)
{
    PluginLockEntry *e = need_entry(c, name);
    PluginLockEntry add = { 0 };
    PluginManifest m;
    char err[256] = "";

    if (!e || !read_manifest(c, name, &m))
        return 1;
    if (!list)
        return fail("grant needs a list of capabilities, or all%s", "");
    if (!plugin_grant(&m, list, &add, err, sizeof err))
        return fail("%s", err);
    for (int i = 0; i < add.granted_count; i++) {
        bool have = false;
        for (int k = 0; k < e->granted_count && !have; k++)
            have = !strcmp(e->granted[k], add.granted[i]);
        if (!have && e->granted_count < PLUGIN_CAPS_MAX)
            snprintf(e->granted[e->granted_count++], PLUGIN_CAP_MAX, "%s", add.granted[i]);
    }
    if (!ctx_save(c))
        return 1;
    printf("%s may now use: ", name);
    for (int k = 0; k < e->granted_count; k++)
        printf("%s%s", k ? ", " : "", e->granted[k]);
    printf("%s\n", e->granted_count ? "" : "nothing");
    return 0;
}

static int cmd_revoke(Ctx *c, const char *name, const char *list)
{
    PluginLockEntry *e = need_entry(c, name);

    if (!e)
        return 1;
    if (!list || !strcmp(list, "all")) {
        e->granted_count = 0;
    } else {
        int kept = 0;
        for (int k = 0; k < e->granted_count; k++) {
            const char *g = e->granted[k];
            bool drop = false;
            char buf[512];
            snprintf(buf, sizeof buf, "%s", list);
            for (char *tok = buf, *next; *tok; tok = next) {
                size_t span = strcspn(tok, ", ");
                size_t n;
                next = tok[span] ? tok + span + 1 : tok + span;
                tok[span] = '\0';
                n = strlen(tok);
                if (n && (!strcmp(g, tok) || (!strncmp(g, tok, n) && g[n] == ':')))
                    drop = true;
            }
            if (!drop)
                memmove(e->granted[kept++], g, PLUGIN_CAP_MAX);
        }
        e->granted_count = kept;
    }
    if (!ctx_save(c))
        return 1;
    printf("Revoked. %s keeps: ", name);
    for (int k = 0; k < e->granted_count; k++)
        printf("%s%s", k ? ", " : "", e->granted[k]);
    printf("%s\n", e->granted_count ? "" : "nothing");
    return 0;
}

static int cmd_enable(Ctx *c, const char *name, bool on)
{
    PluginLockEntry *e = need_entry(c, name);
    if (!e)
        return 1;
    e->enabled = on;
    if (!ctx_save(c))
        return 1;
    printf("%s is %s.\n", name, on ? "enabled" : "disabled");
    return 0;
}

static int cmd_uninstall(Ctx *c, const char *name)
{
    if (!need_entry(c, name))
        return 1;
    if (!keep_previous(c, name))
        return fail("cannot move %s aside", name);
    (void)plugin_lock_remove(&c->lock, name);
    if (!ctx_save(c))
        return 1;
    printf("Uninstalled %s. `termica plugin rollback %s` restores it.\n", name, name);
    return 0;
}

/* Swaps the installed copy (if any) with the one in .previous. */
static int cmd_rollback(Ctx *c, const char *name)
{
    char prev[700], prev_lock[700], cur[700], swap[700], swap_lock[700], err[256] = "";
    PluginLock old;
    PluginLockEntry *current;
    size_t len = 0;
    char *text;

    if (!name || !plugin_name_valid(name))
        return fail("rollback needs a plugin name%s", "");
    previous_paths(c, name, prev, sizeof prev, prev_lock, sizeof prev_lock);
    text = SDL_LoadFile(prev_lock, &len);
    if (!is_dir(prev) || !text) {
        SDL_free(text);
        return fail("there is no earlier copy of %s to go back to", name);
    }
    if (!plugin_lock_parse(text, len, &old, err, sizeof err) || old.count != 1) {
        SDL_free(text);
        return fail("%s is damaged", prev_lock);
    }
    SDL_free(text);

    snprintf(cur, sizeof cur, "%s/%s", c->dir, name);
    snprintf(swap, sizeof swap, "%s/.previous/.swap-%s", c->dir, name);
    snprintf(swap_lock, sizeof swap_lock, "%s/.previous/.swap-%s.lock", c->dir, name);
    (void)remove_tree(swap);
    (void)SDL_RemovePath(swap_lock);
    current = plugin_lock_find(&c->lock, name);
    if (exists(cur) && !move_path(cur, swap))
        return fail("cannot move the installed copy of %s aside", name);
    if (!move_path(prev, cur)) {
        if (exists(swap))
            (void)move_path(swap, cur);
        return fail("cannot restore the earlier copy of %s", name);
    }
    /* The copy we replaced becomes the new "previous". */
    (void)SDL_RemovePath(prev_lock);
    if (exists(swap))
        (void)move_path(swap, prev);
    if (current) {
        PluginLock one = { .count = 1 };
        one.entries[0] = *current;
        text = plugin_lock_format(&one);
        if (text)
            (void)SDL_SaveFile(prev_lock, text, strlen(text));
        free(text);
        *current = old.entries[0];
    } else if (c->lock.count < PLUGINS_MAX) {
        c->lock.entries[c->lock.count++] = old.entries[0];
    }
    if (!ctx_save(c))
        return 1;
    printf("Rolled %s back to %s.\n", name, old.entries[0].version);
    return 0;
}

static int usage(void)
{
    fprintf(stderr,
            "usage: termica plugin list [--json]\n"
            "       termica plugin install PATH [--grant LIST|all]\n"
            "       termica plugin install --from https://URL.zip --sha256 HEX [--grant LIST|all]\n"
            "       termica plugin grant NAME LIST|all\n"
            "       termica plugin revoke NAME [LIST]\n"
            "       termica plugin enable|disable|uninstall|rollback NAME\n");
    return 2;
}

int plugin_cli_main(int argc, char **argv)
{
    const char *command = argc > 2 ? argv[2] : "list";
    const char *positional[3] = { 0 };
    const char *grant = NULL, *from = NULL, *sha = NULL;
    bool json = false;
    int np = 0;
    Ctx *c;
    int rc;

    for (int i = 3; i < argc; i++) {
        if (!strcmp(argv[i], "--json"))
            json = true;
        else if (!strcmp(argv[i], "--grant") && i + 1 < argc)
            grant = argv[++i];
        else if (!strcmp(argv[i], "--from") && i + 1 < argc)
            from = argv[++i];
        else if (!strcmp(argv[i], "--sha256") && i + 1 < argc)
            sha = argv[++i];
        else if (argv[i][0] == '-' && argv[i][1] == '-')
            return usage();
        else if (np < 3)
            positional[np++] = argv[i];
    }
    c = calloc(1, sizeof *c);
    if (!c)
        return 1;
    if (!ctx_open(c)) {
        free(c);
        return 1;
    }
    if (!strcmp(command, "list"))
        rc = cmd_list(c, json);
    else if (!strcmp(command, "install"))
        rc = cmd_install(c, positional[0], from, sha, grant);
    else if (!strcmp(command, "grant"))
        rc = cmd_grant(c, positional[0], positional[1]);
    else if (!strcmp(command, "revoke"))
        rc = cmd_revoke(c, positional[0], positional[1]);
    else if (!strcmp(command, "enable") || !strcmp(command, "disable"))
        rc = cmd_enable(c, positional[0], !strcmp(command, "enable"));
    else if (!strcmp(command, "uninstall") || !strcmp(command, "remove"))
        rc = cmd_uninstall(c, positional[0]);
    else if (!strcmp(command, "rollback"))
        rc = cmd_rollback(c, positional[0]);
    else
        rc = usage();
    free(c);
    return rc;
}
