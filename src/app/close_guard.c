/*
 * termica - close confirmation text (IP-002). See close_guard.h.
 */
#include "close_guard.h"
#include "i18n.h"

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
    case CLOSE_GUARD_PANE:   return TR("Close pane");
    case CLOSE_GUARD_TAB:    return TR("Close tab");
    case CLOSE_GUARD_WINDOW: return TR("Quit");
    case CLOSE_GUARD_OTHER_TABS: return TR("Close tabs");
    }
    return TR("Close");
}

/* Whole sentences per scope, so they translate (IP-302). */
static const char *one_running(CloseGuardScope scope)
{
    switch (scope) {
    case CLOSE_GUARD_TAB:    return TR("%s is still running in this tab. Closing ends it.");
    case CLOSE_GUARD_WINDOW: return TR("%s is still running in this window. Quitting ends it.");
    case CLOSE_GUARD_OTHER_TABS:
        return TR("%s is still running in the other tabs. Closing ends it.");
    case CLOSE_GUARD_PANE:   break;
    }
    return TR("%s is still running in this pane. Closing ends it.");
}

static const char *many_running(CloseGuardScope scope)
{
    switch (scope) {
    case CLOSE_GUARD_TAB:
        return TR("%d panes in this tab have running programs%s%s. Closing ends them.");
    case CLOSE_GUARD_WINDOW:
        return TR("%d panes in this window have running programs%s%s. Quitting ends them.");
    case CLOSE_GUARD_OTHER_TABS:
        return TR("%d panes in the other tabs have running programs%s%s. Closing ends them.");
    case CLOSE_GUARD_PANE:   break;
    }
    return TR("%d panes in this pane have running programs%s%s. Closing ends them.");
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
                 scope == CLOSE_GUARD_WINDOW ? TR("Quit termica?")
                 : scope == CLOSE_GUARD_TAB  ? TR("Close tab?")
                 : scope == CLOSE_GUARD_OTHER_TABS ? TR("Close other tabs?") : TR("Close pane?"));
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
        snprintf(names + used, sizeof names - used, TR(" and %d more"),
                 busy_count - named);

    if (busy_count == 1)
        snprintf(body, body_capacity, one_running(scope), named ? names : TR("A program"));
    else
        snprintf(body, body_capacity, many_running(scope), busy_count, named ? ": " : "",
                 named ? names : "");
}
