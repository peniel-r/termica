/*
 * termica - reclaiming the launching console. See console.h.
 */

#include "console.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>

#ifdef _WIN32

#include <windows.h>

static bool unset(DWORD which)
{
    HANDLE handle = GetStdHandle(which);
    return !handle || GetFileType(handle) == FILE_TYPE_UNKNOWN;
}

void console_reclaim(void)
{
    /* Only claim a stream the launcher left unset. A launcher that handed
     * us the console keeps console output, and one that redirected a stream
     * to a file or a pipe must not be overruled - the self test, the
     * sanitizer runs and the verifier's stderr capture depend on that. */
    bool out = unset(STD_OUTPUT_HANDLE);
    bool err = unset(STD_ERROR_HANDLE);

    if (!out && !err)
        return;

    /* A GUI-subsystem process started from Explorer has no parent console
     * either; then this just fails and the app stays silent. */
    if (!AttachConsole(ATTACH_PARENT_PROCESS))
        return;

    /* CONOUT$ is the console screen buffer, opened for writing. Buffered:
     * this C runtime writes an unbuffered stream one character at a time,
     * so two termica processes sharing the console (a window and
     * `termica mux kill`) interleaved their messages letter by letter.
     * console_flush() writes the buffer out whole: the main loop calls it
     * every pass, and the atexit hook at the end. Sanitizer reports do not
     * go through stdio. */
    if (out && freopen("CONOUT$", "w", stdout))
        setvbuf(stdout, NULL, _IOFBF, 8192);
    if (err && freopen("CONOUT$", "w", stderr))
        setvbuf(stderr, NULL, _IOFBF, 8192);
    atexit(console_flush);
}

void console_flush(void)
{
    fflush(stdout);
    fflush(stderr);
}

#else /* !_WIN32 */

/*
 * Elsewhere the process already has whatever standard streams it was
 * started with; there is nothing to reclaim.
 */

void console_reclaim(void)
{
}

void console_flush(void)
{
    fflush(stdout);
    fflush(stderr);
}

#endif /* _WIN32 */
