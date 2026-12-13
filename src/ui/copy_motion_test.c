/*
 * termica - copy mode motion and hint self tests (IP-105).
 */
#include "copy_motion.h"

#include <stdio.h>
#include <string.h>

static int failures;

static void check_copy(bool ok, const char *name)
{
    printf("%s  %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok)
        failures++;
}

static const char *const SCREEN[] = {
    "$ git log --oneline",
    "a1b2c3d fix: parse foo_bar(x, y)",
    "",
    "   indented line.end",
    "last",
};

static int fake_row(void *ctx, uint64_t y, uint32_t *cells, int max)
{
    const char *line;
    int n = 0;

    (void)ctx;
    if (y >= sizeof SCREEN / sizeof SCREEN[0])
        return 0;
    line = SCREEN[y];
    for (; line[n] && n < max; n++)
        cells[n] = (unsigned char)line[n];
    for (int x = n; x < max; x++)
        cells[x] = 0;
    return max;
}

static bool at(const CopyCursor *c, int x, uint64_t y)
{
    return c->x == x && c->y == y;
}

static bool hint_is(const char *text, const HintMatch *m, const char *want, HintKind kind)
{
    size_t n = strlen(want);

    return m->kind == kind && m->end - m->begin == n && memcmp(text + m->begin, want, n) == 0;
}

int copy_motion_selftest(void)
{
    CopyGrid g = { .columns = 40, .total = 5, .top = 0, .rows = 3, .row = fake_row };
    CopyCursor c = { 0, 1 };

    failures = 0;

    copy_motion(&g, &c, COPY_WORD_NEXT, 1);
    check_copy(at(&c, 8, 1), "copy: w moves to the next word");
    copy_motion(&g, &c, COPY_WORD_NEXT, 1);
    check_copy(at(&c, 11, 1), "copy: w stops at punctuation");
    copy_motion(&g, &c, COPY_WORD_END, 1);
    check_copy(at(&c, 17, 1), "copy: e goes to the end of the word");
    copy_motion(&g, &c, COPY_WORD_NEXT, 1);
    check_copy(at(&c, 19, 1), "copy: w treats foo_bar as one word");
    copy_motion(&g, &c, COPY_WORD_PREV, 1);
    check_copy(at(&c, 13, 1), "copy: b goes back to the word start");
    copy_motion(&g, &c, COPY_LINE_END, 1);
    check_copy(at(&c, 31, 1), "copy: $ is the last character");
    copy_motion(&g, &c, COPY_WORD_NEXT, 1);
    check_copy(at(&c, 3, 3), "copy: w skips an empty row and indentation");
    copy_motion(&g, &c, COPY_LINE_START, 1);
    check_copy(c.x == 0, "copy: 0 is the first column");
    copy_motion(&g, &c, COPY_LINE_FIRST_NONBLANK, 1);
    check_copy(c.x == 3, "copy: ^ is the first non-blank");
    copy_motion(&g, &c, COPY_WORD_PREV, 1);
    check_copy(at(&c, 31, 1), "copy: b crosses rows back to the previous word");
    copy_motion(&g, &c, COPY_BOTTOM, 1);
    check_copy(at(&c, 0, 4), "copy: G is the last row");
    copy_motion(&g, &c, COPY_TOP, 1);
    check_copy(at(&c, 0, 0), "copy: gg is the first row");
    copy_motion(&g, &c, COPY_DOWN, 10);
    check_copy(c.y == 4, "copy: j stops at the last row");
    copy_motion(&g, &c, COPY_LEFT, 3);
    check_copy(c.x == 0, "copy: h stops at the first column");
    copy_motion(&g, &c, COPY_RIGHT, 100);
    check_copy(c.x == 39, "copy: l stops at the last column");

    g.top = 1;
    copy_motion(&g, &c, COPY_VIEW_TOP, 1);
    check_copy(c.y == 1, "copy: H is the top of the view");
    copy_motion(&g, &c, COPY_VIEW_MIDDLE, 1);
    check_copy(c.y == 2, "copy: M is the middle of the view");
    copy_motion(&g, &c, COPY_VIEW_BOTTOM, 1);
    check_copy(c.y == 3, "copy: L is the bottom of the view");
    c.y = 4;
    check_copy(copy_follow(&g, &c) == 2, "copy: the view follows the cursor down");
    c.y = 0;
    check_copy(copy_follow(&g, &c) == 0, "copy: and up");
    c.y = 4;
    copy_motion(&g, &c, COPY_HALF_UP, 1);
    check_copy(c.y == 3, "copy: Ctrl+U moves half a view");

    {
        const char *line = "see https://example.com/a_(b). commit 3f9e1c2a, id "
                           "550e8400-e29b-41d4-a716-446655440000 at 10.0.0.12:8080 "
                           "in (src/app/main.c:42) and plain words 1234567";
        HintMatch m[16];
        int n = hints_scan(line, strlen(line), m, 16);

        check_copy(n == 5, "hints: five matches, plain words and numbers skipped");
        check_copy(n > 0 && hint_is(line, &m[0], "https://example.com/a_(b)", HINT_URL),
                   "hints: a URL keeps balanced brackets, not the trailing dot");
        check_copy(n > 1 && hint_is(line, &m[1], "3f9e1c2a", HINT_HASH), "hints: a git hash");
        check_copy(n > 2 && hint_is(line, &m[2], "550e8400-e29b-41d4-a716-446655440000",
                                    HINT_UUID), "hints: a UUID");
        check_copy(n > 3 && hint_is(line, &m[3], "10.0.0.12:8080", HINT_IP),
                   "hints: an IP address with a port");
        check_copy(n > 4 && hint_is(line, &m[4], "src/app/main.c:42", HINT_PATH),
                   "hints: a path with a line, without the brackets");
    }
    {
        char labels[100][4];

        check_copy(hints_labels(5, labels) == 1 && strcmp(labels[0], "a") == 0 &&
                       strcmp(labels[4], "j") == 0,
                   "hints: up to nine matches get one home-row letter");
        check_copy(hints_labels(30, labels) == 2 && strcmp(labels[0], "aa") == 0 &&
                       strcmp(labels[9], "sa") == 0,
                   "hints: more get two letters, none a prefix of another");
        check_copy(hints_labels(100, labels) == 3, "hints: past 81 matches, three letters");
    }
    return failures;
}
