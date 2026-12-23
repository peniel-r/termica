/*
 * termica - per-session terminal, ConPTY, selection and IME state.
 * See session.h.
 */
#include "session.h"
#include "i18n.h"

#include "paste_guard.h"
#include "i18n.h"
#include "settings.h"
#include "cast.h"
#include "i18n.h"

#include <SDL3/SDL.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The terminal's own replies (device status reports, mode queries, Kitty
 * graphics acknowledgements). They go through pty_write_reply, which on
 * ConPTY re-encodes APC replies the console host would otherwise eat. A
 * no-op before the shell exists or after it is gone. */
static void on_term_write_pty(void *userdata, const void *data, size_t length)
{
    Session *s = (Session *)userdata;

    if (s->pty && length > 0)
        pty_write_reply(s->pty, data, length);
}

bool session_init(Session *s, uint16_t columns, uint16_t rows,
                  TermClipboardWriteFn clipboard_fn, void *clipboard_userdata)
{
    memset(s, 0, sizeof *s);
    if (!term_init(&s->term, columns, rows))
        return false;
    /* Replies from the parser belong in the program's input, like every
     * other keystroke. */
    term_set_writer(&s->term, on_term_write_pty, s);
    term_set_clipboard_write(&s->term, clipboard_fn, clipboard_userdata);
    return true;
}

void session_free(Session *s)
{
    pty_close(s->pty);
    s->pty = NULL;
    search_free(&s->search);
    spawn_profile_free(&s->profile);
    free(s->startup_input);
    s->startup_input = NULL;
    term_free(&s->term);
}

/* Typed or pasted bytes for a serial device: Enter becomes the configured
 * line ending, and local echo shows the text through the receive ring so it
 * stays in order with what the device sends. */
static void serial_send(Session *s, const uint8_t *data, size_t length)
{
    const SerialConfig *config = &s->profile.serial;
    uint8_t  small[256];
    uint8_t *out = small;

    if (!s->pty) {
        /* The disconnect message offers this. */
        if (length == 1 && data[0] == '\r')
            session_serial_connect(s);
        return;
    }
    if (length > sizeof small / 3) {
        if (length > SIZE_MAX / 3)
            return;
        out = malloc(length * 3);
        if (!out)
            return;
    }
    if (pty_write(s->pty, out, serial_encode_input(config->newline, data, length, out)) &&
        config->local_echo)
        pty_inject(s->pty, out, serial_encode_echo(data, length, out));
    if (out != small)
        free(out);
}

void session_send(Session *s, const void *data, size_t length)
{
    if (!length)
        return;
    if (s->cast)
        cast_input(s->cast, SDL_GetTicksNS(), data, length);
    if (s->remote_send)
        s->remote_send(s->remote_ctx, s->remote_id, data, length);
    else if (session_is_serial(s))
        serial_send(s, data, length);
    else if (s->pty)
        pty_write(s->pty, data, length);
}

bool session_is_busy(Session *s)
{
    if (!s || s->shell_exited)
        return false;
    if (s->term.command_running || s->term.command_start_pending)
        return true;
    /* Shell integration says the prompt is waiting for input: trust it over
     * process counting, which some shells (WSL launchers, prompt helpers)
     * would trip permanently. */
    if (s->term.prompt_input_active)
        return false;
    return s->pty && pty_has_child_processes(s->pty);
}

void session_show_message(Session *s, const char *text)
{
    term_write(&s->term, text, strlen(text));
    search_output_changed(&s->search, &s->term);
}

/* A start-up error in red (IP-302: the text is translated by the caller). */
static void show_error(Session *s, const char *text)
{
    char line[512];
    SDL_snprintf(line, sizeof line, "\x1b[31m%s\x1b[0m\r\n", text);
    session_show_message(s, line);
}

/* ------------------------------------------------------------------------- */
/* Serial console                                                             */
/* ------------------------------------------------------------------------- */

bool session_is_serial(const Session *s)
{
    return s && s->profile.is_serial;
}

bool session_serial_connected(const Session *s)
{
    return session_is_serial(s) && s->pty;
}

/* The tab is named after the line until the device sets a title. */
static void serial_show_title(Session *s)
{
    char what[SERIAL_PORT_MAX + 32], text[SERIAL_PORT_MAX + 48];

    serial_config_describe(&s->profile.serial, what, sizeof what);
    SDL_snprintf(text, sizeof text, "\x1b]2;%s\x1b\\", what);
    session_show_message(s, text);
}

/* A dim or red line of its own. CAN ends an escape sequence the device may
 * have left unfinished. */
static void serial_show_status(Session *s, const char *text, bool error)
{
    char line[512];

    SDL_snprintf(line, sizeof line, "\x18\x1b[0m%s\x1b[%sm[%s]\x1b[0m\r\n",
                 s->term.title[0] ? "\r\n" : "", error ? "31" : "2", text);
    session_show_message(s, line);
}

bool session_serial_connect(Session *s)
{
    char what[SERIAL_PORT_MAX + 32], error[256] = "", text[448];

    if (!session_is_serial(s))
        return false;
    pty_close(s->pty);
    s->serial_last_cr = false;
    s->serial_changed = true;
    s->pty = pty_open_serial(&s->profile.serial, s->serial_notify,
                             s->serial_notify_userdata, error, sizeof error);
    if (s->pty) {
        serial_config_describe(&s->profile.serial, what, sizeof what);
        SDL_snprintf(text, sizeof text, TR("Connected to %s"), what);
    } else {
        SDL_snprintf(text, sizeof text,
                     TR("Could not open the serial port: %s. Press Enter to try again"), error);
    }
    serial_show_status(s, text, !s->pty);
    serial_show_title(s);
    return s->pty != NULL;
}

void session_serial_disconnect(Session *s)
{
    char text[SERIAL_PORT_MAX + 160];

    if (!session_serial_connected(s))
        return;
    pty_close(s->pty);
    s->pty = NULL;
    s->serial_changed = true;
    SDL_snprintf(text, sizeof text, TR("Disconnected from %s. Press Enter to reconnect"),
                 s->profile.serial.port);
    serial_show_status(s, text, false);
}

bool session_serial_configure(Session *s, const SerialConfig *config,
                              char *error, size_t error_size)
{
    bool connected = session_serial_connected(s);

    if (!session_is_serial(s) || !serial_config_validate(config, error, error_size))
        return false;
    if (connected && strcmp(config->port, s->profile.serial.port) != 0) {
        s->profile.serial = *config;
        if (session_serial_connect(s))
            return true;
        SDL_snprintf(error, error_size, "could not open %s", config->port);
        return false;
    }
    if (connected && !serial_port_apply(pty_serial_device(s->pty), config, error, error_size)) {
        /* A driver may have taken some of the settings. */
        (void)serial_port_apply(pty_serial_device(s->pty), &s->profile.serial, NULL, 0);
        return false;
    }
    s->profile.serial = *config;
    s->serial_changed = true;
    serial_show_title(s);
    return true;
}

bool session_serial_set_line(Session *s, SerialLine line, bool on)
{
    SerialConfig *config = &s->profile.serial;
    SerialFlow owner = line == SERIAL_LINE_DTR ? SERIAL_FLOW_DSRDTR : SERIAL_FLOW_RTSCTS;

    if (!session_serial_connected(s) || config->flow == owner ||
        !serial_port_set_line(pty_serial_device(s->pty), line, on))
        return false;
    *(line == SERIAL_LINE_DTR ? &config->dtr : &config->rts) = on;
    s->serial_changed = true;
    return true;
}

/* Until the shell reports a directory over OSC 7, the directory module
 * shows the configured cwd or the directory termica started in. */
static void set_initial_pwd(Session *s, const char *cwd_opt)
{
    if (cwd_opt) {
        snprintf(s->term.pwd, sizeof s->term.pwd, "%s", cwd_opt);
    } else {
        char *cwd = SDL_GetCurrentDirectory();

        if (cwd) {
            snprintf(s->term.pwd, sizeof s->term.pwd, "%s", cwd);
            SDL_free(cwd);
        }
    }
}

void session_spawn_shell(Session *s, const Settings *settings, uint16_t columns,
                         uint16_t rows, PtyNotifyFn on_output,
                         void *output_userdata)
{
    session_spawn_shell_ex(s, settings, NULL, columns, rows, on_output,
                           output_userdata);
}

void session_spawn_shell_ex(Session *s, const Settings *settings,
                            const SessionSpawnOptions *opts, uint16_t columns,
                            uint16_t rows, PtyNotifyFn on_output,
                            void *output_userdata)
{
#ifdef _WIN32
    wchar_t *command = NULL;
#else
    const char *arguments[SETTINGS_MAX_ARGS];
    char *default_shell = NULL;
    int argc = 0;
#endif
    PtyEnvEntry env_entries[SETTINGS_MAX_ENV + 4];
    char tab_id_buf[32];
    const char *cwd_opt = NULL;
    char error[256];
    int i;
    bool has_opt_cmd = (opts && opts->command && opts->command_argc > 0);

    if (opts && opts->serial) {
        spawn_profile_set_serial(&s->profile, opts->serial);
        s->serial_notify = on_output;
        s->serial_notify_userdata = output_userdata;
        set_initial_pwd(s, opts->cwd && opts->cwd[0] ? opts->cwd : NULL);
        session_serial_connect(s);
        return;
    }

#ifdef _WIN32
    if (has_opt_cmd) {
        int n = opts->command_argc < SETTINGS_MAX_ARGS ? opts->command_argc
                                                       : SETTINGS_MAX_ARGS;
        command = pty_build_command_line(opts->command, n);
        if (!command) {
            show_error(s, TR("invalid command for new tab"));
        }
    } else if (settings && settings->command_argc > 0) {
        const char *argv[SETTINGS_MAX_ARGS];

        for (i = 0; i < settings->command_argc; i++)
            argv[i] = settings->command[i];
        command = pty_build_command_line(argv, settings->command_argc);
        if (!command) {
            show_error(s, TR("invalid [terminal] command in settings"));
        }
    } else {
        int shell_setting = settings ? (int)settings->shell
                                     : (int)SETTINGS_SHELL_AUTO;

        command = pty_shell_for(shell_setting);
        if (!command) {
            if (shell_setting == SETTINGS_SHELL_AUTO)
                show_error(s, TR("no shell found: pwsh.exe, powershell.exe and cmd.exe "
                                 "are all missing"));
            else
                show_error(s, TR("the shell named in the settings is not installed"));
        }
    }
#else
    if (has_opt_cmd) {
        argc = opts->command_argc < SETTINGS_MAX_ARGS ? opts->command_argc
                                                      : SETTINGS_MAX_ARGS;
        for (i = 0; i < argc; i++)
            arguments[i] = opts->command[i];
    } else if (settings && settings->command_argc > 0 &&
        settings->command_argc <= SETTINGS_MAX_ARGS) {
        argc = settings->command_argc;
        for (i = 0; i < argc; i++)
            arguments[i] = settings->command[i];
    } else if (settings && settings->command_argc > SETTINGS_MAX_ARGS) {
        session_show_message(s, "\x1b[31minvalid [terminal] command in "
                                "settings\x1b[0m\r\n");
    } else if (settings && settings->shell != SETTINGS_SHELL_AUTO) {
        switch (settings->shell) {
        case SETTINGS_SHELL_PWSH: arguments[0] = "pwsh"; break;
        case SETTINGS_SHELL_WINDOWS_POWERSHELL: arguments[0] = "powershell"; break;
        case SETTINGS_SHELL_CMD: arguments[0] = "cmd"; break;
        default: arguments[0] = NULL; break;
        }
        if (arguments[0])
            argc = 1;
        else
            session_show_message(s, "\x1b[31minvalid shell setting\x1b[0m\r\n");
    } else {
        default_shell = pty_default_shell_posix();
        if (default_shell) {
            arguments[0] = default_shell;
            argc = 1;
        } else {
            session_show_message(s, "\x1b[31mcould not select a shell\x1b[0m\r\n");
        }
    }
#endif

    /* Remember what was asked for beyond the configured shell. */
    if (!spawn_profile_set(&s->profile, has_opt_cmd ? opts->command : NULL,
                           has_opt_cmd ? SDL_min(opts->command_argc,
                                                 SETTINGS_MAX_ARGS) : 0,
                           opts ? opts->env : NULL,
                           opts && opts->env
                               ? SDL_clamp(opts->env_count, 0, SETTINGS_MAX_ENV)
                               : 0))
        SDL_Log("termica: could not remember how a pane was started");

    if (opts && opts->cwd && opts->cwd[0])
        cwd_opt = opts->cwd;
    else if (settings && settings->cwd[0])
        cwd_opt = settings->cwd;

#ifdef _WIN32
    if (command) {
#else
    if (argc > 0) {
#endif
        int env_count = 0;
        if (settings) {
            for (i = 0; i < settings->env_count && env_count < SETTINGS_MAX_ENV; i++) {
                env_entries[env_count].key = settings->env[i].key;
                env_entries[env_count].value = settings->env[i].value;
                env_count++;
            }
        }
        if (opts && opts->env) {
            for (i = 0; i < opts->env_count && env_count < SETTINGS_MAX_ENV; i++) {
                int j;
                bool replaced = false;
                for (j = 0; j < env_count; j++) {
                    if (strcmp(env_entries[j].key, opts->env[i].key) == 0) {
                        env_entries[j].value = opts->env[i].value;
                        replaced = true;
                        break;
                    }
                }
                if (!replaced) {
                    env_entries[env_count].key = opts->env[i].key;
                    env_entries[env_count].value = opts->env[i].value;
                    env_count++;
                }
            }
        }
        if (s->tab_id > 0) {
            SDL_snprintf(tab_id_buf, sizeof tab_id_buf, "%llu",
                         (unsigned long long)s->tab_id);
            env_entries[env_count].key = "TERMICA_TAB_ID";
            env_entries[env_count].value = tab_id_buf;
            env_count++;
        }
        if (opts && opts->ipc_path && opts->ipc_path[0]) {
            env_entries[env_count].key = "TERMICA_IPC_SOCKET";
            env_entries[env_count].value = opts->ipc_path;
            env_count++;
        }
#ifdef _WIN32
        {
            char *utf8 = SDL_iconv_string("UTF-8", "WCHAR_T",
                                          (const char *)command,
                                          (wcslen(command) + 1) *
                                              sizeof(wchar_t));
            s->shell_kind = shell_kind_of(utf8);
            SDL_free(utf8);
        }
        s->pty = pty_spawn_ex(command, cwd_opt,
                              env_count > 0 ? env_entries : NULL, env_count,
                              columns, rows, on_output, output_userdata,
                              error, sizeof error);
        free(command);
#else
        s->shell_kind = shell_kind_of(arguments[0]);
        s->pty = pty_spawn_posix(arguments, argc, cwd_opt,
                                 env_count > 0 ? env_entries : NULL, env_count,
                                 columns, rows, on_output, output_userdata,
                                 error, sizeof error);
        free(default_shell);
#endif
        if (!s->pty) {
            char text[400];

            SDL_snprintf(text, sizeof text, TR("could not start a shell: %s"), error);
            show_error(s, text);
        }
    }

    set_initial_pwd(s, cwd_opt);
}

void session_resize(Session *s, uint16_t columns, uint16_t rows,
                    uint32_t cell_width, uint32_t cell_height)
{
    term_resize(&s->term, columns, rows, cell_width, cell_height);
    search_invalidate(&s->search);
    if (s->cast)
        cast_resize(s->cast, SDL_GetTicksNS(), columns, rows);
    /* The console follows the grid, so full-screen programs see the new
     * size and reflow. */
    if (s->pty && !session_is_serial(s))
        pty_resize(s->pty, columns, rows);
}

void session_update_geometry(Session *s, uint32_t pixel_width,
                             uint32_t pixel_height, uint32_t grid_left,
                             uint32_t grid_top, uint32_t grid_right,
                             uint32_t grid_bottom)
{
    term_set_geometry(&s->term, pixel_width, pixel_height, grid_left, grid_top,
                      pixel_width > grid_right ? pixel_width - grid_right : 0,
                      pixel_height > grid_bottom ? pixel_height - grid_bottom
                                                 : 0);
    /* The selection is left alone: the terminal owns a tracked copy of it,
     * so it keeps naming the same text through a reflow. Only the pointer
     * state is reset, because the cell under the cursor changed. */
    s->select.dragging = false;
    s->bar_drag = false;
    s->mouse_held = false;
    term_selection_drag_end(&s->term);
    term_set_mouse_button(&s->term, false);
}

static void show_output(Session *s, const uint8_t *data, size_t length)
{
    if (!length)
        return;
    term_write(&s->term, data, length);
    if (s->cast)
        cast_output(s->cast, SDL_GetTicksNS(), data, length);
}

/* Many devices end lines with a bare LF. With implicit_cr each LF also
 * returns the carriage; a CR LF pair, even split over two reads, does not
 * get a second CR. */
static void show_serial_output(Session *s, const uint8_t *data, size_t length)
{
    size_t start = 0;

    if (s->profile.serial.implicit_cr) {
        for (size_t i = 0; i < length; i++) {
            bool after_cr = i ? data[i - 1] == '\r' : s->serial_last_cr;

            if (data[i] != '\n' || after_cr)
                continue;
            show_output(s, data + start, i - start);
            show_output(s, (const uint8_t *)"\r", 1);
            start = i;
        }
    }
    show_output(s, data + start, length - start);
    s->serial_last_cr = data[length - 1] == '\r';
}

/* Move a bounded amount of pending output on the main thread. The reader
 * may refill the ring while it drains, so the ring size is not a work bound. */
bool session_pump(Session *s, bool *exited_now, bool *more)
{
    uint8_t buffer[32768];
    bool parsed = false;
    size_t bytes = 0;
    bool drained = false;

    if (exited_now)
        *exited_now = false;
    if (more)
        *more = false;
    if (!s->pty)
        return false;

    while (bytes < 65536) {
        size_t got = pty_read(s->pty, buffer, sizeof buffer);

        if (got == 0) {
            drained = true;
            break;
        }
        if (session_is_serial(s))
            show_serial_output(s, buffer, got);
        else
            show_output(s, buffer, got);
        bytes += got;
        parsed = true;
    }
    if (more && !drained)
        *more = pty_pending(s->pty) > 0;
#ifndef _WIN32
    /* A final batch can end exactly at the budget, with no later wake to
     * prompt an empty read. The POSIX reader knows when the exit tail is in. */
    if (!drained && pty_output_drained(s->pty))
        drained = true;
#endif
    if (parsed)
        search_output_changed(&s->search, &s->term);

    /* A lost device is not an exit: the pane stays, and closing the handle
     * lets the port come back under the same name. */
    if (drained && session_is_serial(s)) {
        if (pty_disconnected(s->pty) && pty_pending(s->pty) == 0) {
            session_serial_disconnect(s);
            parsed = true;
        }
        return parsed;
    }

    if (drained && !s->shell_exited) {
        uint32_t code = 0;

#ifdef _WIN32
        if (pty_exit_code(s->pty, &code)) {
#else
        if (pty_output_drained(s->pty) && pty_exit_code(s->pty, &code)) {
#endif
            s->shell_exited = true;
            if (exited_now)
                *exited_now = true;
        }
    }

    return parsed;
}

/* Anything the user types is meant for the live view, so a scrolled-back
 * viewport snaps to the bottom first. The library ignores it when the
 * viewport already follows the active area. */
void session_jump_to_bottom(Session *s)
{
    if (!term_viewport_at_bottom(&s->term))
        term_scroll_bottom(&s->term);
}

bool session_copy_selection(Session *s)
{
    char *text = term_selection_text(&s->term, NULL);
    bool ok;

    if (!text)
        return false;
    ok = SDL_SetClipboardText(text);
    if (!ok)
        fprintf(stderr, "clipboard: %s\n", SDL_GetError());
    free(text);
    return ok;
}

/* Rebuild the selection from the current gesture. The anchor is the tracked
 * reference from the press, the focus is the cell under the pointer; the
 * library owns the semantics (word boundaries, line extents). */
void session_selection_update(Session *s)
{
    SelectionDrag *drag = &s->select;

    switch (drag->mode) {
    case SELECT_WORDS:
        /* The nearest word between the anchor and the pointer, so a drag
         * that passes between words does not collapse to nothing. */
        if (!term_selection_drag_words(&s->term, drag->focus_x,
                                       drag->focus_y))
            term_selection_word(&s->term, drag->focus_x, drag->focus_y);
        break;
    case SELECT_LINES:
        if (!term_selection_drag_line(&s->term))
            term_selection_line(&s->term, drag->anchor_x, drag->anchor_y);
        break;
    default:
        if (!term_selection_drag_cells(&s->term, drag->focus_x,
                                       drag->focus_y, drag->rectangle))
            term_selection_cells(&s->term, drag->anchor_x, drag->anchor_y,
                                 drag->focus_x, drag->focus_y,
                                 drag->rectangle);
        break;
    }
}

/* Send text to the program (layout text, an IME commit). SDL reports Enter
 * as "\r" in SDL_EVENT_TEXT_INPUT as well as on the key event, and the key
 * encoder already sent it, so the carriage returns are dropped here instead
 * of typing twice. */
void session_send_text(Session *s, const char *text)
{
    const char *start;
    const char *cursor;

    if (!text)
        return;
    session_jump_to_bottom(s);
    start = text;
    cursor = text;
    while (*cursor) {
        if (*cursor == '\r') {
            if (cursor > start)
                session_send(s, start, (size_t)(cursor - start));
            start = cursor + 1;
        }
        cursor++;
    }
    if (cursor > start)
        session_send(s, start, (size_t)(cursor - start));
}

void session_set_composing(Session *s, const char *text)
{
    size_t length;

    if (!text || text[0] == '\0') {
        session_clear_composing(s);
        return;
    }

    length = strlen(text);
    if (length >= SESSION_COMPOSING_MAX)
        length = SESSION_COMPOSING_MAX - 1;
    memcpy(s->composing, text, length);
    s->composing[length] = '\0';
    s->composing_length = (int)length;
}

void session_clear_composing(Session *s)
{
    s->composing_length = 0;
    s->composing[0] = '\0';
}

typedef enum PasteChoice {
    PASTE_CHOICE_CANCEL = 0,
    PASTE_CHOICE_INSERT = 1,
    PASTE_CHOICE_RUN    = 2
} PasteChoice;

/* IP-001: show what is about to be pasted and why it was stopped, then let
 * the user choose. "Paste" inserts the text with trailing line breaks
 * trimmed, so nothing runs; it is only offered when that is true. "Paste
 * and run" presses Enter afterwards. Escape always cancels, and Return
 * picks the choice that runs nothing. */
static PasteChoice confirm_paste(SDL_Window *window, const char *text,
                                 size_t length, const PasteGuardInfo *info,
                                 bool bracketed)
{
    bool can_insert = paste_guard_can_insert_without_running(info, bracketed);
    SDL_MessageBoxButtonData buttons[3];
    char detail[4096];
    int count = 0;
    int pressed = PASTE_CHOICE_CANCEL;

    buttons[count++] = (SDL_MessageBoxButtonData){
        SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT |
            (can_insert ? 0 : SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT),
        PASTE_CHOICE_CANCEL, TR("Cancel")
    };
    buttons[count++] = (SDL_MessageBoxButtonData){
        0, PASTE_CHOICE_RUN, TR("Paste and run")
    };
    if (can_insert)
        buttons[count++] = (SDL_MessageBoxButtonData){
            SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, PASTE_CHOICE_INSERT, TR("Paste")
        };

    paste_guard_describe(text, length, info, bracketed, detail, sizeof detail);
    const SDL_MessageBoxData box = {
        SDL_MESSAGEBOX_WARNING, window, TR("Review paste"), detail,
        count, buttons, NULL
    };
    if (!SDL_ShowMessageBox(&box, &pressed))
        return PASTE_CHOICE_CANCEL;
    return (PasteChoice)pressed;
}

/* Press Enter the way the program's keyboard mode encodes it. */
static void send_enter(Session *s)
{
    uint8_t encoded[32];
    size_t length = term_encode_key(&s->term, GHOSTTY_KEY_ACTION_PRESS,
                                    GHOSTTY_KEY_ENTER, 0, 0, encoded,
                                    sizeof encoded);
    if (length)
        session_send(s, encoded, length);
    else
        session_send(s, "\r", 1);
}

static void write_remote_paste(void *userdata, const void *data, size_t length)
{
    Session *s = userdata;
    s->remote_send(s->remote_ctx, s->remote_id, data, length);
}

/* Runs inside a terminal call, so it must not write to the terminal: no
 * reconnecting from here, and local echo goes through the ring. */
static void write_serial_paste(void *userdata, const void *data, size_t length)
{
    if (session_serial_connected(userdata))
        session_send(userdata, data, length);
}

static bool paste_text(Session *s, const char *text, size_t length,
                       bool allow_unsafe, bool *rejected)
{
    Term *term = &s->term;
    char *single = NULL;
    if (!s->remote_send && !session_is_serial(s))
        return term_paste(term, text, length, allow_unsafe, rejected);

    if (!s->remote_send) {
        /* Ghostty turns each LF into Enter, so a CR LF clipboard line would
         * press it twice. */
        size_t used = 0;

        single = malloc(length ? length : 1);
        if (!single)
            return false;
        for (size_t i = 0; i < length; i++)
            if (text[i] != '\r' || i + 1 == length || text[i + 1] != '\n')
                single[used++] = text[i];
        text = single;
        length = used;
    }

    /* Ghostty emits the encoded paste synchronously through the term writer.
     * Restore the passive replica's sink before processing any more output. */
    TermWriteFn writer = term->writer;
    void *writer_userdata = term->writer_userdata;
    term_set_writer(term, s->remote_send ? write_remote_paste : write_serial_paste, s);
    bool pasted = term_paste(term, text, length, allow_unsafe, rejected);
    term_set_writer(term, writer, writer_userdata);
    free(single);
    return pasted;
}

/* Paste the clipboard the way the program asked for it. Safe text goes
 * straight through libghostty, which frames bracketed paste. Text that could
 * run a command or hide from the user (paste_guard_needs_confirm), or that
 * the library itself rejects, is shown to the user first. */
bool session_paste(Session *s, SDL_Window *window)
{
    char *clipboard = SDL_GetClipboardText();
    bool ok;

    if (!clipboard)
        return false;
    ok = session_paste_guarded(s, window, clipboard);
    SDL_free(clipboard);
    return ok;
}

bool session_paste_guarded(Session *s, SDL_Window *window, const char *clipboard)
{
    PasteGuardInfo info;
    size_t length;
    bool bracketed;
    bool rejected = false;

    if (!s || !clipboard)
        return false;
    length = strlen(clipboard);
    session_jump_to_bottom(s);
    paste_guard_inspect(clipboard, length, &info);
    bracketed = term_bracketed_paste(&s->term);

    if (!paste_guard_needs_confirm(&info, bracketed) &&
        (paste_text(s, clipboard, length, false, &rejected) || !rejected))
        return true;

    switch (confirm_paste(window, clipboard, length, &info, bracketed)) {
    case PASTE_CHOICE_RUN:
        if (info.trimmed_bytes)
            paste_text(s, clipboard, info.trimmed_bytes, true, NULL);
        send_enter(s);
        break;
    case PASTE_CHOICE_INSERT:
        if (info.trimmed_bytes)
            paste_text(s, clipboard, info.trimmed_bytes, true, NULL);
        break;
    case PASTE_CHOICE_CANCEL:
        break;
    }
    return true;
}

bool session_paste_text(Session *s, const char *text, size_t length)
{
    bool rejected = false;

    if (!s || !text || length == 0)
        return false;
    session_jump_to_bottom(s);
    return paste_text(s, text, length, false, &rejected) && !rejected;
}
