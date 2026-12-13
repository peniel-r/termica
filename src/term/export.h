#ifndef TERMICA_EXPORT_H
#define TERMICA_EXPORT_H

/* Scrollback export (IP-008): turns the formatter's output into the files
 * and clipboard formats termica writes. Nothing here touches a terminal, so
 * every step is testable on fixed input; term_export produces the input. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum ExportFormat {
    EXPORT_FORMAT_TEXT,
    EXPORT_FORMAT_HTML,
    EXPORT_FORMAT_PNG,      /* IP-205: a snapshot of the visible screen */
} ExportFormat;

/* Save-dialog filter indexes, in the order the dialog lists them. */
enum { EXPORT_FILTER_TEXT = 0, EXPORT_FILTER_HTML = 1, EXPORT_FILTER_PNG = 2 };

typedef struct ExportStyle {
    const char *title;        /* page title; NULL or "" for "termica" */
    const char *font_family;  /* NULL or "" for monospace only */
    uint8_t foreground[3];
    uint8_t background[3];
} ExportStyle;

/* libghostty's HTML fragment as a <pre> block that renders the same in a
 * browser and in rich editors: palette variables become hex colours, the
 * inline <div> runs become <span>, and the block carries the font and the
 * default colours. The caller frees the result. NULL on failure. */
char *export_html_block(const char *fragment, size_t length,
                        const ExportStyle *style, size_t *out_length);

/* A standalone UTF-8 HTML page around export_html_block's output. */
char *export_html_page(const char *block, size_t length,
                       const ExportStyle *style, size_t *out_length);

/* The Windows "HTML Format" clipboard payload (CF_HTML): a header with byte
 * offsets, then a page whose fragment is the block. */
char *export_cf_html(const char *block, size_t length, size_t *out_length);

/* Which format a chosen save path gets: an .htm/.html name is HTML, any
 * other extension is text, and a name without one follows the filter. */
ExportFormat export_format_for_path(const char *path, int filter);

/* The path with the format's extension added when the name has none. The
 * caller frees the result. */
char *export_path_with_extension(const char *path, ExportFormat format);

/* "termica-yyyymmdd-hhmmss" for a local time. No extension: the Windows save
 * dialog does not change a typed one when the filter changes, so the filter
 * the user picks must be what adds it. */
void export_default_name(char *out, size_t cap, int year, int month, int day,
                         int hour, int minute, int second);

/* Write data to path through a temporary file in the same folder, which
 * replaces the target only once everything is written. On failure the
 * target is untouched and error holds a reason. */
bool export_write_file(const char *path, const void *data, size_t length,
                       char *error, size_t error_cap);

/* Lines in text: a final line without a newline counts. */
int export_count_lines(const char *text, size_t length);

int export_selftest(void);

#endif
