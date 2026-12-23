/*
 * termica - the self test from the docs.
 *
 * https://lib.ghostty.org/vt/first-terminal.html walks through the whole
 * flow: create a terminal, write bytes into it, read the screen back out
 * and draw it. This runs exactly that flow, plus the few extras the app
 * depends on (colors, cursor, wide characters, key encoding, resize), and
 * prints PASS or FAIL for each check.
 *
 * Run it with:  termica --selftest
 */

#include "term.h"
#include "pty.h"
#include "chrome.h"
#include "embed.h"
#include "font_lookup.h"
#include "git.h"
#include "desktop_signal.h"
#include "diagnostics.h"
#include "hyperlink.h"
#include "glyph.h"
#include "image.h"
#include "input.h"
#include "keys.h"
#include "layout.h"
#include "lua_engine.h"
#include <lua.h>
#include "ipc.h"
#include "paste_guard.h"
#include "project.h"
#include "layout_presets.h"
#include "inbox.h"
#include "cast.h"
#include "redact.h"
#include "tab_style.h"
#include "close_guard.h"
#include "doctor.h"
#include "serial.h"
#include "lua_serial.h"
#include "shell_path.h"
#include "spawn_profile.h"
#include "attention.h"
#include "program_status.h"
#include "command_risk.h"
#include "i18n.h"
#include "a11y.h"
#include "update.h"
#include "plugin.h"
#include "ssh_config.h"
#include "ssh_mux.h"
#include "approvals.h"
#include "agent_ledger.h"
#include "agent_ledger_store.h"
#include "palette.h"
#include "cursor_fx.h"
#include "pathlink.h"
#include "copy_motion.h"
#include "export.h"
#include "copilot_poll.h"
#include "settings.h"
#include "statusbar.h"
#include "style.h"
#include "ui_layout.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

int config_test(void);
int search_selftest(void);
int glyph_atlas_selftest(void);
int resources_selftest(void);
int ui_selftest(void);
#ifndef _WIN32
int pty_posix_selftest(void);
int git_posix_selftest(void);
int font_posix_selftest(void);
int config_watch_posix_selftest(void);
int hyperlink_posix_selftest(void);
#endif

int mux_selftest(void);

static int failure_count;

static void check(bool passed, const char *description)
{
    printf("%s  %s\n", passed ? "PASS" : "FAIL", description);
    if (!passed)
        failure_count++;
}

/* Write a C string into the terminal. */
static void write_string(GhosttyTerminal terminal, const char *text)
{
    ghostty_terminal_vt_write(terminal, (const uint8_t *)text, strlen(text));
}

/* The whole screen as plain text, as the formatter produces it. The caller
 * frees the result with free(). */
static char *screen_text(GhosttyTerminal terminal)
{
    GhosttyFormatter formatter = NULL;
    GhosttyFormatterFormat format = GHOSTTY_FORMATTER_FORMAT_PLAIN;
    bool trim = true;
    uint8_t *buffer = NULL;
    size_t length = 0;
    char *text;

    if (ghostty_formatter_terminal_new(NULL, &formatter, terminal)
            != GHOSTTY_SUCCESS)
        return NULL;
    if (ghostty_formatter_set(formatter, GHOSTTY_FORMATTER_OPT_EMIT, &format)
            != GHOSTTY_SUCCESS ||
        ghostty_formatter_set(formatter, GHOSTTY_FORMATTER_OPT_TRIM, &trim)
            != GHOSTTY_SUCCESS ||
        ghostty_formatter_format_alloc(formatter, NULL, &buffer, &length)
            != GHOSTTY_SUCCESS) {
        ghostty_formatter_free(formatter);
        return NULL;
    }
    ghostty_formatter_free(formatter);

    text = (char *)malloc(length + 1);
    if (!text) {
        ghostty_free(NULL, buffer, length);
        return NULL;
    }
    if (length > 0)
        memcpy(text, buffer, length);
    text[length] = '\0';
    ghostty_free(NULL, buffer, length);
    return text;
}

/* Is the given line of the formatted screen exactly the expected text? */
static bool line_is(const char *text, int line_index, const char *expected)
{
    const char *line = text;
    size_t length;
    int index;

    for (index = 0; index < line_index; index++) {
        const char *newline = strchr(line, '\n');
        if (!newline)
            return false;
        line = newline + 1;
    }
    length = strcspn(line, "\n");
    return strlen(expected) == length && memcmp(line, expected, length) == 0;
}

/* What is in one cell of the screen? */
typedef struct CellInfo {
    bool found;
    uint32_t codepoint;
    GhosttyCellWide wide;
    GhosttyStyle style;
    bool has_foreground;
    GhosttyColorRgb foreground;
    bool has_background;
    GhosttyColorRgb background;
} CellInfo;

static bool cell_info(GhosttyRenderState render_state, int column, int row,
                      CellInfo *out)
{
    GhosttyRenderStateRowIterator row_iterator = NULL;
    GhosttyRenderStateRowCells cell_iterator = NULL;
    bool found = false;
    int current_column = 0;

    memset(out, 0, sizeof *out);
    if (ghostty_render_state_row_iterator_new(NULL, &row_iterator)
            != GHOSTTY_SUCCESS)
        return false;
    if (ghostty_render_state_row_cells_new(NULL, &cell_iterator)
            != GHOSTTY_SUCCESS) {
        ghostty_render_state_row_iterator_free(row_iterator);
        return false;
    }
    if (ghostty_render_state_get(render_state,
                                 GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR,
                                 &row_iterator) != GHOSTTY_SUCCESS)
        goto done;

    while (!found && ghostty_render_state_row_iterator_next(row_iterator)) {
        int32_t row_position = 0;

        ghostty_render_state_row_get(row_iterator,
                                     GHOSTTY_RENDER_STATE_ROW_DATA_VIEWPORT_Y,
                                     &row_position);
        if (row_position != row)
            continue;
        if (ghostty_render_state_row_get(row_iterator,
                                         GHOSTTY_RENDER_STATE_ROW_DATA_CELLS,
                                         &cell_iterator) != GHOSTTY_SUCCESS)
            goto done;
        current_column = 0;
        while (ghostty_render_state_row_cells_next(cell_iterator)) {
            GhosttyCell raw_cell = 0;

            if (current_column != column) {
                current_column++;
                continue;
            }
            found = true;
            out->found = true;
            if (ghostty_render_state_row_cells_get(
                    cell_iterator, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_RAW,
                    &raw_cell) == GHOSTTY_SUCCESS) {
                ghostty_cell_get(raw_cell, GHOSTTY_CELL_DATA_CODEPOINT,
                                 &out->codepoint);
                ghostty_cell_get(raw_cell, GHOSTTY_CELL_DATA_WIDE, &out->wide);
            }
            ghostty_render_state_row_cells_get(
                cell_iterator, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_STYLE,
                &out->style);
            out->has_foreground = ghostty_render_state_row_cells_get(
                cell_iterator, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_FG_COLOR,
                &out->foreground) == GHOSTTY_SUCCESS;
            out->has_background = ghostty_render_state_row_cells_get(
                cell_iterator, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_BG_COLOR,
                &out->background) == GHOSTTY_SUCCESS;
            current_column++;
        }
    }

done:
    ghostty_render_state_row_cells_free(cell_iterator);
    ghostty_render_state_row_iterator_free(row_iterator);
    return found;
}

/* The cursor position in cells, as the render state reports it. */
static bool cursor_position(GhosttyRenderState render_state, int *column,
                            int *row)
{
    GhosttyRenderStateCursor cursor =
        GHOSTTY_INIT_SIZED(GhosttyRenderStateCursor);

    if (ghostty_render_state_get(render_state, GHOSTTY_RENDER_STATE_DATA_CURSOR,
                                 &cursor) != GHOSTTY_SUCCESS)
        return false;
    if (!cursor.viewport_has_value)
        return false;
    *column = cursor.viewport_x;
    *row = cursor.viewport_y;
    return true;
}

/* ---- the checks ---------------------------------------------------------- */

/* The exact example from the docs. */
static void test_documented_screen(void)
{
    GhosttyTerminal terminal = NULL;
    char *screen;

    if (ghostty_terminal_new(NULL, &terminal, 80, 24) != GHOSTTY_SUCCESS) {
        check(false, "terminal created");
        return;
    }

    write_string(terminal, "Hello, World!\r\n");
    /* ANSI color codes: ESC[1;32m = bold green, ESC[0m = reset */
    write_string(terminal, "\x1b[1;32mGreen Text\x1b[0m\r\n");
    /* Cursor positioning: ESC[1;1H = move to row 1, column 1 */
    write_string(terminal, "\x1b[1;1HTop-left corner\r\n");
    /* Cursor movement: ESC[5B = move down 5 lines */
    write_string(terminal, "\x1b[5B");
    write_string(terminal, "Moved down!\r\n");
    /* Erase line: ESC[2K = clear entire line */
    write_string(terminal, "\x1b[2K");
    write_string(terminal, "New content\r\n");
    write_string(terminal, "Line A\r\nLine B\r\nLine C\r\n");

    screen = screen_text(terminal);
    if (!screen) {
        check(false, "screen formatted");
        ghostty_terminal_free(terminal);
        return;
    }

    /* The cursor moved to row 1 before writing, so "Top-left corner"
     * covers "Hello, World!". */
    check(line_is(screen, 0, "Top-left corner"), "row 0 is 'Top-left corner'");
    check(line_is(screen, 1, "Green Text"), "row 1 is 'Green Text'");
    check(line_is(screen, 6, "Moved down!"), "row 6 is 'Moved down!'");
    check(line_is(screen, 7, "New content"), "row 7 is 'New content'");
    check(line_is(screen, 8, "Line A"), "row 8 is 'Line A'");
    check(line_is(screen, 9, "Line B"), "row 9 is 'Line B'");
    check(line_is(screen, 10, "Line C"), "row 10 is 'Line C'");

    free(screen);
    ghostty_terminal_free(terminal);
}

/* SGR colors and attributes reach the cells. */
static void test_colors_and_attributes(void)
{
    GhosttyTerminal terminal = NULL;
    GhosttyRenderState render_state = NULL;
    GhosttyColorRgb palette[256];
    CellInfo cell;

    if (ghostty_terminal_new(NULL, &terminal, 40, 5) != GHOSTTY_SUCCESS ||
        ghostty_render_state_new(NULL, &render_state) != GHOSTTY_SUCCESS) {
        check(false, "render state created");
        return;
    }

    write_string(terminal,
        "\x1b[1;32mG\x1b[0m\x1b[4mU\x1b[0m\x1b[38;2;255;128;0mR\x1b[0m\r\n");
    ghostty_render_state_update(render_state, terminal);
    ghostty_render_state_get(render_state,
                             GHOSTTY_RENDER_STATE_DATA_COLOR_PALETTE, palette);

    if (cell_info(render_state, 0, 0, &cell)) {
        check((cell.style.flags & GHOSTTY_STYLE_FLAG_BOLD) != 0, "bold flag");
        /* SGR 32 is palette entry 2. The render state resolves it for us. */
        check(cell.has_foreground && cell.foreground.r == palette[2].r &&
              cell.foreground.g == palette[2].g &&
              cell.foreground.b == palette[2].b,
              "green foreground from the palette");
    } else {
        check(false, "cell 0,0 found");
    }

    if (cell_info(render_state, 1, 0, &cell)) {
        check(GHOSTTY_STYLE_UNDERLINE(cell.style) != GHOSTTY_SGR_UNDERLINE_NONE,
              "underline flag");
    } else {
        check(false, "cell 1,0 found");
    }

    if (cell_info(render_state, 2, 0, &cell)) {
        check(cell.has_foreground && cell.foreground.r == 255 &&
              cell.foreground.g == 128 && cell.foreground.b == 0,
              "truecolor foreground");
    } else {
        check(false, "cell 2,0 found");
    }

    ghostty_render_state_free(render_state);
    ghostty_terminal_free(terminal);
}

/* The cursor moves, and the erase sequence clears a line. */
static void test_cursor_and_erase(void)
{
    GhosttyTerminal terminal = NULL;
    GhosttyRenderState render_state = NULL;
    CellInfo cell;
    int column = 0;
    int row = 0;

    if (ghostty_terminal_new(NULL, &terminal, 40, 5) != GHOSTTY_SUCCESS ||
        ghostty_render_state_new(NULL, &render_state) != GHOSTTY_SUCCESS) {
        check(false, "terminal created");
        return;
    }

    write_string(terminal, "abc\r\ndef\r\n");
    write_string(terminal, "\x1b[3;5H");
    ghostty_render_state_update(render_state, terminal);
    check(cursor_position(render_state, &column, &row) && column == 4 &&
          row == 2, "cursor at row 3, col 5");

    /* Erase the second line. */
    write_string(terminal, "\x1b[2;1H");
    write_string(terminal, "\x1b[2K");
    ghostty_render_state_update(render_state, terminal);
    check(cell_info(render_state, 0, 1, &cell) && cell.codepoint == 0,
          "erase line clears the row");
    check(cell_info(render_state, 0, 0, &cell) && cell.codepoint == 'a',
          "erase leaves the other rows alone");

    ghostty_render_state_free(render_state);
    ghostty_terminal_free(terminal);
}

/* A wide character takes two cells: the head has the text, the tail is a
 * spacer that must not be drawn. */
static void test_wide_character(void)
{
    GhosttyTerminal terminal = NULL;
    GhosttyRenderState render_state = NULL;
    CellInfo head;
    CellInfo tail;

    if (ghostty_terminal_new(NULL, &terminal, 10, 3) != GHOSTTY_SUCCESS ||
        ghostty_render_state_new(NULL, &render_state) != GHOSTTY_SUCCESS) {
        check(false, "terminal created");
        return;
    }

    /* U+4E2D, a CJK ideograph: two cells wide. */
    write_string(terminal, "\xe4\xb8\xad");
    ghostty_render_state_update(render_state, terminal);

    if (cell_info(render_state, 0, 0, &head) &&
        cell_info(render_state, 1, 0, &tail)) {
        check(head.codepoint == 0x4E2D, "wide character in the head cell");
        check(head.wide == GHOSTTY_CELL_WIDE_WIDE, "head cell is wide");
        check(tail.wide == GHOSTTY_CELL_WIDE_SPACER_TAIL,
              "tail cell is a spacer");
    } else {
        check(false, "wide character cells found");
    }

    ghostty_render_state_free(render_state);
    ghostty_terminal_free(terminal);
}

/* The key encoder turns key presses into the bytes a program expects. */
static void test_key_encoding(void)
{
    Term term;
    uint8_t buffer[32];
    size_t byte_count;

    if (!term_init(&term, 80, 24)) {
        check(false, "terminal created");
        return;
    }

    byte_count = term_encode_key(&term, GHOSTTY_KEY_ACTION_PRESS,
                                 GHOSTTY_KEY_ARROW_UP, 0, 0, buffer,
                                 sizeof buffer);
    check(byte_count == 3 && buffer[0] == 0x1b && buffer[1] == '[' &&
          buffer[2] == 'A', "arrow up is CSI A");

    byte_count = term_encode_key(&term, GHOSTTY_KEY_ACTION_PRESS,
                                 GHOSTTY_KEY_A, GHOSTTY_MODS_CTRL, 'a',
                                 buffer, sizeof buffer);
    check(byte_count == 1 && buffer[0] == 0x01, "ctrl+a is 0x01");

    byte_count = term_encode_key(&term, GHOSTTY_KEY_ACTION_PRESS,
                                 GHOSTTY_KEY_ENTER, 0, 0, buffer,
                                 sizeof buffer);
    check(byte_count == 1 && buffer[0] == '\r', "enter is CR");

    byte_count = term_encode_key(&term, GHOSTTY_KEY_ACTION_PRESS,
                                 GHOSTTY_KEY_BACKSPACE, 0, 0, buffer,
                                 sizeof buffer);
    check(byte_count == 1 && buffer[0] == 0x7f, "backspace is DEL");

    byte_count = term_encode_key(&term, GHOSTTY_KEY_ACTION_PRESS,
                                 GHOSTTY_KEY_A, 0, 'a', buffer,
                                 sizeof buffer);
    check(byte_count == 0, "a plain letter produces no bytes");

    /* Kitty keyboard mode makes the same plain letter an escape sequence.
     * The input layer must therefore leave text keys to SDL_EVENT_TEXT_INPUT
     * instead of sending both. */
    term_write(&term, "\033[>1u", 5);
    byte_count = term_encode_key(&term, GHOSTTY_KEY_ACTION_PRESS,
                                 GHOSTTY_KEY_A, 0, 'a', buffer,
                                 sizeof buffer);
    check(byte_count == 5 && buffer[0] == 0x1b && buffer[1] == '[' &&
          buffer[2] == '9' && buffer[3] == '7' && buffer[4] == 'u',
          "kitty mode encodes a plain letter as CSI 97 u");

    term_free(&term);
}

/* SDL text input and the key encoder must never both send the same key. */
static void test_key_text_policy(void)
{
    SDL_KeyboardEvent key = { 0 };

    key.key = 'a';
    check(input_key_is_text(&key), "a plain letter is text input");

    key.mod = SDL_KMOD_SHIFT;
    check(input_key_is_text(&key), "a shifted letter is text input");

    key.mod = SDL_KMOD_CTRL;
    check(!input_key_is_text(&key), "ctrl+letter is an escape sequence");

    key.mod = SDL_KMOD_ALT;
    check(!input_key_is_text(&key), "alt+letter is an escape sequence");

    key.mod = SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_MODE;
    check(input_key_is_text(&key), "AltGr-composed text stays text input");

    key.mod = 0;
    key.key = SDLK_ESCAPE;
    check(!input_key_is_text(&key), "escape is an escape sequence");
    key.key = SDLK_RETURN;
    check(!input_key_is_text(&key), "enter is an escape sequence");
    key.key = SDLK_TAB;
    check(!input_key_is_text(&key), "tab is an escape sequence");
    key.key = SDLK_UP;
    check(!input_key_is_text(&key), "arrows are escape sequences");
}

/* Resizing the terminal changes the grid. */
static void test_resize(void)
{
    Term term;
    GhosttyRenderState render_state = NULL;
    uint16_t columns = 0;
    uint16_t rows = 0;

    if (!term_init(&term, 80, 24) ||
        ghostty_render_state_new(NULL, &render_state) != GHOSTTY_SUCCESS) {
        check(false, "terminal created");
        return;
    }

    term_resize(&term, 10, 5, 8, 16);
    ghostty_render_state_update(render_state, term.handle);

    ghostty_render_state_get(render_state, GHOSTTY_RENDER_STATE_DATA_COLS,
                             &columns);
    ghostty_render_state_get(render_state, GHOSTTY_RENDER_STATE_DATA_ROWS,
                             &rows);
    check(columns == 10 && rows == 5, "grid resized to 10x5");

    ghostty_render_state_free(render_state);
    term_free(&term);
}

/* The program sets a window title with OSC 2. */
static void test_title(void)
{
    Term term;

    if (!term_init(&term, 80, 24)) {
        check(false, "terminal created");
        return;
    }

    term_write(&term, "\x1b]2;termica - test\x07", 19);
    check(term.title_changed && strcmp(term.title, "termica - test") == 0,
          "window title from OSC 2");

    term_free(&term);
}

#ifdef _WIN32
/* Run one command through a real ConPTY and collect what came back. The
 * shared helper is what lets the checks below stay small: spawn, drain,
 * report. Returns false when the child could not be started, with the
 * failure text in error. */
static bool pty_run(const wchar_t *command, char *output, size_t capacity,
                    uint32_t *exit_code, char *error, size_t error_size)
{
    Pty    *pty;
    size_t  used = 0;
    uint32_t code = 0;
    bool    exited = false;
    int     spins;

    output[0] = '\0';
    if (exit_code)
        *exit_code = 0;

    pty = pty_spawn(command, 80, 24, NULL, NULL, error, error_size);
    if (!pty)
        return false;

    for (spins = 0; spins < 200; spins++) {
        uint8_t chunk[2048];
        size_t  got = pty_read(pty, chunk, sizeof chunk);

        if (got > 0) {
            size_t room = capacity - 1 - used;
            size_t take = got < room ? got : room;

            if (take > 0) {
                memcpy(output + used, chunk, take);
                used += take;
                output[used] = '\0';
            }
        }
        if (pty_exit_code(pty, &code))
            exited = true;
        /* conhost keeps the pseudoconsole session (and its output pipe)
         * alive until ClosePseudoConsole, so EOF is not the exit signal:
         * stop once the child is gone and the pipe has been quiet for a
         * moment. */
        if (exited && !pty_wait(pty, 100))
            break;
        if (!exited)
            pty_wait(pty, 100);
    }

    if (exit_code)
        *exit_code = code;
    pty_close(pty);
    return exited;
}

/* The only tests that touch a real child process: they prove the pipes, the
 * reader thread, the exit code and the close path work. */
static void test_pty(void)
{
    char     error[256] = "";
    char     output[4096];
    uint32_t code = 0;
    bool     ran;

    ran = pty_run(L"cmd.exe /c \"echo termica-pty-ok\"", output,
                  sizeof output, &code, error, sizeof error);
    if (!ran && error[0]) {
        check(false, "pty spawn");
        printf("      %s\n", error);
        return;
    }
    check(strstr(output, "termica-pty-ok") != NULL,
          "pty output reaches the terminal");
    check(code == 0, "pty child exits with code 0");
    if (strstr(output, "termica-pty-ok") == NULL)
        printf("      output was: %s\n", output);

    /* The codepage question milestone 2 left open. A non-ASCII character
     * that arrives in the child's command line has to come back as the same
     * UTF-8 bytes, whatever the console's own codepage is; if it were
     * translated through an OEM page the sequence below would not match. */
    (void)pty_run(L"cmd.exe /c \"echo caf\u00E9\"", output, sizeof output,
                  &code, error, sizeof error);
    check(strstr(output, "caf\xC3\xA9") != NULL,
          "a non-ASCII argument round-trips as UTF-8");
    if (strstr(output, "caf\xC3\xA9") == NULL)
        printf("      output was: %s\n", output);
}
#endif /* _WIN32 */

/* The text of one viewport row, as the render state reports it, with the
 * trailing blanks removed. */
static void row_text(GhosttyRenderState render_state, int row, char *out,
                     size_t capacity)
{
    GhosttyRenderStateRowIterator rows = NULL;
    GhosttyRenderStateRowCells cells = NULL;
    size_t used = 0;

    out[0] = '\0';
    if (ghostty_render_state_row_iterator_new(NULL, &rows) != GHOSTTY_SUCCESS)
        return;
    if (ghostty_render_state_row_cells_new(NULL, &cells) != GHOSTTY_SUCCESS) {
        ghostty_render_state_row_iterator_free(rows);
        return;
    }
    ghostty_render_state_get(render_state,
                             GHOSTTY_RENDER_STATE_DATA_ROW_ITERATOR, &rows);

    while (ghostty_render_state_row_iterator_next(rows)) {
        int32_t row_position = 0;

        ghostty_render_state_row_get(rows,
                                     GHOSTTY_RENDER_STATE_ROW_DATA_VIEWPORT_Y,
                                     &row_position);
        if (row_position != row)
            continue;
        ghostty_render_state_row_get(rows,
                                     GHOSTTY_RENDER_STATE_ROW_DATA_CELLS,
                                     &cells);
        while (ghostty_render_state_row_cells_next(cells)) {
            uint8_t bytes[64];
            GhosttyBuffer grapheme = { .ptr = bytes, .cap = sizeof bytes };

            ghostty_render_state_row_cells_get(
                cells, GHOSTTY_RENDER_STATE_ROW_CELLS_DATA_GRAPHEMES_UTF8,
                &grapheme);
            if (grapheme.len > 0 && used + grapheme.len + 1 < capacity) {
                memcpy(out + used, grapheme.ptr, grapheme.len);
                used += grapheme.len;
                out[used] = '\0';
            }
        }
        break;
    }
    while (used > 0 && out[used - 1] == ' ')
        out[--used] = '\0';

    ghostty_render_state_row_cells_free(cells);
    ghostty_render_state_row_iterator_free(rows);
}

/* The viewport shows the bottom of the screen; scrolling moves it into the
 * history without the program writing anything. */
static void test_scrollback(void)
{
    Term term;
    GhosttyRenderState render_state = NULL;
    GhosttyTerminalScrollbar bar;
    char line[16];
    char text[128];
    int index;

    if (!term_init(&term, 80, 24) ||
        ghostty_render_state_new(NULL, &render_state) != GHOSTTY_SUCCESS) {
        check(false, "scrollback terminal created");
        return;
    }

    /* Exactly 30 rows, so 6 of them are history for a 24-row grid. */
    for (index = 1; index <= 30; index++) {
        snprintf(line, sizeof line, "L%02d", index);
        term_write(&term, line, strlen(line));
        if (index < 30)
            term_write(&term, "\r\n", 2);
    }

    check(term_viewport_at_bottom(&term), "the viewport follows the bottom");
    ghostty_render_state_update(render_state, term.handle);
    row_text(render_state, 0, text, sizeof text);
    check(strcmp(text, "L07") == 0, "the bottom viewport starts at L07");
    if (strcmp(text, "L07") != 0)
        printf("      row 0 was: %s\n", text);

    term_scroll_rows(&term, -3);
    check(!term_viewport_at_bottom(&term), "scrolling up leaves the bottom");
    ghostty_render_state_update(render_state, term.handle);
    row_text(render_state, 0, text, sizeof text);
    check(strcmp(text, "L04") == 0, "three rows up shows L04");
    if (strcmp(text, "L04") != 0)
        printf("      row 0 was: %s\n", text);

    if (term_scrollbar(&term, &bar)) {
        check(bar.total >= 30 && bar.len == 24 && bar.offset == 3,
              "the scrollbar reports total, length and offset");
        if (!(bar.total >= 30 && bar.len == 24 && bar.offset == 3))
            printf("      total=%llu len=%llu offset=%llu\n",
                   (unsigned long long)bar.total,
                   (unsigned long long)bar.len,
                   (unsigned long long)bar.offset);
    } else {
        check(false, "the scrollbar reports total, length and offset");
    }

    term_scroll_top(&term);
    ghostty_render_state_update(render_state, term.handle);
    row_text(render_state, 0, text, sizeof text);
    check(strcmp(text, "L01") == 0, "scroll to top shows the first row");

    term_scroll_bottom(&term);
    check(term_viewport_at_bottom(&term), "scroll to bottom follows again");
    ghostty_render_state_update(render_state, term.handle);
    row_text(render_state, 0, text, sizeof text);
    check(strcmp(text, "L07") == 0, "the bottom viewport is back");

    ghostty_render_state_free(render_state);
    term_free(&term);
}

/* Selecting cells, words and lines, and reading the text back out. */
static void test_selection(void)
{
    Term term;
    char *text;

    if (!term_init(&term, 80, 24)) {
        check(false, "selection terminal created");
        return;
    }
    term_write(&term, "hello world second\r\n", 20);

    check(!term_selection_has(&term), "nothing is selected at first");

    if (term_selection_cells(&term, 0, 0, 4, 0, false)) {
        check(term_selection_has(&term), "a cell range is installed");
        text = term_selection_text(&term, NULL);
        check(text && strcmp(text, "hello") == 0, "cells 0..4 copy as hello");
        if (text && strcmp(text, "hello") != 0)
            printf("      selection text: %s\n", text);
        free(text);
    } else {
        check(false, "a cell range is installed");
    }

    if (term_selection_word(&term, 6, 0)) {
        text = term_selection_text(&term, NULL);
        check(text && strcmp(text, "world") == 0,
              "a double click copies the whole word");
        free(text);
    } else {
        check(false, "a word can be selected");
    }

    if (term_selection_line(&term, 13, 0)) {
        text = term_selection_text(&term, NULL);
        check(text && strcmp(text, "hello world second") == 0,
              "a triple click copies the whole line");
        free(text);
    } else {
        check(false, "a line can be selected");
    }

    /* A rectangular selection takes only the columns inside the block:
     * row 0 "hello world second" columns 1..3 is "ell", row 1 "abcdef"
     * columns 1..3 is "bcd". */
    term_write(&term, "abcdef\r\n", 8);
    if (term_selection_cells(&term, 1, 0, 3, 1, true)) {
        text = term_selection_text(&term, NULL);
        check(text && strcmp(text, "ell\nbcd") == 0,
              "a block selection takes the columns only");
        if (text && strcmp(text, "ell\nbcd") != 0)
            printf("      block text: %s\n", text);
        free(text);
    } else {
        check(false, "a block can be selected");
    }

    term_selection_clear(&term);
    check(!term_selection_has(&term), "clearing removes the selection");
    check(term_selection_text(&term, NULL) == NULL,
          "an empty selection has no text");

    term_free(&term);
}

/* The mouse encoder follows the program's tracking modes, and focus
 * events come from mode 1004. */
static void test_mouse_and_focus(void)
{
    Term term;
    uint8_t buffer[128];
    size_t bytes;

    if (!term_init(&term, 80, 24)) {
        check(false, "mouse terminal created");
        return;
    }

    check(!term_mouse_tracking(&term), "no mouse tracking by default");
    check(!term_focus_reporting(&term), "no focus reporting by default");

    /* Normal tracking, SGR coordinates, focus events. */
    write_string(term.handle, "\x1b[?1000h\x1b[?1006h\x1b[?1004h");
    check(term_mouse_tracking(&term), "mode 1000 turns tracking on");
    check(term_focus_reporting(&term), "mode 1004 turns focus reporting on");

    /* One cell is 8x16 pixels and the grid fills the window, so the
     * pointer at (8.5, 16.5) sits in column 2, row 2 (1-based). */
    term_resize(&term, 80, 24, 8, 16);
    term_set_geometry(&term, 640, 384, 0, 0, 0, 0);
    term_set_mouse_button(&term, true);

    bytes = term_encode_mouse(&term, GHOSTTY_MOUSE_ACTION_PRESS,
                              GHOSTTY_MOUSE_BUTTON_LEFT, 0, 8.5f, 16.5f,
                              buffer, sizeof buffer);
    check(bytes > 0 && memcmp(buffer, "\x1b[<0;2;2M", 9) == 0,
          "a press is SGR-encoded with the right cell");
    if (!(bytes > 0 && memcmp(buffer, "\x1b[<0;2;2M", 9) == 0)) {
        if (bytes > 0 && bytes < sizeof buffer) {
            buffer[bytes] = '\0';
            printf("      press bytes: %s\n", (char *)buffer);
        } else {
            printf("      press produced %lu bytes\n",
                   (unsigned long)bytes);
        }
    }

    bytes = term_encode_mouse(&term, GHOSTTY_MOUSE_ACTION_RELEASE,
                              GHOSTTY_MOUSE_BUTTON_LEFT, 0, 8.5f, 16.5f,
                              buffer, sizeof buffer);
    check(bytes > 0 && memcmp(buffer, "\x1b[<0;2;2m", 9) == 0,
          "a release ends with the lowercase code");

    term_set_mouse_button(&term, false);
    bytes = term_encode_mouse(&term, GHOSTTY_MOUSE_ACTION_MOTION,
                              GHOSTTY_MOUSE_BUTTON_UNKNOWN, 0, 24.0f, 40.0f,
                              buffer, sizeof buffer);
    check(bytes == 0, "a hover motion is not reported under mode 1000");

    term_write(&term, "\x1b[?1003h", 8);
    bytes = term_encode_mouse(&term, GHOSTTY_MOUSE_ACTION_MOTION,
                              GHOSTTY_MOUSE_BUTTON_UNKNOWN, 0, 24.0f, 40.0f,
                              buffer, sizeof buffer);
    check(bytes > 0, "any-event tracking reports motion");

    bytes = term_encode_focus(&term, true, buffer, sizeof buffer);
    check(bytes == 3 && memcmp(buffer, "\x1b[I", 3) == 0,
          "focus gained is CSI I");
    bytes = term_encode_focus(&term, false, buffer, sizeof buffer);
    check(bytes == 3 && memcmp(buffer, "\x1b[O", 3) == 0,
          "focus lost is CSI O");

    term_free(&term);
}

/* The underline kind has to survive the style layer: a spell-check wave and
 * a hard error are different things and must not draw the same. */
static void test_underline_styles(void)
{
    Term term;
    GhosttyRenderState render_state = NULL;
    GhosttyRenderStateColors colors =
        GHOSTTY_INIT_SIZED(GhosttyRenderStateColors);
    struct { const char *sequence; int expect; const char *what; } cases[] = {
        { "\x1b[4m",   GHOSTTY_SGR_UNDERLINE_SINGLE, "plain SGR 4 is a single line" },
        { "\x1b[4:3m", GHOSTTY_SGR_UNDERLINE_CURLY,  "SGR 4:3 is curly" },
        { "\x1b[4:4m", GHOSTTY_SGR_UNDERLINE_DOTTED, "SGR 4:4 is dotted" },
        { "\x1b[4:5m", GHOSTTY_SGR_UNDERLINE_DASHED, "SGR 4:5 is dashed" },
        { "\x1b[4:2m", GHOSTTY_SGR_UNDERLINE_DOUBLE, "SGR 4:2 is double" },
    };
    size_t index;

    if (!term_init(&term, 80, 24) ||
        ghostty_render_state_new(NULL, &render_state) != GHOSTTY_SUCCESS) {
        check(false, "underline terminal created");
        return;
    }

    for (index = 0; index < sizeof cases / sizeof cases[0]; index++) {
        CellStyle style;
        CellInfo cell;
        bool passed;

        memset(&style, 0, sizeof style);
        /* Reset, home, then one character at (0,0): every case has to be
         * read back from the same place. */
        term_write(&term, "\x1b[0m\x1b[H", strlen("\x1b[0m\x1b[H"));
        term_write(&term, cases[index].sequence, strlen(cases[index].sequence));
        term_write(&term, "x", 1);
        ghostty_render_state_update(render_state, term.handle);
        ghostty_render_state_get(render_state,
                                 GHOSTTY_RENDER_STATE_DATA_COLORS, &colors);

        passed = cell_info(render_state, 0, 0, &cell);
        if (passed) {
            memset(&style, 0, sizeof style);
            style_resolve(&style, &cell.style, cell.has_foreground,
                          cell.foreground, cell.has_background,
                          cell.background, &colors,
                          style_color(colors.foreground, 1.0f),
                          style_color(colors.background, 1.0f), 1.0f, false);
            passed = style.underline &&
                     style.underline_style == cases[index].expect;
        }
        check(passed, cases[index].what);
        if (!passed)
            printf("      got underline=%d style=%d, wanted %d\n",
                   (int)style.underline, style.underline_style,
                   cases[index].expect);
    }

    /* No underline at all must not leave a stale style behind. */
    term_write(&term, "\x1b[0m\x1b[H", strlen("\x1b[0m\x1b[H"));
    term_write(&term, "y", 1);
    ghostty_render_state_update(render_state, term.handle);
    ghostty_render_state_get(render_state, GHOSTTY_RENDER_STATE_DATA_COLORS,
                             &colors);
    {
        CellStyle style;
        CellInfo cell;

        memset(&style, 0, sizeof style);
        if (cell_info(render_state, 0, 0, &cell)) {
            style_resolve(&style, &cell.style, cell.has_foreground,
                          cell.foreground, cell.has_background,
                          cell.background, &colors,
                          style_color(colors.foreground, 1.0f),
                          style_color(colors.background, 1.0f), 1.0f, false);
            check(!style.underline, "reset clears the underline");
        } else {
            check(false, "reset clears the underline");
        }
    }

    ghostty_render_state_free(render_state);
    term_free(&term);
}

static bool eval_lua_settings(Settings *out, const char *code)
{
    char err[256] = "";
    LuaEngine *engine = lua_engine_create("", err, sizeof err);
    Settings candidate = {};
    bool ok;

    if (!engine)
        return false;
    settings_default(&candidate);
    ok = lua_engine_load_string(engine, code, strlen(code), "=selftest",
                                &candidate, err, sizeof err);
    lua_engine_destroy(engine);
    if (ok)
        *out = candidate;
    return ok;
}

/* The settings file: the nested Lua sections, their types and bounds.
 * Nothing here needs a window or the disk. */
static void test_settings(void)
{
    Settings settings;
    char text[4096];
    char long_font[700];
    const char *document =
        "-- a comment\n"
        "return {\n"
        "  font = {\n"
        "    face = [[C:\\fonts\\Maple Mono.ttf]],\n"
        "    size = 13,\n"
        "  },\n"
        "  window = {\n"
        "    opacity = 0.5,\n"
        "    backdrop = 'mica',\n"
        "    decoration = 'compact',\n"
        "    title_bar = true,\n"
        "  },\n"
        "  terminal = {\n"
        "    copy_on_select = true,\n"
        "    shell = 'cmd',\n"
        "    osc52 = 'deny',\n"
        "  },\n"
        "}\n";

    settings_default(&settings);
    check(settings.point_size == 11.0f, "default point size is 11");
    check(settings.panel_opacity == 1.0f, "default opacity is 1.0");
    check(settings.backdrop == 1, "default backdrop is mica");
    check(settings.shell == SETTINGS_SHELL_AUTO, "default shell is auto");
    check(settings.osc52 == SETTINGS_OSC52_DENY, "default osc52 is deny");
    check(settings.font[0] == '\0', "default font is the built-in one");
    check(settings.decoration == SETTINGS_DECORATION_NATIVE,
          "default decoration is native");
    check(settings.title_bar, "default title bar is on");

    check(eval_lua_settings(&settings, document),
          "a full Lua config document evaluates");
    check(strcmp(settings.font, "C:\\fonts\\Maple Mono.ttf") == 0,
          "font face is stored");
    check(settings.point_size == 13.0f, "size is stored");
    check(settings.panel_opacity == 0.5f, "opacity is stored");
    check(settings.backdrop == 1, "backdrop is stored");
    check(settings.decoration == SETTINGS_DECORATION_COMPACT,
          "decoration is stored");
    check(settings.title_bar, "title bar is stored");
    check(settings.copy_on_select, "copy-on-select is stored");
    check(settings.shell == SETTINGS_SHELL_CMD, "shell is stored");
    check(settings.osc52 == SETTINGS_OSC52_DENY, "osc52 is stored");

    check(eval_lua_settings(&settings, "return { font = { size = 13.5 } }\n"),
          "a float size parses");
    check(settings.point_size == 13.5f, "float size is stored");

    check(!eval_lua_settings(&settings, "return { font = { size = 0 } }\n"),
          "a zero size is refused");
    check(settings.point_size == 13.5f, "a refused value left it alone");
    check(!eval_lua_settings(&settings, "return { font = { size = 900 } }\n"),
          "a huge size is refused");
    check(!eval_lua_settings(&settings, "return { font = { size = 0/0 } }\n"),
          "a non-finite size is refused");
    check(!eval_lua_settings(&settings, "return { font = { size = 'big' } }\n"),
          "a non-numeric size is refused");

    check(!eval_lua_settings(&settings, "return { window = { opacity = 2 } }\n"),
          "opacity bounds");
    check(!eval_lua_settings(&settings, "return { window = { opacity = 0/0 } }\n"),
          "a non-finite opacity is refused");
    check(!eval_lua_settings(&settings, "return { window = { opacity = 'half' } }\n"),
          "a non-numeric opacity is refused");
    check(settings.panel_opacity == 1.0f || settings.panel_opacity == 0.5f,
          "a refused opacity left it alone");

    check(eval_lua_settings(&settings,
                            "return { terminal = { copy_on_select = false } }\n"),
          "copy-on-select parses");
    check(!settings.copy_on_select, "copy-on-select stored");
    check(!eval_lua_settings(&settings,
                             "return { terminal = { copy_on_select = 'yes' } }\n"),
          "a non-boolean copy-on-select is refused");
    {
        Settings defaults;

        settings_default(&defaults);
        check(defaults.program_status_notifications &&
              eval_lua_settings(&settings,
                  "return { terminal = { program_status_notifications = false } }\n") &&
              !settings.program_status_notifications &&
              !eval_lua_settings(&settings,
                  "return { terminal = { program_status_notifications = 1 } }\n"),
              "program status notifications default on, parse, and need a boolean");
        check(defaults.program_status_width == 32 && defaults.program_status_marquee &&
              strcmp(settings_program_status_icon(&defaults, "cargo"), "") == 0 &&
              settings_program_status_icon(&defaults, "unknown-tool") == nullptr,
              "program status display defaults: 32 columns, marquee, built-in icons");
        check(eval_lua_settings(&settings,
                  "local c = require('termica').config_builder()\n"
                  "c.program_status.icons.cargo = 'R'\n"
                  "c.program_status.icons['my-agent'] = 'A'\n"
                  "c.program_status.icons.docker = ''\n"
                  "c.program_status.width = 20\n"
                  "c.program_status.marquee = false\n"
                  "return c\n") &&
              settings.program_status_width == 20 && !settings.program_status_marquee &&
              strcmp(settings_program_status_icon(&settings, "cargo"), "R") == 0 &&
              strcmp(settings_program_status_icon(&settings, "my-agent"), "A") == 0 &&
              settings_program_status_icon(&settings, "docker") == nullptr &&
              strcmp(settings_program_status_icon(&settings, "git"), "") == 0,
              "program_status icons override the built-ins; an empty icon shows the name");
        check(!eval_lua_settings(&settings, "return { program_status = { width = -1 } }\n") &&
              !eval_lua_settings(&settings, "return { program_status = { width = 2.5 } }\n") &&
              !eval_lua_settings(&settings, "return { program_status = { marquee = 'yes' } }\n") &&
              !eval_lua_settings(&settings,
                  "return { program_status = { icons = { ['bad name'] = 'x' } } }\n") &&
              !eval_lua_settings(&settings,
                  "return { program_status = { icons = { cargo = 7 } } }\n") &&
              !eval_lua_settings(&settings, "return { program_status = { speed = 1 } }\n"),
              "bad program_status settings are refused");
    }

    check(eval_lua_settings(&settings,
                            "return { window = { backdrop = 'mica_alt' } }\n"),
          "mica_alt parses");
    check(settings.backdrop == 2, "mica_alt stored");
    check(eval_lua_settings(&settings,
                            "return { window = { backdrop = 'glass' } }\n"),
          "glass backdrop parses");
    check(settings.backdrop == 4, "glass backdrop stored");
    check(eval_lua_settings(&settings,
                            "return { window = { backdrop = 'liquid_glass' } }\n"),
          "liquid_glass alias parses");
    check(settings.backdrop == 4, "liquid_glass alias maps to glass");
    check(eval_lua_settings(&settings,
                            "return { window = { backdrop = 'liquid-glass' } }\n"),
          "liquid-glass alias parses");
    check(settings.backdrop == 4, "liquid-glass alias maps to glass");
    check(eval_lua_settings(&settings,
                            "return { window = { backdrop = 'glass_dark' } }\n"),
          "glass_dark backdrop parses");
    check(settings.backdrop == 5, "glass_dark backdrop stored");
    check(eval_lua_settings(&settings,
                            "return { window = { backdrop = 'glass_alt' } }\n"),
          "glass_alt alias parses");
    check(settings.backdrop == 5, "glass_alt alias maps to glass_dark");
    check(eval_lua_settings(&settings,
                            "return { window = { backdrop = 'glass-obscure' } }\n"),
          "glass-obscure alias parses");
    check(settings.backdrop == 5, "glass-obscure alias maps to glass_dark");
    check(!eval_lua_settings(&settings,
                             "return { window = { backdrop = 'bogus' } }\n"),
          "an unknown backdrop is refused");
    check(settings.backdrop == 5, "a refused backdrop left it alone");

    check(eval_lua_settings(&settings,
                            "return { window = { decoration = 'square' } }\n"),
          "square decoration parses");
    check(settings.decoration == SETTINGS_DECORATION_SQUARE,
          "square decoration stored");
    check(eval_lua_settings(&settings,
                            "return { window = { decoration = 'native' } }\n"),
          "native decoration parses");
    check(settings.decoration == SETTINGS_DECORATION_NATIVE,
          "native decoration stored");
    check(!eval_lua_settings(&settings,
                             "return { window = { decoration = 'fancy' } }\n"),
          "an unknown decoration is refused");
    check(settings.decoration == SETTINGS_DECORATION_NATIVE,
          "a refused decoration left it alone");
    check(!eval_lua_settings(&settings,
                             "return { window = { decoration = 2 } }\n"),
          "a non-string decoration is refused");
    check(!eval_lua_settings(&settings,
                             "return { window = { title_bar = 'yes' } }\n"),
          "a non-boolean title bar is refused");
    check(eval_lua_settings(&settings,
                            "return { window = { title_bar = false } }\n"),
          "title_bar = false parses");
    check(!settings.title_bar, "title_bar = false is stored");

    check(eval_lua_settings(&settings,
                            "return { terminal = { shell = 'pwsh' } }\n"),
          "shell parses");
    check(settings.shell == SETTINGS_SHELL_PWSH, "shell stored");
    check(!eval_lua_settings(&settings,
                             "return { terminal = { shell = 'bash' } }\n"),
          "an unknown shell is refused");
    check(eval_lua_settings(&settings,
                            "return { terminal = { osc52 = 'allow' } }\n"),
          "osc52 parses");
    check(settings.osc52 == SETTINGS_OSC52_ALLOW, "osc52 stored");
    check(!eval_lua_settings(&settings,
                             "return { terminal = { osc52 = 'maybe' } }\n"),
          "an unknown osc52 policy is refused");

    check(eval_lua_settings(&settings,
                            "return { nonsense = 1, other = { foo = 'bar' } }\n"),
          "unknown keys and tables are ignored");
    check(eval_lua_settings(&settings, "-- only a comment\n"),
          "a comment-only document keeps defaults");
    check(settings.point_size == 11.0f, "comment-only keeps default point size");

    settings_default(&settings);
    check(!eval_lua_settings(&settings, "return { font = { size = \n"),
          "malformed Lua is refused");
    check(settings.point_size == 11.0f, "malformed Lua changes nothing");

    check(eval_lua_settings(&settings, "return { font = { face = '' } }\n"),
          "an empty font face parses");
    check(settings.font[0] == '\0', "an empty font face is stored");

    memset(long_font, 'a', 600);
    long_font[600] = '\0';
    snprintf(text, sizeof text, "return { font = { face = '%s' } }\n", long_font);
    check(!eval_lua_settings(&settings, text),
          "an oversized font face is refused");
    check(settings.font[0] == '\0', "the oversized face left the font alone");
}

/* What a program asked for the clipboard. The library decodes the payload
 * and hands the app the text, so this checks the copy, the clear request
 * and that the app's answer is what reaches the terminal. */
static char clipboard_text[512];
static size_t clipboard_calls;
static int clipboard_answer = TERM_CLIPBOARD_ALLOWED;

static TermClipboardResult record_clipboard(void *userdata, const char *text,
                                            size_t length, const char *name)
{
    (void)userdata;
    (void)name;
    clipboard_calls++;
    if (length >= sizeof clipboard_text)
        length = sizeof clipboard_text - 1;
    memcpy(clipboard_text, text, length);
    clipboard_text[length] = '\0';
    return (TermClipboardResult)clipboard_answer;
}

static void term_write_text(Term *term, const char *text)
{
    term_write(term, text, strlen(text));
}

static void test_clipboard_write(void)
{
    Term term;

    if (!term_init(&term, 80, 24)) {
        check(false, "clipboard terminal created");
        return;
    }
    term_set_clipboard_write(&term, record_clipboard, NULL);

    clipboard_calls = 0;
    clipboard_text[0] = '\0';
    clipboard_answer = TERM_CLIPBOARD_ALLOWED;
    term_write_text(&term, "\x1b]52;c;b3NjNTItd29ya3M=\x07");
    check(clipboard_calls == 1, "an OSC 52 write reaches the app");
    check(strcmp(clipboard_text, "osc52-works") == 0,
          "the payload arrives decoded");
    if (strcmp(clipboard_text, "osc52-works") != 0)
        printf("      got: [%s]\n", clipboard_text);

    /* Multiple lines survive the round trip. */
    clipboard_calls = 0;
    term_write_text(&term, "\x1b]52;c;dHdvDQpsaW5lcw==\x07");
    check(clipboard_calls == 1 &&
              strcmp(clipboard_text, "two\r\nlines") == 0,
          "a multi-line payload is kept whole");

    /* A clear request comes through as empty text, not as no call. */
    clipboard_calls = 0;
    clipboard_text[0] = 'x';
    term_write_text(&term, "\x1b]52;c;\x07");
    check(clipboard_calls == 1 && clipboard_text[0] == '\0',
          "an empty payload asks to clear");

    /* Denying must not crash: the library's reply path is what changes. */
    clipboard_answer = TERM_CLIPBOARD_DENIED;
    clipboard_calls = 0;
    term_write_text(&term, "\x1b]52;c;b3NjNTItd29ya3M=\x07");
    check(clipboard_calls == 1, "a denied write is still offered to the app");

    /* Without a handler the request is ignored rather than fatal. */
    term_set_clipboard_write(&term, NULL, NULL);
    term_write_text(&term, "\x1b]52;c;b3NjNTItd29ya3M=\x07");
    check(true, "no handler means no crash");

    term_free(&term);
}

static char clipboard_reply[1024];
static size_t clipboard_reply_length;
static bool clipboard_read_allowed;

static void record_terminal_reply(void *userdata, const void *data, size_t length)
{
    size_t available = sizeof clipboard_reply - 1 - clipboard_reply_length;
    (void)userdata;
    if (length > available)
        length = available;
    memcpy(clipboard_reply + clipboard_reply_length, data, length);
    clipboard_reply_length += length;
    clipboard_reply[clipboard_reply_length] = '\0';
}

static TermClipboardResult test_clipboard_read_handler(void *userdata,
                                                       const char *name,
                                                       bool granted, char **text)
{
    (void)userdata;
    (void)name;
    (void)granted;
    if (!clipboard_read_allowed)
        return TERM_CLIPBOARD_DENIED;
    *text = SDL_strdup("clipboard secret");
    return *text ? TERM_CLIPBOARD_ALLOWED : TERM_CLIPBOARD_UNSUPPORTED;
}

static void test_terminal_effects(void)
{
    Term term;
    TermNotification notification;
    size_t limit = 0;

    if (!term_init(&term, 80, 24)) {
        check(false, "initialize terminal for effects");
        return;
    }
    term_set_writer(&term, record_terminal_reply, NULL);
    term_set_clipboard_read(&term, test_clipboard_read_handler, NULL);
    clipboard_read_allowed = true;
    clipboard_reply_length = 0;
    clipboard_reply[0] = '\0';
    term_write_text(&term, "\x1b]52;c;?\x07");
    check(strstr(clipboard_reply, "Y2xpcGJvYXJkIHNlY3JldA==") != NULL,
          "allowed OSC 52 read returns the clipboard text");
    clipboard_read_allowed = false;
    clipboard_reply_length = 0;
    clipboard_reply[0] = '\0';
    term_write_text(&term, "\x1b]52;c;?\x07");
    check(strstr(clipboard_reply, "Y2xpcGJvYXJkIHNlY3JldA==") == NULL,
          "denied OSC 52 read never returns the clipboard text");

    term_resize(&term, 80, 24, 9, 18);
    clipboard_reply_length = 0;
    clipboard_reply[0] = '\0';
    term_write_text(&term, "\x1b[14t");
    check(strcmp(clipboard_reply, "\x1b[4;432;720t") == 0,
          "XTWINOPS CSI 14 t reports window size in pixels");
    clipboard_reply_length = 0;
    clipboard_reply[0] = '\0';
    term_write_text(&term, "\x1b[16t");
    check(strcmp(clipboard_reply, "\x1b[6;18;9t") == 0,
          "XTWINOPS CSI 16 t reports cell size in pixels");
    clipboard_reply_length = 0;
    clipboard_reply[0] = '\0';
    term_write_text(&term, "\x1b[18t");
    check(strcmp(clipboard_reply, "\x1b[8;24;80t") == 0,
          "XTWINOPS CSI 18 t reports window size in cells");

    check(term_set_scrollback_lines(&term, 1000) &&
              ghostty_terminal_get(term.handle, GHOSTTY_TERMINAL_DATA_SCROLLBACK_MAX_LINES,
                                   &limit) == GHOSTTY_SUCCESS && limit == 1000,
          "configured scrollback line limit reaches the terminal");
    term_write_text(&term, "\x1b]777;notify;Title;Body\x07");
    check(term_take_notification(&term, &notification) &&
              strcmp(notification.title, "Title") == 0 &&
              strcmp(notification.body, "Body") == 0,
          "OSC 777 notification is queued with its title and body");
    term_write_text(&term, "\x1b]9;4;1;42\x07");
    check(term.progress_changed &&
              term.progress.state == GHOSTTY_TERMINAL_PROGRESS_STATE_SET &&
              term.progress.progress == 42,
          "OSC 9;4 progress reaches the terminal callback");
    term.progress_changed = false;
    {
        uint32_t ends = term.command_end_count;

        term_write_text(&term, "\x1b]133;C\x07\x1b]133;D;0\x07");
        check(term.progress_changed &&
                  term.progress.state == GHOSTTY_TERMINAL_PROGRESS_STATE_REMOVE,
              "the end of a command clears the progress it left behind");
        check(term.command_end_count == ends + 1 && !term.command_running,
              "a command that starts and ends in one batch is still counted");
        term_write_text(&term, "\x1b]133;D;0\x07");
        check(term.command_end_count == ends + 1,
              "an end without a running command is not counted again");
    }
    term_free(&term);
}

/* IP-102: command blocks from OSC 133. */
static char *block_output(Term *term, const Block *block)
{
    GhosttyTerminalScrollbar bar = { 0 };
    BlockRows rows;

    if (!block || !term_scrollbar(term, &bar) || !blocks_rows(block, bar.total, &rows) ||
        rows.last < rows.output_first)
        return NULL;
    return term_screen_range_text(term, rows.output_first, 0, rows.last, 1u << 20);
}

static bool block_output_is(Term *term, const Block *block, const char *want)
{
    char *text = block_output(term, block);
    bool same = text ? strcmp(text, want) == 0 : want[0] == '\0';

    if (!same)
        fprintf(stderr, "  block output: [%s], want [%s]\n", text ? text : "(none)", want);
    free(text);
    return same;
}

static void test_command_blocks(void)
{
    static const char pwsh[] =
        "\x1b]133;A\x07PS> \x1b]133;B\x07" "echo hi\x1b]133;C;cmdline_url=echo%20hi\x07"
        "\r\nhi\r\nthere\r\n\x1b]133;D;3\x07";
    Term term;
    Block *b;
    int count;

    if (!term_init(&term, 40, 6)) {
        check(false, "term_init for command blocks");
        return;
    }

    /* PowerShell style: C at the end of the input line, with the command. */
    term_write_text(&term, pwsh);
    b = blocks_newest(&term.blocks, 0);
    check(b && b->state == BLOCK_DONE && b->has_exit && b->exit_code == 3,
          "a block records the exit code from 133;D");
    check(b && strcmp(b->command, "echo hi") == 0 && b->command_from_shell,
          "a block takes the command from cmdline_url");
    check(block_output_is(&term, b, "hi\nthere"),
          "copy output excludes the prompt and the command line");

    /* No exit code, no command line: C at the start of the output. */
    term_write_text(&term, "\x1b]133;A\x07$ \x1b]133;B\x07ls -la\r\n\x1b]133;C\x07"
                           "file1\r\nfile2\r\n\x1b]133;D\x07");
    b = blocks_newest(&term.blocks, 0);
    check(b && b->state == BLOCK_DONE && !b->has_exit,
          "an end without an exit code leaves the exit unknown");
    check(b && strcmp(b->command, "ls -la") == 0 && !b->command_from_shell,
          "without cmdline_url the command comes from the input on screen");
    check(block_output_is(&term, b, "file1\nfile2"),
          "output starts on the row where C was sent at column 0");

    /* The same sequence split at every byte. */
    count = term.blocks.count;
    for (size_t i = 0; pwsh[i]; i++)
        term_write(&term, &pwsh[i], 1);
    b = blocks_newest(&term.blocks, 0);
    check(term.blocks.count == count + 1 && b && b->state == BLOCK_DONE &&
              b->exit_code == 3 && strcmp(b->command, "echo hi") == 0 &&
              block_output_is(&term, b, "hi\nthere"),
          "OSC 133 split into single bytes builds the same block");

    /* A prompt that never ran a command does not leave an empty block. */
    count = term.blocks.count;
    term_write_text(&term, "\x1b]133;A\x07$ \x1b]133;B\x07\r\n");
    term_write_text(&term, "\x1b]133;A\x07$ \x1b]133;B\x07");
    check(term.blocks.count == count + 1,
          "an empty prompt is reused, not kept as a block");

    /* A command whose shell never sends D ends at the next prompt. */
    term_write_text(&term, "x\x1b]133;C\x07\r\nout\r\n\x1b]133;A\x07$ ");
    b = blocks_newest(&term.blocks, 1);
    check(b && b->state == BLOCK_DONE && !b->has_exit && strcmp(b->command, "x") == 0,
          "a command without 133;D is finished by the next prompt");

    /* Truncation stays on a UTF-8 boundary. */
    {
        char *seq = (char *)malloc(8192);
        size_t n = 0;

        if (seq) {
            /* libghostty drops an OSC over ~2 KiB, so the command is 1,034
             * bytes: 1,022 ASCII, then é across the 1 KiB cut, then more. */
            n += (size_t)sprintf(seq + n, "\x1b]133;A\x07$ \x1b]133;B\x07\x1b]133;C;cmdline_url=");
            for (int i = 0; i < 1022; i++)
                seq[n++] = 'a';
            n += (size_t)sprintf(seq + n, "%%C3%%A9bbbbbbbbbb");
            n += (size_t)sprintf(seq + n, "\x07\r\n\x1b]133;D;0\x07");
            term_write(&term, seq, n);
            free(seq);
        }
        b = blocks_newest(&term.blocks, 0);
        check(b && b->state == BLOCK_DONE && strlen(b->command) == 1022 &&
                  b->command[1021] == 'a' && b->command_truncated,
              "a long command is cut at 1 KiB on a character boundary");
    }

    /* Reflow: a wrapped output line keeps its block and its text. */
    term_write_text(&term, "\x1b]133;A\x07$ \x1b]133;B\x07\x1b]133;C;cmdline_url=w\x07\r\n"
                           "abcdefghijklmnopqrstuvwxyz0123456789\r\n\x1b]133;D;0\x07");
    b = blocks_newest(&term.blocks, 0);
    term_resize(&term, 20, 6, 8, 16);
    check(b && block_output_is(&term, b, "abcdefghijklmnopqrstuvwxyz0123456789"),
          "after a narrowing resize the block's output text is unchanged");
    term_resize(&term, 40, 8, 8, 16);
    check(b && block_output_is(&term, b, "abcdefghijklmnopqrstuvwxyz0123456789"),
          "after widening again the block still maps to its output");

    /* The ring keeps the newest 512 blocks. */
    for (int i = 0; i < 520; i++)
        term_write_text(&term, "\x1b]133;A\x07$ \x1b]133;B\x07\x1b]133;C;cmdline_url=r\x07"
                               "\r\n\x1b]133;D;0\x07");
    check(term.blocks.count == BLOCKS_MAX && blocks_newest(&term.blocks, 0)->state == BLOCK_DONE,
          "the block ring is capped at 512");
    term_free(&term);

    /* Folding: rows 11-12 of a 5-row viewport at row 10 are one summary;
     * row 9 slides into view. */
    {
        static FoldView view;
        FoldRange range = { .first = 11, .last = 12, .block_id = 7 };

        fold_layout(&view, 10, 5, &range, 1);
        check(view.active && view.slot[0].kind == FOLD_SLOT_SCREEN && view.slot[0].screen_row == 9 &&
                  view.slot[1].kind == FOLD_SLOT_VIEWPORT && view.slot[1].viewport_row == 0 &&
                  view.slot[2].kind == FOLD_SLOT_SUMMARY && view.slot[2].block_id == 7 &&
                  view.slot[3].viewport_row == 3 && view.slot[4].viewport_row == 4,
              "a fold shows a summary and pulls the row above into view");
        check(view.display_of[0] == 1 && view.display_of[1] == -1 &&
                  view.display_of[2] == -1 && view.display_of[4] == 4,
              "folded viewport rows map to no display row");
        range.first = 2;
        range.last = 8;
        fold_layout(&view, 0, 5, &range, 1);
        check(view.slot[4].kind == FOLD_SLOT_SUMMARY && view.slot[3].viewport_row == 1 &&
                  view.slot[2].viewport_row == 0 && view.slot[1].kind == FOLD_SLOT_EMPTY &&
                  view.slot[0].kind == FOLD_SLOT_EMPTY,
              "a fold near the top of the scrollback leaves empty rows above");
    }
}

/* Kitty graphics: the library parses the protocol, stores the pixels and
 * reports where to draw them. This checks the path the app depends on,
 * including the PNG decoder that term_init installs. */
static void test_kitty_graphics(void)
{
    Term term;
    GhosttyKittyGraphics graphics = NULL;
    GhosttyKittyGraphicsImage image;
    GhosttyKittyImageFormat format = GHOSTTY_KITTY_IMAGE_FORMAT_RGB;
    GhosttyString pixels = { 0 };
    GhosttyImageProtocol protocol = GHOSTTY_IMAGE_PROTOCOL_KITTY;
    uint32_t width = 0, height = 0, image_id = 0;
    uint64_t generation = 0, next_ms = 0;
    bool placed = false;

    if (!term_init(&term, 20, 5)) {
        check(false, "initialize terminal for kitty graphics");
        return;
    }
    term_resize(&term, 20, 5, 8, 16);

    /* A 2x2 RGBA image, transmitted in one chunk and displayed at the
     * cursor. */
    term_write_text(&term,
        "\033_Ga=T,f=32,s=2,v=2,i=7;/wAA/wD/AP8AAP///////w==\033\\");
    check(ghostty_terminal_get(term.handle, GHOSTTY_TERMINAL_DATA_KITTY_GRAPHICS,
                               &graphics) == GHOSTTY_SUCCESS && graphics,
          "kitty graphics storage is available");
    image = graphics ? ghostty_kitty_graphics_image(graphics, 7) : NULL;
    check(image != NULL, "raw RGBA image is stored");
    if (image &&
        ghostty_kitty_graphics_image_get(image,
            GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_WIDTH, &width) == GHOSTTY_SUCCESS &&
        ghostty_kitty_graphics_image_get(image,
            GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_HEIGHT, &height) == GHOSTTY_SUCCESS &&
        ghostty_kitty_graphics_image_get(image,
            GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_FORMAT, &format) == GHOSTTY_SUCCESS &&
        ghostty_kitty_graphics_image_get(image,
            GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_PIXELS, &pixels) == GHOSTTY_SUCCESS &&
        width == 2 && height == 2 && format == GHOSTTY_KITTY_IMAGE_FORMAT_RGBA &&
        pixels.ptr && pixels.len >= 16)
        check(true, "stored image is 2x2 RGBA with readable pixels");
    else
        check(false, "stored image is 2x2 RGBA with readable pixels");

    /* The same path with a PNG payload, which only decodes because term_init
     * installed SDL's decoder with ghostty_sys_set. */
    term_write_text(&term,
        "\033_Ga=T,f=100,i=8;"
        "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8DwHwAFAAH/"
        "iZk9HQAAAABJRU5ErkJggg==\033\\");
    image = graphics ? ghostty_kitty_graphics_image(graphics, 8) : NULL;
    check(image != NULL, "PNG payload decodes through the installed decoder");
    if (image &&
        ghostty_kitty_graphics_image_get(image,
            GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_WIDTH, &width) == GHOSTTY_SUCCESS &&
        ghostty_kitty_graphics_image_get(image,
            GHOSTTY_KITTY_GRAPHICS_IMAGE_DATA_HEIGHT, &height) == GHOSTTY_SUCCESS &&
        width == 1 && height == 1)
        check(true, "decoded PNG is 1x1 pixels");
    else
        check(false, "decoded PNG is 1x1 pixels");

    /* The render state is where the placement geometry comes from. */
    if (ghostty_render_state_update(term.render_state, term.handle) ==
            GHOSTTY_SUCCESS &&
        ghostty_render_state_get(term.render_state,
            GHOSTTY_RENDER_STATE_DATA_IMAGE_ITERATOR,
            &term.image_iterator) == GHOSTTY_SUCCESS) {
        while (ghostty_render_state_image_iterator_next(term.image_iterator)) {
            if (ghostty_render_state_image_get(term.image_iterator,
                    GHOSTTY_RENDER_STATE_IMAGE_DATA_PROTOCOL, &protocol) !=
                    GHOSTTY_SUCCESS ||
                ghostty_render_state_image_get(term.image_iterator,
                    GHOSTTY_RENDER_STATE_IMAGE_DATA_IMAGE_ID, &image_id) !=
                    GHOSTTY_SUCCESS ||
                ghostty_render_state_image_get(term.image_iterator,
                    GHOSTTY_RENDER_STATE_IMAGE_DATA_IMAGE_GENERATION,
                    &generation) != GHOSTTY_SUCCESS)
                continue;
            if (protocol == GHOSTTY_IMAGE_PROTOCOL_KITTY && image_id == 7 &&
                generation > 0) {
                placed = true;
                break;
            }
        }
    }
    check(placed, "render state reports the Kitty placement and generation");

    check(!term_animation_tick(&term, 0, &next_ms),
          "a static image asks for no animation frame");

    /* Give the image a second frame and gaps, then start the loop. The tick
     * has a deadline to report from then on. */
    term_write_text(&term,
        "\033_Ga=f,i=7,f=32,s=2,v=2,z=50;/wAA/wD/AP8AAP///////w==\033\\");
    term_write_text(&term, "\033_Ga=a,i=7,r=1,z=50\033\\");
    term_write_text(&term, "\033_Ga=a,i=7,s=3\033\\");
    check(term_animation_tick(&term, 1000, &next_ms) && next_ms >= 1000,
          "a playing animation asks for a deadline");

    /* Deleting the placements and the now-unused image frees the storage
     * entry (uppercase delete removes the data too). */
    term_write_text(&term, "\033_Ga=d,d=I,i=7\033\\");
    check(!graphics || !ghostty_kitty_graphics_image(graphics, 7),
          "deleting an image removes it from storage");

    term_free(&term);
}

/* Read one pixel from a surface, as R, G, B bytes. */
static void surface_pixel(const SDL_Surface *surface, int x, int y,
                          Uint8 out[4])
{
    const Uint8 *pixels = (const Uint8 *)surface->pixels;
    size_t offset = (size_t)y * (size_t)surface->pitch + (size_t)x * 4;

    memcpy(out, pixels + offset, 4);
}

/* Snapshot the renderer into RGBA32 so the test can inspect pixels. */
static SDL_Surface *read_surface(SDL_Renderer *renderer)
{
    SDL_Surface *shot = SDL_RenderReadPixels(renderer, NULL);
    SDL_Surface *rgba;

    if (!shot)
        return NULL;
    rgba = SDL_ConvertSurface(shot, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(shot);
    return rgba;
}

/* Check whether the pixel at (x, y) is the test image's opaque red or the
 * black background. */
static void check_pixel(const SDL_Surface *surface, int x, int y, bool red,
                        const char *description)
{
    Uint8 pixel[4];

    surface_pixel(surface, x, y, pixel);
    check(red ? pixel[0] == 255 && pixel[1] == 0 && pixel[2] == 0
              : pixel[0] == 0 && pixel[1] == 0 && pixel[2] == 0,
          description);
}

/* Clear to black and draw one image layer. */
static void draw_layer(ImageCache **cache, SDL_Renderer *renderer, Term *term,
                       GhosttyImageLayer layer)
{
    SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
    SDL_RenderClear(renderer);
    images_draw(cache, renderer, term, layer, 0, 0, 160, 80);
}

/* Draw real textures through a software renderer. This covers the parts the
 * placement test cannot see: RGBA upload, cell geometry, clipping to the
 * grid and the three image layers. */
static void test_image_draw(void)
{
    Term term;
    SDL_Surface *surface;
    SDL_Surface *shot;
    SDL_Renderer *renderer;
    ImageCache *cache = NULL;

    if (!term_init(&term, 20, 5)) {
        check(false, "initialize terminal for image drawing");
        return;
    }
    term_resize(&term, 20, 5, 8, 16);

    /* Three one-pixel images, one per image layer. Kitty's z-index picks the
     * layer: 0 is above the text, a small negative value is below the text
     * and below INT32_MIN / 2 is below the cell background. */
    term_write_text(&term, "\033[3;4H");
    term_write_text(&term, "\033_Ga=T,f=32,s=1,v=1,i=9,z=0;/wAA/w==\033\\");
    term_write_text(&term, "\033[1;11H");
    term_write_text(&term, "\033_Ga=T,f=24,s=1,v=1,i=10,z=-1;/wAA\033\\");
    term_write_text(&term, "\033[5;16H");
    term_write_text(&term,
                    "\033_Ga=T,f=32,s=1,v=1,i=11,z=-2000000000;/wAA/w==\033\\");

    if (ghostty_render_state_update(term.render_state, term.handle) !=
            GHOSTTY_SUCCESS)
        check(false, "render state updates for image drawing");
    surface = SDL_CreateSurface(160, 80, SDL_PIXELFORMAT_RGBA32);
    renderer = surface ? SDL_CreateSoftwareRenderer(surface) : NULL;
    if (!renderer) {
        check(false, "software renderer for image drawing");
        SDL_DestroySurface(surface);
        term_free(&term);
        return;
    }
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);

    draw_layer(&cache, renderer, &term, GHOSTTY_IMAGE_LAYER_ABOVE_TEXT);
    shot = read_surface(renderer);
    if (shot) {
        check_pixel(shot, 3 * 8, 2 * 16, true,
                    "above-text image draws at its cell");
        check_pixel(shot, 10 * 8, 0, false,
                    "a below-text image is not drawn in the above-text layer");
        check_pixel(shot, 15 * 8, 4 * 16, false,
                    "a below-background image is not drawn above the text");
        check_pixel(shot, 0, 0, false,
                    "image drawing leaves other pixels alone");
        SDL_DestroySurface(shot);
    } else {
        check(false, "read the software renderer for image drawing");
    }

    draw_layer(&cache, renderer, &term, GHOSTTY_IMAGE_LAYER_BELOW_TEXT);
    shot = read_surface(renderer);
    if (shot) {
        check_pixel(shot, 10 * 8, 0, true,
                    "z = -1 image draws in the below-text layer");
        check_pixel(shot, 3 * 8, 2 * 16, false,
                    "an above-text image is not drawn below the text");
        check_pixel(shot, 15 * 8, 4 * 16, false,
                    "a below-background image is not drawn below the text");
        SDL_DestroySurface(shot);
    } else {
        check(false, "read the software renderer for the below-text layer");
    }

    draw_layer(&cache, renderer, &term, GHOSTTY_IMAGE_LAYER_BELOW_BACKGROUND);
    shot = read_surface(renderer);
    if (shot) {
        check_pixel(shot, 15 * 8, 4 * 16, true,
                    "z below INT32_MIN / 2 draws below cell backgrounds");
        check_pixel(shot, 3 * 8, 2 * 16, false,
                    "an above-text image is not drawn below the background");
        check_pixel(shot, 10 * 8, 0, false,
                    "a below-text image is not drawn below the background");
        SDL_DestroySurface(shot);
    } else {
        check(false, "read the software renderer for the background layer");
    }

    /* The next animation frame must upload different pixels for the same ID. */
    uint64_t next_ms = 0;
    term_write_text(&term, "\033_Ga=f,i=9,f=32,s=1,v=1,z=50;AP8A/w==\033\\");
    term_write_text(&term, "\033_Ga=a,i=9,r=1,z=50\033\\\033_Ga=a,i=9,s=3\033\\");
    check(term_animation_tick(&term, 1000, &next_ms) && next_ms == 1050 &&
          term_animation_tick(&term, next_ms, &next_ms) &&
          ghostty_render_state_update(term.render_state, term.handle) == GHOSTTY_SUCCESS,
          "Kitty animation advances and updates the render state");
    draw_layer(&cache, renderer, &term, GHOSTTY_IMAGE_LAYER_ABOVE_TEXT);
    shot = read_surface(renderer);
    if (shot) {
        Uint8 pixel[4];
        surface_pixel(shot, 3 * 8, 2 * 16, pixel);
        check(pixel[0] == 0 && pixel[1] == 255 && pixel[2] == 0,
              "animated RGBA frame replaces the cached texture");
        SDL_DestroySurface(shot);
    } else {
        check(false, "read the software renderer for the animated image");
    }

    /* Reuse the cached ID with different pixels; no pointer to the old
     * version may survive the terminal update. */
    term_write_text(&term, "\033[3;4H\033_Ga=T,f=32,s=1,v=1,i=9,z=0;AAD//w==\033\\");
    check(ghostty_render_state_update(term.render_state, term.handle) ==
          GHOSTTY_SUCCESS, "render state updates for replacement Kitty image");
    draw_layer(&cache, renderer, &term, GHOSTTY_IMAGE_LAYER_ABOVE_TEXT);
    shot = read_surface(renderer);
    if (shot) {
        Uint8 pixel[4];
        surface_pixel(shot, 3 * 8, 2 * 16, pixel);
        check(pixel[0] == 0 && pixel[1] == 0 && pixel[2] == 255,
              "replacement RGBA pixels replace the cached texture");
        SDL_DestroySurface(shot);
    } else {
        check(false, "read the software renderer for the replacement image");
    }

    images_free(&cache);
    SDL_DestroyRenderer(renderer);
    SDL_DestroySurface(surface);
    term_free(&term);
}

#ifdef _WIN32
/* The same path, but with the bytes coming from a real ConPTY child rather
 * than from a string in this test: a program asking for the clipboard over
 * the pipes is the case that has to work. powershell writes the escape and
 * the base64 payload as raw console output, so nothing here types keys or
 * needs a window. */
static void test_clipboard_write_conpty(void)
{
    char error[256] = "";
    char output[8192];
    Term term;
    bool ran;

    ran = pty_run(L"powershell.exe -NoProfile -Command "
                  L"\"[Console]::Write([char]27+']52;c;ZnJvbS10aGUtcHJvZ3JhbQ=="
                  L"'+[char]7)\"",
                  output, sizeof output, NULL, error, sizeof error);
    if (!ran) {
        check(false, "the clipboard child started");
        printf("      %s\n", error);
        return;
    }

    if (!term_init(&term, 80, 24)) {
        check(false, "conpty clipboard terminal created");
        return;
    }
    term_set_clipboard_write(&term, record_clipboard, NULL);
    clipboard_calls = 0;
    clipboard_text[0] = '\0';
    clipboard_answer = TERM_CLIPBOARD_ALLOWED;

    term_write(&term, output, strlen(output));
    check(clipboard_calls >= 1, "a program's OSC 52 through ConPTY reaches the app");
    check(strcmp(clipboard_text, "from-the-program") == 0,
          "the ConPTY payload arrives decoded");
    if (strcmp(clipboard_text, "from-the-program") != 0)
        printf("      got: [%s] after %d call(s)\n", clipboard_text,
               (int)clipboard_calls);

    term_free(&term);
}

/* The image path through a real ConPTY child: what matters is whether the
 * pseudoconsole forwards the APC payload to us at all. The bundled
 * OpenConsole relays it verbatim; the inbox ConPTY consumes it, so with no
 * bundled host this only asserts the text around the image. */
static void test_kitty_graphics_conpty(void)
{
    char output[8192] = "";
    char error[256] = "";
    bool ran;
    bool forwarded;

    ran = pty_run(L"powershell.exe -NoProfile -Command "
                  L"\"[Console]::Write('before|'); "
                  L"[Console]::Write([string][char]27 + "
                  L"'_Ga=T,f=32,s=1,v=1,i=77;/wAA/w==' + "
                  L"[string][char]27 + '\\'); "
                  L"[Console]::Write('|after')\"",
                  output, sizeof output, NULL, error, sizeof error);
    if (!ran) {
        check(false, "the Kitty graphics child started");
        printf("      %s\n", error);
        return;
    }

    check(strstr(output, "before|") && strstr(output, "|after"),
          "ConPTY forwards the text around an APC image payload");
    forwarded = strstr(output, "\x1b_Ga=T,f=32,s=1,v=1,i=77;/wAA/w==\x1b\\")
                != NULL;
    if (pty_bundled_conpty())
        check(forwarded, "the bundled ConPTY forwards the APC image payload");
    else
        check(!forwarded, "the inbox ConPTY consumes APC image payloads");
}

/* APC replies are re-encoded as win32-input-mode key events; other bytes,
 * around and between them, pass unchanged. */
static void test_pty_encode_reply(void)
{
    static const char reply[] = "\x1b[1;1R\x1b_Gi=1;OK\x1b\\x";
    static const char expected[] =
        "\x1b[1;1R"
        "\x1b[0;0;27;1;0;1_\x1b[0;0;95;1;0;1_\x1b[0;0;71;1;0;1_"
        "\x1b[0;0;105;1;0;1_\x1b[0;0;61;1;0;1_\x1b[0;0;49;1;0;1_"
        "\x1b[0;0;59;1;0;1_\x1b[0;0;79;1;0;1_\x1b[0;0;75;1;0;1_"
        "\x1b[0;0;27;1;0;1_\x1b[0;0;92;1;0;1_"
        "x";
    uint8_t out[512];
    size_t  used;

    used = pty_encode_reply(reply, sizeof reply - 1, out, sizeof out);
    check(used == sizeof expected - 1 && memcmp(out, expected, used) == 0,
          "APC replies become win32-input-mode key events");
    check(pty_encode_reply(reply, sizeof reply - 1, out, 20) == 0,
          "reply encoding reports a short buffer");
    used = pty_encode_reply("\x1b[?62;22c", 9, out, sizeof out);
    check(used == 9 && memcmp(out, "\x1b[?62;22c", 9) == 0,
          "non-APC replies pass unchanged");
}

/* End to end: a Kitty reply written through pty_write_reply reaches a
 * raw-stdin child byte for byte, with no stray '\' left over. */
static void test_kitty_reply_conpty(void)
{
    static const char reply[] = "\x1b_Gi=31;OK\x1b\\";
    static const char want[] = "GOT:1b 5f 47 69 3d 33 31 3b 4f 4b 1b 5c 78";
    char    error[256] = "";
    char    output[8192] = "";
    size_t  used = 0;
    int     spins;
    bool    sent = false;
    Pty    *pty;

    pty = pty_spawn(L"powershell.exe -NoProfile -Command "
                    L"\"[Console]::Write('ready|'); "
                    L"$s=[Console]::OpenStandardInput(); "
                    L"$b=New-Object byte[] 64; $n=$s.Read($b,0,64); "
                    L"[Console]::Write('GOT:' + (($b[0..($n-1)] | "
                    L"% { $_.ToString('x2') }) -join ' '))\"",
                    80, 24, NULL, NULL, error, sizeof error);
    if (!pty) {
        check(false, "the Kitty reply child started");
        printf("      %s\n", error);
        return;
    }
    for (spins = 0; spins < 150 && !strstr(output, want); spins++) {
        uint8_t chunk[2048];
        size_t  got = pty_read(pty, chunk, sizeof chunk);
        size_t  room = sizeof output - 1 - used;

        if (got > room)
            got = room;
        memcpy(output + used, chunk, got);
        used += got;
        output[used] = '\0';
        if (!sent && strstr(output, "ready|")) {
            sent = pty_write_reply(pty, reply, sizeof reply - 1) &&
                   pty_write(pty, "x\r", 2);
        }
        pty_wait(pty, 100);
    }
    pty_close(pty);
    check(sent && strstr(output, want) != NULL,
          "a Kitty reply reaches a ConPTY child byte for byte");
    if (!strstr(output, want))
        printf("      got: [%s]\n", strstr(output, "GOT:") ?
                                     strstr(output, "GOT:") : "");
}
#endif /* _WIN32 */

/* The faces compiled into the executable. On Windows they are RCDATA
 * resources; the glyph system relies on the built-in Lilex NF family and the
 * Symbols Nerd Font Mono fallback being present. */
static void test_embedded_fonts(void)
{
    const void *data = NULL;
    size_t size = 0;

    check(embedded_font(EMBEDDED_FONT_REGULAR, &data, &size) &&
              data && size > 1024,
          "the built-in Lilex Nerd Font regular face is embedded");
    check(embedded_font(EMBEDDED_FONT_SYMBOLS_MONO, &data, &size) &&
              data && size > 1024,
          "Symbols Nerd Font Mono is embedded");
    check(embedded_font_available(), "embedded_font_available is true");
}

/* A font setting may be a family name. The resolver leaves a path that
 * already names a file alone and finds an installed family through the
 * Windows font registry. */
static void test_font_lookup(void)
{
    char path[512];
#ifdef _WIN32
    char again[512];
#endif

    check(!font_lookup_path("termica-no-such-font-family", path, sizeof path),
          "an unknown font name is not resolved");
#ifdef _WIN32
    check(font_lookup_path("Consolas", path, sizeof path) && path[0] != '\0',
          "an installed family name resolves to a file");
    check(font_lookup_path(path, again, sizeof again) &&
          strcmp(again, path) == 0,
          "a resolved path is returned unchanged");
#endif
}

/* The status bar config file: parse, format round trip, the 9 pt floor,
 * the format string and the style grammar. */
static void test_statusbar_settings(void)
{
    Statusbar sb;
    Statusbar again;
    char text[8192];
    const char *document =
        "format = '$user@$hostname $directory$git_branch $time'\n"
        "[font]\n"
        "face = 'GeistMono NF'\n"
        "size = 8\n"
        "\n"
        "[directory]\n"
        "truncation_length = 2\n"
        "style = 'fg:#aabbcc bold'\n"
        "\n"
        "[cmd_duration]\n"
        "min_time = 1000\n"
        "[user]\n"
        "format = '[$symbol$value]($style)'\n"
        "symbol = 'U:'\n"
        "style = 'fg:#112233 bold'\n"
        "[hostname]\n"
        "format = '[$value]($style)'\n"
        "symbol = 'H:'\n"
        "style = 'fg:#445566 italic'\n";

    statusbar_default(&sb);
    check(sb.point_size == 11.0f, "default statusbar size is 11");
    check(sb.modules[STATUSBAR_DIRECTORY].truncation_length == 1,
          "default directory truncation is 1");
    check(sb.modules[STATUSBAR_CMD_STATUS].parsed_success.has_fg,
          "cmd success style resolves");

    statusbar_parse_toml(&sb, document, strlen(document));
    check(sb.point_size == 11.0f, "a statusbar size below 9 is refused");
    check(sb.modules[STATUSBAR_DIRECTORY].truncation_length == 2,
          "directory truncation parses");
    check(sb.modules[STATUSBAR_DIRECTORY].parsed_style.has_fg &&
              sb.modules[STATUSBAR_DIRECTORY].parsed_style.bold,
          "module style resolves to color + bold");
    check(sb.modules[STATUSBAR_CMD_DURATION].min_time_ms == 1000,
          "cmd_duration min_time parses");
    check(strcmp(sb.format, "$user@$hostname $directory$git_branch $time") == 0,
          "top-level format parses");

    statusbar_format(&sb, text, sizeof text);
    check(strstr(text, "size = 11") != NULL, "formatted file keeps the size");
    check(strstr(text, "truncation_length = 2") != NULL,
          "formatted file keeps truncation");

    statusbar_default(&again);
    check(statusbar_parse_toml(&again, text, strlen(text)),
          "the formatted file reparses");
    check(again.point_size == 11.0f &&
              again.modules[STATUSBAR_DIRECTORY].truncation_length == 2 &&
              strcmp(again.modules[STATUSBAR_USER].symbol, "U:") == 0 &&
              again.modules[STATUSBAR_USER].parsed_style.bold &&
              strcmp(again.modules[STATUSBAR_HOSTNAME].symbol, "H:") == 0 &&
              again.modules[STATUSBAR_HOSTNAME].parsed_style.italic,
          "statusbar settings including identity styles survive export and reparse");

    /* The three containers and the reserved busy slot parse and round trip. */
    {
        const char *containers =
            "center_format = '$busy'\n"
            "right_format = '$time'\n"
            "[busy]\n"
            "idle = '.'\n";
        Statusbar c;
        char container_text[8192];

        statusbar_default(&c);
        check(statusbar_parse_toml(&c, containers, strlen(containers)),
              "center_format and busy idle parse");
        check(strcmp(c.center_format, "$busy") == 0, "center_format stored");
        check(strcmp(c.right_format, "$time") == 0, "right_format stored");
        check(strcmp(c.modules[STATUSBAR_BUSY].idle, ".") == 0,
              "busy idle stored");
        statusbar_format(&c, container_text, sizeof container_text);
        check(strstr(container_text, "center_format = \"$busy\"") != NULL,
              "formatted file has center_format");
        check(strstr(container_text, "idle = \".\"") != NULL,
              "formatted file has the busy idle");
        statusbar_default(&again);
        check(statusbar_parse_toml(&again, container_text,
                                   strlen(container_text)) &&
              strcmp(again.center_format, "$busy") == 0,
              "center_format survives the round trip");
    }
}

/* The render engine: module values, style runs and the empty-module space
 * elision rule. */
static void test_statusbar_render(void)
{
    Statusbar sb;
    StatusbarState state;
    char out[1024];
    StatusbarRun runs[32];
    int count;

    statusbar_default(&sb);

    memset(&state, 0, sizeof state);
    state.directory.value = "~/proj";
    state.time.value = "12:00:00";
    count = statusbar_render(&sb, &state, "$directory $time", out,
                             sizeof out, runs, 32);
    check(count >= 2, "a populated line produces runs");
    check(strstr(out, "~/proj") != NULL, "directory value renders");
    check(strstr(out, "12:00:00") != NULL, "time value renders");

    memset(&state, 0, sizeof state);
    state.time.value = "12:00:00";
    state.time.symbol = "";
    count = statusbar_render(&sb, &state, "$directory $time", out,
                             sizeof out, runs, 32);
    check(strcmp(out, "12:00:00") == 0,
          "an empty module drops its following space");

    /* Outside a repository the git modules have no data at all. They must
     * collapse entirely, including git_branch's configured symbol. */
    memset(&state, 0, sizeof state);
    count = statusbar_render(&sb, &state, "$git_branch$git_status ", out,
                             sizeof out, runs, 32);
    check(count == 0 && out[0] == '\0',
          "git modules hide completely when there is no repository");

    /* The busy slot keeps its cell when it carries a placeholder, so the
     * bar does not reflow when a command starts; only an empty placeholder
     * collapses. */
    memset(&state, 0, sizeof state);
    state.busy.symbol = " ";
    state.time.value = "12:00:00";
    count = statusbar_render(&sb, &state, "$busy  $time", out,
                             sizeof out, runs, 32);
    check(out[0] == ' ', "the idle busy placeholder reserves a cell");
    check(strstr(out, "12:00:00") != NULL, "time renders after the slot");

    memset(&state, 0, sizeof state);
    state.busy.symbol = "";
    state.time.value = "12:00:00";
    state.time.symbol = "";
    count = statusbar_render(&sb, &state, "$busy $time", out,
                             sizeof out, runs, 32);
    check(strcmp(out, "12:00:00") == 0,
          "an empty busy placeholder collapses with its space");

    /* The fixed resting icon is enlarged to match the bar's Font Awesome
     * icons; the scale reaches the run that carries it. */
    memset(&state, 0, sizeof state);
    state.busy.symbol = ".";
    state.busy.scale = 1.25f;
    count = statusbar_render(&sb, &state, "$busy", out, sizeof out, runs, 32);
    check(count == 1 && runs[0].scale == 1.25f,
          "the resting icon's scale reaches its run");
}

static void test_statusbar_identity(void)
{
    Statusbar sb;
    StatusbarState state = {0};
    StatusbarRun runs[16];
    char out[4096], user[1024], hostname[1024];
    char error[256];
    bool changed;
    int count;
    const char *text =
        "format = '$user@$hostname'\n"
        "[user]\nformat = '[$symbol$value]($style)'\nsymbol = 'U:'\n"
        "style = 'fg:#112233 bold'\n"
        "[hostname]\nformat = '[$value]($style)'\nstyle = 'fg:#445566 italic'\n";

    statusbar_default(&sb);
    check(statusbar_reload_text(&sb, text, strlen(text), &changed, error,
                                sizeof error), "identity module configuration reloads");
    state.user.value = "Zoë";
    state.hostname.value = "dev-host";
    count = statusbar_render(&sb, &state, sb.format, out, sizeof out, runs, 16);
    check(strcmp(out, "U:Zoë@dev-host") == 0 && count == 3 &&
          runs[0].style.bold && runs[0].style.fg.r == 0x11 &&
          runs[2].style.italic && runs[2].style.fg.r == 0x44,
          "UTF-8 user and hostname render with their configured symbols and styles");
    text = "[user]\nstyle = 'invalid'\n";
    check(!statusbar_reload_text(&sb, text, strlen(text), &changed, error,
                                 sizeof error) &&
          strcmp(sb.format, "$user@$hostname") == 0,
          "invalid identity style reload preserves the live configuration");
    text = "[hostname]\nsymbol = 3\n";
    check(!statusbar_reload_text(&sb, text, strlen(text), &changed, error,
                                 sizeof error), "hostname symbol requires a string");

    memset(&state, 0, sizeof state);
    statusbar_render(&sb, &state, "$user $hostname $time", out, sizeof out,
                     runs, 16);
    check(out[0] == '\0', "unavailable identity modules hide their symbols and spacing");

    statusbar_identity(user, sizeof user, hostname, sizeof hostname);
    state.user.value = user[0] ? user : NULL;
    state.hostname.value = hostname[0] ? hostname : NULL;
    statusbar_render(&sb, &state, "$user@$hostname", out, sizeof out, runs, 16);
    check(user[0] && hostname[0] && strstr(out, user) && strstr(out, hostname),
          "native local account and hostname reach the statusbar renderer");
    user[0] = 'x'; user[1] = 'y';
    hostname[0] = 'x'; hostname[1] = 'y';
    statusbar_identity(user, 1, hostname, 1);
    check(user[0] == '\0' && user[1] == 'y' &&
          hostname[0] == '\0' && hostname[1] == 'y',
          "insufficient identity buffers are empty without overwriting adjacent bytes");
    statusbar_identity(user + 1, 0, hostname + 1, 0);
    check(user[1] == 'y' && hostname[1] == 'y',
          "zero-capacity identity buffers remain untouched");
}

static void test_statusbar_resources(void)
{
    Statusbar sb, again;
    StatusbarState state = {0};
    StatusbarUsage ram, cpu, disk, invalid;
    StatusbarRun runs[32];
    char out[2048], expected[2048], exported[32768], error[256];
    bool changed, ram_style = false, cpu_style = false, disk_style = false;
    int count, i;
    const char *text =
        "format = '$ram $cpu $disk'\n"
        "[ram]\n"
        "format = '[$symbol$percentage|$used|$total|$free]($style):$percentage|$used|$total|$free'\n"
        "symbol = 'R:'\nstyle = 'fg:#112233 bold'\n"
        "[cpu]\nformat = '[$symbol$percentage]($style):$percentage'\n"
        "symbol = 'C:'\nstyle = 'fg:#445566 italic'\n"
        "[disk]\nformat = '[$symbol$value]($style)'\n"
        "symbol = 'D:'\nstyle = 'fg:#778899 underline'\n"
        "path = 'data/Zoë'\n";
    static const struct {
        uint64_t bytes;
        const char *text;
    } boundaries[] = {
        {UINT64_C(999), "999 B"}, {UINT64_C(1000), "1.0 KB"},
        {UINT64_C(1000000), "1.0 MB"}, {UINT64_C(999000000), "999.0 MB"},
        {UINT64_C(999999999), "1.0 GB"}, {UINT64_C(1000000000), "1.0 GB"},
        {UINT64_C(999000000000), "999.0 GB"}, {UINT64_C(999999999999), "1.0 TB"},
        {UINT64_C(1000000000000), "1.0 TB"}, {UINT64_C(1000000000000000), "1.0 PB"},
        {UINT64_C(1000000000000000000), "1.0 EB"}, {UINT64_MAX, "18.4 EB"}
    };
    bool decimal_units = true;

    for (i = 0; i < (int)(sizeof boundaries / sizeof boundaries[0]); i++) {
        statusbar_usage(&ram, boundaries[i].bytes, boundaries[i].bytes, 0);
        if (strcmp(ram.used, boundaries[i].text) != 0)
            decimal_units = false;
    }
    check(decimal_units, "resource byte units use decimal boundaries through GB, TB and EB");

    statusbar_usage(&ram, 0, 1000, 1000);
    check(ram.value[0] && ram.used[0] && ram.total[0] && ram.free[0] &&
          strcmp(ram.percentage, "0.0%") == 0,
          "zero-used capacity is valid and displays zero percent");
    statusbar_usage(&ram, 1000, 1000, 0);
    check(strcmp(ram.percentage, "100.0%") == 0,
          "full capacity displays one-decimal 100 percent");
    statusbar_usage(&ram, 1, 3, 1);
    snprintf(expected, sizeof expected, "%s/%s (33.3%%)", ram.used, ram.total);
    check(strcmp(ram.percentage, "33.3%") == 0 &&
          strcmp(ram.value, expected) == 0 && strcmp(ram.free, ram.used) == 0,
          "capacity value rounds fractional percent and preserves caller-available free");
    {
        static const uint64_t invalid_capacities[][3] = {
            {0, 0, 0}, {2, 1, 0}, {0, 1, 2}
        };
        bool empty = true;
        for (i = 0; i < 3; i++) {
            memset(&invalid, 'x', sizeof invalid);
            statusbar_usage(&invalid, invalid_capacities[i][0],
                           invalid_capacities[i][1], invalid_capacities[i][2]);
            empty = empty && !invalid.value[0] && !invalid.percentage[0] &&
                    !invalid.used[0] && !invalid.total[0] && !invalid.free[0];
        }
        check(empty, "invalid capacity clears every resource substitution");
    }
    statusbar_cpu_usage(&cpu, 0.0);
    check(strcmp(cpu.value, "0.0%") == 0 && !cpu.used[0] &&
          !cpu.total[0] && !cpu.free[0], "CPU zero is valid without capacity fields");
    statusbar_cpu_usage(&cpu, 100.0);
    check(strcmp(cpu.value, "100.0%") == 0 &&
          strcmp(cpu.percentage, cpu.value) == 0, "CPU full utilization is normalized to 100 percent");
    {
        const double invalid_cpu[] = {-0.1, 100.1, NAN, INFINITY};
        bool empty = true;
        for (i = 0; i < 4; i++) {
            memset(&invalid, 'x', sizeof invalid);
            statusbar_cpu_usage(&invalid, invalid_cpu[i]);
            empty = empty && !invalid.value[0] && !invalid.percentage[0] &&
                    !invalid.used[0] && !invalid.total[0] && !invalid.free[0];
        }
        check(empty, "invalid, NaN and infinite CPU clear every resource substitution");
    }

    statusbar_default(&sb);
    check(!statusbar_uses_module(&sb, STATUSBAR_RAM) &&
          !statusbar_uses_module(&sb, STATUSBAR_CPU) &&
          !statusbar_uses_module(&sb, STATUSBAR_DISK),
          "default containers do not enable resource sampling");
    snprintf(sb.format, sizeof sb.format, "%s", "$RAM");
    snprintf(sb.center_format, sizeof sb.center_format, "%s", "$cpu");
    snprintf(sb.right_format, sizeof sb.right_format, "%s", "$disk");
    check(statusbar_uses_module(&sb, STATUSBAR_RAM) &&
          statusbar_uses_module(&sb, STATUSBAR_CPU) &&
          statusbar_uses_module(&sb, STATUSBAR_DISK),
          "resource detection normalizes names and checks all containers");
    snprintf(sb.format, sizeof sb.format, "%s", "$ram_extra $cpuLoad $disk2");
    snprintf(sb.center_format, sizeof sb.center_format, "%s", "$image.ram $image.cpu");
    snprintf(sb.right_format, sizeof sb.right_format, "%s", "$image.disk");
    check(!statusbar_uses_module(&sb, STATUSBAR_RAM) &&
          !statusbar_uses_module(&sb, STATUSBAR_CPU) &&
          !statusbar_uses_module(&sb, STATUSBAR_DISK),
          "module prefixes and image names do not enable resource sampling");
    check(statusbar_reload_text(&sb, text, strlen(text), &changed, error,
                                sizeof error), "resource templates, styles, symbols and UTF-8 disk path reload");
    statusbar_usage(&ram, UINT64_C(1000000000), UINT64_C(3000000000), UINT64_C(1000000000));
    statusbar_cpu_usage(&cpu, 12.34);
    statusbar_usage(&disk, UINT64_C(1000000000000), UINT64_C(2000000000000), UINT64_C(500000000000));
    state.ram.value = ram.value;
    state.ram.usage = &ram;
    state.cpu.value = cpu.value;
    state.cpu.usage = &cpu;
    state.disk.value = disk.value;
    state.disk.usage = &disk;
    snprintf(expected, sizeof expected,
             "R:%s|%s|%s|%s:%s|%s|%s|%s C:12.3%%:12.3%% D:%s",
             ram.percentage, ram.used, ram.total, ram.free,
             ram.percentage, ram.used, ram.total, ram.free, disk.value);
    count = statusbar_render(&sb, &state, sb.format, out, sizeof out, runs, 32);
    check(strcmp(out, expected) == 0,
          "resource symbols and all usage substitutions render inside and outside styled groups");
    for (i = 0; i < count; i++) {
        ram_style = ram_style || (runs[i].style.has_fg && runs[i].style.fg.r == 0x11 && runs[i].style.bold);
        cpu_style = cpu_style || (runs[i].style.has_fg && runs[i].style.fg.r == 0x44 && runs[i].style.italic);
        disk_style = disk_style || (runs[i].style.has_fg && runs[i].style.fg.r == 0x77 && runs[i].style.underline);
    }
    check(ram_style && cpu_style && disk_style, "all three resource modules retain configured styles");

    state.ram.value = invalid.value;
    state.ram.usage = &invalid;
    state.cpu.value = NULL;
    state.cpu.usage = NULL;
    state.disk.value = NULL;
    state.disk.usage = NULL;
    count = statusbar_render(&sb, &state, sb.format, out, sizeof out, runs, 32);
    check(count == 0 && !out[0], "unavailable resources collapse symbols, templates and spacing");
    state.time.value = "12:00";
    state.time.symbol = "";
    statusbar_render(&sb, &state, "$ram $cpu $disk $time", out, sizeof out, runs, 32);
    check(strcmp(out, "12:00") == 0, "unavailable resources leave no spaces before a populated module");

    statusbar_format(&sb, exported, sizeof exported);
    statusbar_default(&again);
    check(statusbar_parse_toml(&again, exported, strlen(exported)) &&
          strcmp(again.format, sb.format) == 0 &&
          strcmp(again.modules[STATUSBAR_RAM].format, sb.modules[STATUSBAR_RAM].format) == 0 &&
          strcmp(again.modules[STATUSBAR_RAM].symbol, "R:") == 0 &&
          again.modules[STATUSBAR_RAM].parsed_style.bold &&
          strcmp(again.modules[STATUSBAR_CPU].format, sb.modules[STATUSBAR_CPU].format) == 0 &&
          strcmp(again.modules[STATUSBAR_CPU].symbol, "C:") == 0 &&
          again.modules[STATUSBAR_CPU].parsed_style.italic &&
          strcmp(again.modules[STATUSBAR_DISK].format, sb.modules[STATUSBAR_DISK].format) == 0 &&
          strcmp(again.modules[STATUSBAR_DISK].symbol, "D:") == 0 &&
          again.modules[STATUSBAR_DISK].parsed_style.underline &&
          strcmp(again.modules[STATUSBAR_DISK].path, "data/Zoë") == 0,
          "resource settings and disk path survive export and reparse");
    text = "format = '$time'\n[ram]\nsymbol = 'changed'\n[disk]\npath = 7\n";
    check(!statusbar_reload_text(&sb, text, strlen(text), &changed, error, sizeof error) &&
          !changed && error[0] && strcmp(sb.format, "$ram $cpu $disk") == 0 &&
          strcmp(sb.modules[STATUSBAR_RAM].symbol, "R:") == 0 &&
          strcmp(sb.modules[STATUSBAR_DISK].path, "data/Zoë") == 0,
          "non-string disk path rejects reload transactionally without partial changes");
}

static bool add_test_tab(Layout *layout, Workspace *ws, Session *session)
{
    Pane *pane = layout_create_pane(layout, 0, session);
    Tab *tab = pane ? layout_add_tab(layout, ws, pane) : NULL;
    if (tab && session)
        session->tab_id = tab->id;
    return tab != NULL;
}

static void test_dual_bars(void)
{
    App *app = calloc(1, sizeof *app);
    StatusbarState state = {0};
    StatusbarRun runs[16];
    char out[256], error[256];
    bool changed;
    int i;
    const char *top = "height = 200\nformat = '$user'\n[user]\nsymbol = 'TOP:'\nstyle = 'fg:#112233 bold'\n";
    const char *bottom = "height = 18\nformat = '$hostname'\n[hostname]\nsymbol = 'BOTTOM:'\nstyle = 'fg:#445566'\n";
    if (!app) { check(false, "allocate dual bar test state"); return; }
    layout_init(&app->layout);
    Workspace *ws = layout_add_workspace(&app->layout, NULL);
    if (!ws || !add_test_tab(&app->layout, ws, NULL)) {
        check(false, "create tab fixture for dual bars");
        goto done;
    }
    settings_default(&app->settings);
    statusbar_default(&app->statusbar);
    statusbar_default(&app->top_bar);
    app->display_scale = 1.5f;
    app->glyphs.cell_height = 20;
    app->statusbar_glyphs.cell_height = 16;
    app->top_bar_glyphs.cell_height = 24;
    check(statusbar_reload_text(&app->top_bar, top, strlen(top), &changed, error, sizeof error) &&
          statusbar_reload_text(&app->statusbar, bottom, strlen(bottom), &changed, error, sizeof error),
          "both bars reuse module parsing and explicit height clamping");
    for (i = 0; i < 4; i++) {
        app->settings.statusbar = (i & 1) != 0;
        app->settings.top_bar = (i & 2) != 0;
        check(chrome_statusbar_height(app) == (app->settings.statusbar ? 27 : 0) &&
              chrome_top_bar_height(app) == (app->settings.top_bar ? 144 : 0) &&
              chrome_statusbar_bottom_height(app) == chrome_statusbar_height(app),
              "independent visibility preserves fixed positions and scaled heights");
    }
    app->settings.statusbar = app->settings.top_bar = true;
    app->statusbar.height = app->top_bar.height = 0;
    check(chrome_statusbar_height(app) == 28 && chrome_top_bar_height(app) == 36,
          "automatic heights use each bar's own font metrics and padding");
    {
        static const WindowDecoration decorations[] = { WINDOW_DECORATION_NATIVE,
            WINDOW_DECORATION_SQUARE, WINDOW_DECORATION_COMPACT };
        int decoration, tabs;
        for (decoration = 0; decoration < 3; decoration++) {
            app->decoration = decorations[decoration];
            app->title_bar = true;
            for (tabs = 1; tabs <= 2; tabs++) {
                int without_top;
                if (tabs == 2 && !add_test_tab(&app->layout, ws, NULL)) {
                    check(false, "create second tab for dual bars");
                    goto done;
                }
                app->settings.top_bar = false;
                without_top = chrome_top(app);
                app->settings.top_bar = true;
                check(chrome_top(app) == without_top + chrome_top_bar_height(app),
                      "top bar reserves its height after header without losing native or tab padding");
                if (tabs == 2)
                    layout_remove_tab(&app->layout, ws, 1, NULL, NULL);
            }
        }
    }
    app->title_bar = false;
    app->settings.top_bar = false;
    for (i = 0; i < 3; i++) {
        static const WindowDecoration custom[] = { WINDOW_DECORATION_ROUNDED,
            WINDOW_DECORATION_SQUARE, WINDOW_DECORATION_COMPACT };
        app->decoration = custom[i];
        app->settings.tab_bar = true;
        check(chrome_top(app) == 0 && !chrome_tab_strip_visible(app),
              "titleless single tab reserves no hidden header space");
        if (!add_test_tab(&app->layout, ws, NULL)) {
            check(false, "create second tab for dual bars");
            goto done;
        }
        check(chrome_tab_strip_visible(app) && chrome_top(app) > 0,
              "enabled multiple tabs reserve visible tab strip space");
        app->settings.tab_bar = false;
        check(!chrome_tab_strip_visible(app) && chrome_top(app) == 0,
              "disabled tabs reserve no header space even with multiple sessions");
        app->settings.top_bar = true;
        check(chrome_top(app) == chrome_top_bar_height(app),
              "top modules start at the client edge when title and tabs are hidden");
        app->settings.top_bar = false;
        layout_remove_tab(&app->layout, ws, 1, NULL, NULL);
    }
    state.user.value = "alice";
    state.hostname.value = "host";
    statusbar_render(&app->top_bar, &state, app->top_bar.format, out, sizeof out, runs, 16);
    check(strcmp(out, "TOP:alice") == 0 && runs[0].style.bold && runs[0].style.fg.r == 0x11,
          "top bar renders its own modules and styles");
    statusbar_render(&app->statusbar, &state, app->statusbar.format, out, sizeof out, runs, 16);
    check(strcmp(out, "BOTTOM:host") == 0 && !runs[0].style.bold && runs[0].style.fg.r == 0x44,
          "bottom bar retains independent modules and styles");
    top = "height = -1\n[user]\nsymbol = 'changed'\n";
    check(!statusbar_reload_text(&app->top_bar, top, strlen(top), &changed, error, sizeof error) &&
          strcmp(app->top_bar.modules[STATUSBAR_USER].symbol, "TOP:") == 0 &&
          strcmp(app->statusbar.modules[STATUSBAR_HOSTNAME].symbol, "BOTTOM:") == 0,
          "invalid top bar reload preserves both live configurations");

    {
        bool sdl_ok = SDL_Init(0);
        bool ttf_ok = sdl_ok && TTF_Init();
        SDL_Surface *frame = ttf_ok ? SDL_CreateSurface(360, 100, SDL_PIXELFORMAT_RGBA32) : NULL;
        SDL_Renderer *renderer = frame ? SDL_CreateSoftwareRenderer(frame) : NULL;
        SDL_Surface *snap_left = NULL;
        SDL_Surface *snap_right = NULL;
        bool top_drawn = false;
        bool bottom_drawn = false;
        bool bars_stable = false;

        memset(&app->top_bar_glyphs, 0, sizeof app->top_bar_glyphs);
        memset(&app->statusbar_glyphs, 0, sizeof app->statusbar_glyphs);
        if (renderer &&
            glyphs_open_statusbar(&app->top_bar_glyphs, renderer, NULL, 11.0f, 1.0f) &&
            glyphs_open_statusbar(&app->statusbar_glyphs, renderer, NULL, 11.0f, 1.0f)) {
            SDL_Color fg = { 230, 236, 244, 255 };
            int x, y;

            app->renderer = renderer;
            app->display_scale = 1.0f;
            app->decoration = WINDOW_DECORATION_ROUNDED;
            app->title_bar = false;
            app->settings.top_bar = true;
            app->settings.statusbar = true;
            app->top_bar.height = 0;
            app->statusbar.height = 0;
            app->top_bar.image_count = 0;
            app->statusbar.image_count = 0;
            SDL_strlcpy(app->top_bar.format, "TOPBAR", sizeof app->top_bar.format);
            app->top_bar.center_format[0] = '\0';
            app->top_bar.right_format[0] = '\0';
            SDL_strlcpy(app->statusbar.format, "BOTBAR", sizeof app->statusbar.format);
            app->statusbar.center_format[0] = '\0';
            app->statusbar.right_format[0] = '\0';

            SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND);

            app->grid_left = chrome_padding(app);
            SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
            SDL_RenderClear(renderer);
            chrome_draw_statusbar(app, 360, 100, fg);
            SDL_RenderPresent(renderer);
            snap_left = SDL_DuplicateSurface(frame);

            app->grid_left = 200;
            SDL_SetRenderDrawColor(renderer, 0, 0, 0, 255);
            SDL_RenderClear(renderer);
            chrome_draw_statusbar(app, 360, 100, fg);
            SDL_RenderPresent(renderer);
            snap_right = SDL_DuplicateSurface(frame);

            if (snap_left && snap_right &&
                snap_left->w == snap_right->w &&
                snap_left->h == snap_right->h) {
                for (y = 0; y < snap_right->h; y++) {
                    const Uint8 *row = (const Uint8 *)snap_right->pixels +
                                       (size_t)y * snap_right->pitch;
                    for (x = 0; x < 100 && x < snap_right->w; x++) {
                        if (row[x * 4 + 0] || row[x * 4 + 1] || row[x * 4 + 2]) {
                            if (y < 30)
                                top_drawn = true;
                            if (y >= 70)
                                bottom_drawn = true;
                        }
                    }
                }
                bars_stable = true;
                for (y = 0; y < snap_left->h; y++) {
                    const Uint8 *arow = (const Uint8 *)snap_left->pixels +
                                        (size_t)y * snap_left->pitch;
                    const Uint8 *brow = (const Uint8 *)snap_right->pixels +
                                        (size_t)y * snap_right->pitch;
                    if (memcmp(arow, brow, (size_t)snap_left->w * 4) != 0) {
                        bars_stable = false;
                        break;
                    }
                }
            }
        }
        check(top_drawn && bottom_drawn && bars_stable,
              "top and status bar left items remain anchored when split focus shifts grid_left");
        SDL_DestroySurface(snap_left);
        SDL_DestroySurface(snap_right);
        glyphs_close(&app->top_bar_glyphs);
        glyphs_close(&app->statusbar_glyphs);
        if (renderer)
            SDL_DestroyRenderer(renderer);
        if (frame)
            SDL_DestroySurface(frame);
        if (ttf_ok)
            TTF_Quit();
        if (sdl_ok)
            SDL_Quit();
    }
done:
    layout_free(&app->layout, NULL, NULL);
    free(app);
}

/* The pure statusbar helpers. */
static void test_statusbar_helpers(void)
{
    Statusbar sb;
    char out[256];
    char frames[16][8];
    int count;

    statusbar_default(&sb);
    /* The shipped default is 1 component; the truncation cases below are
     * written for three, so set that explicitly. */
    sb.modules[STATUSBAR_DIRECTORY].truncation_length = 3;

    statusbar_shorten_path(&sb, "C:/Users/me/proj/src", out, sizeof out);
    check(strcmp(out, "me/proj/src") == 0, "path truncation keeps 3 parts");
    statusbar_shorten_path(&sb, "a/b", out, sizeof out);
    check(strcmp(out, "a/b") == 0, "fewer parts than the limit stay whole");

#ifdef _WIN32
    /* The child's PEB reports the working directory with a trailing
     * separator; the display must not show it. */
    sb.modules[STATUSBAR_DIRECTORY].truncation_length = 0;
    statusbar_shorten_path(&sb, "C:\\work\\deep\\path\\", out, sizeof out);
    check(strcmp(out, "C:\\work\\deep\\path") == 0,
          "a trailing separator is dropped");
    sb.modules[STATUSBAR_DIRECTORY].truncation_length = 3;

    /* Home substitution: the leading home components become the configured
     * home symbol and the rest re-joins with a separator. */
    {
        char expected[64];

        SDL_setenv_unsafe("USERPROFILE", "C:\\Users\\tester", 1);
        statusbar_shorten_path(&sb, "C:\\Users\\tester\\Music\\", out,
                               sizeof out);
        snprintf(expected, sizeof expected, "%s\\Music",
                 sb.modules[STATUSBAR_DIRECTORY].home_symbol);
        check(strcmp(out, expected) == 0,
              "the home symbol re-joins with a separator");
    }
#else
    sb.modules[STATUSBAR_DIRECTORY].truncation_length = 0;
    statusbar_shorten_path(&sb, "/tmp/work/project/", out, sizeof out);
    check(strcmp(out, "/tmp/work/project") == 0,
          "full Unix path keeps its root and drops trailing slash");
    statusbar_shorten_path(&sb, "/tmp/a\\b", out, sizeof out);
    check(strcmp(out, "/tmp/a\\b") == 0,
          "a Unix backslash remains part of a directory name");
#endif

    statusbar_format_duration(750, out, sizeof out);
    check(strcmp(out, "750ms") == 0, "millisecond duration");
    statusbar_format_duration(12500, out, sizeof out);
    check(strcmp(out, "12s") == 0, "second duration");
    statusbar_format_duration(185000, out, sizeof out);
    check(strcmp(out, "3m 5s") == 0, "minute duration");

    statusbar_git_status_text(&sb, 2, 0, 1, 0, false, out, sizeof out);
    check(strstr(out, "2") != NULL &&
              strstr(out, sb.modules[STATUSBAR_GIT_STATUS].dirty) != NULL,
          "git status shows ahead and dirty");
    statusbar_git_status_text(&sb, 0, 0, 0, 0, true, out, sizeof out);
    check(strcmp(out, sb.modules[STATUSBAR_GIT_STATUS].clean) == 0,
          "a clean repo shows the clean glyph");

    count = statusbar_busy_frames(frames, 16);
    check(count == 10, "ten fixed spinner frames");
    check(strcmp(frames[0], "\u280B") == 0, "the first spinner frame");
    check(strcmp(statusbar_busy_idle_default(), "\U000F1807") == 0,
          "the resting icon default is fixed");
    check(statusbar_busy_idle_scale() > 1.0f,
          "the resting icon is enlarged to match the folder icon");
}

/* The git porcelain-v2 parser. */
static void test_git_parser(void)
{
    GitStatus status;
    const char *clean =
        "# branch.oid abc\n"
        "# branch.head main\n"
        "# branch.upstream origin/main\n"
        "# branch.ab +0 -0\n";
    const char *dirty =
        "# branch.oid abc\n"
        "# branch.head feature\r\n"
        "# branch.ab +2 -1\n"
        "1 M. N... 100644 100644 100644 file.c\n"
        "u UU N... 100644 100644 100644 conflict.txt\n"
        "? untracked.txt\n";

    check(git_parse_status(clean, strlen(clean), &status),
          "clean repo output parses");
    check(status.in_repo && strcmp(status.branch, "main") == 0,
          "the branch name is parsed");
    check(status.clean, "a clean repo is clean");

    check(git_parse_status(dirty, strlen(dirty), &status),
          "dirty repo output parses");
    check(strcmp(status.branch, "feature") == 0, "CRLF branch name is trimmed");
    check(status.ahead == 2 && status.behind == 1, "ahead/behind are parsed");
    check(status.dirty == 2, "tracked and untracked changes are counted");
    check(status.conflicted == 1, "unmerged entries are counted");
    check(!status.clean, "a dirty repo is not clean");

    check(!git_parse_status("not a repo\n", strlen("not a repo\n"), &status),
          "non-repo output is refused");
}

/* OSC 7 and OSC 133 feed the terminal's pwd and command state. */
static void test_term_pwd_and_prompts(void)
{
    Term term;

    check(term_init(&term, 40, 10), "term_init for pwd and prompts");
    check(term_pwd(&term) == NULL, "no pwd before the shell reports one");

    write_string(term.handle, "\x1b]7;file:///C:/Users/a%20b\x07");
    check(term.pwd_changed, "OSC 7 sets the pwd_changed flag");
#ifdef _WIN32
    /* On Windows the decoded URI path is normalized to backslashes. */
    check(term_pwd(&term) && strcmp(term_pwd(&term), "C:\\Users\\a b") == 0,
          "OSC 7 decodes the file URI");
#else
    check(term_pwd(&term) && strcmp(term_pwd(&term), "C:/Users/a b") == 0,
          "OSC 7 decodes the file URI");
#endif
#ifndef _WIN32
    write_string(term.handle, "\x1b]7;file://localhost/home/a%20b\x07");
    check(term_pwd(&term) && strcmp(term_pwd(&term), "/home/a b") == 0,
          "OSC 7 localhost retains the Unix root slash");
    write_string(term.handle, "\x1b]7;file:///tmp/test\x07");
    check(term_pwd(&term) && strcmp(term_pwd(&term), "/tmp/test") == 0,
          "OSC 7 empty authority retains the Unix root slash");
#endif

    write_string(term.handle, "\x1b]9;9;\"C:\\work\\termica\"\x07");
    check(term_pwd(&term) && strcmp(term_pwd(&term), "C:\\work\\termica") == 0,
          "quoted OSC 9;9 Windows directory has no quotes");
    write_string(term.handle, "\x1b]9;9;C:\\work\\termica\x07");
    check(term_pwd(&term) && strcmp(term_pwd(&term), "C:\\work\\termica") == 0,
          "unquoted OSC 9;9 Windows directory is preserved");
    write_string(term.handle, "\x1b]9;9;\"\\\\server\\share\\dir\"\x07");
    check(term_pwd(&term) && strcmp(term_pwd(&term), "\\\\server\\share\\dir") == 0,
          "quoted OSC 9;9 UNC directory has no quotes");
    write_string(term.handle, "\x1b]9;9;C:\\work\\termica\"\x07");
    check(term_pwd(&term) && strcmp(term_pwd(&term), "C:\\work\\termica\"") == 0,
          "an unmatched quote is preserved");
    write_string(term.handle, "\x1b]7;file:///C:/work/%22name%22\x07");
#ifdef _WIN32
    check(term_pwd(&term) && strcmp(term_pwd(&term), "C:\\work\\\"name\"") == 0,
          "OSC 7 URI-encoded quotes are preserved");
#else
    check(term_pwd(&term) && strcmp(term_pwd(&term), "C:/work/\"name\"") == 0,
          "OSC 7 URI-encoded quotes are preserved");
#endif

    write_string(term.handle, "\x1b]133;D;0\x07");
    check(term.last_command_known && !term.last_duration_known,
          "command end without start does not invent a duration");

    write_string(term.handle, "\x1b]133;C\x07");
    check(term.command_running, "OSC 133 C marks a running command");

    write_string(term.handle, "\x1b]133;D;7\x07");
    check(!term.command_running, "OSC 133 D ends the command");
    check(term.last_command_known, "the exit code is known");
    check(term.last_duration_known, "OSC 133 C and D measure a duration");
    check(term.last_exit_code == 7, "the exit code is stored");

    write_string(term.handle, "\x1b" "c");
    check(!term.command_running, "a hard reset clears the running flag");
    check(term_pwd(&term) == NULL, "a hard reset clears the pwd");

    term_free(&term);
}

/* An integration may report prompt and command end without output start. */
static void test_prompt_duration_without_output_start(void)
{
    App *app = (App *)calloc(1, sizeof *app);
    Session session;
    SDL_KeyboardEvent enter = { 0 };
    uint64_t provisional_start;

    check(app != NULL, "allocate app for prompt duration");
    if (!app)
        return;
    if (!session_init(&session, 40, 10, NULL, NULL)) {
        check(false, "initialize session for prompt duration");
        free(app);
        return;
    }
    settings_default(&app->settings);
    layout_init(&app->layout);
    Workspace *ws = layout_add_workspace(&app->layout, NULL);
    if (!ws || !add_test_tab(&app->layout, ws, &session)) {
        check(false, "create tab fixture for prompt duration");
        goto done;
    }
    enter.scancode = SDL_SCANCODE_RETURN;

    write_string(session.term.handle, "\x1b]133;A\x07\x1b]133;B\x07");
    enter.mod = SDL_KMOD_SHIFT;
    input_handle_key_down(app, &enter);
    check(!session.term.command_start_pending,
          "modified Enter does not start a command timer");
    enter.mod = 0;
    input_handle_key_down(app, &enter);
    check(session.term.command_start_pending,
          "Enter at a marked prompt records a possible start");
    SDL_Delay(40);
    write_string(session.term.handle, "\x1b]133;D;0\x07");
    check(session.term.last_duration_known && session.term.last_command_ms >= 30,
          "command end without C uses elapsed time since Enter");

    write_string(session.term.handle, "\x1b]133;A\x07\x1b]133;B\x07");
    input_handle_key_down(app, &enter);
    provisional_start = session.term.command_started_at;
    SDL_Delay(40);
    write_string(session.term.handle, "\x1b]133;C\x07");
    check(session.term.command_running && !session.term.command_start_pending &&
              session.term.command_started_at >= provisional_start + 30,
          "OSC 133 C supersedes the provisional start");
    write_string(session.term.handle, "\x1b]133;D;0\x07");
    check(session.term.last_duration_known,
          "the real OSC 133 start produces a duration");

    write_string(session.term.handle, "\x1b]133;A\x07\x1b]133;B\x07");
    input_handle_key_down(app, &enter);
    write_string(session.term.handle, "\x1b]133;A\x07\x1b]133;D;0\x07");
    check(!session.term.last_duration_known,
          "a new prompt discards an unused provisional start");
done:
    layout_free(&app->layout, NULL, NULL);
    session_free(&session);
    free(app);
}

typedef struct ReplySink {
    char   data[256];
    size_t len;
} ReplySink;

static void capture_reply(void *userdata, const void *data, size_t length)
{
    ReplySink *sink = (ReplySink *)userdata;
    size_t room = sizeof sink->data - 1 - sink->len;

    if (length > room)
        length = room;
    memcpy(sink->data + sink->len, data, length);
    sink->len += length;
    sink->data[sink->len] = '\0';
}

/* IP-101: OSC 7501 through a real terminal, then into the tab badges,
 * progress and the "seen" rule. */
static void test_program_status(void)
{
    App *app = (App *)calloc(1, sizeof *app);
    Session *one = (Session *)calloc(1, sizeof *one);
    Session *two = (Session *)calloc(1, sizeof *two);
    ReplySink sink = { 0 };
    GhosttyTerminalProgressState state;
    int8_t value;
    uint8_t reasons;
    Pane *pane_two;
    bool one_ok = false, two_ok = false;

    check(app && one && two, "allocate program status fixture");
    if (!app || !one || !two)
        goto out;
    one_ok = session_init(one, 40, 10, NULL, NULL);
    two_ok = session_init(two, 40, 10, NULL, NULL);
    if (!one_ok || !two_ok) {
        check(false, "initialize sessions for program status");
        goto out;
    }
    settings_default(&app->settings);
    app->settings.program_status_notifications = false;
    layout_init(&app->layout);
    Workspace *ws = layout_add_workspace(&app->layout, NULL);
    if (!ws || !add_test_tab(&app->layout, ws, one) ||
        !add_test_tab(&app->layout, ws, two)) {
        check(false, "create tab fixture for program status");
        goto done;
    }
    ws->active_tab = 0;
    pane_two = layout_find_pane(&app->layout, ws->tabs[1]->active_pane_id);
    layout_find_pane(&app->layout, ws->tabs[0]->active_pane_id)->visible = true;

    /* Registering the callback answers the support query. */
    term_set_writer(&two->term, capture_reply, &sink);
    write_string(two->term.handle, "\x1b]7501;?\x1b\\");
    check(strstr(sink.data, "7501;?") != NULL && strstr(sink.data, "blocked") != NULL,
          "program status: the support query gets a reply");

    write_string(two->term.handle,
                 "\x1b]7501;state=working:app=cargo:title=QnVpbGQ=:progress=40:"
                 "msg=Y29tcGlsaW5n\x07");
    check(two->term.program_status.count == 1 &&
          strcmp(two->term.program_status.records[0].message, "compiling") == 0 &&
          strcmp(two->term.program_status.records[0].title, "Build") == 0 &&
          term_effective_progress(&two->term, &state, &value) &&
          state == GHOSTTY_TERMINAL_PROGRESS_STATE_SET && value == 40 &&
          app_tab_progress(app, 1, &state, &value) && value == 40 &&
          !app_tab_progress(app, 0, &state, &value),
          "program status: working 40% shows on its own tab");

    reasons = 0;
    write_string(two->term.handle,
                 "\x1b]7501;state=blocked:kind=permission:app=terraform:msg=QXBwbHk/\x07");
    check(app_take_program_status(app, pane_two, pane_two->id, true, &reasons) &&
          (reasons & ATTENTION_BLOCKED) && app_tab_progress(app, 1, &state, &value) &&
          state == GHOSTTY_TERMINAL_PROGRESS_STATE_PAUSE,
          "program status: blocked in a background tab raises the blocked badge");
    attention_raise(&two->attention, reasons, &app->attention_clock);
    check(attention_top(app_tab_attention(app, 1)) == ATTENTION_BLOCKED &&
          app_tab_attention(app, 0) == 0,
          "program status: the badge lands on the reporting tab only");

    reasons = 0;
    write_string(two->term.handle, "\x1b]7501;state=done:id=lint\x07"
                                   "\x1b]7501;state=error:id=test\x07");
    app_take_program_status(app, pane_two, pane_two->id, true, &reasons);
    check((reasons & ATTENTION_DONE) && (reasons & ATTENTION_FAILED),
          "program status: done and error raise their badges");

    /* A new prompt ends the live work; done and error wait to be seen. */
    write_string(two->term.handle, "\x1b]133;A\x07");
    check(two->term.program_status.count == 2 &&
          app_tab_progress(app, 1, &state, &value) &&
          state == GHOSTTY_TERMINAL_PROGRESS_STATE_ERROR,
          "program status: a prompt removes blocked, keeps done and error");
    ws->active_tab = 1;
    pane_two->visible = true;
    reasons = 0;
    app_take_program_status(app, pane_two, pane_two->id, true, &reasons);
    check(two->term.program_status.count == 0 &&
          !app_tab_progress(app, 1, &state, &value),
          "program status: looking at the pane removes done and error");

    /* Sanitised on store: a right-to-left override cannot disguise text. */
    write_string(two->term.handle, "\x1b]7501;state=blocked:msg=b2vigK5mZHAuZXhl\x07");
    check(two->term.program_status.count == 1 &&
          strcmp(two->term.program_status.records[0].message, "okfdp.exe") == 0,
          "program status: bidi overrides are removed before anyone sees the text");
    write_string(two->term.handle, "\x1b]7501;state=clear\x07");
    check(two->term.program_status.count == 0,
          "program status: an empty clear removes every record");

    /* Lua gets a read-only snapshot, the same as pane:program_status(). */
    {
        char err[256] = "";
        Settings ls;
        LuaEngine *eng = lua_engine_create(".", err, sizeof err);
        const char *src =
            "local t = require('termica')\n"
            "t.on('program-status-changed', function(win, pane, records)\n"
            "  local a, b = records[1], records[2]\n"
            "  local again = pane:program_status()\n"
            "  calls = (calls or 0) + 1\n"
            "  verdict = #records == 2 and a.id == 'deploy' and a.state == 'blocked'\n"
            "    and a.kind == 'permission' and a.message == 'Apply?'\n"
            "    and a.app == 'terraform' and a.progress == nil\n"
            "    and b.id == 'deploy/eu' and b.app == 'terraform' and b.progress == 5\n"
            "    and b.kind == nil and #again == 2 and again[1].id == 'deploy'\n"
            "  a.message = 'changed'\n"
            "end)\n"
            "return {}\n";
        bool lua_ok = false;

        settings_default(&ls);
        if (eng && lua_engine_load_string(eng, src, strlen(src), "=ps", &ls,
                                          err, sizeof err)) {
            lua_State *L = lua_engine_state(eng);

            write_string(two->term.handle,
                         "\x1b]7501;state=blocked:kind=permission:id=deploy:"
                         "app=terraform:msg=QXBwbHk/\x07"
                         "\x1b]7501;state=working:id=deploy/eu:progress=5\x07");
            lua_engine_emit_program_status_changed(eng, app, two);
            lua_getglobal(L, "verdict");
            lua_getglobal(L, "calls");
            lua_ok = lua_toboolean(L, -2) && lua_tointeger(L, -1) == 1 &&
                     strcmp(two->term.program_status.records[0].message, "Apply?") == 0;
            lua_pop(L, 2);
        }
        check(lua_ok, "program status: Lua gets a sorted snapshot with inherited apps");
        lua_engine_destroy(eng);
        write_string(two->term.handle, "\x1b]7501;state=clear\x07");
    }

    /* The status bar module: in the default layout, styled by state. */
    {
        Statusbar sb;
        StatusbarState sbs = { 0 };
        StatusbarRun runs[8];
        char out[256], err[256] = "";
        const char *toml = "[program_status]\nstyle_warning = 'fg:#112233'\n";
        bool changed = false;
        int n;

        statusbar_default(&sb);
        check(strstr(sb.right_format, "$program_status") != NULL,
              "program status: the default status bar shows it");
        check(statusbar_reload_text(&sb, toml, strlen(toml), &changed, err, sizeof err) &&
              sb.modules[STATUSBAR_PROGRAM_STATUS].parsed_warning.fg.r == 0x11,
              "program status: [program_status] style_warning parses");
        sbs.program_status.value = "terraform: Apply?";
        sbs.program_status.style = &sb.modules[STATUSBAR_PROGRAM_STATUS].parsed_warning;
        n = statusbar_render(&sb, &sbs, "$program_status", out, sizeof out, runs, 8);
        check(n >= 1 && strcmp(out, "terraform: Apply?") == 0,
              "program status: the module renders app: message");
        sbs.program_status.value = NULL;
        statusbar_render(&sb, &sbs, "$program_status", out, sizeof out, runs, 8);
        check(out[0] == '\0', "program status: the module is empty with no records");
    }

    /* 1,000 reports in one write stay bounded. */
    {
        char *burst = (char *)malloc(1000 * 48);
        size_t used = 0;
        uint64_t start;

        if (burst) {
            for (int i = 0; i < 1000; i++)
                used += (size_t)snprintf(burst + used, 48,
                                         "\x1b]7501;state=working:id=job%d:progress=%d\x07",
                                         i, i % 101);
            start = SDL_GetTicksNS();
            ghostty_terminal_vt_write(two->term.handle, (const uint8_t *)burst, used);
            printf("      1000 OSC 7501 reports: %.2f ms\n",
                   (double)(SDL_GetTicksNS() - start) / 1e6);
            free(burst);
        }
        check(burst && two->term.program_status.count == PROGRAM_STATUS_MAX,
              "program status: 1,000 reports keep at most 64 records");
    }
done:
    layout_free(&app->layout, NULL, NULL);
out:
    if (one_ok)
        session_free(one);
    if (two_ok)
        session_free(two);
    free(one);
    free(two);
    free(app);
}

/* 1.1: shell profiles (command argv, cwd, [terminal.env]) and Windows
 * command-line quoting / environment block construction. */
static void test_shell_profiles(void)
{
    Settings s;
    const char *doc =
        "return {\n"
        "  terminal = {\n"
        "    command = { 'wsl.exe', '-d', 'Ubuntu 24.04' },\n"
        "    cwd = [[C:\\Users\\dev]],\n"
        "    env = { EDITOR = 'nvim', TERM = 'xterm-ghostty' },\n"
        "  }\n"
        "}\n";
    const char *bad_cmd =
        "return { terminal = { command = { 'ok', 42 } } }\n";

    settings_default(&s);
    check(eval_lua_settings(&s, doc),
          "shell profile Lua parses");
    check(s.command_argc == 3, "command argv count is 3");
    check(strcmp(s.command[0], "wsl.exe") == 0 &&
              strcmp(s.command[1], "-d") == 0 &&
              strcmp(s.command[2], "Ubuntu 24.04") == 0,
          "command argv elements are stored");
    check(strcmp(s.cwd, "C:\\Users\\dev") == 0, "cwd is stored");
    check(s.env_count == 2, "two env entries are stored");
    check((strcmp(s.env[0].key, "EDITOR") == 0 && strcmp(s.env[0].value, "nvim") == 0) ||
          (strcmp(s.env[1].key, "EDITOR") == 0 && strcmp(s.env[1].value, "nvim") == 0),
          "EDITOR env entry is stored");

    /* Non-string command elements are rejected without clobbering. */
    check(!eval_lua_settings(&s, bad_cmd),
          "non-string command element is refused");
    check(s.command_argc == 3, "refused command leaves previous argv intact");

#ifdef _WIN32
    {
        const char *argv[] = {
            "C:\\Program Files\\app.exe",
            "-m",
            "hello \"world\"",
            "trail\\",
            ""
        };
        wchar_t *line = pty_build_command_line(argv, 5);

        check(line != NULL, "pty_build_command_line succeeds");
        check(line && wcscmp(line,
                             L"\"C:\\Program Files\\app.exe\" -m "
                             L"\"hello \\\"world\\\"\" trail\\ \"\"") == 0,
              "Windows command-line quoting matches MSVC rules");
        free(line);
    }
    {
        PtyEnvEntry extras[2] = {
            { "TERMICA_TEST_VAR", "hello_env" },
            { "TERM", "xterm-custom" }
        };
        wchar_t *block = pty_build_environment(extras, 2);
        const wchar_t *cursor;
        bool saw_custom = false;
        bool saw_term_custom = false;
        int term_count = 0;

        check(block != NULL, "pty_build_environment succeeds");
        if (block) {
            for (cursor = block; *cursor; cursor += wcslen(cursor) + 1) {
                if (wcscmp(cursor, L"TERMICA_TEST_VAR=hello_env") == 0)
                    saw_custom = true;
                if (wcsncmp(cursor, L"TERM=", 5) == 0) {
                    term_count++;
                    if (wcscmp(cursor, L"TERM=xterm-custom") == 0)
                        saw_term_custom = true;
                }
            }
            free(block);
        }
        check(saw_custom, "env block contains custom variable");
        check(saw_term_custom && term_count == 1,
              "env block overrides TERM without duplicating it");
    }
#endif
}

/* 1.2: configurable key bindings (chord parsing, defaults, overrides). */
static void test_key_bindings(void)
{
    KeyMap map;
    SDL_Scancode sc;
    uint8_t mods;
    KeyAction act;
    Settings s;
    const char *doc =
        "return {\n"
        "  keys = {\n"
        "    ['Ctrl+V'] = 'paste',\n"
        "    ['Ctrl+Shift+Q'] = 'none',\n"
        "    ['Ctrl+Alt+Z'] = 'font_size_reset',\n"
        "  }\n"
        "}\n";

    keys_default(&map);
    check(keys_lookup(&map, SDL_SCANCODE_V, SDL_KMOD_LCTRL) == KEY_ACTION_NONE,
          "Ctrl+V is unbound by default (reaches vim/readline)");
    check(keys_lookup(&map, SDL_SCANCODE_V,
                      SDL_KMOD_LCTRL | SDL_KMOD_LSHIFT) == KEY_ACTION_PASTE,
          "Ctrl+Shift+V pastes by default");
    check(keys_lookup(&map, SDL_SCANCODE_EQUALS,
                      SDL_KMOD_LCTRL) == KEY_ACTION_FONT_SIZE_UP,
          "Ctrl+= zooms font up by default");
    check(keys_lookup(&map, SDL_SCANCODE_MINUS,
                      SDL_KMOD_LCTRL) == KEY_ACTION_FONT_SIZE_DOWN,
          "Ctrl+- zooms font down by default");
    check(keys_lookup(&map, SDL_SCANCODE_0,
                      SDL_KMOD_RCTRL) == KEY_ACTION_FONT_SIZE_RESET,
          "Ctrl+0 resets font size (side-independent)");

    check(keys_parse_chord("Ctrl+Shift+V", &sc, &mods) &&
              sc == SDL_SCANCODE_V && mods == (KEY_MOD_CTRL | KEY_MOD_SHIFT),
          "chord parser handles Ctrl+Shift+V");
    check(keys_parse_chord("Ctrl++", &sc, &mods) &&
              sc == SDL_SCANCODE_EQUALS && mods == KEY_MOD_CTRL,
          "chord parser handles Ctrl++");
    check(keys_parse_chord("Ctrl+-", &sc, &mods) &&
              sc == SDL_SCANCODE_MINUS && mods == KEY_MOD_CTRL,
          "chord parser handles Ctrl+-");
    check(!keys_parse_chord("Ctrl+BogusKey", &sc, &mods),
          "chord parser refuses unknown key");
    check(keys_parse_action("font-size-up", &act) &&
              act == KEY_ACTION_FONT_SIZE_UP,
          "action parser folds separators and case");
    check(!keys_parse_action("explode", &act),
          "action parser refuses unknown action");

    settings_default(&s);
    check(eval_lua_settings(&s, doc), "[keys] Lua parses");
    check(keys_lookup(&s.keys, SDL_SCANCODE_V, SDL_KMOD_LCTRL) ==
              KEY_ACTION_PASTE,
          "user can bind Ctrl+V back to paste");
    check(keys_lookup(&s.keys, SDL_SCANCODE_Q,
                      SDL_KMOD_LCTRL | SDL_KMOD_LSHIFT) == KEY_ACTION_NONE,
          "binding a chord to none disables it");
    check(keys_lookup(&s.keys, SDL_SCANCODE_Z,
                      SDL_KMOD_LCTRL | SDL_KMOD_LALT) ==
              KEY_ACTION_FONT_SIZE_RESET,
          "custom chord binds to font_size_reset");
}

/* 1.5: font fallback chain configuration and OS fallback resolution. */
static void test_font_fallback(void)
{
    Settings s;
    const char *doc =
        "return { font = { fallback = { 'Consolas', 'Segoe UI Emoji' } } }\n";

    settings_default(&s);
    check(eval_lua_settings(&s, doc),
          "font.fallback Lua parses");
    check(s.font_fallback_count == 2 &&
              strcmp(s.font_fallback[0], "Consolas") == 0 &&
              strcmp(s.font_fallback[1], "Segoe UI Emoji") == 0,
          "font.fallback entries are stored");

#ifdef _WIN32
    {
        const char *user[1] = { "Consolas" };
        char paths[16][256];
        int count = glyphs_resolve_fallback_paths(user, 1, paths, 16);

        check(count >= 2, "fallback resolver finds user and OS fallback fonts");
        check(count >= 1 && SDL_strcasestr(paths[0], "consola") != NULL,
              "user fallback precedes OS fallbacks in chain");

        char cp_path[512];
        int cp_index = -1;
        check(font_lookup_codepoint(0x104Bu, cp_path, sizeof cp_path, &cp_index) &&
                  cp_path[0] != '\0' && cp_index >= 0,
              "DirectWrite per-codepoint fallback resolves Myanmar U+104B");
        check(!font_lookup_codepoint(0x110000u, cp_path, sizeof cp_path, &cp_index) &&
                  !font_lookup_codepoint(0xD800u, cp_path, sizeof cp_path, &cp_index),
              "DirectWrite per-codepoint fallback rejects invalid Unicode scalars");
    }
#endif
}

/* 1.6: colour schemes ([colors] parsing, presets, and libghostty render
 * state propagation). */
static void test_color_schemes(void)
{
    Settings s;
    Term term;
    GhosttyRenderStateColors rc = GHOSTTY_INIT_SIZED(GhosttyRenderStateColors);
    const char *doc =
        "return {\n"
        "  colors = {\n"
        "    scheme = 'light',\n"
        "    foreground = '#112233',\n"
        "    background = '#ddeeff',\n"
        "    cursor = '#ff0088',\n"
        "    selection_background = '#334455',\n"
        "    red = '#cc1122',\n"
        "  }\n"
        "}\n";

    settings_default(&s);
    check(eval_lua_settings(&s, doc), "[colors] Lua parses");
    check(s.colors.custom, "custom flag is set");
    check(strcmp(s.colors.scheme_name, "light") == 0, "light preset loaded");
    check(s.colors.foreground.r == 0x11 && s.colors.foreground.g == 0x22 &&
              s.colors.foreground.b == 0x33,
          "foreground override applied over preset");
    check(s.colors.palette[1].r == 0xcc && s.colors.palette[1].g == 0x11 &&
              s.colors.palette[1].b == 0x22,
          "named palette entry overrides red (index 1)");
    check(s.colors.has_selection_bg && s.colors.selection_bg.r == 0x33,
          "selection_background is stored");

    check(term_init(&term, 40, 10), "term_init for colour scheme");
    term_set_colors(&term, &s.colors);
    ghostty_render_state_update(term.render_state, term.handle);
    ghostty_render_state_get(term.render_state,
                             GHOSTTY_RENDER_STATE_DATA_COLORS, &rc);
    check(rc.foreground.r == 0x11 && rc.foreground.g == 0x22 &&
              rc.foreground.b == 0x33,
          "foreground colour reaches render state");
    check(rc.background.r == 0xdd && rc.background.g == 0xee &&
              rc.background.b == 0xff,
          "background colour reaches render state");
    check(rc.cursor_has_value && rc.cursor.r == 0xff && rc.cursor.g == 0x00 &&
              rc.cursor.b == 0x88,
          "cursor colour reaches render state");
    check(rc.palette[1].r == 0xcc && rc.palette[1].g == 0x11 &&
              rc.palette[1].b == 0x22,
          "ANSI palette index 1 reaches render state");
    term_free(&term);
}

/* 1.8: bell setting and BEL (0x07) callback. */
static void test_bell(void)
{
    Settings s;
    Term term;
    const char *doc = "return { terminal = { bell = 'taskbar' } }\n";

    settings_default(&s);
    check(s.bell == SETTINGS_BELL_VISUAL, "default bell is visual");
    check(eval_lua_settings(&s, doc), "bell setting parses");
    check(s.bell == SETTINGS_BELL_TASKBAR, "bell = taskbar is stored");

    check(term_init(&term, 40, 10), "term_init for bell");
    check(!term.bell_rang, "bell flag starts clear");
    write_string(term.handle, "\x07");
    check(term.bell_rang, "BEL (0x07) sets term.bell_rang");
    term_free(&term);
}

#ifdef _WIN32
/* 1.7: asynchronous pty writer queue preserves FIFO byte ordering across
 * rapid writes into a real ConPTY child. */
/* Wait up to timeout_ms for pty_has_child_processes to equal want, draining
 * output so the child never blocks on a full ring. */
static bool wait_child_state(Pty *pty, bool want, int timeout_ms)
{
    for (int waited = 0; waited <= timeout_ms; waited += 50) {
        uint8_t buf[512];
        if (pty_has_child_processes(pty) == want)
            return true;
        pty_wait(pty, 50);
        while (pty_read(pty, buf, sizeof buf) > 0) {
        }
    }
    return pty_has_child_processes(pty) == want;
}

/* IP-002: the close confirmation must see a running program without shell
 * integration, and must not see one at an idle prompt. */
static void test_pty_child_processes(void)
{
    char error[128];
    Pty *pty = pty_spawn(L"cmd.exe /Q /K", 80, 24, NULL, NULL,
                         error, sizeof error);

    check(pty != NULL, "pty_spawn for child-process detection");
    if (!pty)
        return;
    check(wait_child_state(pty, false, 1000),
          "an idle shell has no child processes");
    pty_write(pty, "ping -n 3 127.0.0.1 >NUL\r\n", 26);
    check(wait_child_state(pty, true, 3000),
          "a running program is seen as a child process");
    check(wait_child_state(pty, false, 8000),
          "child processes clear when the program finishes");
    pty_close(pty);
    check(!pty_has_child_processes(NULL), "child-process check is safe on NULL");
}

static void test_pty_writer_queue(void)
{
    char error[128];
    Pty *pty = pty_spawn(L"cmd.exe /Q /K", 80, 24, NULL, NULL,
                         error, sizeof error);
    char collected[8192];
    size_t used = 0;
    uint32_t code = 99;
    int ticks;
    const char *p1;
    const char *p2;

    check(pty != NULL, "pty_spawn for async writer queue test");
    if (!pty)
        return;

    check(pty_write(pty, "echo QUEUE_FIRST\r\n", 18),
          "async pty_write first chunk");
    check(pty_write(pty, "echo QUEUE_SECOND\r\n", 19),
          "async pty_write second chunk");
    check(pty_write(pty, "exit 0\r\n", 8),
          "async pty_write exit command");

    for (ticks = 0; ticks < 100; ticks++) {
        uint8_t buf[512];
        size_t got;

        pty_wait(pty, 100);
        while ((got = pty_read(pty, buf, sizeof buf)) > 0) {
            size_t copy = got;

            if (used + copy >= sizeof collected)
                copy = sizeof collected - 1 - used;
            if (copy > 0) {
                memcpy(collected + used, buf, copy);
                used += copy;
            }
        }
        if (pty_exit_code(pty, &code))
            break;
    }
    collected[used] = '\0';
    p1 = strstr(collected, "QUEUE_FIRST");
    p2 = strstr(collected, "QUEUE_SECOND");
    check(p1 != NULL && p2 != NULL && p1 < p2,
          "async writer queue delivers writes in strict FIFO order");
    check(code == 0, "async writer child exits with code 0");
    pty_close(pty);
}

static void test_pty_close_with_backpressure(void)
{
    char error[256];
    const size_t ring_size = 1024u * 1024u;
    Pty *pty = pty_spawn(L"powershell.exe -NoProfile -Command "
                         L"\"[Console]::Write('x' * 2097152); Start-Sleep -Seconds 30\"",
                         80, 24, NULL, NULL, error, sizeof error);
    char *input;
    Uint64 deadline;
    Uint64 start;

    if (!pty) {
        check(false, "start child for ConPTY shutdown under backpressure");
        return;
    }
    /* A cold CI runner can take over 5 s just to start powershell.exe. The
     * loop stops as soon as the ring is full; the child sleeps for 30 s. */
    deadline = SDL_GetTicks() + 20000;
    while (pty_pending(pty) < ring_size && SDL_GetTicks() < deadline)
        SDL_Delay(5);
    check(pty_pending(pty) == ring_size, "ConPTY output backs up before close");
    input = SDL_malloc(2 * ring_size);
    if (input) {
        memset(input, 'x', 2 * ring_size);
        check(pty_write(pty, input, 2 * ring_size),
              "ConPTY queues a large write while output is backed up");
        SDL_free(input);
    } else {
        check(false, "allocate the ConPTY backpressure input fixture");
    }
    check(!pty_write(pty, "x", SIZE_MAX), "ConPTY rejects an unrepresentable queue size");
    SDL_Delay(20);
    start = SDL_GetTicks();
    pty_close(pty);
    check(SDL_GetTicks() - start < 5000, "ConPTY closes promptly with unread output");
}

/* A full ring must request another bounded drain; the last OSC title must
 * arrive without waiting for the status-bar timer to wake the event loop. */
static void test_session_pump_continuation(void)
{
    Session session;
    char error[256] = "";
    Uint64 deadline;
    bool more = false, exited = false, resumed = false;

    if (!session_init(&session, 80, 24, NULL, NULL)) {
        check(false, "initialize session for output continuation");
        return;
    }
    session.pty = pty_spawn(
        L"powershell.exe -NoProfile -Command \""
        L"[Console]::Write(('x' * 262144) + [char]27 + ']2;pump-suffix' + [char]7); "
        L"Start-Sleep -Seconds 2\"", 80, 24, NULL, NULL, error, sizeof error);
    if (!session.pty) {
        check(false, "start output continuation child");
        session_free(&session);
        return;
    }
    deadline = SDL_GetTicks() + 10000;
    while (pty_pending(session.pty) < 131072 && SDL_GetTicks() < deadline)
        SDL_Delay(10);
    (void)session_pump(&session, &exited, &more);
    resumed = more;
    while (SDL_GetTicks() < deadline &&
           strcmp(session.term.title, "pump-suffix") != 0 && !exited) {
        if (!more)
            pty_wait(session.pty, 50);
        (void)session_pump(&session, &exited, &more);
    }
    check(resumed && session.term.title_changed &&
              strcmp(session.term.title, "pump-suffix") == 0,
          "bounded PTY drains continue to the final output marker");
    if (!resumed || strcmp(session.term.title, "pump-suffix") != 0)
        printf("      continuation=%d title=[%s] exited=%d pending=%zu\n",
               resumed, session.term.title, exited, pty_pending(session.pty));
    session_free(&session);
}
#endif

/* 2.2: tab keybindings, tab labels and multi-session lifecycle. */
static void test_layout_ownership(void)
{
    Layout layout;
    layout_init(&layout);
    Workspace *workspace = layout_add_workspace(&layout, "main");
    Pane *first = workspace ? layout_create_pane(&layout, 0, NULL) : NULL;
    Tab *tab = first ? layout_add_tab(&layout, workspace, first) : NULL;
    Pane *second = tab ? layout_create_pane(&layout, 0, NULL) : NULL;

    if (!second) {
        check(false, "create layout ownership fixture");
        layout_free(&layout, NULL, NULL);
        return;
    }
    LayoutPaneStyle cards = { true, 10, 6, 10 };
    layout_compute_ex(&layout, tab, 12, 24, 800, 600, 2, 8, 16, &cards);
    check(first->visible && first->grid_left == 12 && first->grid_top == 24 &&
          first->columns == 100 && first->rows == 37,
          "an unsplit pane uses the full viewport with cards enabled");

    uint32_t discarded = second->id;
    check(!layout_split_pane(&layout, tab, 0, SPLIT_LEFT_RIGHT, 0.5f, second) &&
          layout_discard_unattached_pane(&layout, discarded, NULL, NULL) &&
          !layout_find_pane(&layout, discarded) && tab->active_pane_id == first->id,
          "failed split can roll back without changing the active pane");

    second = layout_create_pane(&layout, 0, NULL);
    check(second && second->id > discarded &&
          layout_split_pane(&layout, tab, first->id, SPLIT_TOP_BOTTOM, 0.5f, second) &&
          !layout_add_tab(&layout, workspace, second) &&
          !layout_discard_unattached_pane(&layout, second->id, NULL, NULL) &&
          layout_tab_pane_count(tab) == 2,
          "an attached pane cannot be registered in a second tree or discarded");
    layout_compute_ex(&layout, tab, 0, 0, 800, 600, 2, 8, 16, &cards);
    check(first->visible && first->x == 0 && first->y == 0 &&
          first->w == 800 && first->h == 295 &&
          first->grid_left == 6 && first->grid_top == 6 &&
          first->content_w == 788 && first->content_h == 283 &&
          first->columns == 98 && first->rows == 17 &&
          first->card_radius == 10 &&
          second->y == 305 && second->grid_top == 311 &&
          tab->root->div_y == 295 && tab->root->div_h == 10 &&
          tab->root->div_span == 590,
          "card panes reserve padding and a gutter while snapping cells");

    cards.gutter_px = 0;
    layout_compute_ex(&layout, tab, 0, 0, 800, 600, 2, 8, 16, &cards);
    check(layout_divider_at(tab, 20, 300, 2) == tab->root &&
          layout_divider_at(tab, 20, 302, 2) == NULL,
          "adjacent cards can be resized from their shared edge");
    cards.gutter_px = 10;

    layout_compute(&layout, tab, 0, 0, 1, 1, 6, 8, 16);
    check(layout_pane_at(&layout, tab, 0, 0) == second &&
          layout_pane_at(&layout, tab, 0, 1) == NULL,
          "a one-pixel split does not place a pane outside its viewport");
    check(layout_divider_at(tab, 0, 0, 2) == NULL,
          "a collapsed split has no draggable divider");

    if (second && layout_close_pane(&layout, tab, second->id, NULL, NULL)) {
        layout_compute_ex(&layout, tab, 12, 24, 800, 600, 2, 8, 16, &cards);
        check(first->visible && first->grid_left == 12 && first->grid_top == 24 &&
              first->columns == 100 && first->rows == 37,
              "closing the last split restores the full viewport");
    } else {
        check(false, "close the second pane to restore the unsplit layout");
    }
    layout.next_id = UINT32_MAX;
    check(!layout_create_pane(&layout, 0, NULL) && !layout_add_workspace(&layout, "overflow"),
          "exhausted layout IDs cannot wrap or create an invalid pane");
    layout_free(&layout, NULL, NULL);
}

typedef struct MouseReports {
    char bytes[64];
    size_t length;
} MouseReports;

static bool capture_mouse_report(void *ctx, uint32_t pane_id,
                                 const void *data, size_t length)
{
    MouseReports *reports = ctx;
    (void)pane_id;
    if (length > sizeof reports->bytes - reports->length) {
        reports->length = sizeof reports->bytes;
        return false;
    }
    memcpy(reports->bytes + reports->length, data, length);
    reports->length += length;
    return true;
}

static void test_mouse_release_over_panel(void)
{
    static const char expected[] = "\x1b[<0;2;2M\x1b[<4;1;2m";
    App *app = calloc(1, sizeof *app);
    Session session;
    MouseReports reports = {0};
    UiPanelConfig panel = {
        .id = "dock",
        .dock = UI_DOCK_LEFT,
        .width = 128.0f,
        .visible = true,
    };
    SDL_FRect rect;

    if (!app || !session_init(&session, 50, 10, NULL, NULL)) {
        check(false, "create panel release test terminal");
        free(app);
        return;
    }
    app->display_scale = 1.0f;
    app->glyphs.cell_width = 8;
    app->glyphs.cell_height = 16;
    app->ui_layout = ui_layout_create();
    layout_init(&app->layout);
    Workspace *ws = layout_add_workspace(&app->layout, NULL);
    if (!ws || !add_test_tab(&app->layout, ws, &session) ||
        !ui_layout_upsert_panel(app->ui_layout, &panel)) {
        check(false, "create dock and pane for release test");
        goto done;
    }
    UiViewport vp = ui_layout_solve(app, app->ui_layout, 400, 160, 0, 0, 0,
                                    8, 16, 1.0f, 8.0f, 16.0f);
    if (!vp.valid || !ui_layout_get_rect(app->ui_layout, panel.id, &rect)) {
        check(false, "solve dock and terminal geometry for release test");
        goto done;
    }
    ui_layout_consume_pending_pty_refit(app->ui_layout);
    app->grid_left = vp.x;
    app->grid_top = vp.y;
    app->columns = vp.width / 8;
    app->rows = vp.height / 16;
    term_resize(&session.term, app->columns, app->rows, 8, 16);
    session_update_geometry(&session, 400, 160, vp.x, vp.y,
                            vp.x + app->columns * 8, vp.y + app->rows * 16);
    session.remote_ctx = &reports;
    session.remote_send = capture_mouse_report;

    SDL_MouseButtonEvent terminal = {
        .button = SDL_BUTTON_LEFT, .down = true, .clicks = 1,
        .x = vp.x + 8.5f, .y = vp.y + 16.5f,
    };
    SDL_MouseButtonEvent dock = terminal;
    dock.x = rect.x + rect.w * 0.5f;
    dock.down = false;

    SDL_Keymod saved_mods = SDL_GetModState();
    SDL_SetModState(SDL_KMOD_NONE);
    input_handle_mouse_button(app, &terminal);
    check(session.select.dragging, "a terminal press starts selection");
    input_handle_mouse_button(app, &dock);
    check(!session.select.dragging, "releasing over the dock ends terminal selection");

    write_string(session.term.handle, "\x1b[?1000h\x1b[?1006h");
    input_handle_mouse_button(app, &terminal);
    SDL_MouseButtonEvent other = dock;
    other.button = SDL_BUTTON_RIGHT;
    other.down = true;
    input_handle_mouse_button(app, &other);
    other.down = false;
    other.x = terminal.x;
    input_handle_mouse_button(app, &other);

    SDL_SetModState(SDL_KMOD_LSHIFT);
    input_handle_mouse_button(app, &dock);
    SDL_SetModState(saved_mods);
    check(reports.length == sizeof expected - 1 &&
          memcmp(reports.bytes, expected, sizeof expected - 1) == 0,
          "the shell receives its release over the dock, not the panel button's release");

    /* A wheel the program takes makes it redraw other text into the same
     * cells, so the selection goes; a Shift+wheel scrolls our scrollback,
     * where the selection moves with its text and stays. */
    SDL_MouseWheelEvent wheel = {
        .direction = SDL_MOUSEWHEEL_NORMAL, .y = 1.0f, .integer_y = 1,
        .mouse_x = terminal.x, .mouse_y = terminal.y,
    };
    size_t sent = reports.length;
    term_selection_cells(&session.term, 0, 0, 3, 0, false);
    SDL_SetModState(SDL_KMOD_LSHIFT);
    input_handle_mouse_wheel(app, &wheel);
    check(term_selection_has(&session.term) && reports.length == sent,
          "Shift+wheel scrolls the scrollback and keeps the selection");
    SDL_SetModState(SDL_KMOD_NONE);
    input_handle_mouse_wheel(app, &wheel);
    SDL_SetModState(saved_mods);
    check(!term_selection_has(&session.term) && reports.length > sent,
          "a wheel sent to a mouse-tracking program clears the selection");

done:
    layout_free(&app->layout, NULL, NULL);
    ui_layout_destroy(app->ui_layout);
    session_free(&session);
    free(app);
}

static void test_tabs(void)
{
    KeyMap map;
    Session s1;
    Session s2;
    char label[64];

    keys_default(&map);
    check(keys_lookup(&map, SDL_SCANCODE_T,
                      SDL_KMOD_LCTRL | SDL_KMOD_LSHIFT) == KEY_ACTION_NEW_TAB,
          "Ctrl+Shift+T opens a new tab by default");
    check(keys_lookup(&map, SDL_SCANCODE_D,
                      SDL_KMOD_LCTRL | SDL_KMOD_LSHIFT) == KEY_ACTION_DUPLICATE_TAB,
          "Ctrl+Shift+D duplicates the tab by default");
    check(keys_lookup(&map, SDL_SCANCODE_A,
                      SDL_KMOD_LCTRL | SDL_KMOD_LSHIFT) == KEY_ACTION_NEXT_ATTENTION,
          "Ctrl+Shift+A jumps to the next attention by default");
    check(keys_lookup(&map, SDL_SCANCODE_S,
                      SDL_KMOD_LCTRL | SDL_KMOD_LSHIFT) == KEY_ACTION_SAVE_SCROLLBACK,
          "Ctrl+Shift+S saves the scrollback by default");
    check(keys_lookup(&map, SDL_SCANCODE_C,
                      SDL_KMOD_LCTRL | SDL_KMOD_LSHIFT | SDL_KMOD_LALT) ==
              KEY_ACTION_COPY_SCROLLBACK &&
              keys_lookup(&map, SDL_SCANCODE_C, SDL_KMOD_LCTRL | SDL_KMOD_LSHIFT) ==
              KEY_ACTION_COPY,
          "Ctrl+Shift+Alt+C copies the scrollback; Ctrl+Shift+C still copies");
    check(keys_lookup(&map, SDL_SCANCODE_P,
                      SDL_KMOD_LCTRL | SDL_KMOD_LSHIFT | SDL_KMOD_LALT) ==
              KEY_ACTION_THEME_PICKER,
          "Ctrl+Shift+Alt+P opens the theme picker by default");
    check(keys_lookup(&map, SDL_SCANCODE_RIGHT, SDL_KMOD_LCTRL | SDL_KMOD_LSHIFT) ==
                  KEY_ACTION_SPLIT_RIGHT &&
              keys_lookup(&map, SDL_SCANCODE_DOWN, SDL_KMOD_LCTRL | SDL_KMOD_LSHIFT) ==
                  KEY_ACTION_SPLIT_DOWN,
          "Ctrl+Shift+Right/Down split the pane by default");
    check(keys_lookup(&map, SDL_SCANCODE_LEFT, SDL_KMOD_LALT | SDL_KMOD_LSHIFT) ==
                  KEY_ACTION_PANE_FOCUS_LEFT &&
              keys_lookup(&map, SDL_SCANCODE_UP, SDL_KMOD_RALT | SDL_KMOD_RSHIFT) ==
                  KEY_ACTION_PANE_FOCUS_UP,
          "Alt+Shift+Arrow moves pane focus by default");
    check(keys_lookup(&map, SDL_SCANCODE_DOWN,
                      SDL_KMOD_LCTRL | SDL_KMOD_LSHIFT | SDL_KMOD_LALT) ==
                  KEY_ACTION_PANE_RESIZE_DOWN,
          "Ctrl+Alt+Shift+Arrow resizes the pane by default");
    check(keys_lookup(&map, SDL_SCANCODE_PAGEUP, SDL_KMOD_LCTRL | SDL_KMOD_LSHIFT) ==
                  KEY_ACTION_SCROLL_UP &&
              keys_lookup(&map, SDL_SCANCODE_UP, SDL_KMOD_LCTRL | SDL_KMOD_LSHIFT) ==
                  KEY_ACTION_NONE,
          "line scrolling moved to Ctrl+Shift+PageUp/PageDown");
    check(keys_lookup(&map, SDL_SCANCODE_W,
                      SDL_KMOD_LCTRL | SDL_KMOD_LSHIFT) == KEY_ACTION_CLOSE_TAB,
          "Ctrl+Shift+W closes the active tab by default");
    check(keys_lookup(&map, SDL_SCANCODE_TAB,
                      SDL_KMOD_LCTRL) == KEY_ACTION_NEXT_TAB,
          "Ctrl+Tab switches to the next tab by default");
    check(keys_lookup(&map, SDL_SCANCODE_TAB,
                      SDL_KMOD_LCTRL | SDL_KMOD_LSHIFT) == KEY_ACTION_PREV_TAB,
          "Ctrl+Shift+Tab switches to the previous tab by default");

    check(session_init(&s1, 40, 10, NULL, NULL), "first session initializes");
    check(session_init(&s2, 40, 10, NULL, NULL), "second session initializes");

    chrome_tab_label(&s1, 0, label, sizeof label);
    check(strcmp(label, "Tab 1") == 0,
          "tab label falls back to Tab N when empty");

    snprintf(s1.term.pwd, sizeof s1.term.pwd, "C:\\sandbox\\termica\\");
    chrome_tab_label(&s1, 0, label, sizeof label);
    check(strcmp(label, "termica") == 0,
          "tab label uses last directory component of pwd");

    snprintf(s2.term.title, sizeof s2.term.title, "vim init.lua");
    chrome_tab_label(&s2, 1, label, sizeof label);
    check(strcmp(label, "vim init.lua") == 0,
          "tab label prefers OSC window title over pwd");

    session_resize(&s1, 80, 24, 9, 22);
    session_resize(&s2, 80, 24, 9, 22);
    check(s1.term.columns == 80 && s2.term.rows == 24,
          "independent sessions resize cleanly");

    session_free(&s1);
    session_free(&s2);
}

static void test_tab_pointer_geometry(void)
{
    static const float scales[] = { 1.0f, 1.25f, 1.3f, 1.5f, 2.0f, 2.5f };
    static const WindowDecoration frames[] = { WINDOW_DECORATION_NATIVE,
        WINDOW_DECORATION_ROUNDED, WINDOW_DECORATION_COMPACT };
    App *app = calloc(1, sizeof *app);
    int width, height, pixel_width, pixel_height, frame, scale, title, tab;
    bool close, is_new;
    if (!app) { check(false, "allocate tab pointer test state"); return; }
    settings_default(&app->settings);
    app->window = SDL_CreateWindow("Tab geometry test", 1600, 300,
                                  SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!app->window) { check(false, "create tab pointer test window"); free(app); return; }
    SDL_GetWindowSize(app->window, &width, &height);
    SDL_GetWindowSizeInPixels(app->window, &pixel_width, &pixel_height);
    layout_init(&app->layout);
    Workspace *ws = layout_add_workspace(&app->layout, NULL);
    if (!ws || !add_test_tab(&app->layout, ws, NULL) || !add_test_tab(&app->layout, ws, NULL)) {
        check(false, "create tab fixtures for pointer geometry");
        goto done;
    }
    for (frame = 0; frame < 3; frame++) for (title = 0; title < 2; title++) {
        app->decoration = frames[frame];
        app->title_bar = title != 0;
        for (scale = 0; scale < (int)(sizeof scales / sizeof scales[0]); scale++) {
            float s = scales[scale];
            int start = (int)((frames[frame] == WINDOW_DECORATION_NATIVE ? 4 : 8) * s + 0.5f);
            int tab_width = (int)(180 * s + 0.5f);
            int close_width = (int)(20 * s + 0.5f);
            int strip = (int)((title && frames[frame] != WINDOW_DECORATION_NATIVE ?
                              WINDOW_TITLE_BAR_HEIGHT : WINDOW_TAB_STRIP_HEIGHT) * s + 0.5f);
            float x = (float)(start + 2 * tab_width - close_width / 2) * width / pixel_width;
            float y = strip * 0.5f * height / pixel_height;
            app->display_scale = s;
            check(chrome_tab_hit(app, x, y, &tab, &close, &is_new) && tab == 1 && close && !is_new,
                  "drawn second-tab close center hits close at each DPI and frame");
            app->tab_hover = -1;
            chrome_update_tab_hover(app, x, y);
            check(app->tab_hover == 1, "hover agrees with the visible scaled close icon");
            x = (start + 2 * tab_width + 14 * s) * width / pixel_width;
            check(chrome_tab_hit(app, x, y, &tab, &close, &is_new) && is_new && !close,
                  "drawn scaled new-tab center hits the new-tab button");
            check(!chrome_tab_hit(app, x, (float)strip * height / pixel_height, &tab, &close, &is_new),
                  "pointer immediately below the tab strip is not a tab click");
            if (title && frames[frame] != WINDOW_DECORATION_NATIVE) {
                int button_width = (int)(WINDOW_TITLE_BAR_BUTTON_WIDTH * s + 0.5f);
                x = (pixel_width - button_width * 0.5f) * width / pixel_width;
                check(chrome_title_button_at(app, x, y, &tab) && tab == 2,
                      "scaled title close center agrees with title-button hit testing");
            }
        }
    }
    SDL_SetWindowSize(app->window, 506, 300);
    SDL_GetWindowSize(app->window, &width, &height);
    SDL_GetWindowSizeInPixels(app->window, &pixel_width, &pixel_height);
    app->display_scale = 1.25f;
    app->decoration = WINDOW_DECORATION_ROUNDED;
    app->title_bar = false;
    {
        int tab_width = (pixel_width - 10 - 10 - 35) / 2;
        float x, y;
        if (tab_width > 225) tab_width = 225;
        if (tab_width < 100) tab_width = 100;
        x = (float)(10 + 2 * tab_width - 12) * width / pixel_width;
        y = 20.0f * height / pixel_height;
        check(chrome_tab_hit(app, x, y, &tab, &close, &is_new) && tab == 1 && close,
              "fractional DPI narrow tabs keep drawn close icons inside their hitboxes");
        x = (10 + 2 * tab_width + 17.5f) * width / pixel_width;
        check(chrome_tab_hit(app, x, y, &tab, &close, &is_new) && is_new,
              "fractional DPI new-tab button starts at the exact drawn tab boundary");
    }
    app->settings.tab_bar = false;
    check(!chrome_tab_hit(app, 20, 10, &tab, &close, &is_new), "hidden tab strip cannot receive clicks");
    app->settings.tab_bar = true;
    layout_remove_tab(&app->layout, ws, 1, NULL, NULL);
    check(!chrome_tab_hit(app, 20, 10, &tab, &close, &is_new), "single tab has no hidden tab targets");
done:
    layout_free(&app->layout, NULL, NULL);
    SDL_DestroyWindow(app->window);
    free(app);
}

static void test_user_vars_and_readback(void)
{
    Term term;
    TermUserVar ev;
    const char *v;
    char *text;
    size_t len = 0;

    if (!term_init(&term, 40, 6)) {
        check(false, "term_init for user vars and readback");
        return;
    }

    /* Split an OSC 1337 SetUserVar sequence across two writes (ST terminated). */
    term_write(&term, "\x1b]1337;SetUserVar=AGENT_", 24);
    term_write(&term, "NAME=Y2xhdWRl\x1b\\", 15);
    v = term_get_user_var(&term, "AGENT_NAME");
    check(v && strcmp(v, "claude") == 0,
          "OSC 1337 SetUserVar decodes base64 across split writes");
    check(term_take_user_var_event(&term, &ev) &&
          strcmp(ev.key, "AGENT_NAME") == 0 && strcmp(ev.value, "claude") == 0,
          "OSC 1337 SetUserVar queues user-var-changed event");

    /* BEL-terminated update and empty-value clear. */
    term_write(&term, "\x1b]1337;SetUserVar=AGENT_STATE=dGhpbmtpbmc=\x07", 43);
    v = term_get_user_var(&term, "AGENT_STATE");
    check(v && strcmp(v, "thinking") == 0,
          "OSC 1337 SetUserVar handles BEL terminator");
    term_write(&term, "\x1b]1337;SetUserVar=AGENT_STATE=\x07", 31);
    check(term_get_user_var(&term, "AGENT_STATE") == NULL,
          "OSC 1337 SetUserVar with empty value clears key");

    /* Screen readback. */
    term_write(&term, "line-one\r\nline-two\r\nline-three", 30);
    text = term_visible_text(&term, &len);
    check(text && len > 0 && strstr(text, "line-one") && strstr(text, "line-three"),
          "term_visible_text returns viewport plain text");
    free(text);

    text = term_screen_text(&term, 2, &len);
    check(text && len > 0 && !strstr(text, "line-one") && strstr(text, "line-three"),
          "term_screen_text respects max_lines tail slicing");
    free(text);

    /* Scrollback export (IP-008): push line-one out of the viewport. */
    for (int i = 0; i < 200; i++) {
        char line[32];
        snprintf(line, sizeof line, "\r\nfiller-%03d", i);
        term_write_text(&term, line);
    }
    term_write_text(&term, "\r\n\x1b[31mred\x1b[0m <&> \xe4\xb8\xad");
    text = term_export(&term, TERM_EXPORT_ALL, false, &len);
    check(text && len == strlen(text) && strstr(text, "line-one") &&
              strstr(text, "filler-199") && strstr(text, "red <&> \xe4\xb8\xad"),
          "export: all covers the scrollback and the screen as text");
    free(text);
    text = term_export(&term, TERM_EXPORT_VISIBLE, false, &len);
    check(text && !strstr(text, "line-one") && strstr(text, "filler-199"),
          "export: visible covers only the viewport");
    free(text);
    term_selection_clear(&term);
    check(term_export(&term, TERM_EXPORT_SELECTION, false, &len) == NULL && len == 0,
          "export: no selection exports nothing");
    text = term_export(&term, TERM_EXPORT_ALL, true, &len);
    check(text && strstr(text, "line-one") && strstr(text, "var(--vt-palette-1)") &&
              strstr(text, "&lt;&amp;&gt;"),
          "export: HTML keeps colours and escapes text");
    free(text);
    {
        uint8_t fg[3], bg[3];
        ColorScheme scheme;
        check(colors_preset(&scheme, "dark") &&
                  (term_set_colors(&term, &scheme), term_export_colors(&term, fg, bg)) &&
                  fg[0] == scheme.foreground.r && bg[2] == scheme.background.b,
              "export: the theme's default colours can be read");
    }

    term_free(&term);
}

static void test_statusbar_copilot(void)
{
    Statusbar sb;
    StatusbarState state = { 0 };
    StatusbarUsage usage = { 0 };
    StatusbarRun runs[16];
    char line[256];
    int sev = 0;
    const char *toml =
        "right_format = \"$copilot\"\n"
        "[copilot]\n"
        "symbol = \"CP \"\n"
        "warn_percent = 25\n"
        "critical_percent = 10\n";
    const char *json_ok =
        "{\"host\":\"aptv.ghe.com\",\"remaining\":245,\"entitlement\":300,"
        "\"percent_remaining\":81.7,\"unlimited\":false,\"error\":\"\"}";
    const char *json_crit =
        "{\"host\":\"aptv.ghe.com\",\"remaining\":15,\"entitlement\":300,"
        "\"percent_remaining\":5.0,\"unlimited\":false,\"error\":\"\"}";

    statusbar_default(&sb);
    check(statusbar_parse_toml(&sb, toml, strlen(toml)) &&
          statusbar_uses_module(&sb, STATUSBAR_COPILOT),
          "statusbar parses $copilot token and [copilot] table");
    check(statusbar_copilot_parse_json(json_ok, strlen(json_ok), 25, 10, &usage, &sev) &&
          sev == 0 && strcmp(usage.value, "245/300 (82%)") == 0 &&
          strcmp(usage.free, "245") == 0 && strcmp(usage.used, "55") == 0 &&
          strcmp(usage.total, "300") == 0,
          "statusbar_copilot_parse_json computes remaining/used/total/percentage");
    state.copilot.value = usage.value;
    state.copilot.usage = &usage;
    check(statusbar_render(&sb, &state, sb.right_format, line, sizeof line, runs, 16) > 0 &&
          strstr(line, "CP 245/300 (82%)") != NULL,
          "statusbar renders $copilot module into bar line");
    {
        Statusbar sb_disp;
        StatusbarUsage ram_u = { 0 };
        StatusbarState st_disp = { 0 };
        const char *disp_toml =
            "format = \"$ram\"\n"
            "right_format = \"$copilot\"\n"
            "[ram]\n"
            "display = \"quantity\"\n"
            "[copilot]\n"
            "symbol = \"CP \"\n"
            "display = \"percent\"\n";
        statusbar_default(&sb_disp);
        statusbar_usage(&ram_u, 8000000000ULL, 16000000000ULL, 8000000000ULL);
        st_disp.ram.value = ram_u.value;
        st_disp.ram.usage = &ram_u;
        st_disp.copilot.value = usage.value;
        st_disp.copilot.usage = &usage;
        check(statusbar_parse_toml(&sb_disp, disp_toml, strlen(disp_toml)) &&
              statusbar_render(&sb_disp, &st_disp, sb_disp.format, line, sizeof line, runs, 16) > 0 &&
              ram_u.quantity[0] != '\0' && strstr(line, ram_u.quantity) != NULL &&
              strstr(line, "%") == NULL,
              "ram display = quantity shows quantities without percentage");
        check(statusbar_render(&sb_disp, &st_disp, sb_disp.right_format, line, sizeof line, runs, 16) > 0 &&
              strstr(line, "CP 82%") != NULL && strstr(line, "245/300") == NULL,
              "copilot display = percent shows percentage without quantities");
    }
    check(statusbar_copilot_parse_json(json_crit, strlen(json_crit), 25, 10, &usage, &sev) &&
          sev == 2,
          "statusbar_copilot_parse_json flags critical severity below threshold");
    check(copilot_poll_valid_host("aptv.ghe.com") &&
          !copilot_poll_valid_host("bad host;rm -rf /") &&
          !copilot_poll_valid_host(""),
          "copilot_poll_valid_host accepts valid hostnames and rejects shell metacharacters");
}

int term_selftest(void)
{
    printf("termica self test (libghostty-vt)\n\n");

    test_documented_screen();
    test_colors_and_attributes();
    test_cursor_and_erase();
    test_wide_character();
    test_key_encoding();
    test_key_text_policy();
    test_resize();
    test_title();
    test_scrollback();
    test_selection();
    test_mouse_and_focus();
    test_mouse_release_over_panel();
    test_underline_styles();
    test_settings();
    test_shell_profiles();
    test_key_bindings();
    test_font_fallback();
    test_color_schemes();
    test_bell();
    test_tabs();
    test_layout_ownership();
    failure_count += mux_selftest();
    test_tab_pointer_geometry();
    test_statusbar_settings();
    test_statusbar_render();
    test_statusbar_identity();
    test_statusbar_resources();
    test_dual_bars();
    test_statusbar_helpers();
    test_git_parser();
    test_term_pwd_and_prompts();
    test_prompt_duration_without_output_start();
    test_program_status();
    test_embedded_fonts();
    test_font_lookup();
    test_clipboard_write();
    test_terminal_effects();
    test_kitty_graphics();
    test_command_blocks();
    test_image_draw();
    test_user_vars_and_readback();
    test_statusbar_copilot();
    failure_count += config_test();
    failure_count += project_selftest();
    failure_count += layout_selftest();
    failure_count += tab_style_selftest();
    failure_count += layout_presets_selftest();
    failure_count += inbox_selftest();
    failure_count += cast_selftest();
    failure_count += redact_selftest();
    failure_count += desktop_signal_selftest();
    failure_count += hyperlink_selftest();
    failure_count += search_selftest();
    failure_count += paste_guard_selftest();
    failure_count += close_guard_selftest();
    failure_count += doctor_selftest();
    failure_count += shell_path_selftest();
    failure_count += spawn_profile_selftest();
    failure_count += serial_selftest();
    failure_count += lua_serial_selftest();
    failure_count += attention_selftest();
    failure_count += program_status_selftest();
    failure_count += command_risk_selftest();
    failure_count += i18n_selftest();
    failure_count += a11y_selftest();
    failure_count += update_selftest();
    failure_count += plugin_selftest();
    failure_count += lua_engine_plugin_selftest();
    failure_count += ssh_config_selftest();
    failure_count += ssh_mux_selftest();
    failure_count += approvals_selftest();
    failure_count += agent_ledger_selftest();
    failure_count += agent_ledger_store_selftest();
    failure_count += palette_selftest();
    failure_count += pathlink_selftest();
    failure_count += copy_motion_selftest();
    failure_count += export_selftest();
    failure_count += diagnostics_selftest();
    failure_count += glyph_atlas_selftest();
    failure_count += resources_selftest();
    failure_count += glass_selftest();
    failure_count += ui_selftest();
    failure_count += cursor_fx_selftest();
    failure_count += ipc_selftest();
#ifdef _WIN32
    test_pty();
    test_pty_writer_queue();
    test_pty_child_processes();
    test_pty_close_with_backpressure();
    test_session_pump_continuation();
    test_clipboard_write_conpty();
    test_kitty_graphics_conpty();
    test_pty_encode_reply();
    test_kitty_reply_conpty();
#else
    failure_count += pty_posix_selftest();
    failure_count += git_posix_selftest();
    failure_count += font_posix_selftest();
    failure_count += config_watch_posix_selftest();
    failure_count += hyperlink_posix_selftest();
#endif

    printf("\n%s (%d failure%s)\n", failure_count ? "FAILED" : "OK",
           failure_count, failure_count == 1 ? "" : "s");
    return failure_count;
}
