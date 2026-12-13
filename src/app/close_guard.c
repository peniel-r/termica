/*
 * termica - close confirmation text (IP-002). See close_guard.h.
 */
#include "close_guard.h"

#include <stdio.h>
#include <string.h>

void close_guard_sanitize_title(const char *title, char *out, size_t capacity)
{
    const unsigned char *p = (const unsigned char *)(title ? title : "");
    size_t limit, length = 0;
    bool cut = false;

    if (!out || capacity == 0)
        return;
    /* Leave room for the NUL and a three-byte ellipsis. */
    limit = capacity - 1 < CLOSE_GUARD_TITLE_MAX ? capacity - 1
                                                  : CLOSE_GUARD_TITLE_MAX;
    limit = limit > 3 ? limit - 3 : 0;

    while (*p) {
        size_t step = 1;

        if (*p >= 0xF0)      step = 4;
        else if (*p >= 0xE0) step = 3;
        else if (*p >= 0xC0) step = 2;
        {
            size_t k = 1;
            while (k < step && p[k] != '\0')    /* never read past the NUL */
                k++;
            if (k < step)
                break;                          /* truncated sequence */
        }

        /* Drop C0 controls, DEL, and bidi embeddings/overrides/isolates. */
        if (*p < 0x20 || *p == 0x7F ||
            (step == 3 && p[0] == 0xE2 &&
             ((p[1] == 0x80 && p[2] >= 0xAA && p[2] <= 0xAE) ||
              (p[1] == 0x81 && p[2] >= 0xA6 && p[2] <= 0xA9))) ||
            (step == 2 && p[0] == 0xC2 && p[1] >= 0x80 && p[1] <= 0x9F) ||
            (*p >= 0x80 && *p < 0xC0)) {
            p += step;
            continue;
        }
        if (length + step > limit) {
            cut = true;
            break;
        }
        memcpy(out + length, p, step);
        length += step;
        p += step;
    }
    /* Trim surrounding spaces left by removed characters. */
    while (length && out[length - 1] == ' ')
        length--;
    if (cut && length + 3 < capacity) {
        memcpy(out + length, "\xE2\x80\xA6", 3);
        length += 3;
    }
    out[length] = '\0';
}

const char *close_guard_button(CloseGuardScope scope)
{
    switch (scope) {
    case CLOSE_GUARD_PANE:   return "Close pane";
    case CLOSE_GUARD_TAB:    return "Close tab";
    case CLOSE_GUARD_WINDOW: return "Quit";
    case CLOSE_GUARD_OTHER_TABS: return "Close tabs";
    }
    return "Close";
}

static const char *scope_place(CloseGuardScope scope)
{
    switch (scope) {
    case CLOSE_GUARD_PANE:   return "this pane";
    case CLOSE_GUARD_TAB:    return "this tab";
    case CLOSE_GUARD_WINDOW: return "this window";
    case CLOSE_GUARD_OTHER_TABS: return "the other tabs";
    }
    return "this pane";
}

void close_guard_describe(CloseGuardScope scope, int busy_count,
                          const char *const *titles, int title_count,
                          char *heading, size_t heading_capacity,
                          char *body, size_t body_capacity)
{
    char names[CLOSE_GUARD_NAMED_MAX * (CLOSE_GUARD_TITLE_MAX + 8) + 32];
    size_t used = 0;
    int named = 0;

    if (busy_count < 1)
        busy_count = 1;
    if (heading && heading_capacity)
        snprintf(heading, heading_capacity, "%s",
                 scope == CLOSE_GUARD_WINDOW ? "Quit termica?"
                 : scope == CLOSE_GUARD_TAB  ? "Close tab?"
                 : scope == CLOSE_GUARD_OTHER_TABS ? "Close other tabs?" : "Close pane?");
    if (!body || body_capacity == 0)
        return;

    names[0] = '\0';
    for (int i = 0; titles && i < title_count && named < CLOSE_GUARD_NAMED_MAX; i++) {
        char clean[CLOSE_GUARD_TITLE_MAX + 4];
        int written;

        close_guard_sanitize_title(titles[i], clean, sizeof clean);
        if (!clean[0])
            continue;
        written = snprintf(names + used, sizeof names - used, "%s\"%s\"",
                           named ? ", " : "", clean);
        if (written < 0 || (size_t)written >= sizeof names - used)
            break;
        used += (size_t)written;
        named++;
    }
    if (named && busy_count > named)
        snprintf(names + used, sizeof names - used, " and %d more",
                 busy_count - named);

    if (busy_count == 1)
        snprintf(body, body_capacity,
                 "%s is still running in %s. %s ends it.",
                 named ? names : "A program", scope_place(scope),
                 scope == CLOSE_GUARD_WINDOW ? "Quitting" : "Closing");
    else
        snprintf(body, body_capacity,
                 "%d panes in %s have running programs%s%s. %s ends them.",
                 busy_count, scope_place(scope), named ? ": " : "",
                 named ? names : "",
                 scope == CLOSE_GUARD_WINDOW ? "Quitting" : "Closing");
}
