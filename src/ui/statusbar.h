/*
 * termica - independently configured top and bottom status bars.
 *
 * The bottom bar uses statusbar.toml and the top bar uses top_bar.toml, both
 * next to termica.toml and parsed with tomlc17 the same way. Both files use
 * the Starship model: `format`, `center_format` and `right_format` are the left,
 * centre and right containers, each a string of `$module` tokens and literal
 * text, and one `[module]` table per module carries its own format, symbol,
 * style and options.
 *
 *   format = "$directory$git_branch$git_status $cmd_status$cmd_duration"
 *   center_format = "$busy"
 *   right_format = "$time"
 *
 *   [font]
 *   face = "GeistMono NF"
 *   size = 9
 *
 *   [directory]
 *   style = "fg:#9ccfd8 bold"
 *   truncation_length = 3
 *
 * A module's `format` is a mini template: `[text]($style)` groups carry a
 * style (the literal `$style` means "the module's own style"), and `$symbol`
 * / `$value` substitute the module's glyph and content. A single space that
 * directly follows a `$module` token is dropped when the module rendered
 * empty, which is what lets `$git_branch$git_status ` collapse outside a
 * repository. The busy slot always reserves its cell: while a command runs it
 * shows the next fixed braille frame, and at rest it shows `[busy] idle` if
 * that is set, otherwise the fixed resting icon.
 *
 * Strict C99.
 */

#ifndef TERMICA_STATUSBAR_H
#define TERMICA_STATUSBAR_H

#include <SDL3/SDL.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* One styled run of a rendered line. */
typedef struct StatusbarStyle {
    SDL_Color fg;
    bool      has_fg;
    SDL_Color bg;
    bool      has_bg;
    bool      bold;
    bool      italic;
    bool      underline;
    bool      dim;
} StatusbarStyle;

typedef enum {
    STATUSBAR_DIRECTORY = 0,
    STATUSBAR_GIT_BRANCH,
    STATUSBAR_GIT_STATUS,
    STATUSBAR_CMD_STATUS,
    STATUSBAR_CMD_DURATION,
    STATUSBAR_TIME,
    STATUSBAR_BUSY,
    STATUSBAR_CAVA,
    STATUSBAR_USER,
    STATUSBAR_HOSTNAME,
    STATUSBAR_RAM,
    STATUSBAR_CPU,
    STATUSBAR_DISK,
    STATUSBAR_COPILOT,
    STATUSBAR_PROGRAM_STATUS,   /* IP-101: OSC 7501 records */
    STATUSBAR_MODULE_COUNT
} StatusbarModuleId;
typedef enum {
    STATUSBAR_DISPLAY_BOTH = 0,
    STATUSBAR_DISPLAY_PERCENT,
    STATUSBAR_DISPLAY_QUANTITY
} StatusbarDisplayMode;

typedef enum {
    STATUSBAR_CAVA_GLYPHS = 0,
    STATUSBAR_CAVA_BARS,
    STATUSBAR_CAVA_CENTERED
} StatusbarCavaStyle;


typedef struct StatusbarModule {
    char format[256];          /* the [text]($style) template          */
    char symbol[32];           /* UTF-8 glyph shown before the value   */
    char style[64];            /* style string; parsed_style is it     */
    StatusbarStyle parsed_style;

    /* [directory] */
    int  truncation_length;    /* trailing components, 0 = full        */
    char home_symbol[32];

    /* [git_status] */
    char ahead[16];
    char behind[16];
    char diverged[16];
    char dirty[16];
    char clean[16];
    char conflicted[16];

    /* [cmd_status] */
    char style_success[64];
    char style_failure[64];
    StatusbarStyle parsed_success;
    StatusbarStyle parsed_failure;
    char symbol_success[32];
    char symbol_failure[32];

    /* [cmd_duration] */
    int min_time_ms;

    /* [time] */
    char time_format[64];

    /* [busy] — only `idle` is configurable. The spinner frames and the
     * resting icon are fixed constants (see statusbar_busy_frames and
     * statusbar_busy_idle_default); `idle` optionally overrides the resting
     * icon when the user sets it. */
    char idle[32];             /* resting glyph override, "" = default */

    /* [cava] */
    int  bars;                 /* number of visualizer bars (2..64)    */
    int  framerate;            /* cava update FPS (5..120)             */
    bool hide_when_silent;     /* collapse module when all bars are 0  */
    char bar_chars[128];       /* UTF-8 height ramp, low to high       */
    StatusbarCavaStyle bar_style; /* "glyphs" | "bars" | "centered"    */
    int  bar_width;            /* native bar width in logical px (1..16) */
    int  bar_gap;              /* native bar gap in logical px (0..16) */
    int  bar_height;           /* native max bar height in px, 0 = auto */
    char cava_path[512];       /* optional cava binary path, "" = PATH */

    /* [disk]: empty follows the active shell directory. */
    char path[4096];

    /* [copilot]: warning/critical styles & thresholds; path overrides snapshot file.
     * [program_status]: style_warning for blocked, style_critical for error. */
    char style_warning[64];
    char style_critical[64];
    StatusbarStyle parsed_warning;
    StatusbarStyle parsed_critical;
    int  warn_percent;
    int  critical_percent;
    /* [ram], [disk], [copilot]: "both" | "percent" | "quantity" (default both). */
    StatusbarDisplayMode display;
} StatusbarModule;

#define STATUSBAR_HEIGHT_MAX      96   /* maximum bar / image height (logical px) */
#define STATUSBAR_IMAGE_WIDTH_MAX 512  /* maximum explicit banner width (logical px) */
#define STATUSBAR_MAX_IMAGES      16   /* maximum named [image.<name>] modules */
#define STATUSBAR_MAX_CUSTOM      16   /* maximum named [custom.<name>] modules */
#define STATUSBAR_MAX_BYTES 65536 /* maximum TOML bar document size */

typedef enum {
    STATUSBAR_SCALE_LINEAR = 0,
    STATUSBAR_SCALE_NEAREST
} StatusbarScaleMode;

typedef struct StatusbarImage {
    char name[64];
    char path[512];
    int  height;                   /* logical px, 0 = fit bar, <= STATUSBAR_HEIGHT_MAX */
    int  width;                    /* logical px, 0 = auto aspect, <= STATUSBAR_IMAGE_WIDTH_MAX */
    StatusbarScaleMode scale_mode;
} StatusbarImage;

typedef struct StatusbarCustomModule {
    char name[64];
    char format[256];          /* default "[$symbol$value]($style)"    */
    char symbol[32];
    char style[64];
    StatusbarStyle parsed_style;
    char style_warning[64];
    char style_critical[64];
    StatusbarStyle parsed_warning;
    StatusbarStyle parsed_critical;
    StatusbarDisplayMode display;
} StatusbarCustomModule;

typedef struct Statusbar {
    char font[512];            /* empty = built-in Lilex Nerd Font           */
    float point_size;          /* default 11, never below 9            */
    int height;                /* logical px, 0 = auto, <= STATUSBAR_HEIGHT_MAX */
    char format[512];          /* left container                       */
    char center_format[512];   /* center container                     */
    char right_format[512];    /* right container                      */
    StatusbarModule modules[STATUSBAR_MODULE_COUNT];
    StatusbarImage  images[STATUSBAR_MAX_IMAGES];
    int             image_count;
    StatusbarCustomModule custom[STATUSBAR_MAX_CUSTOM];
    int                   custom_count;
} Statusbar;

void statusbar_default(Statusbar *statusbar);

/* Parse a TOML document and overlay the recognised settings. Unknown keys,
 * wrong types and out-of-range values are ignored; a syntax error leaves
 * the settings untouched. Exposed for the self test. */
bool statusbar_parse_toml(Statusbar *statusbar, const char *text,
                          size_t length);

/* Render settings as TOML for export and round-trip tests. */
void statusbar_format(const Statusbar *statusbar, char *out, size_t capacity);

/* Where the file lives. False when no config directory could be worked
 * out, in which case nothing is read or written. */
bool statusbar_path(char *out, size_t capacity);
bool top_bar_path(char *out, size_t capacity);

/* A missing file is not an error: the defaults stay in place and false is
 * returned so the app knows nothing was read. */
bool statusbar_load(Statusbar *statusbar);
bool top_bar_load(Statusbar *statusbar);

/* Strict, transactional reload from defaults; unknown keys remain compatible.
 * On failure the live bar is untouched and error is suitable for a toast. */
/* Strictly validate and overlay a TOML document onto an existing Statusbar
 * (preserving unspecified fields). On error `statusbar` is untouched. */
bool statusbar_overlay_toml(Statusbar *statusbar, const char *text,
                            size_t length, char *error, size_t error_capacity);
bool statusbar_reload_text(Statusbar *statusbar, const char *text, size_t length,
                           bool *changed, char *error, size_t error_capacity);
bool statusbar_reload(Statusbar *statusbar, bool *changed,
                      char *error, size_t error_capacity);
bool top_bar_reload(Statusbar *statusbar, bool *changed,
                    char *error, size_t error_capacity);

/* Parse a style string: `fg:#RRGGBB`, `bg:#RRGGBB`, `bold`, `italic`,
 * `underline`, `dim`. Returns false when nothing was recognised. */
bool statusbar_style_parse(const char *text, StatusbarStyle *out);

/* ------------------------------------------------------------------------- */
/* Helpers the app and self test share                                        */
/* ------------------------------------------------------------------------- */

/* Local effective account and host as UTF-8. Call once at startup; unavailable
 * values or values that do not fit are empty, never partially truncated. */
void statusbar_identity(char *user, size_t user_capacity,
                        char *hostname, size_t hostname_capacity);

/* A path shortened for the directory module: `home_symbol` replaces the
 * home directory, then only the last `truncation_length` components are
 * kept (0 keeps the whole path). */
void statusbar_shorten_path(const Statusbar *statusbar, const char *path,
                            char *out, size_t capacity);

/* A command duration as text: "750ms", "12s", "3m 5s". */
void statusbar_format_duration(uint64_t ms, char *out, size_t capacity);

/* Format the local time with strftime into `out`. False when `out` would
 * overflow; the result is still usable (truncated). */
bool statusbar_format_time(const char *format, char *out, size_t capacity);

/* The git status glyphs for the given counts, empty when the repository is
 * clean and nothing is ahead or behind. */
void statusbar_git_status_text(const Statusbar *statusbar, int ahead,
                               int behind, int dirty, int conflicted,
                               bool clean, char *out, size_t capacity);

/* Fill `frames` with the fixed spinner frames. Returns the frame count.
 * The animation is not configurable; only the resting icon is (see
 * statusbar_busy_idle_default and the `[busy] idle` setting). */
int statusbar_busy_frames(char frames[][8], int max_frames);

/* The fixed resting icon shown when idle and `[busy] idle` is not set. */
const char *statusbar_busy_idle_default(void);

/* The scale the fixed resting icon is drawn at. That glyph's ink box is
 * narrower than the Font Awesome icons used elsewhere in the bar (the
 * folder symbol, for one), so it is enlarged to match their optical size.
 * A `[busy] idle` override is drawn at its natural size. */
float statusbar_busy_idle_scale(void);

/* True when the module appears in any of the three container formats. */
bool statusbar_uses_module(const Statusbar *statusbar, StatusbarModuleId id);
bool statusbar_uses_custom(const Statusbar *statusbar, const char *name);
bool statusbar_seed_custom(Statusbar *statusbar,
                           const StatusbarCustomModule *defaults);

/* Number of distinct bar-height glyphs configured in `[cava] bar_chars`
 * (at least 2). The cava `ascii_max_range` should be `count - 1`. */
int statusbar_cava_glyph_count(const Statusbar *statusbar);

/* Maximum raw level (`ascii_max_range`) to request from cava for this bar:
 * `glyph_count - 1` in glyph mode, or 100 in native bar modes. */
int statusbar_cava_max_level(const Statusbar *statusbar);

/* Map raw bar levels (0..glyph_count-1) into UTF-8 bar glyphs from
 * `[cava] bar_chars`. */
void statusbar_cava_format_bars(const Statusbar *statusbar,
                                const uint8_t *levels, int count,
                                char *out, size_t capacity);

/* Cached display values: decimal byte units and one decimal percentage.
 * Invalid measurements clear all fields; a valid zero usage remains visible. */
typedef struct StatusbarUsage {
    char value[128];
    char percentage[16];
    char used[32];
    char total[32];
    char free[32];
    char quantity[64];
} StatusbarUsage;

void statusbar_usage(StatusbarUsage *out, uint64_t used, uint64_t total,
                     uint64_t available);
void statusbar_cpu_usage(StatusbarUsage *out, double percent);

/* Parse a Copilot usage JSON snapshot (from integrations/copilot/ghe-usage-poll)
 * into `out` ($value, $percentage, $used, $total, $free) and set *out_severity
 * (0 = normal, 1 = warning, 2 = critical) using warn_pct / crit_pct thresholds.
 * Returns true if usable data was parsed. */
bool statusbar_copilot_parse_json(const char *json, size_t length,
                                  int warn_pct, int crit_pct,
                                  StatusbarUsage *out, int *out_severity);

/* Read the Copilot usage snapshot file (custom_path or platform default). */
bool statusbar_copilot_read_file(const char *custom_path,
                                 int warn_pct, int crit_pct,
                                 StatusbarUsage *out, int *out_severity);

/* ------------------------------------------------------------------------- */
/* Rendering                                                                  */
/* ------------------------------------------------------------------------- */

/* What a module evaluates to for this frame. `style` overrides the module's
 * configured style when non-NULL (used by cmd_status success/failure). A
 * module with neither a value nor a symbol has no data and renders nothing,
 * even when it has a configured symbol (git_branch outside a repository). */
typedef struct StatusbarModuleValue {
    const char *value;         /* substituted for $value, NULL = ""   */
    const char *symbol;        /* substituted for $symbol, NULL = module's */
    const StatusbarStyle *style;
    float scale;               /* glyph scale, 0 = natural size       */
    const StatusbarUsage *usage; /* $percentage, $used, $total, $free */
} StatusbarModuleValue;

typedef struct StatusbarCustomValue {
    char           name[64];
    bool           active;
    char           value[256];
    bool           has_symbol;
    char           symbol[32];
    bool           has_style_override;
    StatusbarStyle parsed_override;
    int            severity;   /* 0 = ok, 1 = warning, 2 = critical    */
    bool           has_usage;
    StatusbarUsage usage;
} StatusbarCustomValue;

typedef struct StatusbarState {
    StatusbarModuleValue directory;
    StatusbarModuleValue git_branch;
    StatusbarModuleValue git_status;
    StatusbarModuleValue cmd_status;
    StatusbarModuleValue cmd_duration;
    StatusbarModuleValue time;
    StatusbarModuleValue busy;
    StatusbarModuleValue cava;
    StatusbarModuleValue user;
    StatusbarModuleValue hostname;
    StatusbarModuleValue ram;
    StatusbarModuleValue cpu;
    StatusbarModuleValue disk;
    StatusbarModuleValue copilot;
    StatusbarModuleValue program_status;
    const StatusbarCustomValue *custom;
    int                         custom_count;
    const uint8_t              *cava_levels;
    int                         cava_level_count;
    int                         cava_max_level;
} StatusbarState;

/* One styled run inside a rendered line. `start` and `length` index `out`
 * (bytes), which `statusbar_render` fills. `image_index >= 0` marks an inline
 * image run referencing `statusbar->images[image_index]`. */
typedef struct StatusbarRun {
    int start;
    int length;
    StatusbarStyle style;
    float scale;               /* glyph scale, 0 = natural size       */
    int image_index;           /* -1 for text run, >= 0 for image     */
    bool cava_bars;            /* true for native cava bar run        */
} StatusbarRun;

/* Render `format` (a `$module`/literal string) into `out` and record the
 * styled runs. Returns the number of runs; 0 means the line is empty. */
int statusbar_render(const Statusbar *statusbar, const StatusbarState *state,
                     const char *format, char *out, size_t out_capacity,
                     StatusbarRun *runs, int max_runs);

#endif /* TERMICA_STATUSBAR_H */
