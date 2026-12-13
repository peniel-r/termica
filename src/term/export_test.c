/*
 * termica - scrollback export self tests (IP-008).
 */
#include "export.h"

#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

static void check_export(bool ok, const char *name)
{
    printf("%s  %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok)
        failures++;
}

/* The shape libghostty's formatter emits: a palette style block, one block
 * div, inline divs for styled runs, escaped text. */
static const char fragment[] =
    "<style>:root{--vt-palette-0: #1d1f21;--vt-palette-1: #cc6666;"
    "--vt-palette-12: #7aa6da;}</style>"
    "<div style=\"font-family: monospace; white-space: pre;\">line-one\n"
    "<div style=\"display: inline;color: var(--vt-palette-1);\">red</div> "
    "<div style=\"display: inline;text-decoration-line: underline;"
    "font-weight: bold;\">bold&lt;&amp;&gt;</div> &#20013; "
    "<div style=\"display: inline;color: rgb(1, 2, 3);\">rgb</div> "
    "a { color: var(--vt-palette-1); }</div>";

static size_t header_value(const char *data, const char *key)
{
    const char *p = strstr(data, key);
    return p ? (size_t)strtoull(p + strlen(key), NULL, 10) : (size_t)-1;
}

static bool read_file(const char *path, char *out, size_t cap)
{
    size_t length = 0;
    void *data = SDL_LoadFile(path, &length);
    bool ok = data && length < cap;

    if (ok) {
        memcpy(out, data, length);
        out[length] = '\0';
    }
    SDL_free(data);
    return ok;
}

static void test_html(void)
{
    ExportStyle style = {
        .title = "build <log> & \"more\"",
        .font_family = "JetBrains Mono'; } body {",
        .foreground = { 0xc5, 0xc8, 0xc6 },
        .background = { 0x1d, 0x1f, 0x21 },
    };
    size_t block_length = 0, page_length = 0;
    char *block = export_html_block(fragment, sizeof fragment - 1, &style,
                                    &block_length);
    char *page = block ? export_html_page(block, block_length, &style,
                                          &page_length) : NULL;

    check_export(block && block_length == strlen(block) &&
                     strncmp(block, "<pre style=\"", 12) == 0 &&
                     strstr(block, "</pre>") == block + block_length - 6,
                 "export: the HTML block is one <pre> element");
    check_export(block && !strstr(block, "<style>") && !strstr(block, "<div") &&
                     !strstr(block, "</div>"),
                 "export: the palette style and block divs are gone");
    check_export(block && strstr(block, "<span style=\"color: #cc6666;\">red</span>") &&
                     strstr(block, "color: rgb(1, 2, 3);\">rgb</span>"),
                 "export: palette colours become hex values in spans");
    check_export(block && strstr(block, "a { color: var(--vt-palette-1); }"),
                 "export: text that looks like a palette variable is kept");
    check_export(block && strstr(block, "underline;font-weight: bold;\">bold&lt;&amp;&gt;</span>") &&
                     strstr(block, "&#20013;"),
                 "export: escapes, bold, underline and wide characters survive");
    check_export(block && strstr(block, "font-family:'JetBrains Mono  body ',monospace;") &&
                     strstr(block, "color:#c5c8c6;background-color:#1d1f21;"),
                 "export: the block carries the font and colours, quoted safely");
    check_export(page && strncmp(page, "<!DOCTYPE html>\n", 16) == 0 &&
                     strstr(page, "<meta charset=\"utf-8\">") &&
                     strstr(page, "<title>build &lt;log&gt; &amp; &quot;more&quot;</title>") &&
                     strstr(page, block) && page_length == strlen(page),
                 "export: the page is complete, UTF-8 and escapes its title");

    {
        size_t n = 0;
        char *empty = export_html_block("", 0, NULL, &n);
        check_export(empty && strcmp(empty, "<pre style=\"margin:0;padding:12px;"
                                            "white-space:pre;font-family:monospace;\"></pre>") == 0,
                     "export: an empty fragment gives an empty block");
        free(empty);
    }

    {
        size_t cf_length = 0;
        char *cf = block ? export_cf_html(block, block_length, &cf_length) : NULL;
        size_t start_html = cf ? header_value(cf, "StartHTML:") : 0;
        size_t end_html = cf ? header_value(cf, "EndHTML:") : 0;
        size_t start_fragment = cf ? header_value(cf, "StartFragment:") : 0;
        size_t end_fragment = cf ? header_value(cf, "EndFragment:") : 0;

        check_export(cf && strncmp(cf, "Version:0.9\r\n", 13) == 0 &&
                         end_html == cf_length && start_html < start_fragment &&
                         strncmp(cf + start_html, "<html>", 6) == 0 &&
                         end_fragment - start_fragment == block_length &&
                         memcmp(cf + start_fragment, block, block_length) == 0 &&
                         strncmp(cf + end_fragment, "<!--EndFragment-->", 18) == 0,
                     "export: the CF_HTML header offsets point at the page and block");
        free(cf);
    }
    free(page);
    free(block);
}

static void test_paths(void)
{
    char name[64];
    char *p;

    check_export(export_format_for_path("C:\\logs\\out.html", EXPORT_FILTER_TEXT) == EXPORT_FORMAT_HTML &&
                     export_format_for_path("out.HTM", EXPORT_FILTER_TEXT) == EXPORT_FORMAT_HTML &&
                     export_format_for_path("out.log", EXPORT_FILTER_HTML) == EXPORT_FORMAT_TEXT &&
                     export_format_for_path("C:\\a.b\\out", EXPORT_FILTER_HTML) == EXPORT_FORMAT_HTML &&
                     export_format_for_path("out", -1) == EXPORT_FORMAT_TEXT,
                 "export: the name's extension wins, else the chosen filter");

    p = export_path_with_extension("C:\\a.b\\out", EXPORT_FORMAT_HTML);
    check_export(p && strcmp(p, "C:\\a.b\\out.html") == 0,
                 "export: a name without an extension gets the format's");
    free(p);
    p = export_path_with_extension("out.", EXPORT_FORMAT_TEXT);
    check_export(p && strcmp(p, "out.txt") == 0,
                 "export: a name ending in a dot is completed, not doubled");
    free(p);
    p = export_path_with_extension("out.log", EXPORT_FORMAT_HTML);
    check_export(p && strcmp(p, "out.log") == 0,
                 "export: an extension the user typed is kept");
    free(p);

    export_default_name(name, sizeof name, 2026, 12, 3, 9, 5, 7);
    check_export(strcmp(name, "termica-20261203-090507") == 0 &&
                     export_format_for_path(name, EXPORT_FILTER_HTML) == EXPORT_FORMAT_HTML &&
                     export_format_for_path(name, EXPORT_FILTER_TEXT) == EXPORT_FORMAT_TEXT,
                 "export: the suggested name has no extension, so the filter decides");

    check_export(export_count_lines("a\nb\n", 4) == 2 &&
                     export_count_lines("a\nb", 3) == 2 &&
                     export_count_lines("", 0) == 0,
                 "export: line count includes an unterminated last line");
}

static void test_write(void)
{
    unsigned long long stamp = (unsigned long long)SDL_GetTicksNS();
    char path[128], bad[160], tmp[160], content[64], error[256];
    bool first, second;

    /* Relative names in the working folder, as the other self tests use. */
    snprintf(path, sizeof path, "termica-export-test-%llu.txt", stamp);
    snprintf(bad, sizeof bad, "termica-no-such-folder-%llu/export-test.txt", stamp);
    snprintf(tmp, sizeof tmp, "%s.termica-tmp", path);

    first = export_write_file(path, "first", 5, error, sizeof error);
    second = export_write_file(path, "second\n", 7, error, sizeof error);
    check_export(first && second && read_file(path, content, sizeof content) &&
                     strcmp(content, "second\n") == 0 &&
                     !SDL_GetPathInfo(tmp, NULL),
                 "export: a save replaces the file and leaves no temporary");
    check_export(!export_write_file(bad, "x", 1, error, sizeof error) &&
                     error[0] != '\0' && !SDL_GetPathInfo(bad, NULL),
                 "export: a failed save reports why and writes nothing");
    SDL_RemovePath(path);
}
int export_selftest(void)
{
    failures = 0;
    test_html();
    test_paths();
    test_write();
    return failures;
}
