/*
 * termica - shell classification and drop-path quoting self tests (IP-004).
 */
#include "shell_path.h"

#include <stdio.h>
#include <string.h>

static int failures;

static void check_shell(bool ok, const char *description)
{
    printf("%s  %s\n", ok ? "PASS" : "FAIL", description);
    if (!ok)
        failures++;
}

/* Quote `path` and compare with `want` ("" when it must be refused). */
static bool quoted_as(ShellKind kind, bool windows, const char *path,
                      const char *want, ShellQuoteResult result)
{
    char out[512];

    return shell_quote_path(kind, windows, path, out, sizeof out) == result &&
           strcmp(out, want) == 0;
}

static void test_kind(void)
{
    check_shell(shell_kind_of("\"C:\\Program Files\\PowerShell\\7\\pwsh.exe\""
                              " -NoLogo") == SHELL_KIND_PWSH,
                "shell: a quoted pwsh command line is pwsh");
    check_shell(shell_kind_of("C:\\Program Files\\PowerShell\\7\\pwsh.exe "
                              "-NoLogo") == SHELL_KIND_PWSH,
                "shell: an unquoted path with spaces is cut after .exe");
    check_shell(shell_kind_of("C:\\WINDOWS\\System32\\WindowsPowerShell\\v1.0"
                              "\\PowerShell.EXE") ==
                    SHELL_KIND_WINDOWS_POWERSHELL,
                "shell: Windows PowerShell matches regardless of case");
    check_shell(shell_kind_of("C:\\Windows\\system32\\cmd.exe") ==
                    SHELL_KIND_CMD,
                "shell: cmd.exe is cmd");
    check_shell(shell_kind_of("/bin/bash") == SHELL_KIND_BASH &&
                    shell_kind_of("/usr/bin/zsh") == SHELL_KIND_ZSH &&
                    shell_kind_of("fish") == SHELL_KIND_FISH &&
                    shell_kind_of("/bin/sh") == SHELL_KIND_SH,
                "shell: POSIX shells are classified by base name");
    check_shell(shell_kind_of("wsl.exe -d Ubuntu") == SHELL_KIND_WSL,
                "shell: wsl.exe with arguments is WSL");
    check_shell(shell_kind_of("C:\\Windows\\System32\\bash.exe") ==
                        SHELL_KIND_WSL &&
                    shell_kind_of("C:\\Program Files\\Git\\bin\\bash.exe") ==
                        SHELL_KIND_BASH,
                "shell: System32 bash is WSL, Git's bash is bash");
    check_shell(shell_kind_of("/usr/bin/bashful") == SHELL_KIND_UNKNOWN &&
                    shell_kind_of("") == SHELL_KIND_UNKNOWN &&
                    shell_kind_of(nullptr) == SHELL_KIND_UNKNOWN,
                "shell: other programs are unknown");
}

static void test_quote(void)
{
    check_shell(quoted_as(SHELL_KIND_PWSH, true, "C:\\a b\\it's $x.txt",
                          "'C:\\a b\\it''s $x.txt'", SHELL_QUOTE_OK),
                "quote: PowerShell doubles single quotes and keeps $ literal");
    check_shell(quoted_as(SHELL_KIND_WINDOWS_POWERSHELL, true,
                          "C:\\x\xE2\x80\x99y",
                          "'C:\\x\xE2\x80\x99\xE2\x80\x99y'", SHELL_QUOTE_OK),
                "quote: PowerShell doubles typographic quotes too");
    check_shell(quoted_as(SHELL_KIND_CMD, true, "C:\\a b\\x.txt",
                          "\"C:\\a b\\x.txt\"", SHELL_QUOTE_OK),
                "quote: cmd wraps the path in double quotes");
    check_shell(quoted_as(SHELL_KIND_UNKNOWN, true, "C:\\x",
                          "\"C:\\x\"", SHELL_QUOTE_OK) &&
                    quoted_as(SHELL_KIND_UNKNOWN, false, "/x y",
                              "'/x y'", SHELL_QUOTE_OK),
                "quote: unknown programs use the host's native form");
    check_shell(quoted_as(SHELL_KIND_CMD, false, "/odd\"name", "",
                          SHELL_QUOTE_UNMAPPABLE),
                "quote: cmd refuses a double quote it cannot escape");
    check_shell(quoted_as(SHELL_KIND_BASH, false, "/tmp/it's here",
                          "'/tmp/it'\\''s here'", SHELL_QUOTE_OK),
                "quote: POSIX shells close and escape single quotes");
    check_shell(quoted_as(SHELL_KIND_FISH, false, "/a\\b/it's",
                          "'/a\\\\b/it\\'s'", SHELL_QUOTE_OK),
                "quote: fish escapes backslash and quote");
    check_shell(quoted_as(SHELL_KIND_BASH, true, "C:\\Program Files\\x",
                          "'C:/Program Files/x'", SHELL_QUOTE_OK),
                "quote: Git Bash on Windows gets forward slashes");
    check_shell(quoted_as(SHELL_KIND_ZSH, false, "/m\xC3\xBCsica/\xE6\x97\xA5",
                          "'/m\xC3\xBCsica/\xE6\x97\xA5'", SHELL_QUOTE_OK),
                "quote: non-ASCII names pass through unchanged");
}

static void test_wsl(void)
{
    check_shell(quoted_as(SHELL_KIND_WSL, true, "C:\\Users\\Pat\\a b.txt",
                          "'/mnt/c/Users/Pat/a b.txt'", SHELL_QUOTE_OK),
                "wsl: a drive path maps to /mnt/<drive>");
    check_shell(quoted_as(SHELL_KIND_WSL, true, "\\\\?\\D:\\x",
                          "'/mnt/d/x'", SHELL_QUOTE_OK),
                "wsl: the long-path prefix is dropped");
    check_shell(quoted_as(SHELL_KIND_WSL, true,
                          "\\\\wsl.localhost\\Ubuntu\\home\\pat\\it's",
                          "'/home/pat/it'\\''s'", SHELL_QUOTE_OK) &&
                    quoted_as(SHELL_KIND_WSL, true, "\\\\wsl$\\Debian",
                              "'/'", SHELL_QUOTE_OK),
                "wsl: \\\\wsl$ and \\\\wsl.localhost paths map to Linux paths");
    check_shell(quoted_as(SHELL_KIND_WSL, true, "\\\\server\\share\\x", "",
                          SHELL_QUOTE_UNMAPPABLE),
                "wsl: other network paths are refused");
}

static void test_refusals(void)
{
    char small[8];

    check_shell(quoted_as(SHELL_KIND_BASH, false, "/tmp/a\nrm -rf ~", "",
                          SHELL_QUOTE_CONTROL) &&
                    quoted_as(SHELL_KIND_PWSH, true, "C:\\a\x1b[31m", "",
                              SHELL_QUOTE_CONTROL),
                "refuse: newlines and escapes are never inserted");
    check_shell(quoted_as(SHELL_KIND_PWSH, true,
                          "C:\\safe\xE2\x80\xAEtxt.exe", "",
                          SHELL_QUOTE_CONTROL),
                "refuse: bidi overrides are never inserted");
    check_shell(shell_quote_path(SHELL_KIND_BASH, false, "/a/long/path",
                                 small, sizeof small) ==
                        SHELL_QUOTE_TOO_LONG &&
                    small[0] == '\0',
                "refuse: a short buffer gives TOO_LONG and an empty result");
}

static void test_format(void)
{
    const char *paths[] = { "C:\\a b", "C:\\bad\x07", "D:\\c" };
    const char *many[SHELL_PATH_MAX_DROP + 3];
    char out[2048];
    char tiny[24];
    int skipped = -1;
    ShellQuoteResult reason = SHELL_QUOTE_OK;
    int written;

    written = shell_format_paths(SHELL_KIND_PWSH, true, paths, 3, out,
                                 sizeof out, &skipped, &reason);
    check_shell(written == 2 && skipped == 1 &&
                    reason == SHELL_QUOTE_CONTROL &&
                    strcmp(out, "'C:\\a b' 'D:\\c' ") == 0,
                "format: paths are joined with spaces; bad ones are skipped");

    for (int i = 0; i < SHELL_PATH_MAX_DROP + 3; i++)
        many[i] = "/x";
    written = shell_format_paths(SHELL_KIND_BASH, false, many,
                                 SHELL_PATH_MAX_DROP + 3, out, sizeof out,
                                 &skipped, &reason);
    check_shell(written == SHELL_PATH_MAX_DROP && skipped == 3 &&
                    reason == SHELL_QUOTE_TOO_LONG,
                "format: at most 64 paths are inserted from one drop");

    written = shell_format_paths(SHELL_KIND_BASH, false, many, 5, tiny,
                                 sizeof tiny, &skipped, &reason);
    check_shell(written == 4 && skipped == 1 &&
                    strcmp(tiny, "'/x' '/x' '/x' '/x' ") == 0,
                "format: paths that do not fit are skipped, not cut");

    written = shell_format_paths(SHELL_KIND_BASH, false, paths + 1, 1, out,
                                 sizeof out, &skipped, &reason);
    check_shell(written == 0 && out[0] == '\0' && skipped == 1,
                "format: nothing usable gives an empty string");
}

static void test_parent(void)
{
    char out[64];

    check_shell(shell_path_parent("C:\\a b\\x.txt", out, sizeof out) &&
                    strcmp(out, "C:\\a b") == 0,
                "parent: a file's folder on Windows");
    check_shell(shell_path_parent("C:\\x.txt", out, sizeof out) &&
                    strcmp(out, "C:\\") == 0 &&
                    shell_path_parent("/x", out, sizeof out) &&
                    strcmp(out, "/") == 0,
                "parent: a file at a root keeps the root separator");
    check_shell(shell_path_parent("/home/pat/src", out, sizeof out) &&
                    strcmp(out, "/home/pat") == 0,
                "parent: a POSIX folder's parent");
    check_shell(!shell_path_parent("name", out, sizeof out) &&
                    !shell_path_parent("/a/b", out, 2),
                "parent: no folder part or no room is refused");
}

int shell_path_selftest(void)
{
    failures = 0;
    test_parent();
    test_kind();
    test_quote();
    test_wsl();
    test_refusals();
    test_format();
    return failures;
}
