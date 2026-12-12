/*
 * termica - shell classification and path quoting. See shell_path.h.
 */

#include "shell_path.h"

#include <string.h>

constexpr size_t SHELL_PATH_SCRATCH = 4096;

static char ascii_lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static bool ends_with_exe(const char *start, const char *end)
{
    return end - start >= 4 && ascii_lower(end[-4]) == '.' &&
           ascii_lower(end[-3]) == 'e' && ascii_lower(end[-2]) == 'x' &&
           ascii_lower(end[-1]) == 'e';
}

/* Does [start, end) end with `suffix`, ignoring ASCII case and treating
 * both slashes alike? */
static bool ends_with_dir(const char *start, const char *end,
                          const char *suffix)
{
    size_t length = strlen(suffix);

    if ((size_t)(end - start) < length)
        return false;
    for (size_t i = 0; i < length; i++) {
        char a = end[(ptrdiff_t)i - (ptrdiff_t)length];
        char b = suffix[i];

        if ((a == '/' || a == '\\') && (b == '/' || b == '\\'))
            continue;
        if (ascii_lower(a) != ascii_lower(b))
            return false;
    }
    return true;
}

ShellKind shell_kind_of(const char *program)
{
    static const struct {
        const char *name;
        ShellKind   kind;
    } NAMES[] = {
        { "pwsh", SHELL_KIND_PWSH },
        { "powershell", SHELL_KIND_WINDOWS_POWERSHELL },
        { "cmd", SHELL_KIND_CMD },
        { "bash", SHELL_KIND_BASH },
        { "zsh", SHELL_KIND_ZSH },
        { "fish", SHELL_KIND_FISH },
        { "sh", SHELL_KIND_SH },
        { "dash", SHELL_KIND_SH },
        { "ksh", SHELL_KIND_SH },
        { "wsl", SHELL_KIND_WSL },
    };
    const char *start;
    const char *end;
    const char *base;
    char name[64];
    size_t length;

    if (!program)
        return SHELL_KIND_UNKNOWN;
    while (*program == ' ')
        program++;
    if (*program == '"') {
        start = program + 1;
        end = strchr(start, '"');
        if (!end)
            end = start + strlen(start);
    } else {
        /* An unquoted Windows path may hold spaces: stop after ".exe" when
         * there is one, else at the first space. */
        start = program;
        end = nullptr;
        for (const char *p = start; *p; p++) {
            if (ends_with_exe(start, p + 1) &&
                (p[1] == '\0' || p[1] == ' ')) {
                end = p + 1;
                break;
            }
        }
        if (!end) {
            end = strchr(start, ' ');
            if (!end)
                end = start + strlen(start);
        }
    }

    base = start;
    for (const char *p = start; p < end; p++) {
        if (*p == '/' || *p == '\\')
            base = p + 1;
    }
    if (ends_with_exe(base, end))
        end -= 4;
    length = (size_t)(end - base);
    if (length == 0 || length >= sizeof name)
        return SHELL_KIND_UNKNOWN;
    for (size_t i = 0; i < length; i++)
        name[i] = ascii_lower(base[i]);
    name[length] = '\0';

    for (size_t i = 0; i < sizeof NAMES / sizeof NAMES[0]; i++) {
        if (strcmp(name, NAMES[i].name) != 0)
            continue;
        /* System32\bash.exe is the WSL launcher, not Git Bash. */
        if (NAMES[i].kind == SHELL_KIND_BASH && base > start &&
            ends_with_dir(start, base, "system32\\"))
            return SHELL_KIND_WSL;
        return NAMES[i].kind;
    }
    return SHELL_KIND_UNKNOWN;
}

/* ------------------------------------------------------------------------- */
/* Quoting                                                                    */
/* ------------------------------------------------------------------------- */

typedef struct Writer {
    char  *out;
    size_t capacity;
    size_t used;
    bool   full;
} Writer;

static void put(Writer *w, const char *text, size_t length)
{
    if (w->full || w->used + length >= w->capacity) {
        w->full = true;
        return;
    }
    memcpy(w->out + w->used, text, length);
    w->used += length;
    w->out[w->used] = '\0';
}

static void put_char(Writer *w, char c)
{
    put(w, &c, 1);
}

/* C0 controls, DEL, and the bidi controls that reorder what is displayed:
 * LRM, RLM, LRE..RLO, LRI..PDI. */
static bool has_hidden_characters(const char *path)
{
    const unsigned char *s = (const unsigned char *)path;

    for (; *s; s++) {
        if (*s < 0x20 || *s == 0x7F)
            return true;
        if (s[0] == 0xE2 && s[1] == 0x80 &&
            (s[2] == 0x8E || s[2] == 0x8F || (s[2] >= 0xAA && s[2] <= 0xAE)))
            return true;
        if (s[0] == 0xE2 && s[1] == 0x81 && s[2] >= 0xA6 && s[2] <= 0xA9)
            return true;
    }
    return false;
}

static bool prefix_nocase(const char *text, const char *prefix)
{
    for (; *prefix; text++, prefix++) {
        if (!*text || ascii_lower(*text) != ascii_lower(*prefix))
            return false;
    }
    return true;
}

static bool is_drive_path(const char *path)
{
    char letter = ascii_lower(path[0]);

    return letter >= 'a' && letter <= 'z' && path[1] == ':' &&
           (path[2] == '\0' || path[2] == '\\' || path[2] == '/');
}

/* Copy `in` with backslashes turned into slashes. */
static void put_slashed(Writer *w, const char *in)
{
    for (; *in; in++)
        put_char(w, *in == '\\' ? '/' : *in);
}

/* A Windows path as WSL sees it: C:\x -> /mnt/c/x and
 * \\wsl$\Distro\x or \\wsl.localhost\Distro\x -> /x. */
static bool map_wsl(const char *path, Writer *w)
{
    if (prefix_nocase(path, "\\\\?\\") && is_drive_path(path + 4))
        path += 4;
    if (is_drive_path(path)) {
        put(w, "/mnt/", 5);
        put_char(w, ascii_lower(path[0]));
        put_slashed(w, path + 2);
        return true;
    }
    if (prefix_nocase(path, "\\\\wsl$\\") ||
        prefix_nocase(path, "\\\\wsl.localhost\\")) {
        const char *distro = strchr(path + 2, '\\') + 1;
        const char *rest = strchr(distro, '\\');

        if (distro[0] == '\0' || distro[0] == '\\')
            return false;
        if (!rest || rest[1] == '\0')
            put_char(w, '/');
        else
            put_slashed(w, rest);
        return true;
    }
    return false;
}

static void quote_posix(Writer *w, const char *s)
{
    put_char(w, '\'');
    for (; *s; s++) {
        if (*s == '\'')
            put(w, "'\\''", 4);
        else
            put_char(w, *s);
    }
    put_char(w, '\'');
}

static void quote_fish(Writer *w, const char *s)
{
    put_char(w, '\'');
    for (; *s; s++) {
        if (*s == '\'' || *s == '\\')
            put_char(w, '\\');
        put_char(w, *s);
    }
    put_char(w, '\'');
}

/* PowerShell treats U+2018..U+201B as single quotes too, so each is doubled
 * like the ASCII one. */
static void quote_powershell(Writer *w, const char *s)
{
    put_char(w, '\'');
    while (*s) {
        const unsigned char *u = (const unsigned char *)s;

        if (*s == '\'') {
            put(w, "''", 2);
            s++;
        } else if (u[0] == 0xE2 && u[1] == 0x80 && u[2] >= 0x98 &&
                   u[2] <= 0x9B) {
            put(w, s, 3);
            put(w, s, 3);
            s += 3;
        } else {
            put_char(w, *s);
            s++;
        }
    }
    put_char(w, '\'');
}

ShellQuoteResult shell_quote_path(ShellKind kind, bool windows_host,
                                  const char *path, char *out,
                                  size_t capacity)
{
    char scratch[SHELL_PATH_SCRATCH];
    Writer mapped = { scratch, sizeof scratch, 0, false };
    Writer w = { out, capacity, 0, false };
    const char *text = path;

    if (!out || capacity == 0)
        return SHELL_QUOTE_TOO_LONG;
    out[0] = '\0';
    if (!path || !path[0])
        return SHELL_QUOTE_UNMAPPABLE;
    if (has_hidden_characters(path))
        return SHELL_QUOTE_CONTROL;
    scratch[0] = '\0';

    switch (kind) {
    case SHELL_KIND_PWSH:
    case SHELL_KIND_WINDOWS_POWERSHELL:
        quote_powershell(&w, text);
        break;
    case SHELL_KIND_WSL:
        if (!windows_host) {
            quote_posix(&w, text);
            break;
        }
        if (!map_wsl(path, &mapped))
            return SHELL_QUOTE_UNMAPPABLE;
        if (mapped.full)
            return SHELL_QUOTE_TOO_LONG;
        quote_posix(&w, scratch);
        break;
    case SHELL_KIND_BASH:
    case SHELL_KIND_ZSH:
    case SHELL_KIND_SH:
    case SHELL_KIND_FISH:
        if (windows_host) {
            /* Git Bash and MSYS read C:/x/y; forward slashes need no
             * escaping inside quotes. */
            put_slashed(&mapped, path);
            if (mapped.full)
                return SHELL_QUOTE_TOO_LONG;
            text = scratch;
        }
        if (kind == SHELL_KIND_FISH)
            quote_fish(&w, text);
        else
            quote_posix(&w, text);
        break;
    case SHELL_KIND_CMD:
    case SHELL_KIND_UNKNOWN:
    default:
        if (!windows_host && kind == SHELL_KIND_UNKNOWN) {
            quote_posix(&w, text);
            break;
        }
        /* Windows names cannot hold '"'; cmd has no way to escape one
         * inside quotes. */
        if (strchr(text, '"'))
            return SHELL_QUOTE_UNMAPPABLE;
        put_char(&w, '"');
        put(&w, text, strlen(text));
        put_char(&w, '"');
        break;
    }
    if (w.full) {
        out[0] = '\0';
        return SHELL_QUOTE_TOO_LONG;
    }
    return SHELL_QUOTE_OK;
}

bool shell_path_parent(const char *path, char *out, size_t capacity)
{
    const char *slash = nullptr;
    size_t length;

    if (!path || !out || capacity == 0)
        return false;
    out[0] = '\0';
    for (const char *p = path; *p; p++) {
        if (*p == '/' || *p == '\\')
            slash = p;
    }
    if (!slash)
        return false;
    length = (size_t)(slash - path);
    /* Keep the separator of a root: "C:\" and "/". */
    if (length == 0 || (length == 2 && path[1] == ':'))
        length++;
    if (length >= capacity)
        return false;
    memcpy(out, path, length);
    out[length] = '\0';
    return true;
}

int shell_format_paths(ShellKind kind, bool windows_host,
                       const char *const *paths, int count, char *out,
                       size_t capacity, int *skipped,
                       ShellQuoteResult *reason)
{
    char quoted[SHELL_PATH_SCRATCH];
    Writer w = { out, capacity, 0, false };
    int written = 0;

    if (skipped)
        *skipped = 0;
    if (reason)
        *reason = SHELL_QUOTE_OK;
    if (!out || capacity == 0)
        return 0;
    out[0] = '\0';
    if (!paths || count <= 0)
        return 0;

    for (int i = 0; i < count; i++) {
        ShellQuoteResult result;
        size_t length;

        if (i >= SHELL_PATH_MAX_DROP) {
            if (skipped)
                *skipped += count - i;
            if (reason)
                *reason = SHELL_QUOTE_TOO_LONG;
            break;
        }
        result = shell_quote_path(kind, windows_host, paths[i], quoted,
                                  sizeof quoted);
        length = strlen(quoted);
        if (result == SHELL_QUOTE_OK && w.used + length + 1 >= capacity)
            result = SHELL_QUOTE_TOO_LONG;
        if (result != SHELL_QUOTE_OK) {
            if (skipped)
                (*skipped)++;
            if (reason)
                *reason = result;
            continue;
        }
        put(&w, quoted, length);
        put_char(&w, ' ');
        written++;
    }
    return written;
}
