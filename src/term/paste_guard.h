/*
 * termica - paste safety gate (IP-001).
 *
 * Pure inspection of clipboard text before it reaches the shell: what in it
 * could run a command or hide from the user, a sanitized preview, and the
 * explanation shown in the Paste / Paste and run / Cancel dialog. No SDL and
 * no terminal state here, so all of it runs under --selftest.
 *
 * libghostty-vt remains the final word on encoding: it frames bracketed
 * paste, rewrites newlines, and replaces control bytes with spaces. This
 * module only decides when the user must see the text first.
 */
#ifndef TERMICA_PASTE_GUARD_H
#define TERMICA_PASTE_GUARD_H

#include <stdbool.h>
#include <stddef.h>

/* At most this many lines, and this many characters per line, are shown in
 * the preview. The rest is summarized, so a 1 MB paste stays a short dialog. */
#define PASTE_GUARD_PREVIEW_LINES   8
#define PASTE_GUARD_PREVIEW_COLUMNS 72

typedef struct PasteGuardInfo {
    size_t bytes;           /* whole clipboard text                        */
    size_t trimmed_bytes;   /* without trailing \r / \n                    */
    size_t lines;           /* lines in the trimmed text; 0 when it is empty */
    size_t line_breaks;     /* breaks inside the trimmed text (\r\n is one) */
    bool   trailing_break;  /* the text ends in \r or \n                    */
    size_t control_chars;   /* C0 except \t \n \r, DEL, and C1 controls     */
    size_t bidi_chars;      /* bidi embeddings, overrides and isolates      */
    bool   end_marker;      /* contains the bracketed paste end, ESC [201~  */
    bool   invalid_utf8;    /* bytes that are not valid UTF-8               */
} PasteGuardInfo;

/* Inspect length bytes of text. NULL text is the same as empty text. */
void paste_guard_inspect(const char *text, size_t length, PasteGuardInfo *info);

/* True when the user must review the paste first. Line breaks are only a
 * risk when the program has not enabled bracketed paste; control, bidi and
 * end-marker characters always are. */
bool paste_guard_needs_confirm(const PasteGuardInfo *info, bool bracketed);

/* True when the trimmed text can be inserted without anything running:
 * either the program brackets pastes, or there is a single line. */
bool paste_guard_can_insert_without_running(const PasteGuardInfo *info,
                                            bool bracketed);

/* Write a printable, valid UTF-8, NUL-terminated preview of text into out.
 * Control characters appear as ^X, bidi and C1 characters as <U+XXXX>,
 * invalid bytes as '?'. Long lines and extra lines are cut and marked.
 * Returns the number of bytes written, not counting the NUL. */
size_t paste_guard_preview(const char *text, size_t length, char *out,
                           size_t capacity);

/* Write the dialog body (findings, preview and what each button does) into
 * out. Returns the number of bytes written, not counting the NUL. */
size_t paste_guard_describe(const char *text, size_t length,
                            const PasteGuardInfo *info, bool bracketed,
                            char *out, size_t capacity);

/* Run the paste guard checks. Returns the number of failures. */
int paste_guard_selftest(void);

#endif /* TERMICA_PASTE_GUARD_H */
