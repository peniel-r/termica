/*
 * termica - `termica doctor` self tests (IP-003).
 */
#include "doctor.h"
#include "window.h"

#include <stdio.h>
#include <string.h>

static int failures;

static void check_doctor(bool ok, const char *description)
{
    printf("%s  %s\n", ok ? "PASS" : "FAIL", description);
    if (!ok)
        failures++;
}

static void test_redact(void)
{
    DoctorRedactions r = { 0 };
    char out[256];

    check_doctor(doctor_redact_add(&r, "pat", "<user>"),
                 "doctor: a user name is accepted as a needle");
    check_doctor(doctor_redact_add(&r, "C:\\Users\\pat", "~"),
                 "doctor: a home directory is accepted as a needle");
    check_doctor(!doctor_redact_add(&r, "ab", "<x>"),
                 "doctor: needles shorter than three bytes are refused");

    doctor_redact(&r, "C:\\Users\\pat\\AppData\\Roaming\\termica", out,
                  sizeof out);
    check_doctor(strcmp(out, "~\\AppData\\Roaming\\termica") == 0,
                 "doctor: the home directory becomes ~ before the user name");

    doctor_redact(&r, "c:/users/PAT/AppData/termica/termica.lua", out,
                  sizeof out);
    check_doctor(strcmp(out, "~/AppData/termica/termica.lua") == 0,
                 "doctor: matching ignores case and slash direction");

    doctor_redact(&r, "D:\\work\\pat-tools", out, sizeof out);
    check_doctor(strcmp(out, "D:\\work\\<user>-tools") == 0,
                 "doctor: a user name outside the home directory is replaced");

    doctor_redact(&r, "a\x1b[31mb\x07" "c\nd", out, sizeof out);
    check_doctor(strcmp(out, "a[31mbc d") == 0,
                 "doctor: controls are dropped and newlines become spaces");

    doctor_redact(&r, "safe\xE2\x80\xAE" "gpj.exe", out, sizeof out);
    check_doctor(strcmp(out, "safegpj.exe") == 0,
                 "doctor: bidi overrides are dropped");

    memset(out, 'x', sizeof out);
    doctor_redact(&r, "\xC3\xA9\xC3\xA9", out, 4);
    check_doctor(strcmp(out, "\xC3\xA9") == 0,
                 "doctor: output is cut on a UTF-8 boundary");

    doctor_redact(nullptr, "plain", out, sizeof out);
    check_doctor(strcmp(out, "plain") == 0,
                 "doctor: no redaction table copies the text");
}

static void test_report(void)
{
    DoctorRedactions r = { 0 };
    DoctorReport report;

    (void)doctor_redact_add(&r, "/home/pat", "~");
    doctor_report_init(&report, &r);
    doctor_report_add(&report, DOCTOR_OK, "termica.lua", "parsed: %s",
                      "/home/pat/.config/termica/termica.lua");
    doctor_report_add(&report, DOCTOR_WARN, "font", "missing");
    doctor_report_add(&report, DOCTOR_INFO, "ipc", "off");
    check_doctor(report.text &&
                 strstr(report.text, "[ok]   termica.lua   parsed: "
                                     "~/.config/termica/termica.lua\n"),
                 "doctor: findings are tagged, aligned and redacted");
    check_doctor(report.text && !strstr(report.text, "/home/pat"),
                 "doctor: the report never holds the raw home directory");
    check_doctor(doctor_report_exit_code(&report) == 0,
                 "doctor: warnings alone exit with 0");

    doctor_report_add(&report, DOCTOR_FAIL, "shell", "missing");
    doctor_report_summary(&report);
    check_doctor(report.counts[DOCTOR_FAIL] == 1 &&
                 report.counts[DOCTOR_WARN] == 1,
                 "doctor: each level is counted");
    check_doctor(report.text &&
                 strstr(report.text,
                        "summary: 1 ok, 1 info, 1 warning, 1 failure\n"),
                 "doctor: the summary counts every level");
    check_doctor(doctor_report_exit_code(&report) == 1,
                 "doctor: a failed check exits with 1");
    doctor_report_free(&report);
}

static void test_shell_kind(void)
{
    check_doctor(doctor_shell_kind("\"C:\\Program Files\\PowerShell\\7\\"
                                   "pwsh.exe\" -NoLogo") == DOCTOR_SHELL_PWSH,
                 "doctor: a quoted pwsh command line is pwsh");
    check_doctor(doctor_shell_kind("C:\\Program Files\\PowerShell\\7\\"
                                   "pwsh.exe -NoLogo") == DOCTOR_SHELL_PWSH,
                 "doctor: an unquoted path with spaces is cut after .exe");
    check_doctor(doctor_shell_kind("C:\\WINDOWS\\System32\\WindowsPowerShell"
                                   "\\v1.0\\PowerShell.EXE") ==
                     DOCTOR_SHELL_WINDOWS_POWERSHELL,
                 "doctor: Windows PowerShell matches regardless of case");
    check_doctor(doctor_shell_kind("C:\\Windows\\system32\\cmd.exe") ==
                     DOCTOR_SHELL_CMD,
                 "doctor: cmd.exe is cmd");
    check_doctor(doctor_shell_kind("/bin/bash") == DOCTOR_SHELL_BASH &&
                     doctor_shell_kind("/usr/bin/zsh") == DOCTOR_SHELL_ZSH &&
                     doctor_shell_kind("fish") == DOCTOR_SHELL_FISH,
                 "doctor: POSIX shells are classified by base name");
    check_doctor(doctor_shell_kind("wsl.exe -d Ubuntu") == DOCTOR_SHELL_WSL,
                 "doctor: wsl.exe with arguments is WSL");
    check_doctor(doctor_shell_kind("/usr/bin/bashful") ==
                         DOCTOR_SHELL_UNKNOWN &&
                     doctor_shell_kind("") == DOCTOR_SHELL_UNKNOWN &&
                     doctor_shell_kind(nullptr) == DOCTOR_SHELL_UNKNOWN,
                 "doctor: other programs are unknown");
}

static void test_profile(void)
{
    static const char PWSH[] =
        "Invoke-Expression (&starship init powershell)\n"
        ". C:\\tools\\termica\\shell\\Termica-Pwsh.ps1\n";
    static const char BASH[] = "source ~/.termica/shell/termica-bash.sh\n";
    static const char INLINE[] = "printf '\\e]133;A\\a'\n";
    static const char NONE[] = "alias ll='ls -l'\n# termica is nice\n";

    check_doctor(doctor_profile_has_integration(PWSH, sizeof PWSH - 1),
                 "doctor: a dot-sourced termica-pwsh.ps1 is found");
    check_doctor(doctor_profile_has_integration(BASH, sizeof BASH - 1),
                 "doctor: a sourced termica-bash.sh is found");
    check_doctor(doctor_profile_has_integration(INLINE, sizeof INLINE - 1),
                 "doctor: a prompt that emits OSC 133 itself counts");
    check_doctor(!doctor_profile_has_integration(NONE, sizeof NONE - 1),
                 "doctor: a profile without integration is reported");
    check_doctor(!doctor_profile_has_integration(BASH, 10),
                 "doctor: the search stays inside the given length");
}

static void test_backdrop(void)
{
    char message[256];

    check_doctor(doctor_backdrop_check(WINDOW_BACKDROP_MICA, true, 26100,
                                       message, sizeof message) == DOCTOR_OK,
                 "doctor: Mica is supported on Windows 11 24H2");
    check_doctor(doctor_backdrop_check(WINDOW_BACKDROP_ACRYLIC, true, 19045,
                                       message, sizeof message) ==
                         DOCTOR_WARN &&
                     strstr(message, "22621") && strstr(message, "19045"),
                 "doctor: Acrylic on Windows 10 warns with both builds");
    check_doctor(doctor_backdrop_check(WINDOW_BACKDROP_MICA_ALT, false, 0,
                                       message, sizeof message) ==
                     DOCTOR_WARN,
                 "doctor: Mica Alt off Windows falls back to the panel");
    check_doctor(doctor_backdrop_check(WINDOW_BACKDROP_GLASS, true, 19045,
                                       message, sizeof message) == DOCTOR_OK,
                 "doctor: Liquid Glass is drawn on any Windows build");
    check_doctor(doctor_backdrop_check(WINDOW_BACKDROP_GLASS_DARK, false, 0,
                                       message, sizeof message) ==
                     DOCTOR_WARN,
                 "doctor: Liquid Glass off Windows falls back to the panel");
    check_doctor(doctor_backdrop_check(WINDOW_BACKDROP_PANEL, false, 0,
                                       message, sizeof message) == DOCTOR_OK,
                 "doctor: the panel works everywhere");
    check_doctor(doctor_backdrop_check(99, true, 26100, message,
                                       sizeof message) == DOCTOR_WARN,
                 "doctor: an unknown backdrop value warns");
}

int doctor_selftest(void)
{
    failures = 0;
    test_redact();
    test_report();
    test_shell_kind();
    test_profile();
    test_backdrop();
    return failures;
}
