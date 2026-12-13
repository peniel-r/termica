/*
 * termica - file path link self tests (IP-104).
 */
#include "pathlink.h"

#include <stdio.h>
#include <string.h>

static int failures;

static void check_path(bool ok, const char *name)
{
    printf("%s  %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok)
        failures++;
}

/* Candidates for a click on the first occurrence of `at` in `line`. */
static int scan(const char *line, const char *at, PathLinkCandidate *out)
{
    const char *hit = strstr(line, at);
    size_t hover = hit ? (size_t)(hit - line) : 0;

    return pathlink_candidates(line, strlen(line), hover, out, PATHLINK_CANDIDATES);
}

static bool has(const PathLinkCandidate *c, int n, const char *path, int line, int column)
{
    for (int i = 0; i < n; i++)
        if (strcmp(c[i].path, path) == 0 && c[i].line == line && c[i].column == column)
            return true;
    return false;
}

int pathlink_selftest(void)
{
    PathLinkCandidate c[PATHLINK_CANDIDATES];
    char out[1024];
    int n;

    failures = 0;

    n = scan("src/main.c:12:5: error: expected ';'", "main", c);
    check_path(n > 0 && strcmp(c[0].path, "src/main.c") == 0 && c[0].line == 12 &&
                   c[0].column == 5,
               "pathlink: compiler form path:line:col: comes first");
    n = scan("see src/app/input.c:42 for details", "input", c);
    check_path(has(c, n, "src/app/input.c", 42, 0), "pathlink: path:line");
    n = scan("C:\\work\\termica\\src\\main.c(120,7): error C2065", "termica", c);
    check_path(n > 0 && strcmp(c[0].path, "C:\\work\\termica\\src\\main.c") == 0 &&
                   c[0].line == 120 && c[0].column == 7,
               "pathlink: MSVC form path(line,col)");
    n = scan("foo.cpp(33): warning", "foo", c);
    check_path(has(c, n, "foo.cpp", 33, 0), "pathlink: MSVC form path(line)");
    n = scan("  File \"C:\\Program Files\\x\\run.py\", line 9, in main", "Files", c);
    check_path(n > 0 && strcmp(c[0].path, "C:\\Program Files\\x\\run.py") == 0 &&
                   c[0].line == 9,
               "pathlink: a quoted Python traceback path with a space");
    n = scan("open C:\\Program Files\\App\\notes.txt now", "notes", c);
    check_path(has(c, n, "C:\\Program Files\\App\\notes.txt now", 0, 0) &&
                   has(c, n, "C:\\Program Files\\App\\notes.txt", 0, 0) &&
                   strlen(c[0].path) >= strlen("C:\\Program Files\\App\\notes.txt"),
               "pathlink: an absolute path may run across spaces, longest first");
    n = scan("open C:\\Program Files\\App\\notes.txt now", "Program", c);
    check_path(has(c, n, "C:\\Program Files\\App\\notes.txt", 0, 0),
               "pathlink: clicking the middle word still finds the spaced path");
    n = scan("modified:   docs/readme.md.", "readme", c);
    check_path(has(c, n, "docs/readme.md", 0, 0), "pathlink: trailing punctuation is dropped");
    n = scan("(see ./tools/run.ps1)", "run", c);
    check_path(has(c, n, "./tools/run.ps1", 0, 0), "pathlink: brackets around a path are dropped");
    n = scan("--config=~/termica.lua", "termica", c);
    check_path(has(c, n, "~/termica.lua", 0, 0), "pathlink: the part after = is a candidate");
    n = scan("visit https://example.com/a.txt", "example", c);
    check_path(!has(c, n, "https://example.com/a.txt", 0, 0),
               "pathlink: URLs are left to the hyperlink detector");
    n = scan("exit code 1234", "1234", c);
    check_path(n == 0, "pathlink: a bare number is not a path");
    n = scan("word other", " other", c);
    check_path(n == 0, "pathlink: a space between plain words is not a path");

    check_path(pathlink_check("\\\\server\\share\\x.txt") == PATHLINK_DENY_NETWORK &&
                   pathlink_check("//server/share") == PATHLINK_DENY_NETWORK &&
                   pathlink_check("\\\\.\\PhysicalDrive0") == PATHLINK_DENY_NETWORK &&
                   pathlink_check("\\\\?\\C:\\x") == PATHLINK_DENY_NETWORK &&
                   pathlink_check("\\??\\C:\\x") == PATHLINK_DENY_NETWORK,
               "pathlink: UNC and device paths are refused");
    check_path(pathlink_check("a\x1b[31mb") == PATHLINK_DENY_CONTROL &&
                   pathlink_check("") == PATHLINK_DENY_EMPTY,
               "pathlink: control characters and empty paths are refused");
    check_path(pathlink_is_executable("C:\\x\\setup.EXE") &&
                   pathlink_is_executable("run.ps1") && pathlink_is_executable("a.b.cmd") &&
                   pathlink_is_executable("evil.exe.") && !pathlink_is_executable("notes.txt") &&
                   !pathlink_is_executable("Makefile") && !pathlink_is_executable("dir.exe\\x.txt"),
               "pathlink: programs and scripts are recognised by extension");

#ifdef _WIN32
    check_path(pathlink_resolve("src/main.c", "C:\\work\\termica", "C:\\Users\\me", out,
                                sizeof out) &&
                   strcmp(out, "C:\\work\\termica\\src\\main.c") == 0,
               "pathlink: a relative path joins the pane's folder");
    check_path(pathlink_resolve("./x.txt", "C:\\work\\", "", out, sizeof out) &&
                   strcmp(out, "C:\\work\\x.txt") == 0,
               "pathlink: ./ is dropped and the separator not doubled");
    check_path(pathlink_resolve("~/termica.lua", "C:\\w", "C:\\Users\\me", out, sizeof out) &&
                   strcmp(out, "C:\\Users\\me\\termica.lua") == 0,
               "pathlink: ~ is the home folder");
    check_path(pathlink_resolve("/temp/a.log", "D:\\src", "", out, sizeof out) &&
                   strcmp(out, "D:\\temp\\a.log") == 0,
               "pathlink: a rooted path uses the folder's drive");
    check_path(!pathlink_resolve("x.txt", "\\\\server\\share", "", out, sizeof out),
               "pathlink: a relative path in a network folder is refused");
#else
    check_path(pathlink_resolve("src/main.c", "/home/me/termica", "/home/me", out,
                                sizeof out) &&
                   strcmp(out, "/home/me/termica/src/main.c") == 0,
               "pathlink: a relative path joins the pane's folder");
    check_path(pathlink_resolve("~/termica.lua", "/w", "/home/me", out, sizeof out) &&
                   strcmp(out, "/home/me/termica.lua") == 0,
               "pathlink: ~ is the home folder");
#endif
    check_path(!pathlink_resolve("x.txt", "", "", out, sizeof out),
               "pathlink: a relative path with no known folder is not resolved");

    {
        const char tmpl[3][256] = { "code", "--goto", "{path}:{line}:{column}" };
        char argv[4][PATHLINK_PATH_MAX + 64];
        int count = pathlink_expand_argv(tmpl, 3, "C:\\a b\\x.c", 12, 0, argv, 4);

        check_path(count == 3 && strcmp(argv[2], "C:\\a b\\x.c:12:1") == 0 &&
                       strcmp(argv[0], "code") == 0,
                   "pathlink: the editor template fills path, line and column");
    }
    return failures;
}
