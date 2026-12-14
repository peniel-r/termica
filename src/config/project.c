/*
 * termica - project workspaces (IP-201). See project.h.
 *
 * Strict C23.
 */
#include "project.h"

#include "tomlc17.h"

#include <ctype.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define PROJECT_SEP '\\'
#else
#define PROJECT_SEP '/'
#endif

static void fail(char *error, size_t cap, int line, const char *fmt, ...)
{
    char text[256];
    va_list args;

    if (!error || !cap)
        return;
    va_start(args, fmt);
    vsnprintf(text, sizeof text, fmt, args);
    va_end(args);
    if (line > 0)
        snprintf(error, cap, "line %d: %s", line, text);
    else
        snprintf(error, cap, "%s", text);
}

static bool has_control(const char *s)
{
    for (; *s; s++)
        if ((unsigned char)*s < 0x20 || *s == 0x7f)
            return true;
    return false;
}

/* A string value that fits, without control characters. */
static bool take_string(toml_datum_t value, const char *what, char *out, size_t cap,
                        char *error, size_t error_cap)
{
    if (value.type != TOML_STRING) {
        fail(error, error_cap, value.lineno, "%s must be a string", what);
        return false;
    }
    if ((size_t)value.u.str.len >= cap) {
        fail(error, error_cap, value.lineno, "%s is longer than %zu bytes", what, cap - 1);
        return false;
    }
    if (has_control(value.u.str.ptr)) {
        fail(error, error_cap, value.lineno, "%s contains a control character", what);
        return false;
    }
    memcpy(out, value.u.str.ptr, (size_t)value.u.str.len + 1);
    return true;
}

/* A pane folder: relative, never leaving the project folder. */
static bool valid_relative(const char *path)
{
    const char *p = path;

    if (!path[0])
        return true;
    if (path[0] == '/' || path[0] == '\\' || path[0] == '~' || strchr(path, ':'))
        return false;
    while (*p) {
        size_t n = strcspn(p, "/\\");

        if (n == 2 && p[0] == '.' && p[1] == '.')
            return false;
        p += n;
        while (*p == '/' || *p == '\\')
            p++;
    }
    return true;
}

static bool take_pane(toml_datum_t table, bool first, ProjectPane *pane, char *error,
                      size_t error_cap)
{
    for (int i = 0; i < table.u.tab.size; i++) {
        const char *key = table.u.tab.key[i];
        toml_datum_t value = table.u.tab.value[i];

        if (strcmp(key, "cwd") == 0) {
            if (!take_string(value, "cwd", pane->cwd, sizeof pane->cwd, error, error_cap))
                return false;
            if (!valid_relative(pane->cwd)) {
                fail(error, error_cap, value.lineno,
                     "cwd must be a folder inside the project (relative, no '..')");
                return false;
            }
        } else if (strcmp(key, "run") == 0) {
            if (!take_string(value, "run", pane->run, sizeof pane->run, error, error_cap))
                return false;
        } else if (!first && strcmp(key, "split") == 0) {
            char split[16];

            if (!take_string(value, "split", split, sizeof split, error, error_cap))
                return false;
            if (strcmp(split, "right") == 0)
                pane->split_down = false;
            else if (strcmp(split, "down") == 0)
                pane->split_down = true;
            else {
                fail(error, error_cap, value.lineno, "split must be \"right\" or \"down\"");
                return false;
            }
        } else if (!(first && (strcmp(key, "title") == 0 || strcmp(key, "panes") == 0))) {
            fail(error, error_cap, value.lineno, "unknown key '%s' in %s", key,
                 first ? "[[tabs]]" : "[[tabs.panes]]");
            return false;
        }
    }
    return true;
}

static bool take_tab(toml_datum_t table, ProjectTab *tab, char *error, size_t error_cap)
{
    toml_datum_t panes;

    if (table.type != TOML_TABLE) {
        fail(error, error_cap, table.lineno, "each [[tabs]] entry must be a table");
        return false;
    }
    memset(tab, 0, sizeof *tab);
    tab->pane_count = 1;
    if (!take_pane(table, true, &tab->panes[0], error, error_cap))
        return false;
    {
        toml_datum_t title = toml_get(table, "title");

        if (title.type != TOML_UNKNOWN &&
            !take_string(title, "title", tab->title, sizeof tab->title, error, error_cap))
            return false;
    }
    panes = toml_get(table, "panes");
    if (panes.type == TOML_UNKNOWN)
        return true;
    if (panes.type != TOML_ARRAY) {
        fail(error, error_cap, panes.lineno, "panes must be written as [[tabs.panes]]");
        return false;
    }
    if (panes.u.arr.size + 1 > PROJECT_MAX_PANES) {
        fail(error, error_cap, panes.lineno, "a tab has at most %d panes", PROJECT_MAX_PANES);
        return false;
    }
    for (int i = 0; i < panes.u.arr.size; i++) {
        toml_datum_t pane = panes.u.arr.elem[i];

        if (pane.type != TOML_TABLE) {
            fail(error, error_cap, pane.lineno, "each [[tabs.panes]] entry must be a table");
            return false;
        }
        if (!take_pane(pane, false, &tab->panes[tab->pane_count++], error, error_cap))
            return false;
    }
    return true;
}

static bool valid_env_key(const char *key)
{
    if (!(isalpha((unsigned char)key[0]) || key[0] == '_'))
        return false;
    for (const char *p = key; *p; p++)
        if (!(isalnum((unsigned char)*p) || *p == '_'))
            return false;
    return true;
}

static bool take_env(toml_datum_t table, ProjectConfig *out, char *error, size_t error_cap)
{
    if (table.type != TOML_TABLE) {
        fail(error, error_cap, table.lineno, "env must be a table: [env]");
        return false;
    }
    for (int i = 0; i < table.u.tab.size; i++) {
        const char *key = table.u.tab.key[i];
        toml_datum_t value = table.u.tab.value[i];
        SettingsEnv *e;

        if (!valid_env_key(key) || strlen(key) >= sizeof out->env[0].key) {
            fail(error, error_cap, value.lineno, "'%s' is not a valid environment variable name", key);
            return false;
        }
        /* termica's own variables tell the shell about the pane. */
        if (strncmp(key, "TERMICA_", 8) == 0) {
            fail(error, error_cap, value.lineno, "%s is set by termica and cannot be changed", key);
            return false;
        }
        if (out->env_count >= SETTINGS_MAX_ENV) {
            fail(error, error_cap, value.lineno, "at most %d environment variables", SETTINGS_MAX_ENV);
            return false;
        }
        e = &out->env[out->env_count];
        snprintf(e->key, sizeof e->key, "%s", key);
        if (!take_string(value, key, e->value, sizeof e->value, error, error_cap))
            return false;
        out->env_count++;
    }
    return true;
}

static bool take_agent_rule(toml_datum_t table, ProjectAgentRule *rule, char *error,
                            size_t error_cap)
{
    if (table.type != TOML_TABLE) {
        fail(error, error_cap, table.lineno, "each [[agents.allow]] entry must be a table");
        return false;
    }
    memset(rule, 0, sizeof *rule);
    for (int i = 0; i < table.u.tab.size; i++) {
        const char *key = table.u.tab.key[i];
        toml_datum_t value = table.u.tab.value[i];

        if (strcmp(key, "command") == 0) {
            if (!take_string(value, "command", rule->command, sizeof rule->command, error,
                             error_cap))
                return false;
        } else if (strcmp(key, "prefix") == 0) {
            if (!take_string(value, "prefix", rule->prefix, sizeof rule->prefix, error,
                             error_cap))
                return false;
        } else if (strcmp(key, "agent") == 0) {
            if (!take_string(value, "agent", rule->agent, sizeof rule->agent, error, error_cap))
                return false;
        } else if (strcmp(key, "cwd") == 0) {
            if (!take_string(value, "cwd", rule->cwd, sizeof rule->cwd, error, error_cap))
                return false;
            if (!valid_relative(rule->cwd)) {
                fail(error, error_cap, value.lineno,
                     "cwd must be a folder inside the project (relative, no '..')");
                return false;
            }
        } else {
            fail(error, error_cap, value.lineno, "unknown key '%s' in [[agents.allow]]", key);
            return false;
        }
    }
    if (!rule->command[0] == !rule->prefix[0]) {
        fail(error, error_cap, table.lineno,
             "each [[agents.allow]] rule needs exactly one of command or prefix");
        return false;
    }
    {
        const char *text = rule->command[0] ? rule->command : rule->prefix;
        size_t len = strlen(text);
        if (text[0] == ' ' || text[0] == '\t' || text[len - 1] == ' ' || text[len - 1] == '\t') {
            fail(error, error_cap, table.lineno,
                 "an [[agents.allow]] command or prefix may not start or end with a space");
            return false;
        }
    }
    return true;
}

static bool take_agents(toml_datum_t table, ProjectConfig *out, char *error, size_t error_cap)
{
    if (table.type != TOML_TABLE) {
        fail(error, error_cap, table.lineno, "agents must be a table");
        return false;
    }
    for (int i = 0; i < table.u.tab.size; i++) {
        const char *key = table.u.tab.key[i];
        toml_datum_t value = table.u.tab.value[i];

        if (strcmp(key, "allow") != 0) {
            fail(error, error_cap, value.lineno, "unknown key '%s' in [agents]", key);
            return false;
        }
        if (value.type != TOML_ARRAY) {
            fail(error, error_cap, value.lineno, "agents.allow must be written as [[agents.allow]]");
            return false;
        }
        if (value.u.arr.size > PROJECT_AGENT_RULES_MAX) {
            fail(error, error_cap, value.lineno, "at most %d [[agents.allow]] rules",
                 PROJECT_AGENT_RULES_MAX);
            return false;
        }
        for (int r = 0; r < value.u.arr.size; r++)
            if (!take_agent_rule(value.u.arr.elem[r], &out->agent_rules[out->agent_rule_count++],
                                 error, error_cap))
                return false;
    }
    return true;
}

bool project_parse(const char *text, size_t length, ProjectConfig *out, char *error,
                   size_t error_cap)
{
    toml_result_t doc;
    toml_datum_t top;
    bool ok = false;
    bool have_version = false;
    int agents_line = 0;

    if (error && error_cap)
        error[0] = '\0';
    memset(out, 0, sizeof *out);
    if (!text || length > PROJECT_FILE_MAX) {
        fail(error, error_cap, 0, "the file is larger than %d KiB", PROJECT_FILE_MAX / 1024);
        return false;
    }
    doc = toml_parse(text, (int)length);
    if (!doc.ok) {
        fail(error, error_cap, 0, "%s", doc.errmsg);
        toml_free(doc);
        return false;
    }
    top = doc.toptab;
    for (int i = 0; i < top.u.tab.size; i++) {
        const char *key = top.u.tab.key[i];
        toml_datum_t value = top.u.tab.value[i];

        if (strcmp(key, "version") == 0) {
            if (value.type != TOML_INT64) {
                fail(error, error_cap, value.lineno, "version must be a number");
                goto done;
            }
            if (value.u.int64 < 1 || value.u.int64 > PROJECT_VERSION_MAX) {
                fail(error, error_cap, value.lineno,
                     "version %lld is not supported (this termica reads versions 1 and %d)",
                     (long long)value.u.int64, PROJECT_VERSION_MAX);
                goto done;
            }
            have_version = true;
            out->version = (int)value.u.int64;
        } else if (strcmp(key, "name") == 0) {
            if (!take_string(value, "name", out->name, sizeof out->name, error, error_cap))
                goto done;
        } else if (strcmp(key, "theme") == 0) {
            if (!take_string(value, "theme", out->theme, sizeof out->theme, error, error_cap))
                goto done;
        } else if (strcmp(key, "env") == 0) {
            if (!take_env(value, out, error, error_cap))
                goto done;
        } else if (strcmp(key, "agents") == 0) {
            if (!take_agents(value, out, error, error_cap))
                goto done;
            agents_line = value.lineno;
        } else if (strcmp(key, "tabs") == 0) {
            if (value.type != TOML_ARRAY) {
                fail(error, error_cap, value.lineno, "tabs must be written as [[tabs]]");
                goto done;
            }
            if (value.u.arr.size > PROJECT_MAX_TABS) {
                fail(error, error_cap, value.lineno, "at most %d tabs", PROJECT_MAX_TABS);
                goto done;
            }
            for (int t = 0; t < value.u.arr.size; t++)
                if (!take_tab(value.u.arr.elem[t], &out->tabs[out->tab_count++], error, error_cap))
                    goto done;
        } else {
            fail(error, error_cap, value.lineno, "unknown key '%s'", key);
            goto done;
        }
    }
    if (!have_version) {
        fail(error, error_cap, 0, "version = 1 is missing");
        goto done;
    }
    if (agents_line && out->version < 2) {
        fail(error, error_cap, agents_line, "[agents] needs version = 2");
        goto done;
    }
    ok = true;
done:
    toml_free(doc);
    if (!ok)
        memset(out, 0, sizeof *out);
    return ok;
}

/* ---- paths ------------------------------------------------------------------ */

static bool is_sep(char c)
{
    return c == '/' || c == '\\';
}

static size_t trimmed_length(const char *p)
{
    size_t n = strlen(p);

    /* Keep the separator of a root ("C:\", "/"). */
    while (n > 1 && is_sep(p[n - 1]) && !(n == 3 && p[1] == ':'))
        n--;
    return n;
}

static int fold(int c)
{
#ifdef _WIN32
    if (c == '/')
        return '\\';
    return tolower(c);
#else
    return c;
#endif
}

bool project_same_path(const char *a, const char *b)
{
    size_t na = trimmed_length(a), nb = trimmed_length(b);

    if (na != nb)
        return false;
    for (size_t i = 0; i < na; i++)
        if (fold((unsigned char)a[i]) != fold((unsigned char)b[i]))
            return false;
    return true;
}

bool project_path_inside(const char *path, const char *folder)
{
    size_t nf = trimmed_length(folder), np = trimmed_length(path);

    if (np <= nf)
        return false;
    for (size_t i = 0; i < nf; i++)
        if (fold((unsigned char)path[i]) != fold((unsigned char)folder[i]))
            return false;
    /* "C:\a" is not inside "C:\ab"; a root already ends with a separator. */
    return is_sep(folder[nf - 1]) || is_sep(path[nf]);
}

static bool network_or_device(const char *p)
{
    return is_sep(p[0]) && is_sep(p[1]);
}

bool project_find_root(const char *cwd, ProjectExistsFn exists, void *ctx, char *root,
                       size_t root_cap)
{
    char dir[PROJECT_PATH_MAX];
    char file[PROJECT_PATH_MAX + 32];
    size_t n;

    if (!cwd || !cwd[0] || network_or_device(cwd) || strlen(cwd) >= sizeof dir)
        return false;
    snprintf(dir, sizeof dir, "%s", cwd);
    n = trimmed_length(dir);
    dir[n] = '\0';
    for (int depth = 0; depth < 64; depth++) {
        bool root_dir = is_sep(dir[n - 1]);

        snprintf(file, sizeof file, "%s%s%s", dir, root_dir ? "" : (char[]){ PROJECT_SEP, 0 },
                 PROJECT_FILE_NAME);
        if (exists(file, ctx)) {
            if (strlen(dir) >= root_cap)
                return false;
            snprintf(root, root_cap, "%s", dir);
            return true;
        }
        if (root_dir)
            return false;
        while (n > 0 && !is_sep(dir[n - 1]))
            n--;
        if (n == 0)
            return false;
        /* Keep the separator when the parent is a root. */
        if (n == 1 || (n == 3 && dir[1] == ':'))
            dir[n] = '\0';
        else
            dir[--n] = '\0';
        n = strlen(dir);
    }
    return false;
}

bool project_join(const char *root, const char *relative, char *out, size_t cap)
{
    size_t n = trimmed_length(root);
    size_t len = 0;

    if (n + 2 + strlen(relative) >= cap)
        return false;
    memcpy(out, root, n);
    len = n;
    /* "." segments are dropped; valid_relative already refused "..". */
    for (const char *p = relative; *p;) {
        size_t seg = strcspn(p, "/\\");

        if (seg > 0 && !(seg == 1 && p[0] == '.')) {
            if (!is_sep(out[len - 1]))
                out[len++] = PROJECT_SEP;
            memcpy(out + len, p, seg);
            len += seg;
        }
        p += seg;
        while (is_sep(*p))
            p++;
    }
    out[len] = '\0';
    return true;
}

void project_folder_name(const char *root, char *out, size_t cap)
{
    size_t n = trimmed_length(root);
    size_t start = n;

    while (start > 0 && !is_sep(root[start - 1]))
        start--;
    if (start == n)
        snprintf(out, cap, "%s", root);
    else
        snprintf(out, cap, "%.*s", (int)(n - start), root + start);
}

/* ---- the prompt text ----------------------------------------------------------- */

typedef struct Text {
    char  *p;
    size_t cap, len;
} Text;

static void add(Text *t, const char *fmt, ...)
{
    va_list args;
    int n;

    if (t->len + 1 >= t->cap)
        return;
    va_start(args, fmt);
    n = vsnprintf(t->p + t->len, t->cap - t->len, fmt, args);
    va_end(args);
    if (n > 0)
        t->len = (size_t)n < t->cap - t->len ? t->len + (size_t)n : t->cap - 1;
}

static void describe_pane(Text *t, const ProjectPane *pane, bool first)
{
    add(t, "%s in %s", first ? "" : pane->split_down ? "    split down," : "    split right,",
        pane->cwd[0] ? pane->cwd : "the project folder");
    if (pane->run[0])
        add(t, ", runs: %s", pane->run);
    add(t, "\n");
}

void project_describe(const ProjectConfig *config, const char *root, const char *sha256_hex,
                      char *out, size_t cap)
{
    Text t = { out, cap, 0 };
    char name[PROJECT_NAME_MAX];

    if (!cap)
        return;
    out[0] = '\0';
    if (config->name[0])
        snprintf(name, sizeof name, "%s", config->name);
    else
        project_folder_name(root, name, sizeof name);
    add(&t, "Folder: %s\nFile: %s (SHA-256 %.12s...)\n\n", root, PROJECT_FILE_NAME, sha256_hex);
    add(&t, "Opens workspace \"%s\"\n", name);
    if (config->theme[0])
        add(&t, "Theme: %s\n", config->theme);
    if (config->env_count) {
        add(&t, "Environment for its panes:\n");
        for (int i = 0; i < config->env_count; i++)
            add(&t, "  %s=%s\n", config->env[i].key, config->env[i].value);
    }
    if (config->tab_count == 0) {
        add(&t, "One tab in the project folder\n");
    } else {
        for (int i = 0; i < config->tab_count; i++) {
            const ProjectTab *tab = &config->tabs[i];

            add(&t, "Tab %d%s%s%s", i + 1, tab->title[0] ? " \"" : "", tab->title,
                tab->title[0] ? "\"" : "");
            for (int k = 0; k < tab->pane_count; k++)
                describe_pane(&t, &tab->panes[k], k == 0);
        }
    }
    if (config->agent_rule_count) {
        add(&t, "\nLets agents run these commands without asking"
                " (a high-risk command still asks):\n");
        for (int i = 0; i < config->agent_rule_count; i++) {
            const ProjectAgentRule *rule = &config->agent_rules[i];

            if (rule->command[0])
                add(&t, "  %d. exactly: %s", i + 1, rule->command);
            else
                add(&t, "  %d. starting with: %s", i + 1, rule->prefix);
            if (rule->agent[0])
                add(&t, " (agent %s)", rule->agent);
            add(&t, " in %s\n", rule->cwd[0] ? rule->cwd : "the project folder");
        }
    }
}

/* ---- trust store ------------------------------------------------------------------ */

static ProjectTrustEntry *find_entry(ProjectTrust *trust, const char *root)
{
    for (int i = 0; i < trust->count; i++)
        if (project_same_path(trust->entries[i].path, root))
            return &trust->entries[i];
    return nullptr;
}

ProjectTrustState project_trust_check(const ProjectTrust *trust, const char *root,
                                      const char *sha256_hex)
{
    const ProjectTrustEntry *own = find_entry((ProjectTrust *)trust, root);

    if (own) {
        switch (own->decision) {
        case PROJECT_NEVER:
            return PROJECT_STATE_DENIED;
        case PROJECT_TRUST_CHILDREN:
            return PROJECT_STATE_TRUSTED;
        case PROJECT_TRUST:
        default:
            return strcmp(own->sha256, sha256_hex) == 0 ? PROJECT_STATE_TRUSTED
                                                       : PROJECT_STATE_CHANGED;
        }
    }
    for (int i = 0; i < trust->count; i++)
        if (trust->entries[i].decision == PROJECT_TRUST_CHILDREN &&
            project_path_inside(root, trust->entries[i].path))
            return PROJECT_STATE_TRUSTED;
    return PROJECT_STATE_UNKNOWN;
}

bool project_trust_set(ProjectTrust *trust, const char *root, const char *sha256_hex,
                       ProjectDecision decision)
{
    ProjectTrustEntry *e = find_entry(trust, root);

    if (strlen(root) >= sizeof e->path || has_control(root))
        return false;
    if (!e) {
        if (trust->count >= PROJECT_TRUST_MAX)
            return false;
        e = &trust->entries[trust->count++];
    }
    memset(e, 0, sizeof *e);
    snprintf(e->path, sizeof e->path, "%s", root);
    snprintf(e->sha256, sizeof e->sha256, "%s", sha256_hex ? sha256_hex : "");
    e->decision = decision;
    return true;
}

bool project_trust_remove(ProjectTrust *trust, const char *root)
{
    ProjectTrustEntry *e = find_entry(trust, root);

    if (!e)
        return false;
    memmove(e, e + 1, (size_t)(trust->entries + trust->count - (e + 1)) * sizeof *e);
    trust->count--;
    return true;
}

static const char *const DECISIONS[] = { "trust", "trust-children", "never" };

bool project_trust_parse(const char *text, size_t length, ProjectTrust *out, char *error,
                         size_t error_cap)
{
    toml_result_t doc;
    toml_datum_t list;
    bool ok = false;

    memset(out, 0, sizeof *out);
    if (error && error_cap)
        error[0] = '\0';
    if (!text || length == 0)
        return true;
    if (length > INT_MAX) {
        fail(error, error_cap, 0, "the trust store is too large");
        return false;
    }
    doc = toml_parse(text, (int)length);
    if (!doc.ok) {
        fail(error, error_cap, 0, "%s", doc.errmsg);
        toml_free(doc);
        return false;
    }
    list = toml_get(doc.toptab, "project");
    if (list.type == TOML_UNKNOWN) {
        ok = true;
        goto done;
    }
    if (list.type != TOML_ARRAY) {
        fail(error, error_cap, list.lineno, "project must be written as [[project]]");
        goto done;
    }
    for (int i = 0; i < list.u.arr.size; i++) {
        toml_datum_t item = list.u.arr.elem[i];
        toml_datum_t path = toml_get(item, "path");
        toml_datum_t hash = toml_get(item, "sha256");
        toml_datum_t decision = toml_get(item, "decision");
        int d = -1;

        if (item.type != TOML_TABLE || path.type != TOML_STRING || decision.type != TOML_STRING) {
            fail(error, error_cap, item.lineno, "each [[project]] needs path and decision");
            goto done;
        }
        for (int k = 0; k < 3; k++)
            if (strcmp(decision.u.s, DECISIONS[k]) == 0)
                d = k;
        if (d < 0 || (d == PROJECT_TRUST && (hash.type != TOML_STRING || hash.u.str.len != 64))) {
            fail(error, error_cap, item.lineno, "unknown decision or missing sha256");
            goto done;
        }
        if (!project_trust_set(out, path.u.s, hash.type == TOML_STRING ? hash.u.s : "",
                               (ProjectDecision)d)) {
            fail(error, error_cap, item.lineno, "invalid project path");
            goto done;
        }
    }
    ok = true;
done:
    toml_free(doc);
    if (!ok)
        memset(out, 0, sizeof *out);
    return ok;
}

/* A TOML basic string: backslash and quote escaped. Paths have no control
 * characters (project_trust_set refuses them). */
static void add_quoted(Text *t, const char *s)
{
    add(t, "\"");
    for (; *s; s++) {
        if (*s == '\\' || *s == '"')
            add(t, "\\%c", *s);
        else
            add(t, "%c", *s);
    }
    add(t, "\"");
}

char *project_trust_format(const ProjectTrust *trust)
{
    size_t cap = 512 + (size_t)trust->count * (PROJECT_PATH_MAX * 2 + 160);
    char *buffer = (char *)malloc(cap);
    Text t = { buffer, cap, 0 };

    if (!buffer)
        return nullptr;
    buffer[0] = '\0';
    add(&t, "# termica: your answers to project trust prompts (.termica.toml).\n"
            "# Delete an entry, or run the revoke_project_trust action in the project,\n"
            "# to be asked again.\n");
    for (int i = 0; i < trust->count; i++) {
        const ProjectTrustEntry *e = &trust->entries[i];

        add(&t, "\n[[project]]\npath = ");
        add_quoted(&t, e->path);
        add(&t, "\ndecision = \"%s\"\n", DECISIONS[e->decision]);
        if (e->sha256[0])
            add(&t, "sha256 = \"%s\"\n", e->sha256);
    }
    return buffer;
}
