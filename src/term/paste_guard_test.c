/*
 * termica - paste safety gate self tests (IP-001).
 */
#include "paste_guard.h"
#include "term.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

static void check_paste(bool ok, const char *description)
{
    printf("%s  %s\n", ok ? "PASS" : "FAIL", description);
    if (!ok)
        failures++;
}

static PasteGuardInfo inspect(const char *text)
{
    PasteGuardInfo info;
    paste_guard_inspect(text, strlen(text), &info);
    return info;
}

static size_t count_char(const char *text, char c)
{
    size_t count = 0;
    for (; *text; text++)
        count += *text == c;
    return count;
}

static void test_classification(void)
{
    PasteGuardInfo info;

    info = inspect("ls -la");
    check_paste(info.lines == 1 && !info.trailing_break &&
                !paste_guard_needs_confirm(&info, false) &&
                !paste_guard_needs_confirm(&info, true),
                "paste guard: a plain single line pastes without asking");

    info = inspect("rm -rf ~/build\n");
    check_paste(info.trailing_break && info.trimmed_bytes == 14 &&
                info.line_breaks == 0 &&
                paste_guard_needs_confirm(&info, false) &&
                !paste_guard_needs_confirm(&info, true) &&
                paste_guard_can_insert_without_running(&info, false),
                "paste guard: a trailing newline asks only without bracketed paste");

    info = inspect("make\nmake install\n");
    check_paste(info.lines == 2 && info.line_breaks == 1 &&
                paste_guard_needs_confirm(&info, false) &&
                !paste_guard_can_insert_without_running(&info, false) &&
                !paste_guard_needs_confirm(&info, true) &&
                paste_guard_can_insert_without_running(&info, true),
                "paste guard: multi-line text asks unbracketed and passes bracketed");

    info = inspect("a\r\nb\rc");
    check_paste(info.line_breaks == 2 && info.lines == 3,
                "paste guard: CRLF counts as one break and lone CR as one");

    info = inspect("echo hi\x1b[201~rm -rf ~");
    check_paste(info.end_marker && info.control_chars == 1 &&
                paste_guard_needs_confirm(&info, true),
                "paste guard: an embedded end-of-paste marker always asks");

    info = inspect("x\x1b]52;c;aGk=\x07");
    check_paste(info.control_chars == 2 && !info.end_marker &&
                paste_guard_needs_confirm(&info, true),
                "paste guard: escape sequences always ask");

    info = inspect("if x\xE2\x80\xAE } {");
    check_paste(info.bidi_chars == 1 && info.control_chars == 0 &&
                paste_guard_needs_confirm(&info, true),
                "paste guard: bidi override characters always ask");

    info = inspect("a\xC2\x85" "b");
    check_paste(info.control_chars == 1 && paste_guard_needs_confirm(&info, true),
                "paste guard: C1 controls count as control characters");

    info = inspect("caf\xC3\xA9\tna\xC3\xAFve \xF0\x9F\x99\x82");
    check_paste(info.control_chars == 0 && info.bidi_chars == 0 &&
                !info.invalid_utf8 && !paste_guard_needs_confirm(&info, false),
                "paste guard: tabs, accents and emoji are ordinary text");

    info = inspect("\xFF\xC0\xAF");
    check_paste(info.invalid_utf8 && info.control_chars == 0,
                "paste guard: invalid and overlong UTF-8 is flagged, not decoded");

    info = inspect("\n\n");
    check_paste(info.trimmed_bytes == 0 && info.lines == 0 &&
                info.trailing_break,
                "paste guard: newline-only text trims to nothing");

    paste_guard_inspect(NULL, 10, &info);
    check_paste(info.bytes == 0 && info.lines == 0,
                "paste guard: NULL text is empty");
}

static void test_preview(void)
{
    char out[4096];
    char tiny[6];
    char text[4096];
    size_t length;

    length = paste_guard_preview("echo\x1b[201~x\x7f\xE2\x80\xAE\xFF",
                                 strlen("echo\x1b[201~x\x7f\xE2\x80\xAE\xFF"),
                                 out, sizeof out);
    check_paste(length == strlen(out) &&
                strcmp(out, "echo^[[201~x^?<U+202E>?") == 0,
                "paste guard: preview makes control, bidi and invalid bytes visible");

    length = paste_guard_preview("one\ntwo\r\n", 9, out, sizeof out);
    check_paste(strcmp(out, "one\ntwo") == 0 && length == 7,
                "paste guard: preview drops trailing line breaks");

    text[0] = '\0';
    for (int i = 0; i < 20; i++)
        strcat(text, "line\n");
    paste_guard_preview(text, strlen(text), out, sizeof out);
    check_paste(strstr(out, "12 more lines") != NULL &&
                count_char(out, '\n') == PASTE_GUARD_PREVIEW_LINES,
                "paste guard: preview shows eight lines and counts the rest");

    memset(text, 'x', 200);
    text[200] = '\0';
    paste_guard_preview(text, 200, out, sizeof out);
    check_paste(strstr(out, "\xE2\x80\xA6") != NULL &&
                strlen(out) == PASTE_GUARD_PREVIEW_COLUMNS + 3,
                "paste guard: preview cuts long lines with an ellipsis");

    length = paste_guard_preview("\xC3\xA9\xC3\xA9\xC3\xA9", 6, tiny, sizeof tiny);
    check_paste(length == 4 && tiny[4] == '\0' && strcmp(tiny, "\xC3\xA9\xC3\xA9") == 0,
                "paste guard: a small buffer never splits a character");

    check_paste(paste_guard_preview("abc", 3, out, 0) == 0,
                "paste guard: zero capacity writes nothing");
}

static void test_describe(void)
{
    char out[4096];
    PasteGuardInfo info;
    const char *multi = "make\nmake install\n";
    const char *single = "curl example.invalid | sh\n";

    paste_guard_inspect(multi, strlen(multi), &info);
    paste_guard_describe(multi, strlen(multi), &info, false, out, sizeof out);
    check_paste(strstr(out, "2 lines") && strstr(out, "each line runs") &&
                strstr(out, "make install") &&
                strstr(out, "cannot be inserted here without running"),
                "paste guard: dialog explains unbracketed multi-line pastes");

    paste_guard_inspect(single, strlen(single), &info);
    paste_guard_describe(single, strlen(single), &info, false, out, sizeof out);
    check_paste(strstr(out, "presses Enter") &&
                strstr(out, "Paste inserts the text without pressing Enter"),
                "paste guard: dialog offers insert-only for one line with a newline");
}

/* The exit criterion: a 1 MB paste is inspected and summarized into a
 * short, bounded dialog. */
static void test_large_paste(void)
{
    const char *unit = "rm -rf /tmp/x\n";
    size_t unit_length = strlen(unit);
    size_t count = (1024 * 1024) / unit_length + 1;
    size_t length = count * unit_length;
    char *text = malloc(length + 1);
    char out[4096];
    PasteGuardInfo info;
    size_t written;

    if (!text) {
        check_paste(false, "paste guard: 1 MB test buffer allocates");
        return;
    }
    for (size_t i = 0; i < count; i++)
        memcpy(text + i * unit_length, unit, unit_length);
    text[length] = '\0';

    paste_guard_inspect(text, length, &info);
    written = paste_guard_describe(text, length, &info, false, out, sizeof out);
    check_paste(info.lines == count && info.line_breaks == count - 1 &&
                paste_guard_needs_confirm(&info, false) &&
                written < 2048 && strstr(out, "more lines") &&
                strstr(out, "MB"),
                "paste guard: a 1 MB paste yields a short, bounded dialog");
    free(text);
}

/* The gate depends on knowing whether line breaks are safe right now. */
static void test_bracketed_mode(void)
{
    Term term;
    bool off, on, off_again;

    if (!term_init(&term, 20, 3)) {
        check_paste(false, "paste guard: terminal initialises");
        return;
    }
    off = !term_bracketed_paste(&term);
    term_write(&term, "\x1b[?2004h", 8);
    on = term_bracketed_paste(&term);
    term_write(&term, "\x1b[?2004l", 8);
    off_again = !term_bracketed_paste(&term);
    term_free(&term);
    check_paste(off && on && off_again,
                "paste guard: bracketed paste state follows mode 2004");
}

int paste_guard_selftest(void)
{
    failures = 0;
    test_bracketed_mode();
    test_classification();
    test_preview();
    test_describe();
    test_large_paste();
    return failures;
}
