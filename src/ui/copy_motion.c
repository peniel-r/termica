/*
 * termica - copy mode motions and hint labels (IP-105). See copy_motion.h.
 *
 * Strict C23.
 */
#include "copy_motion.h"

#include <string.h>

/* ---- motions ------------------------------------------------------------- */

typedef struct RowCache {
    const CopyGrid *g;
    uint64_t        y;
    bool            valid;
    int             count;
    uint32_t        cells[COPY_MAX_COLUMNS];
} RowCache;

static const uint32_t *row_cells(RowCache *rc, uint64_t y, int *count)
{
    if (!rc->valid || rc->y != y) {
        int max = rc->g->columns < COPY_MAX_COLUMNS ? rc->g->columns : COPY_MAX_COLUMNS;

        rc->count = rc->g->row(rc->g->ctx, y, rc->cells, max);
        if (rc->count < 0)
            rc->count = 0;
        rc->y = y;
        rc->valid = true;
    }
    *count = rc->count;
    return rc->cells;
}

/* 0 blank, 1 word, 2 punctuation. Past the end of a row is blank. */
static int cell_class(RowCache *rc, uint64_t y, int x)
{
    int count;
    const uint32_t *cells = row_cells(rc, y, &count);
    uint32_t cp;

    if (x < 0 || x >= count)
        return 0;
    cp = cells[x];
    if (cp == 0 || cp == ' ' || cp == '\t')
        return 0;
    if ((cp >= '0' && cp <= '9') || (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z') ||
        cp == '_' || cp >= 0x80)
        return 1;
    return 2;
}

static int last_column(const CopyGrid *g)
{
    return g->columns > 0 ? g->columns - 1 : 0;
}

/* Step through cells in reading order; false at either end of the screen. */
static bool step_forward(const CopyGrid *g, CopyCursor *c)
{
    if (c->x < last_column(g)) {
        c->x++;
        return true;
    }
    if (c->y + 1 >= g->total)
        return false;
    c->y++;
    c->x = 0;
    return true;
}

static bool step_back(const CopyGrid *g, CopyCursor *c)
{
    if (c->x > 0) {
        c->x--;
        return true;
    }
    if (c->y == 0)
        return false;
    c->y--;
    c->x = last_column(g);
    return true;
}

static int line_end(RowCache *rc, uint64_t y)
{
    int count;
    const uint32_t *cells = row_cells(rc, y, &count);

    while (count > 0 && (cells[count - 1] == 0 || cells[count - 1] == ' '))
        count--;
    return count > 0 ? count - 1 : 0;
}

static int first_nonblank(RowCache *rc, uint64_t y)
{
    int count;
    const uint32_t *cells = row_cells(rc, y, &count);

    for (int x = 0; x < count; x++)
        if (cells[x] != 0 && cells[x] != ' ' && cells[x] != '\t')
            return x;
    return 0;
}

static void word_next(const CopyGrid *g, RowCache *rc, CopyCursor *c)
{
    CopyCursor p = *c;
    int cls = cell_class(rc, p.y, p.x);
    uint64_t row = p.y;

    /* Off the current word... */
    if (cls != 0)
        while (cell_class(rc, p.y, p.x) == cls && p.y == row && step_forward(g, &p)) {}
    /* ...then over blanks (row ends count as blanks). */
    while (cell_class(rc, p.y, p.x) == 0)
        if (!step_forward(g, &p))
            return;
    *c = p;
}

static void word_prev(const CopyGrid *g, RowCache *rc, CopyCursor *c)
{
    CopyCursor p = *c;
    int cls;

    if (!step_back(g, &p))
        return;
    while (cell_class(rc, p.y, p.x) == 0)
        if (!step_back(g, &p))
            return;
    cls = cell_class(rc, p.y, p.x);
    for (;;) {
        CopyCursor q = p;

        if (!step_back(g, &q) || q.y != p.y || cell_class(rc, q.y, q.x) != cls)
            break;
        p = q;
    }
    *c = p;
}

static void word_end(const CopyGrid *g, RowCache *rc, CopyCursor *c)
{
    CopyCursor p = *c;
    int cls;

    if (!step_forward(g, &p))
        return;
    while (cell_class(rc, p.y, p.x) == 0)
        if (!step_forward(g, &p))
            return;
    cls = cell_class(rc, p.y, p.x);
    for (;;) {
        CopyCursor q = p;

        if (!step_forward(g, &q) || q.y != p.y || cell_class(rc, q.y, q.x) != cls)
            break;
        p = q;
    }
    *c = p;
}

static uint64_t clamp_row(const CopyGrid *g, int64_t y)
{
    if (y < 0)
        return 0;
    if (g->total == 0)
        return 0;
    if ((uint64_t)y >= g->total)
        return g->total - 1;
    return (uint64_t)y;
}

void copy_motion(const CopyGrid *g, CopyCursor *c, CopyMotion m, int count)
{
    RowCache rc_storage;
    RowCache *rc = &rc_storage;
    int half = g->rows / 2 > 0 ? g->rows / 2 : 1;

    if (!g || !c || g->columns <= 0 || g->total == 0)
        return;
    rc->g = g;
    rc->valid = false;
    if (count < 1)
        count = 1;
    for (int i = 0; i < count; i++) {
        switch (m) {
        case COPY_LEFT:  if (c->x > 0) c->x--; break;
        case COPY_RIGHT: if (c->x < last_column(g)) c->x++; break;
        case COPY_UP:    if (c->y > 0) c->y--; break;
        case COPY_DOWN:  if (c->y + 1 < g->total) c->y++; break;
        case COPY_WORD_NEXT: word_next(g, rc, c); break;
        case COPY_WORD_PREV: word_prev(g, rc, c); break;
        case COPY_WORD_END:  word_end(g, rc, c); break;
        case COPY_LINE_START: c->x = 0; break;
        case COPY_LINE_FIRST_NONBLANK: c->x = first_nonblank(rc, c->y); break;
        case COPY_LINE_END: c->x = line_end(rc, c->y); break;
        case COPY_TOP:
            c->y = 0;
            c->x = first_nonblank(rc, c->y);
            break;
        case COPY_BOTTOM:
            c->y = g->total - 1;
            c->x = first_nonblank(rc, c->y);
            break;
        case COPY_VIEW_TOP:    c->y = clamp_row(g, (int64_t)g->top); break;
        case COPY_VIEW_MIDDLE: c->y = clamp_row(g, (int64_t)g->top + (g->rows - 1) / 2); break;
        case COPY_VIEW_BOTTOM: c->y = clamp_row(g, (int64_t)g->top + g->rows - 1); break;
        case COPY_HALF_UP:     c->y = clamp_row(g, (int64_t)c->y - half); break;
        case COPY_HALF_DOWN:   c->y = clamp_row(g, (int64_t)c->y + half); break;
        }
    }
    if (c->x > last_column(g))
        c->x = last_column(g);
}

uint64_t copy_follow(const CopyGrid *g, const CopyCursor *c)
{
    uint64_t top = g->top;
    uint64_t max_top = g->total > (uint64_t)g->rows ? g->total - (uint64_t)g->rows : 0;

    if (c->y < top)
        top = c->y;
    else if (g->rows > 0 && c->y >= top + (uint64_t)g->rows)
        top = c->y - (uint64_t)g->rows + 1;
    return top > max_top ? max_top : top;
}

/* ---- hints --------------------------------------------------------------- */

static bool is_hex(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static bool is_alnum(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static bool is_space(char c)
{
    return c == ' ' || c == '\t' || (unsigned char)c < 0x20;
}

static bool lead_junk(char c)
{
    return c == '(' || c == '[' || c == '{' || c == '<' || c == '"' || c == '\'' || c == '`';
}

static bool tail_junk(char c)
{
    return c == '.' || c == ',' || c == ';' || c == ':' || c == '!' || c == '?' || c == ')' ||
           c == ']' || c == '}' || c == '>' || c == '"' || c == '\'' || c == '`';
}

static bool full_uuid(const char *s, size_t n)
{
    static const int groups[] = { 8, 4, 4, 4, 12 };
    size_t i = 0;

    if (n != 36)
        return false;
    for (int g = 0; g < 5; g++) {
        for (int k = 0; k < groups[g]; k++, i++)
            if (!is_hex(s[i]))
                return false;
        if (g < 4 && s[i++] != '-')
            return false;
    }
    return true;
}

static bool full_hash(const char *s, size_t n)
{
    bool digit = false, letter = false;

    if (n < 7 || n > 40)
        return false;
    for (size_t i = 0; i < n; i++) {
        if (s[i] >= '0' && s[i] <= '9')
            digit = true;
        else if (s[i] >= 'a' && s[i] <= 'f')
            letter = true;
        else
            return false;
    }
    return digit && letter;
}

static bool full_ip(const char *s, size_t n)
{
    size_t i = 0;

    for (int part = 0; part < 4; part++) {
        int value = 0, digits = 0;

        while (i < n && s[i] >= '0' && s[i] <= '9' && digits < 4) {
            value = value * 10 + (s[i] - '0');
            digits++;
            i++;
        }
        if (digits == 0 || digits > 3 || value > 255)
            return false;
        if (part < 3) {
            if (i >= n || s[i] != '.')
                return false;
            i++;
        }
    }
    if (i < n && s[i] == ':') {
        size_t port = ++i;

        while (i < n && s[i] >= '0' && s[i] <= '9')
            i++;
        if (i == port || i - port > 5)
            return false;
    }
    return i == n;
}

static bool looks_path(const char *s, size_t n)
{
    bool alnum = false;

    for (size_t i = 0; i < n; i++)
        alnum = alnum || is_alnum(s[i]);
    if (!alnum)
        return false;
    if (memchr(s, '/', n) || memchr(s, '\\', n))
        return n >= 2;
    /* name.ext:line */
    {
        const char *colon = memchr(s, ':', n);
        const char *dot = memchr(s, '.', n);

        return colon && dot && dot < colon && colon + 1 < s + n &&
               colon[1] >= '0' && colon[1] <= '9';
    }
}

static size_t url_start(const char *s, size_t n)
{
    static const char *const schemes[] = { "https://", "http://", "file://" };

    for (size_t i = 0; i < n; i++)
        for (size_t k = 0; k < sizeof schemes / sizeof schemes[0]; k++) {
            size_t len = strlen(schemes[k]);

            if (n - i > len && strncmp(s + i, schemes[k], len) == 0 &&
                (i == 0 || !is_alnum(s[i - 1])))
                return i;
        }
    return n;
}

int hints_scan(const char *text, size_t length, HintMatch *out, int max)
{
    int count = 0;
    size_t i = 0;

    while (i < length && count < max) {
        size_t begin, end, core_begin, core_end, u;

        while (i < length && is_space(text[i]))
            i++;
        if (i >= length)
            break;
        begin = i;
        while (i < length && !is_space(text[i]))
            i++;
        end = i;

        core_begin = begin;
        while (core_begin < end && lead_junk(text[core_begin]))
            core_begin++;
        u = url_start(text + core_begin, end - core_begin);
        if (u < end - core_begin) {
            size_t url_end = end;
            int parens = 0;

            core_begin += u;
            for (size_t k = core_begin; k < url_end; k++) {
                if (text[k] == '(')
                    parens++;
                else if (text[k] == ')' && parens-- == 0) {
                    url_end = k;
                    break;
                }
            }
            while (url_end > core_begin && tail_junk(text[url_end - 1]) &&
                   text[url_end - 1] != ')')
                url_end--;
            out[count++] = (HintMatch){ core_begin, url_end, HINT_URL };
            continue;
        }
        core_end = end;
        while (core_end > core_begin && tail_junk(text[core_end - 1]))
            core_end--;
        if (core_end <= core_begin)
            continue;
        {
            const char *s = text + core_begin;
            size_t n = core_end - core_begin;
            HintKind kind;

            if (full_uuid(s, n))
                kind = HINT_UUID;
            else if (full_ip(s, n))
                kind = HINT_IP;
            else if (full_hash(s, n))
                kind = HINT_HASH;
            else if (looks_path(s, n))
                kind = HINT_PATH;
            else
                continue;
            out[count++] = (HintMatch){ core_begin, core_end, kind };
        }
    }
    return count;
}

int hints_labels(int count, char (*out)[4])
{
    static const char keys[] = "asdfjklgh";
    const int k = (int)(sizeof keys - 1);
    int len = count <= k ? 1 : count <= k * k ? 2 : 3;

    for (int i = 0; i < count; i++) {
        int v = i;

        for (int p = len - 1; p >= 0; p--) {
            out[i][p] = keys[v % k];
            v /= k;
        }
        out[i][len] = '\0';
    }
    return len;
}
