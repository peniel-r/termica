/*
 * termica - project workspace and SHA-256 tests (IP-201).
 *
 * Strict C23.
 */
#include "project.h"

#include "sha256.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

static void check(bool ok, const char *name)
{
    printf("%s  project: %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok)
        failures++;
}

static bool parse(const char *text, ProjectConfig *c, char *error)
{
    return project_parse(text, strlen(text), c, error, 256);
}

/* Files that "exist" for the search test. */
static bool fake_exists(const char *path, void *ctx)
{
    for (const char *const *p = (const char *const *)ctx; *p; p++)
        if (project_same_path(path, *p))
            return true;
    return false;
}

int project_selftest(void)
{
    static ProjectConfig c;
    static ProjectTrust trust;
    char error[256];
    char hex[65];
    char root[PROJECT_PATH_MAX];
    char out[2048];

    failures = 0;

    sha256_hex("", 0, hex);
    check(strcmp(hex, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0,
          "SHA-256 of the empty string");
    sha256_hex("abc", 3, hex);
    check(strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0,
          "SHA-256 of \"abc\"");
    {
        static const char two_blocks[] =
            "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";

        sha256_hex(two_blocks, strlen(two_blocks), hex);
        check(strcmp(hex, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1") == 0,
              "SHA-256 across a block boundary");
    }

    check(parse("version = 1\n"
                "name = \"demo\"\ntheme = \"Dracula\"\n"
                "[env]\nRUST_LOG = \"debug\"\nAPP_MODE = \"dev\"\n"
                "[[tabs]]\ntitle = \"code\"\ncwd = \"src\"\nrun = \"nvim .\"\n"
                "[[tabs.panes]]\nsplit = \"down\"\ncwd = \".\"\nrun = \"cargo watch\"\n"
                "[[tabs]]\ncwd = \"docs/api\"\n", &c, error) &&
              strcmp(c.name, "demo") == 0 && strcmp(c.theme, "Dracula") == 0 &&
              c.env_count == 2 && strcmp(c.env[1].key, "APP_MODE") == 0 &&
              c.tab_count == 2 && c.tabs[0].pane_count == 2 &&
              strcmp(c.tabs[0].panes[0].run, "nvim .") == 0 && c.tabs[0].panes[1].split_down &&
              strcmp(c.tabs[1].panes[0].cwd, "docs/api") == 0,
          "a full v1 file parses");
    check(parse("version = 1\n", &c, error) && c.tab_count == 0,
          "a file with only the version is valid");
    check(!parse("name = \"x\"\n", &c, error) && strstr(error, "version"),
          "a missing version is an error");
    check(!parse("version = 3\n", &c, error) && strstr(error, "not supported"),
          "a newer version is refused");
    check(parse("version = 1\n[[tabs]]\ncwd = \"src\"\n", &c, error) && c.version == 1 &&
              c.agent_rule_count == 0,
          "a version 1 file still loads");
    check(parse("version = 2\n"
                "[[agents.allow]]\ncommand = \"zig build test\"\n"
                "[[agents.allow]]\nprefix = \"git status\"\nagent = \"claude\"\ncwd = \".\"\n",
                &c, error) &&
              c.version == 2 && c.agent_rule_count == 2 &&
              strcmp(c.agent_rules[0].command, "zig build test") == 0 &&
              strcmp(c.agent_rules[1].prefix, "git status") == 0 &&
              strcmp(c.agent_rules[1].agent, "claude") == 0 && strcmp(c.agent_rules[1].cwd, ".") == 0,
          "version 2 loads [[agents.allow]] rules");
    check(!parse("version = 1\n[[agents.allow]]\ncommand = \"make\"\n", &c, error) &&
              strstr(error, "version = 2"),
          "agent rules need version 2");
    check(!parse("version = 2\n[[agents.allow]]\ncommand = \"make\"\nprefix = \"make\"\n", &c, error) &&
              !parse("version = 2\n[[agents.allow]]\nagent = \"claude\"\n", &c, error),
          "a rule has exactly one of command or prefix");
    check(!parse("version = 2\n[[agents.allow]]\nprefix = \"git\"\ncwd = \"../x\"\n", &c, error) &&
              !parse("version = 2\n[[agents.allow]]\ncommand = \"a\nb\"\n", &c, error) &&
              !parse("version = 2\n[[agents.allow]]\nprefix = \"git \"\n", &c, error),
          "a rule stays in the project, on one line, with no trailing space");
    check(!parse("version = 2\n[agents]\napproval = \"off\"\n", &c, error) &&
              strstr(error, "unknown key"),
          "a project file cannot turn approvals off");
    {
        static char many[8192];
        size_t used = (size_t)snprintf(many, sizeof many, "version = 2\n");
        for (int i = 0; i < 33; i++)
            used += (size_t)snprintf(many + used, sizeof many - used,
                                     "[[agents.allow]]\ncommand = \"make %d\"\n", i);
        check(!parse(many, &c, error) && strstr(error, "at most 32"),
              "at most 32 agent rules");
    }
    check(parse("version = 2\n[[agents.allow]]\ncommand = \"zig build test\"\n"
                "[[agents.allow]]\nprefix = \"git status\"\nagent = \"claude\"\n", &c, error),
          "rules for the trust prompt parse");
    project_describe(&c, "C:\\src\\app", hex, out, sizeof out);
    check(strstr(out, "1. exactly: zig build test in the project folder") &&
              strstr(out, "2. starting with: git status (agent claude)") &&
              strstr(out, "high-risk command still asks"),
          "the trust prompt lists every agent rule");
    check(!parse("version = 1\ncolour = \"red\"\n", &c, error) && strstr(error, "line 2") &&
              strstr(error, "colour"),
          "an unknown key names its line");
    check(!parse("version = 1\n[[tabs]]\ncwd = \"../outside\"\n", &c, error),
          "a pane folder may not leave the project");
    check(!parse("version = 1\n[[tabs]]\ncwd = \"C:\\\\Windows\"\n", &c, error) &&
              !parse("version = 1\n[[tabs]]\ncwd = \"/etc\"\n", &c, error),
          "an absolute pane folder is refused");
    check(!parse("version = 1\n[env]\nTERMICA_TAB_ID = \"1\"\n", &c, error),
          "termica's own variables cannot be set");
    check(!parse("version = 1\n[env]\n\"BAD NAME\" = \"1\"\n", &c, error),
          "an invalid variable name is refused");
    check(!parse("version = 1\n[[tabs]]\nrun = \"a\\nb\"\n", &c, error) && strstr(error, "control"),
          "a startup command is one line");
    check(!parse("version = 1\n[[tabs]]\n[[tabs.panes]]\nsplit = \"left\"\n", &c, error),
          "split is right or down");
    check(!parse("version = 1\n[[tabs]]\n[[tabs.panes]]\n[[tabs.panes]]\n[[tabs.panes]]\n[[tabs.panes]]\n",
                 &c, error),
          "a tab has at most four panes");
    check(!parse("version = 1\nname = \n", &c, error) && error[0],
          "malformed TOML reports an error");

    {
        const char *files[] = { "C:\\src\\app\\.termica.toml", nullptr };

        check(project_find_root("C:\\src\\app\\lib\\deep", fake_exists, files, root, sizeof root) &&
                  strcmp(root, "C:\\src\\app") == 0,
              "the nearest project folder above the directory is found");
        check(project_find_root("C:\\src\\app", fake_exists, files, root, sizeof root),
              "the project folder itself is found");
        check(!project_find_root("C:\\src\\other", fake_exists, files, root, sizeof root),
              "a folder outside any project finds none");
    }
    {
        const char *files[] = { "C:\\.termica.toml", nullptr };

        check(project_find_root("C:\\src", fake_exists, files, root, sizeof root) &&
                  strcmp(root, "C:\\") == 0,
              "a project at a drive root is found");
    }
    {
        const char *files[] = { "\\\\server\\share\\.termica.toml", nullptr };

        check(!project_find_root("\\\\server\\share\\x", fake_exists, files, root, sizeof root),
              "network folders are never searched");
    }

    project_join("C:\\src\\app", "docs/api", out, sizeof out);
#ifdef _WIN32
    check(strcmp(out, "C:\\src\\app\\docs\\api") == 0, "a pane folder joins the project folder");
#else
    check(strcmp(out, "C:\\src\\app/docs/api") == 0, "a pane folder joins the project folder");
#endif
    project_join("C:\\src\\app", ".", out, sizeof out);
    check(strcmp(out, "C:\\src\\app") == 0, "\".\" is the project folder");
    project_folder_name("C:\\src\\app\\", out, sizeof out);
    check(strcmp(out, "app") == 0, "the default name is the folder name");

    check(parse("version = 1\nname = \"demo\"\n[env]\nK = \"v\"\n[[tabs]]\nrun = \"make\"\n", &c, error),
          "describe: parse");
    project_describe(&c, "C:\\src\\app", "0123456789abcdef", out, sizeof out);
    check(strstr(out, "C:\\src\\app") && strstr(out, "K=v") && strstr(out, "runs: make") &&
              strstr(out, "\"demo\""),
          "the prompt shows the folder, variables and commands");

    memset(&trust, 0, sizeof trust);
    sha256_hex("v1", 2, hex);
    check(project_trust_check(&trust, "C:\\src\\app", hex) == PROJECT_STATE_UNKNOWN,
          "an unanswered folder is unknown");
    project_trust_set(&trust, "C:\\src\\app", hex, PROJECT_TRUST);
    check(project_trust_check(&trust, "c:\\SRC\\app\\", hex) == PROJECT_STATE_TRUSTED,
          "trust matches the same folder written differently");
    {
        char other[65];

        sha256_hex("v2", 2, other);
        check(project_trust_check(&trust, "C:\\src\\app", other) == PROJECT_STATE_CHANGED,
              "a changed file is no longer trusted");
        check(project_trust_check(&trust, "C:\\src\\app\\sub", hex) == PROJECT_STATE_UNKNOWN,
              "trust is not inherited by subfolders");
        project_trust_set(&trust, "C:\\work", other, PROJECT_TRUST_CHILDREN);
        check(project_trust_check(&trust, "C:\\work\\a\\b", hex) == PROJECT_STATE_TRUSTED &&
                  project_trust_check(&trust, "C:\\workshop", hex) == PROJECT_STATE_UNKNOWN,
              "\"trust children\" covers folders below it, not siblings");
        project_trust_set(&trust, "C:\\work\\a\\b", hex, PROJECT_NEVER);
        check(project_trust_check(&trust, "C:\\work\\a\\b", hex) == PROJECT_STATE_DENIED,
              "\"never\" wins for its own folder");
    }
    {
        char *text = project_trust_format(&trust);
        static ProjectTrust back;

        check(text && project_trust_parse(text, strlen(text), &back, error, sizeof error) &&
                  back.count == trust.count &&
                  project_trust_check(&back, "C:\\src\\app", hex) == PROJECT_STATE_TRUSTED &&
                  project_trust_check(&back, "C:\\work\\a\\b", hex) == PROJECT_STATE_DENIED,
              "the trust store survives a save and load");
        free(text);
        check(!project_trust_parse("[[project]]\npath = \"C:\\\\x\"\ndecision = \"trust\"\n", 46,
                                   &back, error, sizeof error) && back.count == 0,
              "a trust entry without its hash is refused");
    }
    check(project_trust_remove(&trust, "C:\\SRC\\APP") &&
              project_trust_check(&trust, "C:\\src\\app", hex) == PROJECT_STATE_UNKNOWN,
          "revoking forgets the folder's answer");

    return failures;
}
