/*
 * termica - program status records (IP-101). See program_status.h.
 */
#include "program_status.h"

#include <stdlib.h>
#include <string.h>

void program_status_free(ProgramStatus *ps)
{
    if (!ps)
        return;
    free(ps->records);
    *ps = (ProgramStatus){ 0 };
}

/* Characters a program could use to disguise text outside the terminal:
 * controls, text-direction marks and overrides, and zero-width characters. */
static bool hidden_codepoint(uint32_t cp)
{
    return cp < 0x20 || (cp >= 0x7F && cp < 0xA0) ||
           cp == 0x061C ||
           (cp >= 0x200B && cp <= 0x200F) ||
           (cp >= 0x202A && cp <= 0x202E) ||
           (cp >= 0x2060 && cp <= 0x2069) ||
           cp == 0xFEFF;
}

/* Decode one UTF-8 sequence; 0 for an invalid or truncated one. */
static size_t utf8_decode(const unsigned char *s, size_t len, uint32_t *out)
{
    size_t need;
    uint32_t cp;

    if (len == 0)
        return 0;
    if (s[0] < 0x80) {
        *out = s[0];
        return 1;
    }
    if ((s[0] & 0xE0) == 0xC0) { need = 2; cp = s[0] & 0x1F; }
    else if ((s[0] & 0xF0) == 0xE0) { need = 3; cp = s[0] & 0x0F; }
    else if ((s[0] & 0xF8) == 0xF0) { need = 4; cp = s[0] & 0x07; }
    else return 0;
    if (len < need)
        return 0;
    for (size_t i = 1; i < need; i++) {
        if ((s[i] & 0xC0) != 0x80)
            return 0;
        cp = (cp << 6) | (s[i] & 0x3F);
    }
    if ((need == 2 && cp < 0x80) || (need == 3 && cp < 0x800) ||
        (need == 4 && (cp < 0x10000 || cp > 0x10FFFF)) ||
        (cp >= 0xD800 && cp <= 0xDFFF))
        return 0;
    *out = cp;
    return need;
}

size_t program_status_sanitize(char *dst, size_t cap, const char *src, size_t len)
{
    const unsigned char *s = (const unsigned char *)src;
    size_t used = 0;

    if (!dst || cap == 0)
        return 0;
    for (size_t i = 0; src && i < len;) {
        uint32_t cp;
        size_t n = utf8_decode(s + i, len - i, &cp);

        if (n == 0) {
            i++;
            continue;
        }
        if (!hidden_codepoint(cp)) {
            if (used + n >= cap)
                break;
            memcpy(dst + used, s + i, n);
            used += n;
        }
        i += n;
    }
    dst[used] = '\0';
    return used;
}

static int find_record(const ProgramStatus *ps, const char *id)
{
    for (int i = 0; i < ps->count; i++)
        if (strcmp(ps->records[i].id, id) == 0)
            return i;
    return -1;
}

static void remove_record(ProgramStatus *ps, int index)
{
    ps->records[index] = ps->records[ps->count - 1];
    ps->count--;
    ps->changed = true;
}

bool program_status_put(ProgramStatus *ps, const char *id, size_t id_len,
                        uint8_t state, uint8_t kind, int8_t progress,
                        const char *app, size_t app_len,
                        const char *title, size_t title_len,
                        const char *message, size_t message_len,
                        uint64_t now_ms)
{
    ProgramStatusRecord next = { 0 };
    int index;

    if (!ps || state >= PROGRAM_STATUS_STATE_COUNT)
        return false;
    if (!ps->records) {
        ps->records = calloc(PROGRAM_STATUS_MAX, sizeof *ps->records);
        if (!ps->records)
            return false;
    }
    program_status_sanitize(next.id, sizeof next.id, id, id_len);
    program_status_sanitize(next.app, sizeof next.app, app, app_len);
    program_status_sanitize(next.title, sizeof next.title, title, title_len);
    program_status_sanitize(next.message, sizeof next.message, message, message_len);
    next.state = state;
    next.kind = kind <= PROGRAM_STATUS_KIND_AUTH ? kind : PROGRAM_STATUS_KIND_NONE;
    next.progress = progress >= 0 && progress <= 100 ? progress : -1;
    next.updated = ++ps->sequence;
    next.updated_ms = now_ms;

    index = find_record(ps, next.id);
    next.message_since_ms = index >= 0 &&
            strcmp(ps->records[index].message, next.message) == 0
        ? ps->records[index].message_since_ms : now_ms;
    if (index < 0 || ps->records[index].state != state) {
        if (state == PROGRAM_STATUS_DONE || state == PROGRAM_STATUS_BLOCKED ||
            state == PROGRAM_STATUS_ERROR)
            ps->raised |= PROGRAM_STATUS_RAISED(state);
    }
    if (index < 0) {
        if (ps->count == PROGRAM_STATUS_MAX) {
            int oldest = 0;

            for (int i = 1; i < ps->count; i++)
                if (ps->records[i].updated < ps->records[oldest].updated)
                    oldest = i;
            remove_record(ps, oldest);
        }
        index = ps->count++;
    }
    ps->records[index] = next;
    ps->changed = true;
    return true;
}

/* `id` is `root` or lies beneath it ("root/..."); "" is everyone's root. */
static bool in_subtree(const char *id, const char *root, size_t root_len)
{
    if (root_len == 0)
        return true;
    return strncmp(id, root, root_len) == 0 &&
           (id[root_len] == '\0' || id[root_len] == '/');
}

bool program_status_clear(ProgramStatus *ps, const char *id, size_t id_len)
{
    char root[PROGRAM_STATUS_ID_MAX];
    size_t root_len;
    bool removed = false;

    if (!ps)
        return false;
    root_len = program_status_sanitize(root, sizeof root, id, id_len);
    for (int i = ps->count - 1; i >= 0; i--) {
        if (in_subtree(ps->records[i].id, root, root_len)) {
            remove_record(ps, i);
            removed = true;
        }
    }
    return removed;
}

static bool remove_states(ProgramStatus *ps, uint8_t mask)
{
    bool removed = false;

    if (!ps)
        return false;
    for (int i = ps->count - 1; i >= 0; i--) {
        if (mask & PROGRAM_STATUS_RAISED(ps->records[i].state)) {
            remove_record(ps, i);
            removed = true;
        }
    }
    return removed;
}

bool program_status_prompt_started(ProgramStatus *ps)
{
    return remove_states(ps, PROGRAM_STATUS_RAISED(PROGRAM_STATUS_WORKING) |
                             PROGRAM_STATUS_RAISED(PROGRAM_STATUS_BLOCKED) |
                             PROGRAM_STATUS_RAISED(PROGRAM_STATUS_IDLE));
}

bool program_status_seen(ProgramStatus *ps)
{
    return remove_states(ps, PROGRAM_STATUS_RAISED(PROGRAM_STATUS_DONE) |
                             PROGRAM_STATUS_RAISED(PROGRAM_STATUS_ERROR));
}

const char *program_status_app(const ProgramStatus *ps, int index)
{
    char parent[PROGRAM_STATUS_ID_MAX];

    if (!ps || index < 0 || index >= ps->count)
        return "";
    if (ps->records[index].app[0])
        return ps->records[index].app;
    memcpy(parent, ps->records[index].id, sizeof parent);
    while (parent[0]) {
        char *slash = strrchr(parent, '/');
        int found;

        if (slash)
            *slash = '\0';
        else
            parent[0] = '\0';
        found = find_record(ps, parent);
        if (found >= 0 && ps->records[found].app[0])
            return ps->records[found].app;
    }
    return "";
}

static int urgency(uint8_t state)
{
    switch (state) {
    case PROGRAM_STATUS_BLOCKED: return 4;
    case PROGRAM_STATUS_ERROR:   return 3;
    case PROGRAM_STATUS_WORKING: return 2;
    case PROGRAM_STATUS_DONE:    return 1;
    default:                     return 0;
    }
}

int program_status_top(const ProgramStatus *ps)
{
    int best = -1;

    if (!ps)
        return -1;
    for (int i = 0; i < ps->count; i++) {
        const ProgramStatusRecord *r = &ps->records[i];

        if (best < 0 || urgency(r->state) > urgency(ps->records[best].state) ||
            (urgency(r->state) == urgency(ps->records[best].state) &&
             r->updated > ps->records[best].updated))
            best = i;
    }
    return best;
}

int program_status_sorted(const ProgramStatus *ps, int order[PROGRAM_STATUS_MAX])
{
    int count = ps ? ps->count : 0;

    for (int i = 0; i < count; i++) {
        int j = i;

        order[i] = i;
        while (j > 0 && strcmp(ps->records[order[j - 1]].id,
                               ps->records[order[j]].id) > 0) {
            int t = order[j - 1];
            order[j - 1] = order[j];
            order[j] = t;
            j--;
        }
    }
    return count;
}

const char *program_status_state_name(uint8_t state)
{
    static const char *const names[] = { "idle", "working", "done", "blocked", "error" };

    return state < PROGRAM_STATUS_STATE_COUNT ? names[state] : "idle";
}

const char *program_status_kind_name(uint8_t kind)
{
    switch (kind) {
    case PROGRAM_STATUS_KIND_PERMISSION: return "permission";
    case PROGRAM_STATUS_KIND_QUESTION:   return "question";
    case PROGRAM_STATUS_KIND_AUTH:       return "auth";
    default:                             return nullptr;
    }
}

int program_status_columns(const char *text)
{
    int columns = 0;

    for (const unsigned char *p = (const unsigned char *)text; p && *p; p++)
        if ((*p & 0xC0) != 0x80)
            columns++;
    return columns;
}

int program_status_marquee_offset(uint64_t elapsed_ms, int text_columns)
{
    uint64_t loop = (uint64_t)text_columns + PROGRAM_STATUS_GAP;
    uint64_t cycle = PROGRAM_STATUS_HOLD_MS + loop * PROGRAM_STATUS_STEP_MS;
    uint64_t t = elapsed_ms % cycle;

    if (t < PROGRAM_STATUS_HOLD_MS)
        return 0;
    return (int)((t - PROGRAM_STATUS_HOLD_MS) / PROGRAM_STATUS_STEP_MS);
}

/* Byte offset of character `n` in `text` (the end when it is shorter). */
static size_t char_offset(const char *text, int n)
{
    size_t i = 0;

    while (text[i] && n > 0) {
        i++;
        while ((text[i] & 0xC0) == 0x80)
            i++;
        n--;
    }
    return i;
}

static void append(char *dst, size_t cap, size_t *used, const char *src, size_t len)
{
    if (*used + len >= cap)
        len = cap - 1 - *used;
    memcpy(dst + *used, src, len);
    *used += len;
    dst[*used] = '\0';
}

void program_status_fit(char *dst, size_t cap, const char *text, int width,
                        bool marquee, uint64_t elapsed_ms)
{
    int columns = program_status_columns(text);
    size_t used = 0;

    if (!dst || cap == 0)
        return;
    dst[0] = '\0';
    if (!text)
        return;
    if (width <= 0 || columns <= width) {
        append(dst, cap, &used, text, strlen(text));
        return;
    }
    if (!marquee) {
        append(dst, cap, &used, text, char_offset(text, width - 1));
        append(dst, cap, &used, "\xE2\x80\xA6", 3);   /* … */
        return;
    }
    /* A window of `width` characters over text, gap, text, ... */
    {
        int loop = columns + PROGRAM_STATUS_GAP;
        int start = program_status_marquee_offset(elapsed_ms, columns) % loop;

        for (int k = 0; k < width; k++) {
            int pos = (start + k) % loop;

            if (pos >= columns) {
                append(dst, cap, &used, " ", 1);
            } else {
                size_t from = char_offset(text, pos);
                size_t to = char_offset(text, pos + 1);
                append(dst, cap, &used, text + from, to - from);
            }
        }
    }
}