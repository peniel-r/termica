/* termica - read the hosts in ~/.ssh/config. See ssh_config.h. */
#include "ssh_config.h"

#include <SDL3/SDL.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool ssh_host_valid(const char *host)
{
    size_t n = host ? strlen(host) : 0;
    if (n == 0 || n >= SSH_HOST_NAME_MAX || host[0] == '-')
        return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)host[i];
        if (c <= ' ' || c == 0x7f || c == '"' || c == '\'' || c == '`' || c == ';' ||
            c == '&' || c == '|' || c == '<' || c == '>' || c == '$' || c == '\\')
            return false;
    }
    return true;
}

/* Next word of a line: quoted with "..." or up to whitespace / '='. */
static const char *word(const char *p, const char *end, char *out, size_t cap, bool is_key)
{
    size_t n = 0;
    while (p < end && (*p == ' ' || *p == '\t'))
        p++;
    if (p < end && *p == '"') {
        p++;
        while (p < end && *p != '"') {
            if (n + 1 < cap)
                out[n++] = *p;
            p++;
        }
        if (p < end)
            p++;
    } else {
        while (p < end && *p != ' ' && *p != '\t' && !(is_key && *p == '=')) {
            if (n + 1 < cap)
                out[n++] = *p;
            p++;
        }
    }
    out[n] = '\0';
    while (p < end && (*p == ' ' || *p == '\t'))
        p++;
    if (is_key && p < end && *p == '=') {
        p++;
        while (p < end && (*p == ' ' || *p == '\t'))
            p++;
    }
    return p;
}

static SshHost *find(SshHosts *out, const char *alias)
{
    for (int i = 0; i < out->count; i++)
        if (strcmp(out->hosts[i].alias, alias) == 0)
            return &out->hosts[i];
    return NULL;
}

void ssh_config_parse(const char *text, size_t length, SshHosts *out,
                      SshIncludeFn include, int depth, void *ctx)
{
    const char *p = text, *end = text + length;
    /* The hosts the current block applies to (indexes into out). */
    int current[16];
    int ncurrent = 0;
    bool in_match = false;

    while (p < end) {
        const char *eol = memchr(p, '\n', (size_t)(end - p));
        const char *line_end = eol ? eol : end;
        char key[64], value[512];
        const char *q;

        if (line_end > p && line_end[-1] == '\r')
            line_end--;
        q = word(p, line_end, key, sizeof key, true);
        p = eol ? eol + 1 : end;
        if (!key[0] || key[0] == '#')
            continue;
        if (!SDL_strcasecmp(key, "Host")) {
            ncurrent = 0;
            in_match = false;
            while (q < line_end) {
                q = word(q, line_end, value, sizeof value, false);
                if (!value[0] || strpbrk(value, "*?!") || !ssh_host_valid(value))
                    continue;
                SshHost *h = find(out, value);
                if (!h && out->count < SSH_HOSTS_MAX) {
                    h = &out->hosts[out->count++];
                    memset(h, 0, sizeof *h);
                    snprintf(h->alias, sizeof h->alias, "%s", value);
                }
                if (h && ncurrent < 16)
                    current[ncurrent++] = (int)(h - out->hosts);
            }
            continue;
        }
        if (!SDL_strcasecmp(key, "Match")) {
            ncurrent = 0;
            in_match = true;
            continue;
        }
        if (!SDL_strcasecmp(key, "Include")) {
            while (include && q < line_end) {
                q = word(q, line_end, value, sizeof value, false);
                if (value[0])
                    include(value, out, depth + 1, ctx);
            }
            continue;
        }
        if (in_match)
            continue;
        (void)word(q, line_end, value, sizeof value, false);
        /* ssh uses the first value it sees for each key. */
        for (int i = 0; i < ncurrent; i++) {
            SshHost *h = &out->hosts[current[i]];
            if (!SDL_strcasecmp(key, "HostName") && !h->hostname[0])
                snprintf(h->hostname, sizeof h->hostname, "%s", value);
            else if (!SDL_strcasecmp(key, "User") && !h->user[0])
                snprintf(h->user, sizeof h->user, "%s", value);
            else if (!SDL_strcasecmp(key, "Port") && !h->port)
                h->port = atoi(value);
        }
    }
}

typedef struct LoadCtx {
    char ssh_dir[1024];
} LoadCtx;

static void load_file(const char *path, SshHosts *out, int depth, LoadCtx *ctx);

static void include_cb(const char *arg, SshHosts *out, int depth, void *userdata)
{
    LoadCtx *ctx = userdata;
    char path[1200], dir[1200];
    const char *slash, *pattern;

    if (depth > 4)
        return;
    if (arg[0] == '~')
        snprintf(path, sizeof path, "%s/..%s", ctx->ssh_dir, arg + 1);
    else if (arg[0] == '/' || arg[0] == '\\' || (arg[0] && arg[1] == ':'))
        snprintf(path, sizeof path, "%s", arg);
    else
        snprintf(path, sizeof path, "%s/%s", ctx->ssh_dir, arg);
    if (!strchr(path, '*')) {
        load_file(path, out, depth, ctx);
        return;
    }
    slash = strrchr(path, '/');
    if (!slash || strchr(path, '\\') > slash)
        slash = strrchr(path, '\\');
    if (!slash)
        return;
    snprintf(dir, sizeof dir, "%.*s", (int)(slash - path), path);
    pattern = slash + 1;
    if (strchr(dir, '*'))
        return;                       /* only the file name may have a wildcard */
    {
        int n = 0;
        char **items = SDL_GlobDirectory(dir, pattern, 0, &n);
        for (int i = 0; items && i < n; i++) {
            char full[1400];
            if (strchr(items[i], '/') || strchr(items[i], '\\'))
                continue;
            snprintf(full, sizeof full, "%s/%s", dir, items[i]);
            load_file(full, out, depth, ctx);
        }
        SDL_free(items);
    }
}

static void load_file(const char *path, SshHosts *out, int depth, LoadCtx *ctx)
{
    size_t len = 0;
    char *text = SDL_LoadFile(path, &len);
    if (!text)
        return;
    if (len <= 1024 * 1024)
        ssh_config_parse(text, len, out, include_cb, depth, ctx);
    SDL_free(text);
}

void ssh_config_load(const char *path, SshHosts *out)
{
    LoadCtx ctx;
    char file[1100];
#ifdef _WIN32
    const char *home = SDL_getenv("USERPROFILE");
#else
    const char *home = SDL_getenv("HOME");
#endif

    out->count = 0;
    snprintf(ctx.ssh_dir, sizeof ctx.ssh_dir, "%s/.ssh", home ? home : ".");
    if (path && path[0]) {
        const char *slash = strrchr(path, '/');
        const char *bslash = strrchr(path, '\\');
        if (bslash > slash)
            slash = bslash;
        if (slash)
            snprintf(ctx.ssh_dir, sizeof ctx.ssh_dir, "%.*s", (int)(slash - path), path);
        snprintf(file, sizeof file, "%s", path);
    } else {
        snprintf(file, sizeof file, "%s/config", ctx.ssh_dir);
    }
    load_file(file, out, 0, &ctx);
}

/* ---- self-test ----------------------------------------------------------- */

static int failures;

static void check(bool ok, const char *what)
{
    printf("%s  ssh config: %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        failures++;
}

static void fake_include(const char *arg, SshHosts *out, int depth, void *ctx)
{
    (void)ctx;
    if (!strcmp(arg, "extra.conf")) {
        const char *t = "Host included\n  HostName inc.example.com\n";
        ssh_config_parse(t, strlen(t), out, fake_include, depth, ctx);
    }
}

int ssh_config_selftest(void)
{
    const char *text =
        "# comment\r\n"
        "Host web web-alias\r\n"
        "    HostName web.example.com\r\n"
        "    User deploy\r\n"
        "    Port 2222\r\n"
        "    User ignored\r\n"
        "Host *.internal !bastion gate*\n"
        "    User nobody\n"
        "Host db\n"
        "  HostName=db.example.com\n"
        "Match host db exec \"true\"\n"
        "  User matched\n"
        "Host \"quoted\"\n"
        "  hostname q.example.com\n"
        "Include extra.conf\n"
        "Host -oProxyCommand=evil\n"
        "Host web\n"
        "  HostName later.example.com\n";
    SshHosts *hosts = calloc(1, sizeof *hosts);
    SshHost *h;

    failures = 0;
    if (!hosts)
        return 1;
    ssh_config_parse(text, strlen(text), hosts, fake_include, 0, NULL);
    check(hosts->count == 5, "concrete aliases are listed; patterns and option-like names are not");
    h = find(hosts, "web");
    check(h && !strcmp(h->hostname, "web.example.com") && !strcmp(h->user, "deploy") && h->port == 2222,
          "HostName, User and Port apply, the first value wins (CRLF lines too)");
    h = find(hosts, "web-alias");
    check(h && !strcmp(h->user, "deploy"), "every alias on a Host line gets the block");
    h = find(hosts, "db");
    check(h && !strcmp(h->hostname, "db.example.com") && !h->user[0], "key=value works; Match blocks are skipped");
    check(find(hosts, "quoted") && !strcmp(find(hosts, "quoted")->hostname, "q.example.com"),
          "quoted names and lower-case keys");
    check(find(hosts, "included") != NULL, "Include is followed");
    check(ssh_host_valid("user@host.example") && !ssh_host_valid("-oProxyCommand=x") &&
          !ssh_host_valid("a b") && !ssh_host_valid("a;b") && !ssh_host_valid(""),
          "host arguments cannot be options or carry shell characters");
    free(hosts);
    return failures;
}
