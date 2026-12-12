/*
 * termica - `termica doctor` (IP-003).
 *
 * One command that reports what Termica would see at startup: the
 * configuration files and whether they parse, the PTY transport, the shell
 * and its integration, the font, the backdrop, and the clipboard,
 * notification and IPC policies. The report is meant to be pasted into an
 * issue, so the home directory, user name and host name are replaced and
 * no environment value is printed.
 *
 * The formatting, redaction and classification helpers are pure so the
 * self test covers them; the probes in doctor.c read the real system.
 *
 * Strict C23.
 */

#ifndef TERMICA_DOCTOR_H
#define TERMICA_DOCTOR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum DoctorLevel : uint8_t {
    DOCTOR_OK = 0,
    DOCTOR_INFO,
    DOCTOR_WARN,
    DOCTOR_FAIL,
    DOCTOR_LEVEL_COUNT
} DoctorLevel;

constexpr int DOCTOR_REDACT_MAX    = 6;
constexpr int DOCTOR_REDACT_NEEDLE = 512;
constexpr int DOCTOR_REDACT_LABEL  = 16;
/* Needles shorter than this are not replaced: a two-letter user name would
 * otherwise blank out unrelated words. */
constexpr size_t DOCTOR_REDACT_MIN = 3;

/* Private strings to hide from the report, each with its replacement.
 * Matching ignores ASCII case and treats '/' and '\\' as equal, so a home
 * directory is found whichever separator a path was built with. */
typedef struct DoctorRedactions {
    char needle[DOCTOR_REDACT_MAX][DOCTOR_REDACT_NEEDLE];
    char label[DOCTOR_REDACT_MAX][DOCTOR_REDACT_LABEL];
    int  count;
} DoctorRedactions;

/* Add a needle; longer needles are applied first. False when it is too
 * short, too long, or the table is full. */
bool doctor_redact_add(DoctorRedactions *redactions, const char *needle,
                       const char *label);

/* Copy `in` to `out` with every needle replaced and C0 controls, DEL and
 * bidi controls removed, so a value from the system cannot reshape the
 * report. Always NUL-terminates; output is cut on a UTF-8 boundary. */
void doctor_redact(const DoctorRedactions *redactions, const char *in,
                   char *out, size_t capacity);

/* An append-only report: one line per finding plus free-form text. */
typedef struct DoctorReport {
    char                   *text;
    size_t                  length;
    size_t                  capacity;
    int                     counts[DOCTOR_LEVEL_COUNT];
    const DoctorRedactions *redactions;
    bool                    out_of_memory;
} DoctorReport;

void doctor_report_init(DoctorReport *report,
                        const DoctorRedactions *redactions);
void doctor_report_free(DoctorReport *report);

/* Append "[tag] area  message" and count the level. The message is
 * redacted after formatting. */
[[gnu::format(printf, 4, 5)]]
void doctor_report_add(DoctorReport *report, DoctorLevel level,
                       const char *area, const char *format, ...);

/* Append a redacted free-form line (headers, the summary). */
[[gnu::format(printf, 2, 3)]]
void doctor_report_line(DoctorReport *report, const char *format, ...);

/* Append the closing summary line. */
void doctor_report_summary(DoctorReport *report);

/* Exit status for the CLI: 1 when any check failed, else 0. */
int doctor_report_exit_code(const DoctorReport *report);

typedef enum DoctorShellKind : uint8_t {
    DOCTOR_SHELL_UNKNOWN = 0,
    DOCTOR_SHELL_PWSH,
    DOCTOR_SHELL_WINDOWS_POWERSHELL,
    DOCTOR_SHELL_CMD,
    DOCTOR_SHELL_BASH,
    DOCTOR_SHELL_ZSH,
    DOCTOR_SHELL_FISH,
    DOCTOR_SHELL_WSL
} DoctorShellKind;

/* Classify a program path or Windows command line by its executable's base
 * name: `"C:\Program Files\PowerShell\7\pwsh.exe" -NoLogo` is pwsh. */
DoctorShellKind doctor_shell_kind(const char *program);

/* Does a shell profile load Termica's shell integration? True when it names
 * one of the shell/ scripts or emits OSC 133 itself. */
bool doctor_profile_has_integration(const char *text, size_t length);

/* Judge a backdrop setting (a WindowBackdrop value) against the platform.
 * `windows_build` is the Windows build number, ignored elsewhere. Writes a
 * one-line explanation into message. */
DoctorLevel doctor_backdrop_check(int backdrop, bool windows,
                                  uint32_t windows_build,
                                  char *message, size_t capacity);

/* `termica doctor [--help]`. Prints the report to stdout. */
int doctor_cli_main(int argc, char **argv);

/* Self tests for the pure helpers; returns the failure count. */
int doctor_selftest(void);

#endif /* TERMICA_DOCTOR_H */
