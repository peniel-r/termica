/*
 * termica - which shell a pane runs, and how to quote a file path for it.
 *
 * Used by drag-and-drop path insertion (IP-004) and `termica doctor`
 * (IP-003). Pure string code: no filesystem access, no allocation.
 *
 * Strict C23.
 */

#ifndef TERMICA_SHELL_PATH_H
#define TERMICA_SHELL_PATH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum ShellKind : uint8_t {
    SHELL_KIND_UNKNOWN = 0,
    SHELL_KIND_PWSH,
    SHELL_KIND_WINDOWS_POWERSHELL,
    SHELL_KIND_CMD,
    SHELL_KIND_BASH,
    SHELL_KIND_ZSH,
    SHELL_KIND_FISH,
    SHELL_KIND_SH,
    SHELL_KIND_WSL
} ShellKind;

/* Classify a program path or Windows command line by its executable's base
 * name: `"C:\Program Files\PowerShell\7\pwsh.exe" -NoLogo` is pwsh.
 * `wsl.exe` and `...\System32\bash.exe` are WSL. */
ShellKind shell_kind_of(const char *program);

/* At most this many paths are inserted from one drop. */
constexpr int SHELL_PATH_MAX_DROP = 64;

typedef enum ShellQuoteResult : uint8_t {
    SHELL_QUOTE_OK = 0,
    SHELL_QUOTE_CONTROL,     /* control, DEL or bidi character: refused    */
    SHELL_QUOTE_UNMAPPABLE,  /* no form of this path exists in that shell  */
    SHELL_QUOTE_TOO_LONG     /* the output buffer is too small             */
} ShellQuoteResult;

/* Quote one path for `kind`. `windows_host` says the path came from Windows,
 * which decides the form for unknown programs, Git Bash and WSL. On success
 * `out` holds the quoted path; otherwise it holds "". */
ShellQuoteResult shell_quote_path(ShellKind kind, bool windows_host,
                                  const char *path, char *out,
                                  size_t capacity);

/* Quote up to SHELL_PATH_MAX_DROP paths, separated by spaces and followed
 * by one space. Paths that cannot be quoted are skipped and counted in
 * *skipped (and the last reason in *reason, when given). Returns the number
 * of paths written; `out` holds "" when it is 0. */
int shell_format_paths(ShellKind kind, bool windows_host,
                       const char *const *paths, int count, char *out,
                       size_t capacity, int *skipped,
                       ShellQuoteResult *reason);

/* The folder holding `path`: C:\a\b.txt -> C:\a, C:\b.txt -> C:\,
 * /a/b -> /a, /b -> /. False when `path` has no folder part or `out` is
 * too small. */
bool shell_path_parent(const char *path, char *out, size_t capacity);

/* Self tests; returns the failure count. */
int shell_path_selftest(void);

#endif /* TERMICA_SHELL_PATH_H */
