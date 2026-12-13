/*
 * termica - program status self tests (IP-101).
 */
#include "program_status.h"

#include <stdio.h>
#include <string.h>

static int failures;

static void check_ps(bool ok, const char *name)
{
    printf("%s  %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok)
        failures++;
}

static bool put(ProgramStatus *ps, const char *id, uint8_t state,
                const char *app, const char *message)
{
    return program_status_put(ps, id, strlen(id), state, PROGRAM_STATUS_KIND_NONE,
                              -1, app, strlen(app), "", 0, message,
                              strlen(message), 0);
}

static int find(const ProgramStatus *ps, const char *id)
{
    for (int i = 0; i < ps->count; i++)
        if (strcmp(ps->records[i].id, id) == 0)
            return i;
    return -1;
}

int program_status_selftest(void)
{
    ProgramStatus ps = { 0 };
    char buf[64];
    int order[PROGRAM_STATUS_MAX];

    failures = 0;

    /* A report replaces its record completely. */
    program_status_put(&ps, "", 0, PROGRAM_STATUS_WORKING, PROGRAM_STATUS_KIND_NONE,
                       40, "cargo", 5, "Build", 5, "compiling", 9, 10);
    check_ps(ps.count == 1 && ps.records[0].progress == 40 &&
             strcmp(ps.records[0].app, "cargo") == 0 && ps.changed,
             "program status: a report creates its record");
    program_status_put(&ps, "", 0, PROGRAM_STATUS_BLOCKED,
                       PROGRAM_STATUS_KIND_PERMISSION, -1, "", 0, "", 0,
                       "Apply?", 6, 20);
    check_ps(ps.count == 1 && ps.records[0].state == PROGRAM_STATUS_BLOCKED &&
             ps.records[0].kind == PROGRAM_STATUS_KIND_PERMISSION &&
             ps.records[0].app[0] == '\0' && ps.records[0].title[0] == '\0' &&
             ps.records[0].progress == -1,
             "program status: a report replaces every field of its record");
    check_ps(ps.raised == PROGRAM_STATUS_RAISED(PROGRAM_STATUS_BLOCKED),
             "program status: entering blocked is raised, working is not");
    ps.raised = 0;
    put(&ps, "", PROGRAM_STATUS_BLOCKED, "", "Still?");
    check_ps(ps.raised == 0, "program status: staying blocked raises nothing again");
    program_status_free(&ps);

    /* Clear removes the record and its descendants only. */
    put(&ps, "build", PROGRAM_STATUS_WORKING, "make", "");
    put(&ps, "build/test", PROGRAM_STATUS_WORKING, "", "");
    put(&ps, "build/test/unit", PROGRAM_STATUS_DONE, "", "");
    put(&ps, "builder", PROGRAM_STATUS_WORKING, "", "");
    put(&ps, "deploy", PROGRAM_STATUS_WORKING, "", "");
    check_ps(strcmp(program_status_app(&ps, find(&ps, "build/test/unit")), "make") == 0 &&
             strcmp(program_status_app(&ps, find(&ps, "deploy")), "") == 0,
             "program status: a record without an app takes its ancestor's");
    check_ps(program_status_clear(&ps, "build", 5) && ps.count == 2 &&
             find(&ps, "builder") >= 0 && find(&ps, "deploy") >= 0,
             "program status: clear removes the id and everything beneath it");
    check_ps(program_status_clear(&ps, "", 0) && ps.count == 0,
             "program status: an empty clear removes every record");
    program_status_free(&ps);

    /* The cap evicts the least recently updated record. */
    for (int i = 0; i < PROGRAM_STATUS_MAX; i++) {
        snprintf(buf, sizeof buf, "r%d", i);
        put(&ps, buf, PROGRAM_STATUS_WORKING, "", "");
    }
    put(&ps, "r0", PROGRAM_STATUS_WORKING, "", "touched");
    put(&ps, "extra", PROGRAM_STATUS_WORKING, "", "");
    check_ps(ps.count == PROGRAM_STATUS_MAX && find(&ps, "extra") >= 0 &&
             find(&ps, "r0") >= 0 && find(&ps, "r1") < 0,
             "program status: the 65th record evicts the least recently updated");
    program_status_free(&ps);

    /* Lifetime: a prompt clears live work; done and error wait until seen. */
    put(&ps, "a", PROGRAM_STATUS_WORKING, "", "");
    put(&ps, "b", PROGRAM_STATUS_BLOCKED, "", "");
    put(&ps, "c", PROGRAM_STATUS_IDLE, "", "");
    put(&ps, "d", PROGRAM_STATUS_DONE, "", "");
    put(&ps, "e", PROGRAM_STATUS_ERROR, "", "");
    check_ps(program_status_prompt_started(&ps) && ps.count == 2 &&
             find(&ps, "d") >= 0 && find(&ps, "e") >= 0,
             "program status: a prompt removes working, blocked and idle records");
    check_ps(program_status_seen(&ps) && ps.count == 0,
             "program status: seeing the pane removes done and error records");
    program_status_free(&ps);

    /* The most urgent record wins, then the newest. */
    put(&ps, "w1", PROGRAM_STATUS_WORKING, "", "");
    put(&ps, "e", PROGRAM_STATUS_ERROR, "", "");
    put(&ps, "w2", PROGRAM_STATUS_WORKING, "", "");
    check_ps(strcmp(ps.records[program_status_top(&ps)].id, "e") == 0,
             "program status: error outranks working");
    put(&ps, "b", PROGRAM_STATUS_BLOCKED, "", "");
    check_ps(strcmp(ps.records[program_status_top(&ps)].id, "b") == 0,
             "program status: blocked outranks everything");
    program_status_clear(&ps, "b", 1);
    program_status_clear(&ps, "e", 1);
    check_ps(strcmp(ps.records[program_status_top(&ps)].id, "w2") == 0,
             "program status: among equals the newest wins");
    check_ps(program_status_sorted(&ps, order) == 2 &&
             strcmp(ps.records[order[0]].id, "w1") == 0 &&
             strcmp(ps.records[order[1]].id, "w2") == 0,
             "program status: the snapshot is sorted by id");
    program_status_free(&ps);
    check_ps(program_status_top(&ps) == -1, "program status: no records, no top");

    /* Sanitising: bidi, zero-width and controls go; text is cut on a
     * character boundary; invalid bytes are dropped. */
    {
        const char evil[] = "ok\xE2\x80\xAE" "fdp.exe\xE2\x80\x8B\x07!";
        const char accents[] = "caf\xC3\xA9";

        program_status_sanitize(buf, sizeof buf, evil, sizeof evil - 1);
        check_ps(strcmp(buf, "okfdp.exe!") == 0,
                 "program status: bidi overrides, zero-width and controls are removed");
        program_status_sanitize(buf, 5, accents, sizeof accents - 1);
        check_ps(strcmp(buf, "caf") == 0,
                 "program status: text is cut on a character boundary");
        program_status_sanitize(buf, sizeof buf, "a\xFF" "b\xC3", 4);
        check_ps(strcmp(buf, "ab") == 0, "program status: invalid UTF-8 is dropped");
    }

    /* Out-of-range values are normalised. */
    program_status_put(&ps, "x", 1, PROGRAM_STATUS_WORKING, 9, 120, "", 0, "", 0,
                       "", 0, 0);
    check_ps(ps.records[0].kind == PROGRAM_STATUS_KIND_NONE &&
             ps.records[0].progress == -1 &&
             !program_status_put(&ps, "x", 1, 9, 0, 0, "", 0, "", 0, "", 0, 0),
             "program status: unknown kinds, bad progress and states are rejected");
    check_ps(strcmp(program_status_state_name(PROGRAM_STATUS_BLOCKED), "blocked") == 0 &&
             strcmp(program_status_kind_name(PROGRAM_STATUS_KIND_AUTH), "auth") == 0 &&
             program_status_kind_name(PROGRAM_STATUS_KIND_NONE) == nullptr,
             "program status: state and kind names");
    program_status_free(&ps);

    /* The scroll restarts only when the message changes. */
    program_status_put(&ps, "", 0, PROGRAM_STATUS_WORKING, 0, 10, "", 0, "", 0,
                       "Compiling", 9, 1000);
    program_status_put(&ps, "", 0, PROGRAM_STATUS_WORKING, 0, 20, "", 0, "", 0,
                       "Compiling", 9, 5000);
    check_ps(ps.records[0].message_since_ms == 1000,
             "program status: new progress keeps the message's scroll position");
    program_status_put(&ps, "", 0, PROGRAM_STATUS_WORKING, 0, 30, "", 0, "", 0,
                       "Linking", 7, 6000);
    check_ps(ps.records[0].message_since_ms == 6000,
             "program status: a new message starts scrolling from the beginning");
    program_status_free(&ps);

    /* Fitting a message to the bar. */
    {
        char out[128];
        const uint64_t step = PROGRAM_STATUS_STEP_MS;

        program_status_fit(out, sizeof out, "short", 10, true, 99999);
        check_ps(strcmp(out, "short") == 0, "program status: short text is left alone");
        program_status_fit(out, sizeof out, "abcdefghij", 0, true, 99999);
        check_ps(strcmp(out, "abcdefghij") == 0, "program status: width 0 means no limit");
        program_status_fit(out, sizeof out, "abcdefghij", 5, false, 0);
        check_ps(strcmp(out, "abcd\xE2\x80\xA6") == 0,
                 "program status: without marquee long text ends in an ellipsis");
        program_status_fit(out, sizeof out, "abcdefghij", 5, true, 0);
        check_ps(strcmp(out, "abcde") == 0,
                 "program status: the marquee holds at the start");
        program_status_fit(out, sizeof out, "abcdefghij", 5, true,
                           PROGRAM_STATUS_HOLD_MS + 2 * step);
        check_ps(strcmp(out, "cdefg") == 0,
                 "program status: then moves one column per step, right to left");
        program_status_fit(out, sizeof out, "abcdefghij", 5, true,
                           PROGRAM_STATUS_HOLD_MS + 8 * step);
        check_ps(strcmp(out, "ij   ") == 0,
                 "program status: a gap follows the end of the text");
        program_status_fit(out, sizeof out, "abcdefghij", 5, true,
                           PROGRAM_STATUS_HOLD_MS + 12 * step);
        check_ps(strcmp(out, " abcd") == 0,
                 "program status: and the text comes round again");
        program_status_fit(out, sizeof out, "caf\xC3\xA9 au lait", 4, true,
                           PROGRAM_STATUS_HOLD_MS + 1 * step);
        check_ps(strcmp(out, "af\xC3\xA9 ") == 0 &&
                 program_status_columns("caf\xC3\xA9") == 4,
                 "program status: the marquee moves by characters, not bytes");
    }

    return failures;
}
