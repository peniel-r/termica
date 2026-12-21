/* termica - accessibility model (IP-301). See a11y.h. */
#include "a11y.h"

#include "settings.h"
#include "window.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool a11y_effective(uint8_t setting, bool system_value)
{
    return setting == A11Y_ON || (setting == A11Y_AUTO && system_value);
}

void a11y_apply_reduced_motion(Settings *s)
{
    if (!s)
        return;
    s->cursor_fx = false;
    s->cursor_smooth_blink = false;
    s->cursor_vfx_mode = SETTINGS_CURSOR_VFX_NONE;
    s->program_status_marquee = false;
    if (window_backdrop_is_glass((WindowBackdrop)s->backdrop))
        s->backdrop = WINDOW_BACKDROP_MICA;
}

static ColorRgb rgb(uint8_t r, uint8_t g, uint8_t b)
{
    return (ColorRgb){ r, g, b };
}

static bool is_dark(ColorRgb c)
{
    return (299 * c.r + 587 * c.g + 114 * c.b) / 1000 < 128;
}

void a11y_high_contrast_scheme(ColorScheme *out, const A11ySystemColors *sys)
{
    /* Saturated colours for a dark background, deep ones for a light one;
     * both keep at least 4.5:1 against the background they are for. */
    static const ColorRgb on_dark[16] = {
        { 0, 0, 0 },       { 255, 96, 96 },  { 0, 255, 0 },     { 255, 255, 0 },
        { 96, 160, 255 },  { 255, 96, 255 }, { 0, 255, 255 },   { 255, 255, 255 },
        { 192, 192, 192 }, { 255, 128, 128 },{ 128, 255, 128 }, { 255, 255, 128 },
        { 144, 192, 255 }, { 255, 144, 255 },{ 128, 255, 255 }, { 255, 255, 255 },
    };
    static const ColorRgb on_light[16] = {
        { 0, 0, 0 },       { 160, 0, 0 },    { 0, 96, 0 },      { 96, 64, 0 },
        { 0, 0, 176 },     { 128, 0, 128 },  { 0, 88, 96 },     { 64, 64, 64 },
        { 64, 64, 64 },    { 176, 0, 0 },    { 0, 112, 0 },     { 112, 72, 0 },
        { 0, 0, 200 },     { 144, 0, 144 },  { 0, 96, 104 },    { 0, 0, 0 },
    };
    A11ySystemColors builtin = {
        .foreground = rgb(255, 255, 255), .background = rgb(0, 0, 0),
        .selection_fg = rgb(0, 0, 0), .selection_bg = rgb(26, 235, 255),
        .accent = rgb(255, 255, 0),
    };
    const A11ySystemColors *c = sys ? sys : &builtin;
    bool dark = is_dark(c->background);

    memset(out, 0, sizeof *out);
    snprintf(out->scheme_name, sizeof out->scheme_name, "%s", "high-contrast");
    out->foreground = c->foreground;
    out->background = c->background;
    out->cursor = c->accent;
    out->has_selection_fg = out->has_selection_bg = out->has_accent = true;
    out->selection_fg = c->selection_fg;
    out->selection_bg = c->selection_bg;
    out->accent = c->accent;
    memcpy(out->palette, dark ? on_dark : on_light, sizeof out->palette);
    /* Black on black (or white on white) would hide text: map palette 0/7
     * and 8/15 to the scheme's own background/foreground pair. */
    out->palette[0] = c->background;
    out->palette[15] = c->foreground;
    out->palette[7] = c->foreground;
    out->custom = true;
}

void a11y_apply_high_contrast(Settings *s, const A11ySystemColors *sys)
{
    if (!s)
        return;
    a11y_high_contrast_scheme(&s->colors, sys);
    s->panel_opacity = 1.0f;
    s->backdrop = WINDOW_BACKDROP_PANEL;
    s->background_image[0] = '\0';
    s->theme_follow_system = false;
}

/* ---- text model ---------------------------------------------------------- */

static int utf8_decode(const unsigned char *s, size_t n, uint32_t *cp)
{
    if (n == 0)
        return 0;
    if (s[0] < 0x80) {
        *cp = s[0];
        return 1;
    }
    int len = (s[0] & 0xE0) == 0xC0 ? 2 : (s[0] & 0xF0) == 0xE0 ? 3 : (s[0] & 0xF8) == 0xF0 ? 4 : 0;
    if (len == 0 || (size_t)len > n) {
        *cp = 0xFFFD;
        return 1;
    }
    uint32_t v = s[0] & (0x7F >> len);
    for (int i = 1; i < len; i++) {
        if ((s[i] & 0xC0) != 0x80) {
            *cp = 0xFFFD;
            return 1;
        }
        v = (v << 6) | (s[i] & 0x3F);
    }
    *cp = v;
    return len;
}

/* East Asian wide and emoji ranges: two cells. Enough to keep the caret
 * column right for CJK prompts; anything else counts one. */
static int cp_cells(uint32_t cp)
{
    if ((cp >= 0x1100 && cp <= 0x115F) || (cp >= 0x2E80 && cp <= 0xA4CF) ||
        (cp >= 0xAC00 && cp <= 0xD7A3) || (cp >= 0xF900 && cp <= 0xFAFF) ||
        (cp >= 0xFE30 && cp <= 0xFE4F) || (cp >= 0xFF00 && cp <= 0xFF60) ||
        (cp >= 0xFFE0 && cp <= 0xFFE6) || (cp >= 0x1F300 && cp <= 0x1FAFF) ||
        (cp >= 0x20000 && cp <= 0x3FFFD))
        return 2;
    return 1;
}

typedef struct Buf16 {
    uint16_t *p;
    int       n, cap;
    bool      failed;
} Buf16;

static void put16(Buf16 *b, uint16_t u)
{
    if (b->failed)
        return;
    if (b->n + 2 > b->cap) {
        int cap = b->cap ? b->cap * 2 : 256;
        uint16_t *p = realloc(b->p, (size_t)cap * sizeof *p);
        if (!p) {
            b->failed = true;
            return;
        }
        b->p = p;
        b->cap = cap;
    }
    b->p[b->n++] = u;
}

static void put_cp(Buf16 *b, uint32_t cp)
{
    if (cp >= 0x10000) {
        cp -= 0x10000;
        put16(b, (uint16_t)(0xD800 + (cp >> 10)));
        put16(b, (uint16_t)(0xDC00 + (cp & 0x3FF)));
    } else {
        put16(b, (uint16_t)cp);
    }
}

A11yText *a11y_text_build(const char *utf8, size_t length,
                          int caret_row, int caret_col,
                          int sel_row0, int sel_col0, int sel_row1, int sel_col1)
{
    A11yText *t = calloc(1, sizeof *t);
    Buf16 b = { 0 };
    int line_cap = 64;
    const unsigned char *s = (const unsigned char *)(utf8 ? utf8 : "");
    size_t n = utf8 ? length : 0;
    size_t i = 0;
    int row = 0;
    int sel0 = -1, sel1 = -1;

    if (!t)
        return NULL;
    t->line_start = malloc((size_t)line_cap * sizeof *t->line_start);
    if (!t->line_start) {
        free(t);
        return NULL;
    }
    t->caret = -1;
    for (;;) {
        int col = 0;

        if (row == line_cap) {
            int *p = realloc(t->line_start, (size_t)line_cap * 2 * sizeof *p);
            if (!p)
                break;
            t->line_start = p;
            line_cap *= 2;
        }
        t->line_start[row] = b.n;
        while (i < n && s[i] != '\n') {
            uint32_t cp;
            int len = utf8_decode(s + i, n - i, &cp);
            int cells = cp_cells(cp);

            if (cp == '\r') {
                i += (size_t)len;
                continue;
            }
            if (row == caret_row && col <= caret_col && caret_col < col + cells)
                t->caret = b.n;
            if (row == sel_row0 && col <= sel_col0 && sel_col0 < col + cells)
                sel0 = b.n;
            if (row == sel_row1 && col <= sel_col1 && sel_col1 < col + cells)
                sel1 = b.n;
            put_cp(&b, cp < 0x20 ? 0x20 : cp);
            col += cells;
            i += (size_t)len;
        }
        if (row == caret_row && t->caret < 0) {
            while (col < caret_col && col < 1024) {
                put16(&b, ' ');
                col++;
            }
            t->caret = b.n;
        }
        if (row == sel_row0 && sel0 < 0)
            sel0 = b.n;
        if (row == sel_row1 && sel1 < 0)
            sel1 = b.n;
        row++;
        if (i >= n)
            break;
        i++;                    /* the '\n' */
        put16(&b, '\r');
        put16(&b, '\n');
    }
    put16(&b, 0);
    if (b.failed) {
        free(b.p);
        free(t->line_start);
        free(t);
        return NULL;
    }
    t->text = b.p;
    t->length = b.n - 1;
    t->lines = row;
    if (t->caret < 0)
        t->caret = t->length;
    if (sel_row1 >= 0 && sel0 >= 0 && sel1 >= 0) {
        if (sel1 < sel0) {
            int x = sel0;
            sel0 = sel1;
            sel1 = x;
        }
        t->sel_start = sel0;
        t->sel_end = sel1 < t->length ? sel1 + 1 : t->length;  /* inclusive end cell */
    } else {
        t->sel_start = t->sel_end = t->caret;
    }
    return t;
}

void a11y_text_free(A11yText *t)
{
    if (!t)
        return;
    free(t->text);
    free(t->line_start);
    free(t);
}

bool a11y_text_same(const A11yText *a, const A11yText *b)
{
    if (!a || !b)
        return a == b;
    return a->length == b->length &&
           memcmp(a->text, b->text, (size_t)a->length * sizeof *a->text) == 0;
}

int a11y_line_of(const A11yText *t, int pos)
{
    int lo = 0, hi = t->lines - 1;

    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        if (t->line_start[mid] <= pos)
            lo = mid;
        else
            hi = mid - 1;
    }
    return lo;
}

static bool is_space(uint16_t u)
{
    return u == ' ' || u == '\t' || u == '\r' || u == '\n' || u == 0xA0;
}

static bool is_low_surrogate(uint16_t u)
{
    return u >= 0xDC00 && u <= 0xDFFF;
}

/* Word boundaries: a word is a run of non-space units plus the spaces that
 * follow it, as in Windows' own edit controls. */
static bool word_start(const A11yText *t, int pos)
{
    if (pos <= 0 || pos >= t->length)
        return true;
    if (t->text[pos - 1] == '\n')
        return true;
    return !is_space(t->text[pos]) && is_space(t->text[pos - 1]);
}

void a11y_unit_bounds(const A11yText *t, int pos, A11yUnit unit, int *start, int *end)
{
    if (pos < 0)
        pos = 0;
    if (pos > t->length)
        pos = t->length;
    switch (unit) {
    case A11Y_UNIT_CHARACTER:
        if (pos >= t->length && pos > 0)
            pos--;
        if (pos > 0 && is_low_surrogate(t->text[pos]))
            pos--;
        *start = pos;
        *end = pos < t->length ? pos + 1 : pos;
        if (*end < t->length && is_low_surrogate(t->text[*end]))
            (*end)++;
        if (*start < t->length && t->text[*start] == '\r' && *end < t->length)
            (*end)++;
        return;
    case A11Y_UNIT_FORMAT:
    case A11Y_UNIT_WORD: {
        int s = pos >= t->length && pos > 0 ? pos - 1 : pos;
        int e;
        while (s > 0 && !word_start(t, s))
            s--;
        e = s + 1;
        while (e < t->length && !word_start(t, e))
            e++;
        *start = s;
        *end = e < t->length ? e : t->length;
        return;
    }
    case A11Y_UNIT_LINE:
    case A11Y_UNIT_PARAGRAPH: {
        int line = a11y_line_of(t, pos);
        if (pos >= t->length && line > 0 && t->line_start[line] == t->length)
            line--;
        *start = t->line_start[line];
        *end = line + 1 < t->lines ? t->line_start[line + 1] : t->length;
        return;
    }
    case A11Y_UNIT_PAGE:
    case A11Y_UNIT_DOCUMENT:
    default:
        *start = 0;
        *end = t->length;
        return;
    }
}

int a11y_move_by_unit(const A11yText *t, int pos, A11yUnit unit, int count, int *moved)
{
    int done = 0;

    if (pos < 0)
        pos = 0;
    if (pos > t->length)
        pos = t->length;
    while (count > 0) {
        int s, e;
        if (pos >= t->length)
            break;
        a11y_unit_bounds(t, pos, unit, &s, &e);
        if (e <= pos)
            break;
        pos = e;
        count--;
        done++;
    }
    while (count < 0) {
        int s, e;
        if (pos <= 0)
            break;
        a11y_unit_bounds(t, pos - 1, unit, &s, &e);
        pos = s;
        count++;
        done--;
    }
    if (moved)
        *moved = done;
    return pos;
}

/* ---- announcements ------------------------------------------------------- */

typedef struct Lines {
    const char **at;
    int         *len;
    int          n;
} Lines;

static bool split_lines(const char *text, Lines *out)
{
    int cap = 64;
    const char *p = text ? text : "";

    out->n = 0;
    out->at = malloc((size_t)cap * sizeof *out->at);
    out->len = malloc((size_t)cap * sizeof *out->len);
    if (!out->at || !out->len)
        return false;
    for (;;) {
        const char *nl = strchr(p, '\n');
        int len = nl ? (int)(nl - p) : (int)strlen(p);

        if (out->n == cap) {
            const char **a = realloc(out->at, (size_t)cap * 2 * sizeof *a);
            int *l;
            if (!a)
                return false;
            out->at = a;
            l = realloc(out->len, (size_t)cap * 2 * sizeof *l);
            if (!l)
                return false;
            out->len = l;
            cap *= 2;
        }
        while (len > 0 && (p[len - 1] == ' ' || p[len - 1] == '\r'))
            len--;
        out->at[out->n] = p;
        out->len[out->n] = len;
        out->n++;
        if (!nl)
            break;
        p = nl + 1;
    }
    /* Trailing blank rows are not content. */
    while (out->n > 0 && out->len[out->n - 1] == 0)
        out->n--;
    return true;
}

static bool line_eq(const Lines *a, int i, const Lines *b, int j)
{
    return a->len[i] == b->len[j] && memcmp(a->at[i], b->at[j], (size_t)a->len[i]) == 0;
}

/* The scroll between two screens: the smallest k such that old row i + k
 * is new row i for every row both show, except the last two old rows,
 * which the program may still be rewriting (a prompt, a progress line). */
static int scroll_shift(const Lines *o, const Lines *nw)
{
    for (int k = 0; k <= o->n; k++) {
        int overlap = o->n - k;
        int check = overlap - 2;
        bool ok = true;
        bool content = false;

        if (check > nw->n)
            check = nw->n;
        for (int i = 0; i < check && ok; i++) {
            ok = line_eq(o, i + k, nw, i);
            content |= o->len[i + k] > 0;
        }
        if (ok && (content || check <= 0))
            return k;
    }
    return o->n;
}

char *a11y_new_output(const char *old_text, const char *new_text, int skip_row,
                      int max_lines)
{
    Lines o = { 0 }, nw = { 0 };
    int *pick = NULL;
    int count = 0, k;
    size_t bytes = 0;
    char *out = NULL;

    if (max_lines < 1)
        max_lines = 1;
    if (!split_lines(old_text, &o) || !split_lines(new_text, &nw))
        goto done;
    k = scroll_shift(&o, &nw);
    pick = malloc((size_t)(nw.n + 1) * sizeof *pick);
    if (!pick)
        goto done;
    for (int i = 0; i < nw.n; i++) {
        bool same = i + k < o.n && line_eq(&o, i + k, &nw, i);
        if (same || i == skip_row || nw.len[i] == 0)
            continue;
        pick[count++] = i;
    }
    if (count == 0)
        goto done;
    {
        int first = 0;
        char head[64] = "";
        if (count > max_lines) {
            /* The tail is what was just written: say how much came, then
             * read the last lines. */
            snprintf(head, sizeof head, "%d lines.\n", count);
            first = count - 3 > 0 ? count - 3 : 0;
        }
        bytes = strlen(head) + 1;
        for (int j = first; j < count; j++)
            bytes += (size_t)nw.len[pick[j]] + 1;
        out = malloc(bytes);
        if (!out)
            goto done;
        size_t used = (size_t)snprintf(out, bytes, "%s", head);
        for (int j = first; j < count; j++) {
            memcpy(out + used, nw.at[pick[j]], (size_t)nw.len[pick[j]]);
            used += (size_t)nw.len[pick[j]];
            out[used++] = '\n';
        }
        while (used > 0 && out[used - 1] == '\n')
            used--;
        out[used] = '\0';
    }
done:
    free(pick);
    free(o.at);
    free(o.len);
    free(nw.at);
    free(nw.len);
    return out;
}

/* ---- self-test ----------------------------------------------------------- */

static int failures;

static void check(bool ok, const char *what)
{
    printf("%s  a11y: %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        failures++;
}

static bool text_is(const A11yText *t, int s, int e, const char *ascii)
{
    size_t n = strlen(ascii);
    if ((int)n != e - s)
        return false;
    for (size_t i = 0; i < n; i++)
        if (t->text[s + (int)i] != (uint16_t)(unsigned char)ascii[i])
            return false;
    return true;
}

static bool says(const char *got, const char *want)
{
    if (!got || !want)
        return got == want;
    return strcmp(got, want) == 0;
}

int a11y_selftest(void)
{
    failures = 0;
    check(a11y_effective(A11Y_AUTO, true) && !a11y_effective(A11Y_AUTO, false) &&
          a11y_effective(A11Y_ON, false) && !a11y_effective(A11Y_OFF, true),
          "auto follows Windows; on and off are forced");

    {
        const char *screen = "PS C:\\> echo hi\nhi\nPS C:\\>\n\n";
        A11yText *t = a11y_text_build(screen, strlen(screen), 2, 8, -1, 0, -1, 0);
        int s, e, moved;

        check(t && t->lines == 5, "the model keeps one line per screen row");
        check(t && text_is(t, 0, 15, "PS C:\\> echo hi"), "UTF-8 rows become UTF-16 text");
        check(t && t->caret == t->line_start[2] + 8 &&
              text_is(t, t->line_start[2], t->line_start[2] + 8, "PS C:\\> "),
              "the caret row is padded to the caret after a trimmed space");
        check(t && t->sel_start == t->caret && t->sel_end == t->caret,
              "no selection is a degenerate range at the caret");
        a11y_unit_bounds(t, 3, A11Y_UNIT_WORD, &s, &e);
        check(text_is(t, s, e, "C:\\> "), "a word runs to the next word, with its spaces");
        a11y_unit_bounds(t, t->line_start[1], A11Y_UNIT_LINE, &s, &e);
        check(text_is(t, s, e, "hi\r\n"), "a line includes its line break");
        a11y_unit_bounds(t, t->length, A11Y_UNIT_LINE, &s, &e);
        check(s == t->line_start[t->lines - 2] && e == t->length,
              "a range at the end of an empty last row expands to the row before");
        s = a11y_move_by_unit(t, 0, A11Y_UNIT_LINE, 2, &moved);
        check(moved == 2 && s == t->line_start[2], "moving two lines forward");
        s = a11y_move_by_unit(t, s, A11Y_UNIT_WORD, -1, &moved);
        check(moved == -1 && s == t->line_start[1], "moving a word back lands on its start");
        s = a11y_move_by_unit(t, t->length, A11Y_UNIT_CHARACTER, 5, &moved);
        check(moved == 0 && s == t->length, "moving past the end does not move");
        a11y_unit_bounds(t, 4, A11Y_UNIT_DOCUMENT, &s, &e);
        check(s == 0 && e == t->length, "document and page are the whole screen");
        a11y_text_free(t);
    }
    {
        const char *screen = "ab\xe4\xb8\xad" "cd\n\xf0\x9f\x98\x80x";
        A11yText *t = a11y_text_build(screen, strlen(screen), 0, 4, 0, 1, 1, 2);
        int s, e;

        check(t && t->caret == 3, "a wide character counts two cells for the caret");
        check(t && t->sel_start == 1 && t->sel_end == t->line_start[1] + 3,
              "a selection covers its last cell, a surrogate pair counted as one");
        a11y_unit_bounds(t, t->line_start[1], A11Y_UNIT_CHARACTER, &s, &e);
        check(e - s == 2, "a surrogate pair is one character");
        a11y_text_free(t);
    }
    {
        A11yText *a = a11y_text_build("x\ny", 3, 0, 0, -1, 0, -1, 0);
        A11yText *b = a11y_text_build("x\ny", 3, 1, 0, -1, 0, -1, 0);
        A11yText *c = a11y_text_build("x\nz", 3, 1, 0, -1, 0, -1, 0);
        check(a11y_text_same(a, b) && !a11y_text_same(b, c),
              "snapshots compare by text, not caret");
        a11y_text_free(a);
        a11y_text_free(b);
        a11y_text_free(c);
    }

    {
        char *s;
        s = a11y_new_output("PS> ls\n\n\n", "PS> ls\nfile1\nfile2\nPS> \n", 3, 20);
        check(says(s, "file1\nfile2"), "new output is the lines that appeared, not the typing row");
        free(s);
        s = a11y_new_output("PS> ls\nfile1\nfile2\nPS> ", "PS> ls\nfile1\nfile2\nPS> ", 3, 20);
        check(s == NULL, "an unchanged screen says nothing");
        free(s);
        s = a11y_new_output("PS> ", "PS> dir", 0, 20);
        check(s == NULL, "typing on the caret row is left to the screen reader's echo");
        free(s);
        s = a11y_new_output("a\nb\nc\nd\ne", "c\nd\ne\nf\ng", -1, 20);
        check(says(s, "f\ng"), "scrolled output announces only the new lines");
        free(s);
        s = a11y_new_output("a\nb\nc", "1\n2\n3\n4\n5\n6", -1, 4);
        check(says(s, "6 lines.\n4\n5\n6"), "a screenful is summarised with its last lines");
        free(s);
        s = a11y_new_output("a\nb\nPS> make", "a\nb\nPS> make\nerror: x\nPS> ", 4, 20);
        check(says(s, "error: x"), "the new prompt row is skipped while it is typed on");
        free(s);
        s = a11y_new_output("a\nb\nPS> make", "a\nb\nPS> make\nerror: x\nPS> ", -1, 20);
        check(says(s, "error: x\nPS>"), "otherwise the new prompt is announced");
        free(s);
    }

    {
        ColorScheme cs;
        A11ySystemColors white = {
            .foreground = rgb(0, 0, 0), .background = rgb(255, 255, 255),
            .selection_fg = rgb(255, 255, 255), .selection_bg = rgb(55, 0, 110),
            .accent = rgb(0, 0, 255),
        };
        a11y_high_contrast_scheme(&cs, NULL);
        check(cs.background.r == 0 && cs.foreground.r == 255 && cs.palette[0].r == 0 &&
              cs.palette[15].r == 255 && cs.has_selection_bg,
              "built-in high contrast is white on black");
        a11y_high_contrast_scheme(&cs, &white);
        check(cs.background.r == 255 && cs.palette[1].r == 160 && cs.palette[7].r == 0,
              "a light system scheme gets the deep palette and its own foreground");
    }
    {
        Settings s = { 0 };
        s.cursor_fx = true;
        s.program_status_marquee = true;
        s.backdrop = WINDOW_BACKDROP_GLASS;
        s.panel_opacity = 0.5f;
        a11y_apply_reduced_motion(&s);
        check(!s.cursor_fx && !s.program_status_marquee && s.backdrop == WINDOW_BACKDROP_MICA,
              "reduced motion stops the cursor animation, the marquee and live glass");
        a11y_apply_high_contrast(&s, NULL);
        check(s.panel_opacity == 1.0f && s.backdrop == WINDOW_BACKDROP_PANEL &&
              strcmp(s.colors.scheme_name, "high-contrast") == 0,
              "high contrast makes the window opaque with its own scheme");
    }
    return failures;
}
