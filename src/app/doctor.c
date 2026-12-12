/*
 * termica - `termica doctor` (IP-003). See doctor.h.
 *
 * Every probe is read-only: doctor evaluates termica.lua the same way a live
 * reload does, but creates no directory, writes no file, starts no shell and
 * opens no window.
 */

#include "doctor.h"

#include "embed.h"
#include "font_lookup.h"
#include "lua_engine.h"
#include "pty.h"
#include "settings.h"
#include "statusbar.h"
#include "ui_settings.h"
#include "window.h"
#include "diagnostics.h"

#include <SDL3/SDL.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include <shlobj.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <sys/utsname.h>
#include <unistd.h>
#endif

/* ConPTY shipped in Windows 10 1809; DWMWA_SYSTEMBACKDROP_TYPE in 22H2. */
constexpr uint32_t DOCTOR_CONPTY_BUILD   = 17763;
constexpr uint32_t DOCTOR_BACKDROP_BUILD = 22621;
/* Shell profiles bigger than this are not read. */
constexpr int64_t DOCTOR_PROFILE_MAX = 4 * 1024 * 1024;
constexpr size_t DOCTOR_LINE_MAX = 2048;
constexpr int DOCTOR_AREA_WIDTH = 13;

/* ------------------------------------------------------------------------- */
/* Redaction                                                                  */
/* ------------------------------------------------------------------------- */

static char ascii_lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static bool redact_equal(char a, char b)
{
    if ((a == '/' || a == '\\') && (b == '/' || b == '\\'))
        return true;
    return ascii_lower(a) == ascii_lower(b);
}

bool doctor_redact_add(DoctorRedactions *redactions, const char *needle,
                       const char *label)
{
    size_t length;
    int at;

    if (!redactions || !needle || !label ||
        redactions->count >= DOCTOR_REDACT_MAX)
        return false;
    length = strlen(needle);
    if (length < DOCTOR_REDACT_MIN || length >= (size_t)DOCTOR_REDACT_NEEDLE ||
        strlen(label) >= (size_t)DOCTOR_REDACT_LABEL)
        return false;

    /* Keep the table longest first, so a home directory is replaced before
     * the user name inside it. */
    at = redactions->count;
    while (at > 0 && strlen(redactions->needle[at - 1]) < length) {
        memcpy(redactions->needle[at], redactions->needle[at - 1],
               sizeof redactions->needle[at]);
        memcpy(redactions->label[at], redactions->label[at - 1],
               sizeof redactions->label[at]);
        at--;
    }
    snprintf(redactions->needle[at], sizeof redactions->needle[at], "%s",
             needle);
    snprintf(redactions->label[at], sizeof redactions->label[at], "%s",
             label);
    redactions->count++;
    return true;
}

/* Length of the needle matched at `text`, or 0. */
static size_t redact_match(const char *text, const char *needle)
{
    size_t i;

    for (i = 0; needle[i]; i++) {
        if (!text[i] || !redact_equal(text[i], needle[i]))
            return 0;
    }
    return i;
}

static size_t utf8_sequence_length(unsigned char lead)
{
    if (lead < 0x80)
        return 1;
    if ((lead & 0xE0) == 0xC0)
        return 2;
    if ((lead & 0xF0) == 0xE0)
        return 3;
    if ((lead & 0xF8) == 0xF0)
        return 4;
    return 1;
}

/* LRM, RLM, LRE..RLO, LRI..PDI. */
static bool is_bidi_control(const unsigned char *s)
{
    if (s[0] != 0xE2)
        return false;
    if (s[1] == 0x80)
        return s[2] == 0x8E || s[2] == 0x8F || (s[2] >= 0xAA && s[2] <= 0xAE);
    if (s[1] == 0x81)
        return s[2] >= 0xA6 && s[2] <= 0xA9;
    return false;
}

void doctor_redact(const DoctorRedactions *redactions, const char *in,
                   char *out, size_t capacity)
{
    size_t used = 0;
    size_t i = 0;

    if (!out || capacity == 0)
        return;
    out[0] = '\0';
    if (!in)
        return;

    while (in[i]) {
        const unsigned char c = (unsigned char)in[i];
        const char *piece = in + i;
        size_t piece_length;
        size_t advance;
        bool replaced = false;

        if (redactions) {
            for (int r = 0; r < redactions->count; r++) {
                size_t matched = redact_match(in + i, redactions->needle[r]);

                if (matched) {
                    piece = redactions->label[r];
                    piece_length = strlen(piece);
                    advance = matched;
                    replaced = true;
                    break;
                }
            }
        }
        if (!replaced) {
            if (c == '\n' || c == '\r' || c == '\t') {
                piece = " ";
                piece_length = 1;
                advance = 1;
            } else if (c < 0x20 || c == 0x7F) {
                i++;
                continue;
            } else {
                size_t k;

                piece_length = utf8_sequence_length(c);
                for (k = 1; k < piece_length; k++) {
                    if (!in[i + k]) {
                        piece_length = k;
                        break;
                    }
                }
                advance = piece_length;
                if (piece_length == 3 &&
                    is_bidi_control((const unsigned char *)in + i)) {
                    i += 3;
                    continue;
                }
            }
        }
        if (used + piece_length >= capacity)
            break;
        memcpy(out + used, piece, piece_length);
        used += piece_length;
        i += advance;
    }
    out[used] = '\0';
}

/* ------------------------------------------------------------------------- */
/* Report                                                                     */
/* ------------------------------------------------------------------------- */

void doctor_report_init(DoctorReport *report,
                        const DoctorRedactions *redactions)
{
    if (!report)
        return;
    memset(report, 0, sizeof *report);
    report->redactions = redactions;
}

void doctor_report_free(DoctorReport *report)
{
    if (!report)
        return;
    free(report->text);
    report->text = nullptr;
    report->length = 0;
    report->capacity = 0;
}

static void report_append(DoctorReport *report, const char *text)
{
    size_t length = strlen(text);

    if (report->out_of_memory)
        return;
    if (report->length + length + 1 > report->capacity) {
        size_t capacity = report->capacity ? report->capacity : 1024;
        char *grown;

        while (report->length + length + 1 > capacity)
            capacity *= 2;
        grown = realloc(report->text, capacity);
        if (!grown) {
            report->out_of_memory = true;
            return;
        }
        report->text = grown;
        report->capacity = capacity;
    }
    memcpy(report->text + report->length, text, length + 1);
    report->length += length;
}

static const char *level_tag(DoctorLevel level)
{
    switch (level) {
    case DOCTOR_OK:   return "[ok]  ";
    case DOCTOR_INFO: return "[info]";
    case DOCTOR_WARN: return "[warn]";
    case DOCTOR_FAIL: return "[FAIL]";
    default:          return "[?]   ";
    }
}

void doctor_report_add(DoctorReport *report, DoctorLevel level,
                       const char *area, const char *format, ...)
{
    char raw[DOCTOR_LINE_MAX];
    char clean[DOCTOR_LINE_MAX];
    char line[DOCTOR_LINE_MAX + 64];
    va_list args;

    if (!report || level >= DOCTOR_LEVEL_COUNT || !format)
        return;
    va_start(args, format);
    vsnprintf(raw, sizeof raw, format, args);
    va_end(args);
    doctor_redact(report->redactions, raw, clean, sizeof clean);
    snprintf(line, sizeof line, "%s %-*s %s\n", level_tag(level),
             DOCTOR_AREA_WIDTH, area ? area : "", clean);
    report_append(report, line);
    report->counts[level]++;
}

void doctor_report_line(DoctorReport *report, const char *format, ...)
{
    char raw[DOCTOR_LINE_MAX];
    char clean[DOCTOR_LINE_MAX];
    va_list args;

    if (!report || !format)
        return;
    va_start(args, format);
    vsnprintf(raw, sizeof raw, format, args);
    va_end(args);
    doctor_redact(report->redactions, raw, clean, sizeof clean);
    report_append(report, clean);
    report_append(report, "\n");
}

void doctor_report_summary(DoctorReport *report)
{
    if (!report)
        return;
    doctor_report_line(report, "");
    doctor_report_line(report,
                       "summary: %d ok, %d info, %d warning%s, %d failure%s",
                       report->counts[DOCTOR_OK], report->counts[DOCTOR_INFO],
                       report->counts[DOCTOR_WARN],
                       report->counts[DOCTOR_WARN] == 1 ? "" : "s",
                       report->counts[DOCTOR_FAIL],
                       report->counts[DOCTOR_FAIL] == 1 ? "" : "s");
}

int doctor_report_exit_code(const DoctorReport *report)
{
    if (!report || report->out_of_memory)
        return 1;
    return report->counts[DOCTOR_FAIL] > 0 ? 1 : 0;
}

/* ------------------------------------------------------------------------- */
/* Classification                                                             */
/* ------------------------------------------------------------------------- */

static bool ends_with_exe(const char *start, const char *end)
{
    return end - start >= 4 && ascii_lower(end[-4]) == '.' &&
           ascii_lower(end[-3]) == 'e' && ascii_lower(end[-2]) == 'x' &&
           ascii_lower(end[-1]) == 'e';
}

DoctorShellKind doctor_shell_kind(const char *program)
{
    static const struct {
        const char     *name;
        DoctorShellKind kind;
    } NAMES[] = {
        { "pwsh", DOCTOR_SHELL_PWSH },
        { "powershell", DOCTOR_SHELL_WINDOWS_POWERSHELL },
        { "cmd", DOCTOR_SHELL_CMD },
        { "bash", DOCTOR_SHELL_BASH },
        { "zsh", DOCTOR_SHELL_ZSH },
        { "fish", DOCTOR_SHELL_FISH },
        { "wsl", DOCTOR_SHELL_WSL },
    };
    const char *start;
    const char *end;
    const char *base;
    char name[64];
    size_t length;

    if (!program)
        return DOCTOR_SHELL_UNKNOWN;
    while (*program == ' ')
        program++;
    if (*program == '"') {
        start = program + 1;
        end = strchr(start, '"');
        if (!end)
            end = start + strlen(start);
    } else {
        /* An unquoted Windows path may hold spaces: stop after ".exe" when
         * there is one, else at the first space. */
        const char *p;

        start = program;
        end = nullptr;
        for (p = start; *p; p++) {
            if (ends_with_exe(start, p + 1) &&
                (p[1] == '\0' || p[1] == ' ')) {
                end = p + 1;
                break;
            }
        }
        if (!end) {
            end = strchr(start, ' ');
            if (!end)
                end = start + strlen(start);
        }
    }

    base = start;
    for (const char *p = start; p < end; p++) {
        if (*p == '/' || *p == '\\')
            base = p + 1;
    }
    if (ends_with_exe(base, end))
        end -= 4;
    length = (size_t)(end - base);
    if (length == 0 || length >= sizeof name)
        return DOCTOR_SHELL_UNKNOWN;
    for (size_t i = 0; i < length; i++)
        name[i] = ascii_lower(base[i]);
    name[length] = '\0';

    for (size_t i = 0; i < sizeof NAMES / sizeof NAMES[0]; i++) {
        if (strcmp(name, NAMES[i].name) == 0)
            return NAMES[i].kind;
    }
    return DOCTOR_SHELL_UNKNOWN;
}

static bool contains_ascii_nocase(const char *text, size_t length,
                                  const char *needle)
{
    size_t needle_length = strlen(needle);

    if (needle_length == 0 || needle_length > length)
        return false;
    for (size_t i = 0; i + needle_length <= length; i++) {
        size_t k;

        for (k = 0; k < needle_length; k++) {
            if (ascii_lower(text[i + k]) != ascii_lower(needle[k]))
                break;
        }
        if (k == needle_length)
            return true;
    }
    return false;
}

bool doctor_profile_has_integration(const char *text, size_t length)
{
    static const char *const MARKERS[] = {
        "termica-pwsh", "termica-bash", "termica-zsh", "]133;A"
    };

    if (!text)
        return false;
    for (size_t i = 0; i < sizeof MARKERS / sizeof MARKERS[0]; i++) {
        if (contains_ascii_nocase(text, length, MARKERS[i]))
            return true;
    }
    return false;
}

DoctorLevel doctor_backdrop_check(int backdrop, bool windows,
                                  uint32_t windows_build,
                                  char *message, size_t capacity)
{
    const char *name = settings_backdrop_name(backdrop);

    if (!message || capacity == 0)
        return DOCTOR_INFO;
    switch (backdrop) {
    case WINDOW_BACKDROP_PANEL:
        snprintf(message, capacity, "panel: drawn by Termica");
        return DOCTOR_OK;
    case WINDOW_BACKDROP_MICA:
    case WINDOW_BACKDROP_MICA_ALT:
    case WINDOW_BACKDROP_ACRYLIC:
        if (!windows) {
            snprintf(message, capacity,
                     "%s is a Windows 11 material; this platform draws the "
                     "panel instead", name);
            return DOCTOR_WARN;
        }
        if (windows_build < DOCTOR_BACKDROP_BUILD) {
            snprintf(message, capacity,
                     "%s needs Windows 11 22H2 (build %u) or later; this is "
                     "build %u, so the drawn panel is used", name,
                     (unsigned)DOCTOR_BACKDROP_BUILD, (unsigned)windows_build);
            return DOCTOR_WARN;
        }
        snprintf(message, capacity, "%s: supported (Windows build %u)", name,
                 (unsigned)windows_build);
        return DOCTOR_OK;
    case WINDOW_BACKDROP_GLASS:
    case WINDOW_BACKDROP_GLASS_DARK:
        if (!windows) {
            snprintf(message, capacity,
                     "%s needs Windows; this platform draws the panel "
                     "instead", name);
            return DOCTOR_WARN;
        }
        snprintf(message, capacity,
                 "%s: drawn by Termica over a wallpaper capture", name);
        return DOCTOR_OK;
    default:
        snprintf(message, capacity,
                 "unknown backdrop value %d; the drawn panel is used",
                 backdrop);
        return DOCTOR_WARN;
    }
}

/* ------------------------------------------------------------------------- */
/* Platform probes                                                            */
/* ------------------------------------------------------------------------- */

static const char *architecture_name(void)
{
#if defined(__aarch64__) || defined(_M_ARM64)
    return "arm64";
#elif defined(__x86_64__) || defined(_M_X64)
    return "x86_64";
#elif defined(__i386__) || defined(_M_IX86)
    return "x86";
#else
    return "unknown";
#endif
}

static bool file_exists(const char *path)
{
    SDL_PathInfo info;

    return path && path[0] && SDL_GetPathInfo(path, &info) &&
           info.type == SDL_PATHTYPE_FILE;
}

static bool directory_exists(const char *path)
{
    SDL_PathInfo info;

    return path && path[0] && SDL_GetPathInfo(path, &info) &&
           info.type == SDL_PATHTYPE_DIRECTORY;
}

#ifdef _WIN32
static bool wide_to_utf8(const wchar_t *in, char *out, size_t capacity)
{
    int bytes;

    if (!in || !out || capacity == 0 || capacity > (size_t)INT32_MAX)
        return false;
    bytes = WideCharToMultiByte(CP_UTF8, 0, in, -1, out, (int)capacity,
                                NULL, NULL);
    if (bytes <= 0) {
        out[0] = '\0';
        return false;
    }
    return true;
}

static bool utf8_to_wide(const char *in, wchar_t *out, size_t capacity)
{
    int count;

    if (!in || !out || capacity == 0 || capacity > (size_t)INT32_MAX)
        return false;
    count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, in, -1, out,
                                (int)capacity);
    return count > 0;
}

typedef LONG (WINAPI *RtlGetVersionFn)(OSVERSIONINFOW *);

/* GetVersionEx lies to unmanifested callers; RtlGetVersion does not. */
static bool windows_version(uint32_t *major, uint32_t *minor, uint32_t *build)
{
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    RtlGetVersionFn get_version;
    OSVERSIONINFOW info;

    if (!ntdll)
        return false;
    get_version = (RtlGetVersionFn)(void (*)(void))GetProcAddress(
        ntdll, "RtlGetVersion");
    if (!get_version)
        return false;
    memset(&info, 0, sizeof info);
    info.dwOSVersionInfoSize = sizeof info;
    if (get_version(&info) != 0)
        return false;
    *major = info.dwMajorVersion;
    *minor = info.dwMinorVersion;
    *build = info.dwBuildNumber;
    return true;
}

static bool find_program(const char *name, char *out, size_t capacity)
{
    wchar_t wide_name[1024];
    wchar_t found[1024];
    DWORD length;

    if (!utf8_to_wide(name, wide_name, sizeof wide_name / sizeof wide_name[0]))
        return false;
    length = SearchPathW(NULL, wide_name, L".exe",
                         (DWORD)(sizeof found / sizeof found[0]), found, NULL);
    if (length == 0 || length >= sizeof found / sizeof found[0])
        return false;
    return wide_to_utf8(found, out, capacity);
}

static bool documents_directory(char *out, size_t capacity)
{
    wchar_t path[MAX_PATH];

    if (FAILED(SHGetFolderPathW(NULL, CSIDL_PERSONAL, NULL,
                                SHGFP_TYPE_CURRENT, path)))
        return false;
    return wide_to_utf8(path, out, capacity);
}
#else
static bool find_program(const char *name, char *out, size_t capacity)
{
    const char *path;
    const char *cursor;

    if (!name || !name[0])
        return false;
    if (strchr(name, '/')) {
        if (access(name, X_OK) != 0)
            return false;
        snprintf(out, capacity, "%s", name);
        return true;
    }
    path = getenv("PATH");
    if (!path || !path[0])
        path = "/usr/bin:/bin";
    cursor = path;
    while (*cursor) {
        const char *colon = strchr(cursor, ':');
        size_t length = colon ? (size_t)(colon - cursor) : strlen(cursor);
        char candidate[1024];
        int written;

        if (length == 0)
            written = snprintf(candidate, sizeof candidate, "./%s", name);
        else
            written = snprintf(candidate, sizeof candidate, "%.*s/%s",
                               (int)length, cursor, name);
        if (written > 0 && (size_t)written < sizeof candidate &&
            access(candidate, X_OK) == 0 && file_exists(candidate)) {
            snprintf(out, capacity, "%s", candidate);
            return true;
        }
        if (!colon)
            break;
        cursor = colon + 1;
    }
    return false;
}
#endif

static const char *home_directory(void)
{
#ifdef _WIN32
    const char *home = SDL_getenv("USERPROFILE");

    if (home && home[0])
        return home;
#endif
    return SDL_getenv("HOME");
}

/* ------------------------------------------------------------------------- */
/* Checks                                                                     */
/* ------------------------------------------------------------------------- */

static const char *policy_name(SettingsOsc52 policy)
{
    switch (policy) {
    case SETTINGS_OSC52_ASK:   return "ask";
    case SETTINGS_OSC52_ALLOW: return "allow";
    case SETTINGS_OSC52_DENY:  return "deny";
    default:                   return "unknown";
    }
}

static const char *bell_name(SettingsBell bell)
{
    switch (bell) {
    case SETTINGS_BELL_VISUAL:  return "visual";
    case SETTINGS_BELL_TASKBAR: return "taskbar";
    case SETTINGS_BELL_NONE:    return "none";
    default:                    return "unknown";
    }
}

static const char *decoration_name(int decoration)
{
    static const char *const NAMES[] = {
        "rounded", "square", "compact", "native"
    };

    if (decoration >= 0 && decoration < (int)(sizeof NAMES / sizeof NAMES[0]))
        return NAMES[decoration];
    return "unknown";
}

static void check_platform(DoctorReport *report, uint32_t *windows_build)
{
    *windows_build = 0;
#ifdef _WIN32
    {
        uint32_t major = 0;
        uint32_t minor = 0;

        if (windows_version(&major, &minor, windows_build))
            doctor_report_line(report, "os:       Windows %u.%u.%u %s",
                               (unsigned)major, (unsigned)minor,
                               (unsigned)*windows_build, architecture_name());
        else
            doctor_report_line(report, "os:       Windows (version unknown) %s",
                               architecture_name());
    }
#else
    {
        struct utsname name;

        if (uname(&name) == 0)
            doctor_report_line(report, "os:       %s %s %s", name.sysname,
                               name.release, architecture_name());
        else
            doctor_report_line(report, "os:       %s %s", SDL_GetPlatform(),
                               architecture_name());
    }
#endif
}

/* termica.lua, ui_overrides.toml and the two bar files. Leaves `settings`
 * as the app would see it at startup: defaults when termica.lua fails,
 * with ui_overrides.toml applied on top. */
static void check_config(DoctorReport *report, Settings *settings)
{
    char directory[512];
    char path[512];
    char error[512];
    UiOverrides overrides;

    settings_default(settings);
    if (!config_directory(directory, sizeof directory)) {
        doctor_report_add(report, DOCTOR_FAIL, "config",
                          "cannot locate the configuration directory "
                          "(APPDATA, XDG_CONFIG_HOME and HOME are unset)");
        return;
    }
    doctor_report_add(report, DOCTOR_INFO, "config", "directory: %s%s",
                      directory,
                      directory_exists(directory) ? "" : " (not created yet)");

    if (!settings_path(path, sizeof path) || !file_exists(path)) {
        doctor_report_add(report, DOCTOR_INFO, "termica.lua",
                          "not found; built-in defaults are in effect");
    } else {
        Settings candidate;
        LuaEngine *engine = nullptr;

        if (settings_evaluate_lua(&candidate, &engine, error, sizeof error)) {
            *settings = candidate;
            doctor_report_add(report, DOCTOR_OK, "termica.lua", "parsed: %s",
                              path);
        } else {
            /* Lua shortens long chunk names to "...tail", which can cut a
             * user name in half and slip past redaction; start the message
             * at the file name instead. */
            const char *message = strstr(error, "termica.lua:");

            doctor_report_add(report, DOCTOR_FAIL, "termica.lua",
                              "%s; Termica starts with built-in defaults",
                              message ? message
                                      : error[0] ? error : "evaluation failed");
        }
        lua_engine_destroy(engine);
    }

    if (ui_overrides_path(path, sizeof path) && file_exists(path)) {
        if (ui_overrides_load_path(path, &overrides)) {
            ui_overrides_apply(&overrides, settings);
            doctor_report_add(report, DOCTOR_OK, "ui_overrides",
                              "parsed; hotkey overrides apply over "
                              "termica.lua");
        } else {
            doctor_report_add(report, DOCTOR_FAIL, "ui_overrides",
                              "%s is not valid TOML and is ignored; delete it "
                              "to clear all hotkey overrides", path);
        }
    } else {
        doctor_report_add(report, DOCTOR_INFO, "ui_overrides", "none");
    }

    {
        static const struct {
            const char *area;
            bool (*path)(char *, size_t);
        } BARS[] = {
            { "statusbar", statusbar_path },
            { "top_bar", top_bar_path },
        };
        Statusbar *bar = calloc(1, sizeof *bar);

        for (size_t i = 0; i < sizeof BARS / sizeof BARS[0]; i++) {
            if (!BARS[i].path(path, sizeof path) || !file_exists(path)) {
                doctor_report_add(report, DOCTOR_INFO, BARS[i].area,
                                  "no file; built-in layout");
                continue;
            }
            if (!bar) {
                doctor_report_add(report, DOCTOR_WARN, BARS[i].area,
                                  "not checked (out of memory)");
                continue;
            }
            statusbar_default(bar);
            error[0] = '\0';
            if (statusbar_reload(bar, nullptr, error, sizeof error))
                doctor_report_add(report, DOCTOR_OK, BARS[i].area,
                                  "parsed: %s", path);
            else
                doctor_report_add(report, DOCTOR_FAIL, BARS[i].area,
                                  "%s: %s; the built-in layout is used",
                                  path, error[0] ? error : "invalid");
        }
        free(bar);
    }
}

static void check_pty(DoctorReport *report, uint32_t windows_build)
{
#ifdef _WIN32
    if (windows_build && windows_build < DOCTOR_CONPTY_BUILD)
        doctor_report_add(report, DOCTOR_FAIL, "pty",
                          "ConPTY needs Windows 10 1809 (build %u) or later; "
                          "this is build %u", (unsigned)DOCTOR_CONPTY_BUILD,
                          (unsigned)windows_build);
    else if (pty_bundled_conpty())
        doctor_report_add(report, DOCTOR_OK, "pty",
                          "ConPTY: bundled conpty.dll + OpenConsole.exe "
                          "(Kitty graphics pass through)");
    else
        doctor_report_add(report, DOCTOR_WARN, "pty",
                          "ConPTY: inbox host; Kitty graphics are dropped. "
                          "Keep conpty.dll and OpenConsole.exe beside "
                          "termica.exe");
#else
    (void)windows_build;
    {
        int fd = posix_openpt(O_RDWR | O_NOCTTY);

        if (fd < 0) {
            doctor_report_add(report, DOCTOR_FAIL, "pty",
                              "posix_openpt failed: %s", strerror(errno));
        } else {
            close(fd);
            doctor_report_add(report, DOCTOR_OK, "pty",
                              "POSIX pseudo-terminal available");
        }
    }
#endif
}

/* Which shell profiles to look in, for the shells that have a script in
 * shell/. Writes at most DOCTOR_PROFILES_MAX paths; returns the count. */
constexpr int DOCTOR_PROFILES_MAX = 3;

static int profile_paths(DoctorShellKind kind,
                         char paths[DOCTOR_PROFILES_MAX][512])
{
    const char *home = home_directory();
    int count = 0;

    switch (kind) {
    case DOCTOR_SHELL_PWSH:
    case DOCTOR_SHELL_WINDOWS_POWERSHELL: {
#ifdef _WIN32
        char documents[512];
        const char *folder = kind == DOCTOR_SHELL_PWSH ? "PowerShell"
                                                       : "WindowsPowerShell";

        if (!documents_directory(documents, sizeof documents))
            break;
        snprintf(paths[count++], 512,
                 "%s\\%s\\Microsoft.PowerShell_profile.ps1", documents, folder);
        snprintf(paths[count++], 512, "%s\\%s\\profile.ps1", documents, folder);
#else
        const char *xdg = getenv("XDG_CONFIG_HOME");

        if (xdg && xdg[0]) {
            snprintf(paths[count++], 512,
                     "%s/powershell/Microsoft.PowerShell_profile.ps1", xdg);
            snprintf(paths[count++], 512, "%s/powershell/profile.ps1", xdg);
        } else if (home) {
            snprintf(paths[count++], 512,
                     "%s/.config/powershell/Microsoft.PowerShell_profile.ps1",
                     home);
            snprintf(paths[count++], 512,
                     "%s/.config/powershell/profile.ps1", home);
        }
#endif
        break;
    }
    case DOCTOR_SHELL_BASH:
        if (home) {
            snprintf(paths[count++], 512, "%s/.bashrc", home);
            snprintf(paths[count++], 512, "%s/.bash_profile", home);
            snprintf(paths[count++], 512, "%s/.profile", home);
        }
        break;
    case DOCTOR_SHELL_ZSH: {
        const char *zdotdir = getenv("ZDOTDIR");

        if (zdotdir && zdotdir[0])
            snprintf(paths[count++], 512, "%s/.zshrc", zdotdir);
        else if (home)
            snprintf(paths[count++], 512, "%s/.zshrc", home);
        break;
    }
    default:
        break;
    }
    return count;
}

static bool profile_loads_integration(const char *path)
{
    SDL_PathInfo info;
    char *text;
    size_t length = 0;
    bool found;

    if (!SDL_GetPathInfo(path, &info) || info.type != SDL_PATHTYPE_FILE ||
        info.size > (Uint64)DOCTOR_PROFILE_MAX)
        return false;
    text = (char *)SDL_LoadFile(path, &length);
    if (!text)
        return false;
    found = doctor_profile_has_integration(text, length);
    SDL_free(text);
    return found;
}

static void check_integration(DoctorReport *report, const char *program)
{
    static const char *const SCRIPTS[] = {
        [DOCTOR_SHELL_PWSH] = "termica-pwsh.ps1",
        [DOCTOR_SHELL_WINDOWS_POWERSHELL] = "termica-pwsh.ps1",
        [DOCTOR_SHELL_BASH] = "termica-bash.sh",
        [DOCTOR_SHELL_ZSH] = "termica-zsh.sh",
    };
    DoctorShellKind kind = doctor_shell_kind(program);
    char paths[DOCTOR_PROFILES_MAX][512];
    char checked[DOCTOR_PROFILES_MAX * 520] = "";
    int count;

    switch (kind) {
    case DOCTOR_SHELL_CMD:
        doctor_report_add(report, DOCTOR_INFO, "integration",
                          "cmd.exe has no shell integration; the status bar "
                          "directory, git and command modules stay empty");
        return;
    case DOCTOR_SHELL_WSL:
        doctor_report_add(report, DOCTOR_INFO, "integration",
                          "WSL: source shell/termica-bash.sh or "
                          "termica-zsh.sh inside the distribution; not "
                          "checked from here");
        return;
    case DOCTOR_SHELL_FISH:
    case DOCTOR_SHELL_UNKNOWN:
        doctor_report_add(report, DOCTOR_INFO, "integration",
                          "no Termica script for this shell; emit OSC 7 and "
                          "OSC 133 from its prompt to enable the status bar "
                          "modules");
        return;
    default:
        break;
    }

    count = profile_paths(kind, paths);
    for (int i = 0; i < count; i++) {
        if (profile_loads_integration(paths[i])) {
            doctor_report_add(report, DOCTOR_OK, "integration",
                              "%s loads %s", paths[i], SCRIPTS[kind]);
            return;
        }
        if (i > 0)
            strncat(checked, ", ", sizeof checked - strlen(checked) - 1);
        strncat(checked, paths[i], sizeof checked - strlen(checked) - 1);
    }
    doctor_report_add(report, DOCTOR_WARN, "integration",
                      "%s not found in %s; source shell/%s after your prompt "
                      "setup (docs/status-bar.md#shell-integration)",
                      SCRIPTS[kind], count ? checked : "any profile",
                      SCRIPTS[kind]);
}

static void check_shell(DoctorReport *report, const Settings *settings)
{
    char program[1024] = "";
    char found[1024];

    if (settings->command_argc > 0) {
        const char *name = settings->command[0];

        if (find_program(name, found, sizeof found)) {
            doctor_report_add(report, DOCTOR_OK, "shell",
                              "terminal.command: %s -> %s (%d argument%s)",
                              name, found, settings->command_argc - 1,
                              settings->command_argc == 2 ? "" : "s");
            snprintf(program, sizeof program, "%s", found);
        } else {
            doctor_report_add(report, DOCTOR_FAIL, "shell",
                              "terminal.command: %s is not installed or not "
                              "on PATH", name);
            snprintf(program, sizeof program, "%s", name);
        }
    } else {
#ifdef _WIN32
        wchar_t *line = pty_shell_for((int)settings->shell);
        static const char *const SHELLS[] = {
            "auto", "pwsh", "powershell", "cmd"
        };
        const char *label = (int)settings->shell < 4
                                ? SHELLS[(int)settings->shell] : "unknown";

        if (line && wide_to_utf8(line, program, sizeof program)) {
            doctor_report_add(report, DOCTOR_OK, "shell", "%s -> %s", label,
                              program);
        } else if (settings->shell == SETTINGS_SHELL_AUTO) {
            doctor_report_add(report, DOCTOR_FAIL, "shell",
                              "auto: pwsh.exe, powershell.exe and cmd.exe "
                              "are all missing from PATH");
        } else {
            doctor_report_add(report, DOCTOR_FAIL, "shell",
                              "terminal.shell = \"%s\" is not installed",
                              label);
        }
        free(line);
#else
        const char *named = nullptr;

        switch (settings->shell) {
        case SETTINGS_SHELL_PWSH: named = "pwsh"; break;
        case SETTINGS_SHELL_WINDOWS_POWERSHELL: named = "powershell"; break;
        case SETTINGS_SHELL_CMD: named = "cmd"; break;
        default: break;
        }
        if (named) {
            if (find_program(named, found, sizeof found)) {
                doctor_report_add(report, DOCTOR_OK, "shell", "%s -> %s",
                                  named, found);
                snprintf(program, sizeof program, "%s", found);
            } else {
                doctor_report_add(report, DOCTOR_FAIL, "shell",
                                  "terminal.shell = \"%s\" is not on PATH",
                                  named);
                snprintf(program, sizeof program, "%s", named);
            }
        } else {
            char *shell = pty_default_shell_posix();

            if (shell) {
                doctor_report_add(report, DOCTOR_OK, "shell", "auto -> %s",
                                  shell);
                snprintf(program, sizeof program, "%s", shell);
                free(shell);
            } else {
                doctor_report_add(report, DOCTOR_FAIL, "shell",
                                  "auto: no usable $SHELL or /bin/sh");
            }
        }
#endif
    }

    if (settings->cwd[0]) {
        if (directory_exists(settings->cwd))
            doctor_report_add(report, DOCTOR_OK, "cwd", "%s", settings->cwd);
        else
            doctor_report_add(report, DOCTOR_FAIL, "cwd",
                              "terminal.cwd %s does not exist", settings->cwd);
    }
    if (settings->env_count > 0)
        doctor_report_add(report, DOCTOR_INFO, "env",
                          "%d terminal.env override%s (values not shown)",
                          settings->env_count,
                          settings->env_count == 1 ? "" : "s");

    if (program[0])
        check_integration(report, program);
}

static void check_fonts(DoctorReport *report, const Settings *settings)
{
    char found[1024];

    if (!settings->font[0]) {
        if (embedded_font_available())
            doctor_report_add(report, DOCTOR_OK, "font",
                              "Lilex Nerd Font (built in), %.1f pt",
                              (double)settings->point_size);
        else
            doctor_report_add(report, DOCTOR_WARN, "font",
                              "this build has no embedded font; a system "
                              "monospace font is used");
    } else if (font_lookup_path(settings->font, found, sizeof found)) {
        doctor_report_add(report, DOCTOR_OK, "font", "\"%s\" -> %s, %.1f pt",
                          settings->font, found,
                          (double)settings->point_size);
    } else {
        doctor_report_add(report, DOCTOR_WARN, "font",
                          "\"%s\" is not an installed family or a font file; "
                          "the built-in Lilex Nerd Font is used instead",
                          settings->font);
    }

    for (int i = 0; i < settings->font_fallback_count; i++) {
        const char *name = settings->font_fallback[i];

        if (font_lookup_path(name, found, sizeof found))
            doctor_report_add(report, DOCTOR_OK, "font fallback",
                              "\"%s\" -> %s", name, found);
        else
            doctor_report_add(report, DOCTOR_WARN, "font fallback",
                              "\"%s\" not found; skipped", name);
    }
}

static void check_window(DoctorReport *report, const Settings *settings,
                         uint32_t windows_build)
{
    char message[256];
    DoctorLevel level;
#ifdef _WIN32
    const bool windows = true;
#else
    const bool windows = false;
#endif

    level = doctor_backdrop_check(settings->backdrop, windows, windows_build,
                                  message, sizeof message);
    doctor_report_add(report, level, "backdrop", "%s", message);
    doctor_report_add(report, DOCTOR_INFO, "decoration",
                      "%s, opacity %.2f", decoration_name(settings->decoration),
                      (double)settings->panel_opacity);
}

static void check_policies(DoctorReport *report, const Settings *settings)
{
    const char *diagnostics = SDL_getenv("TERMICA_DIAGNOSTICS");

    doctor_report_add(report,
                      settings->osc52 == SETTINGS_OSC52_ALLOW ? DOCTOR_WARN
                                                              : DOCTOR_INFO,
                      "clipboard", "OSC 52 reads: %s%s; copy on select: %s",
                      policy_name(settings->osc52),
                      settings->osc52 == SETTINGS_OSC52_ALLOW
                          ? " (any program can read your clipboard)" : "",
                      settings->copy_on_select ? "on" : "off");
    doctor_report_add(report, DOCTOR_INFO, "paste",
                      "paste guard: multi-line and control-character pastes "
                      "ask first");
    doctor_report_add(report, DOCTOR_INFO, "notifications",
                      "OSC 9/777: %s; bell: %s",
                      policy_name(settings->notifications),
                      bell_name(settings->bell));
    if (settings->ipc)
        doctor_report_add(report, DOCTOR_INFO, "ipc",
                          "on (local only)%s%s",
                          settings->ipc_path[0] ? ", path " : "",
                          settings->ipc_path);
    else
        doctor_report_add(report, DOCTOR_INFO, "ipc", "off");
    if (settings->copilot_host[0])
        doctor_report_add(report, DOCTOR_INFO, "copilot",
                          "usage poll on, every %d s (host not shown)",
                          settings->copilot_poll_seconds);
#ifdef _WIN32
    if (diagnostics && strcmp(diagnostics, "0") == 0)
        doctor_report_add(report, DOCTOR_INFO, "diagnostics",
                          "off (TERMICA_DIAGNOSTICS=0)");
    else
        doctor_report_add(report, DOCTOR_INFO, "diagnostics",
                          "on; logs and minidumps go to "
                          "%%LOCALAPPDATA%%\\termica\\logs and may hold "
                          "private data");
#else
    (void)diagnostics;
#endif
}

/* ------------------------------------------------------------------------- */
/* Entry point                                                                */
/* ------------------------------------------------------------------------- */

static void collect_redactions(DoctorRedactions *redactions)
{
    const char *home = home_directory();
    char user[257] = "";
    char host[257] = "";

    memset(redactions, 0, sizeof *redactions);
    if (home && home[0]) {
        char trimmed[DOCTOR_REDACT_NEEDLE];
        size_t length;

        snprintf(trimmed, sizeof trimmed, "%s", home);
        length = strlen(trimmed);
        while (length > 1 &&
               (trimmed[length - 1] == '/' || trimmed[length - 1] == '\\'))
            trimmed[--length] = '\0';
        (void)doctor_redact_add(redactions, trimmed, "~");
    }
    statusbar_identity(user, sizeof user, host, sizeof host);
    if (user[0])
        (void)doctor_redact_add(redactions, user, "<user>");
    if (host[0])
        (void)doctor_redact_add(redactions, host, "<host>");
}

static void print_doctor_usage(void)
{
    printf("usage: termica doctor\n"
           "\n"
           "Report configuration, shell, PTY, font, backdrop and policy\n"
           "status. Your home directory, user name and host name are\n"
           "replaced, and no environment value is printed, so the output can\n"
           "be pasted into an issue. Exit status is 1 when a check fails.\n");
}

int doctor_cli_main(int argc, char **argv)
{
    DoctorRedactions redactions;
    DoctorReport report;
    Settings *settings;
    uint32_t windows_build = 0;
    int exit_code;

    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_doctor_usage();
            return 0;
        }
        fprintf(stderr, "termica doctor: unknown option '%s'\n", argv[i]);
        print_doctor_usage();
        return 2;
    }

    /* Settings holds the key map and several path buffers; keep it off the
     * stack. */
    settings = calloc(1, sizeof *settings);
    if (!settings) {
        fprintf(stderr, "termica doctor: out of memory\n");
        return 1;
    }

    collect_redactions(&redactions);
    doctor_report_init(&report, &redactions);
    doctor_report_line(&report, "termica doctor");
    doctor_report_line(&report, "version:  %s", diagnostics_version());
    check_platform(&report, &windows_build);
    doctor_report_line(&report, "");

    check_config(&report, settings);
    check_pty(&report, windows_build);
    check_shell(&report, settings);
    check_fonts(&report, settings);
    check_window(&report, settings, windows_build);
    check_policies(&report, settings);
    doctor_report_summary(&report);
    doctor_report_line(&report,
                       "Home directory, user and host names are replaced; "
                       "check the report before sharing it.");

    if (report.out_of_memory) {
        fprintf(stderr, "termica doctor: out of memory\n");
    } else {
        fputs(report.text, stdout);
        fflush(stdout);
    }
    exit_code = doctor_report_exit_code(&report);
    doctor_report_free(&report);
    free(settings);
    return exit_code;
}
