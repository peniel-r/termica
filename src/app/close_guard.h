/*
 * termica - close confirmation text (IP-002).
 *
 * Pure: builds the heading and body for "close running work?" dialogs from
 * the titles of the busy panes. Titles come from programs (OSC 0/2), so they
 * are sanitized and shortened here before they reach a dialog.
 */
#ifndef TERMICA_CLOSE_GUARD_H
#define TERMICA_CLOSE_GUARD_H

#include <stdbool.h>
#include <stddef.h>

/* How many busy pane titles a dialog names before "and N more". */
#define CLOSE_GUARD_NAMED_MAX 3
/* Longest title shown, in bytes, before it is cut with an ellipsis. */
#define CLOSE_GUARD_TITLE_MAX 48

typedef enum CloseGuardScope {
    CLOSE_GUARD_PANE = 0,
    CLOSE_GUARD_TAB,
    CLOSE_GUARD_WINDOW,
    CLOSE_GUARD_OTHER_TABS    /* IP-202 close_other_tabs */
} CloseGuardScope;

/* Copy a program-supplied title into out with control and bidi characters
 * removed, cut on a UTF-8 boundary at CLOSE_GUARD_TITLE_MAX bytes. */
void close_guard_sanitize_title(const char *title, char *out, size_t capacity);

/* The confirm button's label for scope ("Close pane", "Close tab", "Quit"). */
const char *close_guard_button(CloseGuardScope scope);

/* Write the dialog heading and body for busy_count busy panes. titles holds
 * title_count raw titles (may be NULL or empty strings). */
void close_guard_describe(CloseGuardScope scope, int busy_count,
                          const char *const *titles, int title_count,
                          char *heading, size_t heading_capacity,
                          char *body, size_t body_capacity);

/* Run the close-guard and closed-tab checks. Returns the failure count. */
int close_guard_selftest(void);

#endif /* TERMICA_CLOSE_GUARD_H */
