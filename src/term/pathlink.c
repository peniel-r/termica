/*
 * termica - file path links (IP-104). See pathlink.h.
 *
 * Strict C23.
 */
#include "pathlink.h"

#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#define PATHLINK_SEP '\\'
#else
#define PATHLINK_SEP '/'
#endif

static bool is_space(char c)
{
    return c == ' ' || c == '\t';
}

static bool is_digit(char c)
{
    return c >= '0' && c <= '9';
}

static bool is_alpha(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static bool is_slash(char c)
{
    return c == '/' || c == '\\';
}

/* A start that only a path has, so a candidate may run across spaces. */
static bool looks_absolute(const char *s, size_t n)
{
    if (n >= 3 && is_alpha(s[0]) && s[1] == ':' && is_slash(s[2]))
        return true;
    if (n >= 1 && s[0] == '/')
        return true;
    if (n >= 2 && s[0] == '~' && is_slash(s[1]))
        return true;
    if (n >= 2 && s[0] == '.' && is_slash(s[1]))
        return true;
    return n >= 3 && s[0] == '.' && s[1] == '.' && is_slash(s[2]);
}

static int parse_number(const char *s, size_t n)
{
    long v = 0;

    if (n == 0 || n > 7)
        return -1;
    for (size_t i = 0; i < n; i++) {
        if (!is_digit(s[i]))
            return -1;
        v = v * 10 + (s[i] - '0');
    }
    return (int)v;
}

/* Split a trailing `:line[:col][:]` or `(line[,col])` off text[begin, end).
 * Returns the end of the path part and sets line/column. */
static size_t split_suffix(const char *text, size_t begin, size_t end, int *line, int *column)
{
    size_t i, a, b;

    *line = *column = 0;
    if (end > begin && text[end - 1] == ':')
        end--;
    if (end > begin && text[end - 1] == ')') {
        /* MSVC: path(12) or path(12,5) */
        i = end - 1;
        while (i > begin && text[i - 1] != '(')
            i--;
        if (i > begin + 1) {
            const char *inner = text + i;
            size_t len = end - 1 - i;
            const char *comma = memchr(inner, ',', len);

            if (comma) {
                int l = parse_number(inner, (size_t)(comma - inner));
                int c = parse_number(comma + 1, len - (size_t)(comma - inner) - 1);

                if (l > 0 && c >= 0) {
                    *line = l;
                    *column = c;
                    return i - 1;
                }
            } else {
                int l = parse_number(inner, len);

                if (l > 0) {
                    *line = l;
                    return i - 1;
                }
            }
        }
    }
    /* :digits at the end, possibly twice. */
    b = end;
    while (b > begin && is_digit(text[b - 1]))
        b--;
    if (b == end || b <= begin + 1 || text[b - 1] != ':')
        return end;
    a = b - 1;   /* the colon before the last number */
    {
        size_t c = a;
        int last = parse_number(text + b, end - b);

        while (c > begin && is_digit(text[c - 1]))
            c--;
        if (c < a && c > begin + 1 && text[c - 1] == ':') {
            int first = parse_number(text + c, a - c);

            if (first > 0 && last >= 0) {
                *line = first;
                *column = last;
                return c - 1;
            }
        }
        if (last > 0) {
            *line = last;
            return a;
        }
    }
    return end;
}

static bool trailing_junk(char c)
{
    return c == '.' || c == ',' || c == ';' || c == '!' || c == '?' || c == '\'' ||
           c == '"' || c == ']' || c == '}' || c == '>' || c == '`';
}

static bool has_open_paren(const char *text, size_t begin, size_t end)
{
    return memchr(text + begin, '(', end - begin) != nullptr;
}

static bool path_text_ok(const char *s, size_t n)
{
    bool non_digit = false;

    if (n == 0 || n >= PATHLINK_PATH_MAX)
        return false;
    for (size_t i = 0; i < n; i++) {
        /* Characters no Windows path has, and that end quoted paths. */
        if ((unsigned char)s[i] < 0x20 || s[i] == 0x7f || s[i] == '"' || s[i] == '<' ||
            s[i] == '>' || s[i] == '|' || s[i] == '*' || s[i] == '?')
            return false;
#ifdef _WIN32
        /* A colon only follows a drive letter. */
        if (s[i] == ':' && i != 1)
            return false;
#endif
        non_digit = non_digit || !is_digit(s[i]);
    }
    if (!non_digit)
        return false;
    /* URLs belong to the hyperlink detector. */
    for (size_t i = 0; i + 2 < n; i++)
        if (s[i] == ':' && s[i + 1] == '/' && s[i + 2] == '/')
            return false;
    return true;
}

static int add_candidate(PathLinkCandidate *out, int count, int max, const char *text,
                         size_t begin, size_t path_end, size_t end, int line, int column)
{
    size_t n = path_end - begin;

    if (count >= max || !path_text_ok(text + begin, n))
        return count;
    for (int i = 0; i < count; i++)
        if (strlen(out[i].path) == n && memcmp(out[i].path, text + begin, n) == 0 &&
            out[i].line == line && out[i].column == column)
            return count;
    out[count].begin = begin;
    out[count].end = end;
    memcpy(out[count].path, text + begin, n);
    out[count].path[n] = '\0';
    out[count].line = line;
    out[count].column = column;
    return count + 1;
}

/* A candidate over text[begin, raw_end): trim punctuation, split the suffix. */
static int add_range(PathLinkCandidate *out, int count, int max, const char *text,
                     size_t begin, size_t raw_end, size_t hover)
{
    size_t end = raw_end;
    size_t path_end;
    int line, column;

    for (int guard = 0; guard < 4 && end > begin; guard++) {
        char c = text[end - 1];

        if (trailing_junk(c))
            end--;
        else if (c == ')' && !has_open_paren(text, begin, end - 1))
            end--;
        else
            break;
    }
    if (end <= begin || hover < begin || hover >= raw_end)
        return count;
    path_end = split_suffix(text, begin, end, &line, &column);
    /* A trailing ':' left by "path: message" is not part of the path. */
    while (path_end > begin && (text[path_end - 1] == ':' || trailing_junk(text[path_end - 1])))
        path_end--;
    if (path_end <= begin)
        return count;
    if (path_end == 2 && is_alpha(text[begin]) && text[begin + 1] == ':')
        return count;
    return add_candidate(out, count, max, text, begin, path_end, end, line, column);
}

/* "path" or 'path' around the hover, with a suffix after the quote. */
static int add_quoted(PathLinkCandidate *out, int count, int max, const char *text,
                      size_t length, size_t hover)
{
    static const char quotes[] = { '"', '\'' };

    for (size_t q = 0; q < sizeof quotes; q++) {
        size_t open = hover + 1, close = hover, end;
        int line = 0, column = 0;

        while (open > 0 && text[open - 1] != quotes[q])
            open--;
        if (open == 0)
            continue;
        while (close < length && text[close] != quotes[q])
            close++;
        if (close >= length || close <= open || hover < open - 1 || hover > close)
            continue;
        end = close + 1;
        /* , line N (Python) */
        if (end + 7 < length && memcmp(text + end, ", line ", 7) == 0) {
            size_t d = end + 7;

            while (d < length && is_digit(text[d]))
                d++;
            line = parse_number(text + end + 7, d - end - 7);
            if (line > 0)
                end = d;
            else
                line = 0;
        } else if (end < length && (text[end] == ':' || text[end] == '(')) {
            size_t d = end + 1;

            while (d < length && (is_digit(text[d]) || text[d] == ':' || text[d] == ',' ||
                                  text[d] == ')'))
                d++;
            /* split_suffix needs a path before the suffix: put "x" there. */
            {
                int l = 0, c = 0;
                char buf[32];
                size_t n = d - end;

                if (n < sizeof buf - 2) {
                    buf[0] = 'x';
                    memcpy(buf + 1, text + end, n);
                    buf[n + 1] = '\0';
                    if (split_suffix(buf, 0, n + 1, &l, &c) == 1 && l > 0) {
                        line = l;
                        column = c;
                        end = d;
                    } else {
                        line = column = 0;
                    }
                }
            }
        }
        count = add_candidate(out, count, max, text, open, close, end, line, column);
    }
    return count;
}

static bool start_delimiter(char c)
{
    return c == '=' || c == '(' || c == '[' || c == '{' || c == ',' || c == '"' ||
           c == '\'' || c == '<' || c == '`';
}

typedef struct Word {
    size_t begin, end;
} Word;

int pathlink_candidates(const char *text, size_t length, size_t hover,
                        PathLinkCandidate *out, int max)
{
    Word words[256];
    int word_count = 0, wl = -1, wr = -1, count = 0;

    if (!text || !out || max <= 0 || hover >= length)
        return 0;
    if ((unsigned char)text[hover] < 0x20)
        return 0;

    count = add_quoted(out, count, max, text, length, hover);

    for (size_t i = 0; i < length && word_count < (int)(sizeof words / sizeof words[0]);) {
        while (i < length && is_space(text[i]))
            i++;
        if (i >= length)
            break;
        words[word_count].begin = i;
        while (i < length && !is_space(text[i]) && (unsigned char)text[i] >= 0x20)
            i++;
        words[word_count].end = i;
        if (words[word_count].end > words[word_count].begin)
            word_count++;
        while (i < length && (unsigned char)text[i] < 0x20)
            i++;
    }
    for (int w = 0; w < word_count; w++) {
        if (hover >= words[w].begin && hover < words[w].end)
            wl = wr = w;
        else if (words[w].end <= hover)
            wl = w;
        else if (wr < 0 && words[w].begin > hover)
            wr = w;
    }
    if (wl < 0 || wr < 0)
        return count;
    if (wl != wr && !(hover >= words[wl].end && hover < words[wr].begin))
        return count;

    /* Longest spans first: wider word ranges, then inner starts. */
    for (int span = 6; span >= 0; span--) {
        for (int sw = wl - 3 < 0 ? 0 : wl - 3; sw <= wl; sw++) {
            int ew = sw + span;
            size_t starts[6];
            int start_count = 0;

            if (ew < wr || ew >= word_count || ew > wr + 3)
                continue;
            starts[start_count++] = words[sw].begin;
            for (size_t p = words[sw].begin + 1;
                 p < words[sw].end && start_count < 6; p++)
                if (start_delimiter(text[p - 1]) && (sw < wl || p <= hover))
                    starts[start_count++] = p;
            for (int s = 0; s < start_count; s++) {
                size_t begin = starts[s];

                if ((sw != ew || wl != wr) &&
                    !looks_absolute(text + begin, words[sw].end - begin))
                    continue;
                count = add_range(out, count, max, text, begin, words[ew].end, hover);
            }
        }
    }

    /* Longest path first; equal lengths keep their order (quoted first). */
    for (int i = 1; i < count; i++) {
        PathLinkCandidate tmp = out[i];
        size_t n = strlen(tmp.path);
        int j = i;

        while (j > 0 && strlen(out[j - 1].path) < n) {
            out[j] = out[j - 1];
            j--;
        }
        out[j] = tmp;
    }
    return count;
}

PathLinkVerdict pathlink_check(const char *path)
{
    if (!path || !path[0])
        return PATHLINK_DENY_EMPTY;
    for (const char *p = path; *p; p++)
        if ((unsigned char)*p < 0x20 || *p == 0x7f)
            return PATHLINK_DENY_CONTROL;
    if (is_slash(path[0]) && is_slash(path[1]))
        return PATHLINK_DENY_NETWORK;
    if (path[0] == '\\' && path[1] == '?' && path[2] == '?' && path[3] == '\\')
        return PATHLINK_DENY_NETWORK;
    return PATHLINK_OK;
}

bool pathlink_resolve(const char *path, const char *cwd, const char *home,
                      char *out, size_t cap)
{
    int n;

    if (!path || !out || cap == 0 || pathlink_check(path) != PATHLINK_OK)
        return false;
    if (path[0] == '~' && (path[1] == '\0' || is_slash(path[1]))) {
        if (!home || !home[0])
            return false;
        n = snprintf(out, cap, "%s%s", home, path + 1);
    }
#ifdef _WIN32
    else if (is_alpha(path[0]) && path[1] == ':' && is_slash(path[2])) {
        n = snprintf(out, cap, "%s", path);
    } else if (is_slash(path[0])) {
        /* Root of the current folder's drive. */
        if (!cwd || !is_alpha(cwd[0]) || cwd[1] != ':')
            return false;
        n = snprintf(out, cap, "%c:%s", cwd[0], path);
    }
#else
    else if (path[0] == '/') {
        n = snprintf(out, cap, "%s", path);
    }
#endif
    else {
        size_t len;

        if (!cwd || !cwd[0])
            return false;
        len = strlen(cwd);
        n = snprintf(out, cap, "%s%s%s", cwd,
                     len && is_slash(cwd[len - 1]) ? "" : (PATHLINK_SEP == '\\' ? "\\" : "/"),
                     path[0] == '.' && is_slash(path[1]) ? path + 2 : path);
    }
    if (n < 0 || (size_t)n >= cap)
        return false;
#ifdef _WIN32
    for (char *p = out; *p; p++)
        if (*p == '/')
            *p = '\\';
#endif
    return pathlink_check(out) == PATHLINK_OK;
}

bool pathlink_is_executable(const char *path)
{
    static const char *const EXT[] = {
        "exe", "com", "bat", "cmd", "ps1", "psm1", "psd1", "vbs", "vbe", "js", "jse",
        "wsf", "wsh", "msi", "msp", "msc", "scr", "lnk", "pif", "cpl", "hta", "jar",
        "reg", "url", "appref-ms", "application", "gadget", "inf", "scf", "sh",
        "app", "command",
    };
    const char *dot, *base;

    if (!path)
        return false;
    base = path;
    for (const char *p = path; *p; p++)
        if (is_slash(*p))
            base = p + 1;
    /* Windows ignores trailing dots and spaces: "x.exe." runs x.exe. */
    {
        char name[PATHLINK_PATH_MAX], ext[16];
        size_t len = strlen(base), n = 0;

        if (len >= sizeof name)
            return false;
        memcpy(name, base, len + 1);
        while (len > 0 && (name[len - 1] == '.' || name[len - 1] == ' '))
            name[--len] = '\0';
        dot = strrchr(name, '.');
        if (!dot || strlen(dot + 1) >= sizeof ext)
            return false;
        for (const char *p = dot + 1; *p; p++)
            ext[n++] = (*p >= 'A' && *p <= 'Z') ? (char)(*p + 32) : *p;
        ext[n] = '\0';
        for (size_t i = 0; i < sizeof EXT / sizeof EXT[0]; i++)
            if (strcmp(ext, EXT[i]) == 0)
                return true;
    }
    return false;
}

int pathlink_expand_argv(const char (*tmpl)[256], int count, const char *path,
                         int line, int column, char (*out)[PATHLINK_PATH_MAX + 64],
                         int max)
{
    char line_text[16], column_text[16];

    snprintf(line_text, sizeof line_text, "%d", line > 0 ? line : 1);
    snprintf(column_text, sizeof column_text, "%d", column > 0 ? column : 1);
    if (count > max)
        return 0;
    for (int i = 0; i < count; i++) {
        const char *src = tmpl[i];
        size_t n = 0;
        size_t cap = sizeof out[0];

        while (*src) {
            const char *value = nullptr;
            size_t skip = 0;

            if (strncmp(src, "{path}", 6) == 0) {
                value = path;
                skip = 6;
            } else if (strncmp(src, "{line}", 6) == 0) {
                value = line_text;
                skip = 6;
            } else if (strncmp(src, "{column}", 8) == 0) {
                value = column_text;
                skip = 8;
            }
            if (value) {
                size_t len = strlen(value);

                if (n + len >= cap)
                    return 0;
                memcpy(out[i] + n, value, len);
                n += len;
                src += skip;
            } else {
                if (n + 1 >= cap)
                    return 0;
                out[i][n++] = *src++;
            }
        }
        out[i][n] = '\0';
    }
    return count;
}
