/* Self-test coverage for transactional reload and targeted configuration edits. */
#include "cava.h"
#include "config_watch.h"
#include "settings.h"
#include "statusbar.h"

#include <stdio.h>
#include <string.h>

static void config_check(bool condition, const char *description, int *failures)
{
    if (!condition) {
        printf("FAIL: %s\n", description);
        (*failures)++;
    }
}

int config_test(void)
{
    Settings settings;
    Settings ligatures;
    Statusbar statusbar;
    unsigned diff;
    bool changed;
    int failures = 0;
    char error[256], out[4096], quoted[128];
    const char *text;

    settings_default(&settings);
    config_check(settings.statusbar && !settings.top_bar,
                 "bottom visible and top hidden by default", &failures);
    config_check(settings.osc52 == SETTINGS_OSC52_DENY &&
                 settings.notifications == SETTINGS_OSC52_DENY &&
                 settings.scrollback_lines == SETTINGS_SCROLLBACK_DEFAULT &&
                 settings.ligatures,
                 "secure policies, ligatures and scrollback default", &failures);
    settings_default(&ligatures);
    text = "[font]\nligatures = false\n";
    config_check(settings_reload_text(&ligatures, text, strlen(text), &diff,
                                      error, sizeof error) &&
                 diff == SETTINGS_DIFF_LIGATURES && !ligatures.ligatures,
                 "font ligatures can be disabled", &failures);
    text = "[font]\nligatures = \"yes\"\n";
    config_check(!settings_reload_text(&ligatures, text, strlen(text), &diff,
                                       error, sizeof error) &&
                 !ligatures.ligatures,
                 "ligatures require a boolean", &failures);
    text = "[font]\nsize = 15\n[colors]\nscheme = \"light\"\n"
           "[terminal]\nscrollback_lines = 42\n";
    config_check(settings_reload_text(&settings, text, strlen(text), &diff,
                                      error, sizeof error) &&
                 diff == (SETTINGS_DIFF_FONT | SETTINGS_DIFF_COLORS |
                          SETTINGS_DIFF_TERMINAL) &&
                 settings.point_size == 15.0f && settings.scrollback_lines == 42,
                 "reload reports effective font, color and terminal changes", &failures);
    config_check(settings_reload_text(&settings, text, strlen(text), &diff,
                                      error, sizeof error) && diff == 0,
                 "unchanged reload has empty diff", &failures);
    text = "[font]\nsize = 18\n[terminal]\nscrollback_lines = -1\n";
    config_check(!settings_reload_text(&settings, text, strlen(text), &diff,
                                       error, sizeof error) &&
                 settings.point_size == 15.0f && settings.scrollback_lines == 42 &&
                 error[0] != '\0',
                 "invalid value rejects whole settings reload", &failures);
    text = "[font]\nsize = 12\n[terminal]\nosc52 = \"bad\"\n";
    config_check(!settings_reload_text(&settings, text, strlen(text), &diff,
                                       error, sizeof error) && settings.point_size == 15.0f,
                 "invalid policy leaves old settings", &failures);
    text = "[font\nsize = 12\n";
    config_check(!settings_reload_text(&settings, text, strlen(text), &diff,
                                       error, sizeof error) && settings.point_size == 15.0f,
                 "malformed reload leaves old settings", &failures);
    text = "# empty and unknown settings are valid\n[future]\nfoo = 1\n";
    config_check(settings_reload_text(&settings, text, strlen(text), &diff,
                                      error, sizeof error) &&
                 settings.point_size == 11.0f &&
                 settings.scrollback_lines == SETTINGS_SCROLLBACK_DEFAULT,
                 "valid unknown-only reload restores defaults", &failures);
    text = "[terminal]\nscrollback_lines = 1000001\n";
    config_check(!settings_reload_text(&settings, text, strlen(text), &diff,
                                       error, sizeof error),
                 "scrollback upper bound enforced", &failures);
    text = "[terminal]\ncursor_shape = \"underscore\"\n";
    config_check(settings_reload_text(&settings, text, strlen(text), &diff,
                                      error, sizeof error) &&
                 (diff & SETTINGS_DIFF_TERMINAL) != 0 &&
                 settings.cursor_shape == SETTINGS_CURSOR_UNDERLINE,
                 "underscore cursor shape reloads", &failures);
    settings_format(&settings, out, sizeof out);
    config_check(strstr(out, "cursor_shape = \"underline\"") != NULL,
                 "cursor shape formats canonically", &failures);
    text = "[terminal]\ncursor_shape = \"triangle\"\n";
    config_check(!settings_reload_text(&settings, text, strlen(text), &diff,
                                       error, sizeof error) &&
                 settings.cursor_shape == SETTINGS_CURSOR_UNDERLINE,
                 "unknown cursor shape is refused transactionally", &failures);
    settings.scrollback_lines = SETTINGS_SCROLLBACK_MAX;
    settings_format(&settings, out, sizeof out);
    config_check(strstr(out, "scrollback_lines = 1000000") != NULL,
                 "scrollback formats", &failures);
    settings.ligatures = false;
    settings_format(&settings, out, sizeof out);
    config_check(strstr(out, "ligatures = false") != NULL,
                 "disabled ligatures format", &failures);
    text = "[window]\nbackdrop = \"glass\"\n";
    config_check(settings_reload_text(&settings, text, strlen(text), &diff,
                                      error, sizeof error) &&
                 (diff & SETTINGS_DIFF_WINDOW) != 0 && settings.backdrop == 4,
                 "glass backdrop live reload reports window diff", &failures);
    settings_format(&settings, out, sizeof out);
    config_check(strstr(out, "backdrop = \"glass\"") != NULL,
                 "glass backdrop formats canonically", &failures);
    text = "[window]\nbackdrop = \"glass_dark\"\n";
    config_check(settings_reload_text(&settings, text, strlen(text), &diff,
                                      error, sizeof error) &&
                 (diff & SETTINGS_DIFF_WINDOW) != 0 && settings.backdrop == 5,
                 "glass_dark backdrop live reload reports window diff", &failures);
    settings_format(&settings, out, sizeof out);
    config_check(strstr(out, "backdrop = \"glass_dark\"") != NULL,
                 "glass_dark backdrop formats canonically", &failures);
    text = "[window]\nstatusbar = false\ntop_bar = true\n";
    config_check(settings_reload_text(&settings, text, strlen(text), &diff,
                                      error, sizeof error) &&
                 (diff & SETTINGS_DIFF_WINDOW) != 0 &&
                 !settings.statusbar && settings.top_bar,
                 "independent fixed bar visibility reloads cleanly", &failures);
    settings_format(&settings, out, sizeof out);
    config_check(strstr(out, "statusbar = false") != NULL &&
                 strstr(out, "top_bar = true") != NULL,
                 "both bar visibility settings format canonically", &failures);
    text = "[window]\ntop_bar = 'yes'\n";
    config_check(!settings_reload_text(&settings, text, strlen(text), &diff,
                                       error, sizeof error) && settings.top_bar,
                 "nonboolean top bar visibility is refused transactionally", &failures);
    text = "[window]\ntab_bar = false\n";
    config_check(settings_reload_text(&settings, text, strlen(text), &diff,
                                      error, sizeof error) && !settings.tab_bar &&
                 (diff & SETTINGS_DIFF_WINDOW),
                 "tab visibility reload triggers a window layout update", &failures);
    settings_format(&settings, out, sizeof out);
    config_check(strstr(out, "tab_bar = false") != NULL,
                 "tab visibility exports as a boolean", &failures);
    text = "[window]\ntab_bar = 'no'\n";
    config_check(!settings_reload_text(&settings, text, strlen(text), &diff,
                                       error, sizeof error) && !settings.tab_bar,
                 "invalid tab visibility preserves live configuration", &failures);

    statusbar_default(&statusbar);
    text = "[font]\nsize = 16\n[directory]\ntruncation_length = 2\n";
    config_check(statusbar_reload_text(&statusbar, text, strlen(text), &changed,
                                       error, sizeof error) && changed &&
                 statusbar.point_size == 16.0f,
                 "statusbar reload reports changes", &failures);
    text = "[font]\nsize = 12\n[directory]\ntruncation_length = -1\n";
    config_check(!statusbar_reload_text(&statusbar, text, strlen(text), &changed,
                                        error, sizeof error) &&
                 statusbar.point_size == 16.0f,
                 "invalid statusbar reload is transactional", &failures);
    text = "# blank\n";
    config_check(statusbar_reload_text(&statusbar, text, strlen(text), &changed,
                                       error, sizeof error) && changed &&
                 statusbar.point_size == 11.0f,
                 "empty statusbar reload restores defaults", &failures);

    text = "height = 999\n"
           "format = \"$image.logo $directory\"\n"
           "right_format = \"$image.banner $time\"\n"
           "[image.logo]\n"
           "path = 'assets/icons/termica-16.png'\n"
           "height = 16\n"
           "scale_mode = \"nearest\"\n"
           "[image.banner]\n"
           "path = 'banner.svg'\n"
           "height = 200\n"
           "width = 9999\n";
    config_check(statusbar_reload_text(&statusbar, text, strlen(text), &changed,
                                       error, sizeof error) && changed &&
                 statusbar.height == STATUSBAR_HEIGHT_MAX &&
                 statusbar.image_count == 2 &&
                 strcmp(statusbar.images[0].name, "logo") == 0 &&
                 statusbar.images[0].height == 16 &&
                 statusbar.images[0].scale_mode == STATUSBAR_SCALE_NEAREST &&
                 strcmp(statusbar.images[1].name, "banner") == 0 &&
                 statusbar.images[1].height == STATUSBAR_HEIGHT_MAX &&
                 statusbar.images[1].width == STATUSBAR_IMAGE_WIDTH_MAX,
                 "statusbar height and named image modules parse and clamp to max",
                 &failures);
    {
        StatusbarState st;
        StatusbarRun runs[16];
        char line[256];
        int count;

        memset(&st, 0, sizeof st);
        st.directory.value = "termica";
        count = statusbar_render(&statusbar, &st, statusbar.format,
                                 line, sizeof line, runs, 16);
        config_check(count >= 2 && runs[0].image_index == 0 &&
                     runs[1].image_index == -1,
                     "$image.<name> emits an inline image run before text",
                     &failures);
    }
    text = "height = -5\n";
    config_check(!statusbar_reload_text(&statusbar, text, strlen(text), &changed,
                                        error, sizeof error),
                 "negative statusbar height is refused", &failures);

    statusbar_default(&statusbar);
    config_check(!statusbar_uses_module(&statusbar, STATUSBAR_CAVA),
                 "default statusbar does not activate cava", &failures);
    text = "center_format = \"$cava\"\n"
           "[cava]\n"
           "bars = 16\n"
           "framerate = 60\n"
           "hide_when_silent = true\n"
           "bar_chars = \"_.oO\"\n"
           "cava_path = \"/usr/bin/cava\"\n";
    config_check(statusbar_reload_text(&statusbar, text, strlen(text), &changed,
                                       error, sizeof error) &&
                 statusbar_uses_module(&statusbar, STATUSBAR_CAVA) &&
                 statusbar.modules[STATUSBAR_CAVA].bars == 16 &&
                 statusbar.modules[STATUSBAR_CAVA].framerate == 60 &&
                 statusbar.modules[STATUSBAR_CAVA].hide_when_silent &&
                 statusbar_cava_glyph_count(&statusbar) == 4 &&
                 strcmp(statusbar.modules[STATUSBAR_CAVA].cava_path, "/usr/bin/cava") == 0,
                 "[cava] module parses and activates on $cava", &failures);
    {
        uint8_t levels[8];
        char bars_out[64];
        StatusbarState st;
        StatusbarRun runs[8];
        char line[128];
        int n = cava_parse_frame("0;1;2;3;9;", 10, 3, levels, 8);
        int run_count;

        config_check(n == 5 && levels[0] == 0 && levels[1] == 1 &&
                     levels[2] == 2 && levels[3] == 3 && levels[4] == 3,
                     "cava_parse_frame parses and clamps raw ASCII frames",
                     &failures);
        statusbar_cava_format_bars(&statusbar, levels, n, bars_out, sizeof bars_out);
        config_check(strcmp(bars_out, "_.oOO") == 0,
                     "statusbar_cava_format_bars maps levels to bar_chars",
                     &failures);
        memset(&st, 0, sizeof st);
        st.cava.value = bars_out;
        run_count = statusbar_render(&statusbar, &st, "$cava", line, sizeof line,
                                     runs, 8);
        config_check(run_count == 1 && strcmp(line, "_.oOO") == 0,
                     "$cava renders formatted equalizer bars", &failures);
    }
    text = "[cava]\nbars = 999\n";
    config_check(!statusbar_reload_text(&statusbar, text, strlen(text), &changed,
                                        error, sizeof error),
                 "out-of-range [cava] bars is refused on reload", &failures);

    text = "# header\r\n[window]\r\n  opacity = 0.8   # keep this\r\n"
           "backdrop = \"mica\" # and this\r\n[font]\r\nsize = 11\r\n";
    config_check(config_update_text(text, strlen(text), "window", "backdrop", "\"glass\"",
                                    out, sizeof out) &&
                 strstr(out, "backdrop = \"glass\" # and this") != NULL,
                 "string value updated in place", &failures);
    config_check(config_update_text("[window]\nbackdrop = 'mica'\n", 27,
                                    "window", "backdrop", "\"glass_dark\"",
                                    out, sizeof out) &&
                 strcmp(out, "[window]\nbackdrop = \"glass_dark\"\n") == 0,
                 "single-quoted string value updated in place", &failures);
    config_check(config_update_text("[font]\nface = \"\"\n", 17,
                                    "font", "face", "\"Lilex\"",
                                    out, sizeof out) &&
                 strcmp(out, "[font]\nface = \"Lilex\"\n") == 0,
                 "empty string value updated in place", &failures);
    config_check(config_update_text(text, strlen(text), "window", "opacity", "0.5",
                                    out, sizeof out) &&
                 strcmp(out, "# header\r\n[window]\r\n  opacity = 0.5   # keep this\r\n"
                             "backdrop = \"mica\" # and this\r\n[font]\r\nsize = 11\r\n") == 0,
                 "targeted edit preserves comments, whitespace and CRLF", &failures);
    config_check(config_update_text(text, strlen(text), "window", "title_bar", "false",
                                    out, sizeof out) &&
                 strstr(out, "title_bar = false\r\n[font]") != NULL &&
                 strstr(out, "# keep this") != NULL,
                 "missing key inserted in existing section", &failures);
    text = "# leave intact\n[font]\nsize = 11\n";
    config_check(config_update_text(text, strlen(text), "window", "backdrop", "\"mica\"",
                                    out, sizeof out) &&
                 strstr(out, "# leave intact\n[font]\nsize = 11\n[window]\nbackdrop = \"mica\"\n") != NULL,
                 "missing section appended without canonical rewrite", &failures);
    text = "window = { opacity = 0.8 }\n";
    config_check(config_update_text(text, strlen(text), "window", "opacity", "0.5",
                                    out, sizeof out) &&
                 strcmp(out, "window = { opacity = 0.5 }\n") == 0,
                 "inline table value changed in place", &failures);
    config_check(config_update_text(text, strlen(text), "window", "title_bar", "false",
                                    out, sizeof out) &&
                 strstr(out, "title_bar = false") != NULL,
                 "missing key inserted in inline table", &failures);
    text = "window.opacity = 0.8 # comment\n[font]\nsize = 11\n";
    config_check(config_update_text(text, strlen(text), "window", "opacity", "0.5",
                                    out, sizeof out) &&
                 strstr(out, "window.opacity = 0.5 # comment") != NULL,
                 "dotted key changed in place", &failures);
    config_check(config_update_text(text, strlen(text), "window", "title_bar", "false",
                                    out, sizeof out) &&
                 strstr(out, "\"window\".title_bar = false\n[font]") != NULL,
                 "missing dotted key inserted before tables", &failures);
    text = "[\"win\\u0064ow\"] # quoted header\nother = 1\n[font]\nsize = 11\n";
    config_check(config_update_text(text, strlen(text), "window", "opacity", "0.5",
                                    out, sizeof out) &&
                 strstr(out, "opacity = 0.5\n[font]") != NULL &&
                 strstr(out, "# quoted header") != NULL,
                 "escaped table header receives new key", &failures);
    text = "[window]\nopacity = 0.8 # keep\n[font]\nfallback = [\n  \"# inside\",\n]\n";
    config_check(config_update_text(text, strlen(text), "window", "opacity", "0.5",
                                    out, sizeof out) &&
                 strstr(out, "opacity = 0.5 # keep") != NULL &&
                 strstr(out, "\"# inside\"") != NULL,
                 "multiline value and comment remain intact", &failures);
    config_check(config_quote_string("a\"b\\c\n", quoted, sizeof quoted) &&
                 strcmp(quoted, "\"a\\\"b\\\\c\\u000A\"") == 0,
                 "TOML string quoting", &failures);
    if (failures) printf("config tests: %d failure(s)\n", failures);
    return failures;
}
