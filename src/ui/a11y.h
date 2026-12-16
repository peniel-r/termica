/*
 * termica - accessibility model (IP-301).
 *
 * The parts of the screen-reader bridge that need no platform: the visible
 * text as UTF-16 with a caret and selection, text-unit navigation for UI
 * Automation text ranges, the "what is new on screen" diff that is
 * announced, and the effective high-contrast / reduced-motion settings.
 * src/platform/uia.c exposes the model to UI Automation on Windows.
 *
 * Strict C23.
 */
#ifndef TERMICA_A11Y_H
#define TERMICA_A11Y_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "colors.h"

typedef struct Settings Settings;

/* Tri-state settings: follow Windows, or forced. */
enum {
    A11Y_AUTO = 0,
    A11Y_OFF  = 1,
    A11Y_ON   = 2,
};

bool a11y_effective(uint8_t setting, bool system_value);

/* Reduced motion: no cursor animation or effects, no smooth blink, no
 * status marquee, and the live Liquid Glass backdrop becomes Mica. */
void a11y_apply_reduced_motion(Settings *settings);

/* High contrast: an opaque window with the given system colours (or, with
 * `system` NULL, a built-in black scheme) and a palette chosen to stay
 * readable on that background. */
typedef struct A11ySystemColors {
    ColorRgb foreground, background, selection_fg, selection_bg, accent;
} A11ySystemColors;
void a11y_high_contrast_scheme(ColorScheme *out, const A11ySystemColors *system);
void a11y_apply_high_contrast(Settings *settings, const A11ySystemColors *system);

/* ---- text model ---------------------------------------------------------- */

typedef enum A11yUnit {
    A11Y_UNIT_CHARACTER = 0,   /* same values as UI Automation's TextUnit */
    A11Y_UNIT_FORMAT    = 1,
    A11Y_UNIT_WORD      = 2,
    A11Y_UNIT_LINE      = 3,
    A11Y_UNIT_PARAGRAPH = 4,
    A11Y_UNIT_PAGE      = 5,
    A11Y_UNIT_DOCUMENT  = 6,
} A11yUnit;

/* An immutable snapshot, shared by reference between the publisher and
 * the text ranges handed to screen readers. Offsets are UTF-16 units. */
typedef struct A11yText {
    uint16_t *text;        /* lines joined with "\r\n", NUL-terminated */
    int       length;
    int      *line_start;  /* offset of each line's first unit       */
    int       lines;
    int       caret;
    int       sel_start, sel_end;   /* == caret when nothing is selected */
    char      name[160];   /* UTF-8 accessible name of the element    */
} A11yText;

/* Builds the model from the visible screen text ("\n"-separated UTF-8).
 * Rows and columns are cells of the visible screen; a selection end row
 * below 0 means none. The caret row is padded with spaces up to the
 * caret, so a screen reader finds it after a trailing space. */
A11yText *a11y_text_build(const char *utf8, size_t length,
                          int caret_row, int caret_col,
                          int sel_row0, int sel_col0, int sel_row1, int sel_col1);
void a11y_text_free(A11yText *t);
bool a11y_text_same(const A11yText *a, const A11yText *b);  /* text only */

/* The unit containing `pos`: [*start, *end). A degenerate range at the
 * document end expands to the last unit. */
void a11y_unit_bounds(const A11yText *t, int pos, A11yUnit unit, int *start, int *end);

/* Moves `pos` by `count` unit boundaries (negative moves back) and
 * returns the new offset; *moved says how many units it moved. */
int a11y_move_by_unit(const A11yText *t, int pos, A11yUnit unit, int count, int *moved);

/* The line of an offset (0-based), and the cell column to UTF-16 offset
 * mapping a11y_text_build uses. */
int a11y_line_of(const A11yText *t, int pos);

/* ---- announcements ------------------------------------------------------- */

/* What appeared on screen between two snapshots of the visible text
 * ("\n"-separated UTF-8): lines that are new (scrolled in or written) or
 * changed, top to bottom, without blank lines and without `skip_row`
 * (the row being typed on; -1 for none). A screen of output is
 * summarised: more than `max_lines` lines become their count and the
 * last few lines. Returns a malloc'd string, or NULL when nothing is new. */
char *a11y_new_output(const char *old_text, const char *new_text, int skip_row,
                      int max_lines);

int a11y_selftest(void);

#endif /* TERMICA_A11Y_H */
