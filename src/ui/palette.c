/*
 * termica - command palette model (IP-103). See palette.h.
 *
 * Strict C23.
 */
#include "palette.h"

#include <stdlib.h>
#include <string.h>

static char fold(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static void copy_text(char *dst, size_t cap, const char *src)
{
    size_t n = 0;

    if (!cap)
        return;
    if (src) {
        n = strlen(src);
        if (n >= cap) {
            n = cap - 1;
            /* Never end inside a UTF-8 sequence. */
            while (n > 0 && ((unsigned char)src[n] & 0xC0) == 0x80)
                n--;
        }
        memcpy(dst, src, n);
    }
    dst[n] = '\0';
}

void palette_free(Palette *p)
{
    if (!p)
        return;
    free(p->entries);
    free(p->results);
    p->entries = nullptr;
    p->results = nullptr;
    p->count = p->capacity = p->result_count = 0;
}

void palette_clear(Palette *p)
{
    p->count = 0;
    p->result_count = 0;
    p->selected = 0;
    p->scroll = 0;
}

bool palette_add(Palette *p, PaletteKind kind, int64_t value, const char *label,
                 const char *detail, const char *key)
{
    PaletteEntry *e;

    if (p->count == p->capacity) {
        int next = p->capacity ? p->capacity * 2 : 256;
        PaletteEntry *entries = (PaletteEntry *)realloc(p->entries,
                                                        (size_t)next * sizeof *entries);
        int *results;

        if (!entries)
            return false;
        p->entries = entries;
        results = (int *)realloc(p->results, (size_t)next * sizeof *results);
        if (!results)
            return false;
        p->results = results;
        p->capacity = next;
    }
    e = &p->entries[p->count++];
    e->kind = kind;
    e->value = value;
    copy_text(e->label, sizeof e->label, label);
    copy_text(e->detail, sizeof e->detail, detail);
    copy_text(e->key, sizeof e->key, key ? key : label);
    return true;
}

static bool word_start(const char *text, size_t i)
{
    char prev, cur;

    if (i == 0)
        return true;
    prev = text[i - 1];
    cur = text[i];
    if (prev == ' ' || prev == '_' || prev == '-' || prev == '.' || prev == ':' ||
        prev == '/' || prev == '\\' || prev == '(' || prev == '[' || prev == '#' ||
        prev == '@' || prev == '>')
        return true;
    return prev >= 'a' && prev <= 'z' && cur >= 'A' && cur <= 'Z';
}

int palette_score(const char *pattern, const char *text, uint16_t *positions,
                  int max_positions, int *position_count)
{
    size_t plen, tlen, pi, ti, start, end;
    int score = 0;
    int written = 0;
    size_t last = (size_t)-1;

    if (position_count)
        *position_count = 0;
    if (!pattern || !text)
        return -1;
    plen = strlen(pattern);
    tlen = strlen(text);
    if (plen == 0)
        return 0;
    if (plen > tlen)
        return -1;

    /* Forward: does every pattern character appear in order? */
    for (pi = 0, ti = 0; ti < tlen && pi < plen; ti++)
        if (fold(text[ti]) == fold(pattern[pi]))
            pi++;
    if (pi < plen)
        return -1;
    end = ti;   /* one past the last character of the first full match */

    /* Backward from there: the tightest window ending at `end`. */
    pi = plen;
    start = end;
    while (start > 0 && pi > 0) {
        start--;
        if (fold(text[start]) == fold(pattern[pi - 1]))
            pi--;
    }

    /* Forward again inside the window, preferring word starts: a pattern
     * character jumps ahead to a later word start when one is available
     * before the next pattern character is needed. */
    pi = 0;
    for (ti = start; ti < tlen && pi < plen; ti++) {
        int bonus = 0;

        if (fold(text[ti]) != fold(pattern[pi]))
            continue;
        if (!word_start(text, ti) && last != ti - 1) {
            /* Look for the same character at a word start later on. */
            for (size_t look = ti + 1; look < tlen && look < ti + 24; look++) {
                if (fold(text[look]) == fold(pattern[pi]) && word_start(text, look)) {
                    ti = look;
                    break;
                }
            }
        }
        score += 16;
        if (word_start(text, ti))
            bonus += pi == 0 ? 32 : 16;
        if (last != (size_t)-1 && ti == last + 1)
            bonus += 28;
        else if (last != (size_t)-1)
            score -= (int)((ti - last - 1) > 12 ? 12 : (ti - last - 1));
        if (text[ti] == pattern[pi])
            bonus += 1;
        score += bonus;
        if (positions && written < max_positions)
            positions[written++] = (uint16_t)ti;
        last = ti;
        pi++;
    }
    if (pi < plen) {
        /* The word-start jumps skipped past a needed character; fall back to
         * the plain window. */
        score = 0;
        written = 0;
        last = (size_t)-1;
        for (pi = 0, ti = start; ti < tlen && pi < plen; ti++) {
            if (fold(text[ti]) != fold(pattern[pi]))
                continue;
            score += 16 + (word_start(text, ti) ? 16 : 0) +
                     (last != (size_t)-1 && ti == last + 1 ? 28 : 0);
            if (positions && written < max_positions)
                positions[written++] = (uint16_t)ti;
            last = ti;
            pi++;
        }
    }
    score -= (int)(start > 20 ? 20 : start);
    score -= (int)(tlen / 16);
    if (position_count)
        *position_count = written;
    return score < 1 ? 1 : score;
}

uint32_t palette_prefix_kinds(const char *query, const char **pattern)
{
    const uint32_t all = (1u << PALETTE_KIND_COUNT) - 1u;
    /* Inbox entries only show in the inbox (IP-203), which lists nothing
     * else, so every kind still matches there. */
    uint32_t kinds = all;
    const char *rest = query ? query : "";

    switch (rest[0]) {
    case '>': kinds = (1u << PALETTE_ACTION) | (1u << PALETTE_LUA); break;
    case '#': kinds = 1u << PALETTE_THEME; break;
    case '@': kinds = (1u << PALETTE_TAB) | (1u << PALETTE_WORKSPACE) |
                      (1u << PALETTE_SHELL); break;
    case '/': kinds = 1u << PALETTE_DIRECTORY; break;
    default: break;
    }
    if (kinds != all) {
        rest++;
        while (*rest == ' ')
            rest++;
    }
    if (pattern)
        *pattern = rest;
    return kinds;
}

static int mru_rank(const Palette *p, const char *key)
{
    for (int i = 0; i < p->mru_count; i++)
        if (strcmp(p->mru[i], key) == 0)
            return i;
    return -1;
}

typedef struct Scored {
    int score;
    int index;
} Scored;

static int compare_scored(const void *a, const void *b)
{
    const Scored *x = (const Scored *)a;
    const Scored *y = (const Scored *)b;

    if (x->score != y->score)
        return x->score > y->score ? -1 : 1;
    return x->index - y->index;
}

void palette_filter(Palette *p)
{
    const char *pattern;
    uint32_t kinds = palette_prefix_kinds(p->query, &pattern);
    Scored *scored;
    int n = 0;

    p->result_count = 0;
    p->selected = 0;
    p->scroll = 0;
    if (p->count == 0)
        return;
    if (p->keep_order) {
        /* The caller filtered already (IP-306 ledger search). */
        for (int i = 0; i < p->count; i++)
            p->results[i] = i;
        p->result_count = p->count;
        return;
    }
    scored = (Scored *)malloc((size_t)p->count * sizeof *scored);
    if (!scored)
        return;
    for (int i = 0; i < p->count; i++) {
        const PaletteEntry *e = &p->entries[i];
        int score, rank;

        if (!(kinds & (1u << e->kind)))
            continue;
        rank = mru_rank(p, e->key);
        if (!pattern[0]) {
            /* MRU first (most recent highest), then insertion order. */
            score = rank >= 0 ? 100000 - rank : 0;
        } else {
            int label = palette_score(pattern, e->label, nullptr, 0, nullptr);
            int detail = palette_score(pattern, e->detail, nullptr, 0, nullptr);

            score = label;
            if (detail >= 0 && detail - 30 > score)
                score = detail - 30 > 0 ? detail - 30 : 1;
            if (score < 0)
                continue;
            if (rank >= 0)
                score += (PALETTE_MRU_MAX - rank) * 2;
        }
        scored[n].score = score;
        scored[n].index = i;
        n++;
    }
    qsort(scored, (size_t)n, sizeof *scored, compare_scored);
    for (int i = 0; i < n; i++)
        p->results[i] = scored[i].index;
    p->result_count = n;
    free(scored);
}

bool palette_insert(Palette *p, const char *text)
{
    size_t add;

    if (!text || !text[0])
        return false;
    add = strlen(text);
    if (p->length + add >= sizeof p->query)
        return false;
    memmove(p->query + p->cursor + add, p->query + p->cursor,
            p->length - p->cursor + 1);
    memcpy(p->query + p->cursor, text, add);
    p->length += add;
    p->cursor += add;
    palette_filter(p);
    return true;
}

void palette_backspace(Palette *p)
{
    size_t from;

    if (p->cursor == 0)
        return;
    from = p->cursor - 1;
    while (from > 0 && ((unsigned char)p->query[from] & 0xC0) == 0x80)
        from--;
    memmove(p->query + from, p->query + p->cursor, p->length - p->cursor + 1);
    p->length -= p->cursor - from;
    p->cursor = from;
    palette_filter(p);
}

void palette_set_query(Palette *p, const char *text)
{
    copy_text(p->query, sizeof p->query, text ? text : "");
    p->length = strlen(p->query);
    p->cursor = p->length;
    palette_filter(p);
}

void palette_move(Palette *p, int delta)
{
    if (p->result_count == 0) {
        p->selected = 0;
        return;
    }
    p->selected += delta;
    if (p->selected < 0)
        p->selected = 0;
    if (p->selected >= p->result_count)
        p->selected = p->result_count - 1;
    if (p->selected < p->scroll)
        p->scroll = p->selected;
    if (p->selected >= p->scroll + PALETTE_VISIBLE)
        p->scroll = p->selected - PALETTE_VISIBLE + 1;
}

const PaletteEntry *palette_selected(const Palette *p)
{
    if (!p || p->selected < 0 || p->selected >= p->result_count)
        return nullptr;
    return &p->entries[p->results[p->selected]];
}

void palette_touch(Palette *p, const char *key)
{
    int rank;

    if (!key || !key[0])
        return;
    rank = mru_rank(p, key);
    if (rank < 0)
        rank = p->mru_count < PALETTE_MRU_MAX ? p->mru_count++ : PALETTE_MRU_MAX - 1;
    memmove(p->mru[1], p->mru[0], (size_t)rank * sizeof p->mru[0]);
    copy_text(p->mru[0], sizeof p->mru[0], key);
}
