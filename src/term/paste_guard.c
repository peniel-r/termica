/*
 * termica - paste safety gate (IP-001). See paste_guard.h.
 */
#include "paste_guard.h"
#include "i18n.h"

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

static const char END_MARKER[] = "\x1b[201~";

/* Decode one UTF-8 sequence. Returns its length, or 0 when the bytes at p
 * are not a valid, shortest-form sequence (the caller then skips a byte). */
static size_t utf8_decode(const unsigned char *p, size_t available,
                          uint32_t *codepoint)
{
    unsigned char b0 = p[0];
    size_t length;
    uint32_t value;
    unsigned char low = 0x80, high = 0xBF;

    if (b0 < 0x80) {
        *codepoint = b0;
        return 1;
    }
    if (b0 >= 0xC2 && b0 <= 0xDF) {
        length = 2;
        value = b0 & 0x1F;
    } else if (b0 >= 0xE0 && b0 <= 0xEF) {
        length = 3;
        value = b0 & 0x0F;
        if (b0 == 0xE0) low = 0xA0;         /* overlong   */
        if (b0 == 0xED) high = 0x9F;        /* surrogates */
    } else if (b0 >= 0xF0 && b0 <= 0xF4) {
        length = 4;
        value = b0 & 0x07;
        if (b0 == 0xF0) low = 0x90;         /* overlong   */
        if (b0 == 0xF4) high = 0x8F;        /* > U+10FFFF */
    } else {
        return 0;
    }
    if (available < length)
        return 0;
    if (p[1] < low || p[1] > high)
        return 0;
    for (size_t i = 1; i < length; i++) {
        if (i > 1 && (p[i] & 0xC0) != 0x80)
            return 0;
        value = (value << 6) | (p[i] & 0x3F);
    }
    *codepoint = value;
    return length;
}

static bool is_bidi_control(uint32_t cp)
{
    return (cp >= 0x202A && cp <= 0x202E) || (cp >= 0x2066 && cp <= 0x2069);
}

/* Characters libghostty replaces with spaces, plus C1 controls, which some
 * programs still act on. Tab and line breaks are handled separately. */
static bool is_control(uint32_t cp)
{
    if (cp == '\t' || cp == '\n' || cp == '\r')
        return false;
    return cp < 0x20 || cp == 0x7F || (cp >= 0x80 && cp <= 0x9F);
}

static size_t trimmed_length(const char *text, size_t length)
{
    while (length > 0 &&
           (text[length - 1] == '\n' || text[length - 1] == '\r'))
        length--;
    return length;
}

void paste_guard_inspect(const char *text, size_t length, PasteGuardInfo *info)
{
    const unsigned char *bytes = (const unsigned char *)text;
    size_t i;

    memset(info, 0, sizeof *info);
    if (!text)
        length = 0;
    info->bytes = length;
    info->trimmed_bytes = trimmed_length(text, length);
    info->trailing_break = info->trimmed_bytes < length;

    for (i = 0; i < info->trimmed_bytes; i++) {
        if (text[i] == '\r') {
            info->line_breaks++;
            if (i + 1 < info->trimmed_bytes && text[i + 1] == '\n')
                i++;
        } else if (text[i] == '\n') {
            info->line_breaks++;
        }
    }
    info->lines = info->trimmed_bytes ? info->line_breaks + 1 : 0;

    i = 0;
    while (i < length) {
        uint32_t cp;
        size_t step = utf8_decode(bytes + i, length - i, &cp);

        if (step == 0) {
            info->invalid_utf8 = true;
            i++;
            continue;
        }
        if (cp == 0x1B && length - i >= sizeof END_MARKER - 1 &&
            memcmp(text + i, END_MARKER, sizeof END_MARKER - 1) == 0)
            info->end_marker = true;
        if (is_control(cp))
            info->control_chars++;
        else if (is_bidi_control(cp))
            info->bidi_chars++;
        i += step;
    }
}

bool paste_guard_needs_confirm(const PasteGuardInfo *info, bool bracketed)
{
    if (info->control_chars || info->bidi_chars || info->end_marker)
        return true;
    return !bracketed && (info->line_breaks || info->trailing_break);
}

bool paste_guard_can_insert_without_running(const PasteGuardInfo *info,
                                            bool bracketed)
{
    return bracketed || info->line_breaks == 0;
}

/* A bounded, NUL-terminated output buffer. Appends are all-or-nothing, so a
 * multi-byte character or marker is never cut in half. */
typedef struct Out {
    char  *buffer;
    size_t capacity;
    size_t length;
    bool   full;
} Out;

static bool out_put(Out *out, const char *text, size_t length)
{
    if (out->full || out->length + length + 1 > out->capacity) {
        out->full = true;
        return false;
    }
    memcpy(out->buffer + out->length, text, length);
    out->length += length;
    out->buffer[out->length] = '\0';
    return true;
}

static bool out_puts(Out *out, const char *text)
{
    return out_put(out, text, strlen(text));
}

static bool out_printf(Out *out, const char *format, ...)
{
    char line[512];
    va_list args;
    int written;

    va_start(args, format);
    written = vsnprintf(line, sizeof line, format, args);
    va_end(args);
    if (written < 0)
        return false;
    if ((size_t)written >= sizeof line)
        written = (int)sizeof line - 1;
    return out_put(out, line, (size_t)written);
}

static void preview_into(Out *out, const char *text, size_t length)
{
    const unsigned char *bytes = (const unsigned char *)text;
    PasteGuardInfo info;
    size_t i = 0, line = 0, column = 0;
    bool cut = false;

    paste_guard_inspect(text, length, &info);
    length = info.trimmed_bytes;

    while (i < length && !out->full) {
        unsigned char c = bytes[i];
        uint32_t cp;
        size_t step;

        if (c == '\r' || c == '\n') {
            i += (c == '\r' && i + 1 < length && bytes[i + 1] == '\n') ? 2 : 1;
            line++;
            column = 0;
            cut = false;
            if (line >= PASTE_GUARD_PREVIEW_LINES)
                break;
            out_puts(out, "\n");
            continue;
        }
        if (cut) {
            i++;
            continue;
        }
        if (column >= PASTE_GUARD_PREVIEW_COLUMNS) {
            out_puts(out, "\xE2\x80\xA6");          /* … */
            cut = true;
            continue;
        }

        step = utf8_decode(bytes + i, length - i, &cp);
        if (step == 0) {
            out_puts(out, "?");
            column++;
            i++;
            continue;
        }
        if (cp == '\t') {
            out_puts(out, " ");
            column++;
        } else if (cp < 0x20) {
            char caret[2] = { '^', (char)(cp + 0x40) };
            out_put(out, caret, 2);
            column += 2;
        } else if (cp == 0x7F) {
            out_puts(out, "^?");
            column += 2;
        } else if (is_control(cp) || is_bidi_control(cp)) {
            out_printf(out, "<U+%04X>", (unsigned)cp);
            column += 8;
        } else {
            out_put(out, text + i, step);
            column++;
        }
        i += step;
    }

    if (line >= PASTE_GUARD_PREVIEW_LINES &&
        info.lines > PASTE_GUARD_PREVIEW_LINES) {
        size_t more = info.lines - PASTE_GUARD_PREVIEW_LINES;
        out_printf(out, TRN(more, "\n\xE2\x80\xA6 %zu more line", "\n\xE2\x80\xA6 %zu more lines"), more);
    }
}

size_t paste_guard_preview(const char *text, size_t length, char *out,
                           size_t capacity)
{
    Out o = { out, capacity, 0, false };

    if (!out || capacity == 0)
        return 0;
    out[0] = '\0';
    if (!text)
        length = 0;
    preview_into(&o, text, length);
    return o.length;
}

static void size_text(size_t bytes, char *out, size_t capacity)
{
    if (bytes < 1024)
        snprintf(out, capacity, TRN(bytes, "%zu byte", "%zu bytes"), bytes);
    else if (bytes < 1024 * 1024)
        snprintf(out, capacity, "%.1f KB", (double)bytes / 1024.0);
    else
        snprintf(out, capacity, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
}

size_t paste_guard_describe(const char *text, size_t length,
                            const PasteGuardInfo *info, bool bracketed,
                            char *out, size_t capacity)
{
    Out o = { out, capacity, 0, false };
    char size[32];

    if (!out || capacity == 0)
        return 0;
    out[0] = '\0';

    size_text(info->bytes, size, sizeof size);
    out_printf(&o, TRN(info->lines, "The clipboard holds %zu line (%s).\n\n",
                       "The clipboard holds %zu lines (%s).\n\n"), info->lines, size);

    if (!bracketed && info->line_breaks)
        out_printf(&o, TRN(info->line_breaks,
                           "- It has %zu line break, and this program has not "
                           "turned on bracketed paste, so each line runs as a "
                           "command.\n",
                           "- It has %zu line breaks, and this program has not "
                           "turned on bracketed paste, so each line runs as a "
                           "command.\n"), info->line_breaks);
    else if (!bracketed && info->trailing_break)
        out_puts(&o, TR("- It ends with a line break, which presses Enter.\n"));
    if (info->end_marker)
        out_puts(&o, TR("- It contains a bracketed-paste end marker (ESC [201~), "
                        "which can break out of a paste. The escape is replaced "
                        "with a space.\n"));
    if (info->control_chars)
        out_printf(&o, TRN(info->control_chars,
                           "- It has %zu control character (shown as ^X or "
                           "<U+XXXX>). Escape and other C0 controls are replaced "
                           "with spaces.\n",
                           "- It has %zu control characters (shown as ^X or "
                           "<U+XXXX>). Escape and other C0 controls are replaced "
                           "with spaces.\n"), info->control_chars);
    if (info->bidi_chars)
        out_printf(&o, TRN(info->bidi_chars,
                           "- %zu hidden text-direction character can make the "
                           "text look different from what runs (shown as "
                           "<U+XXXX>).\n",
                           "- %zu hidden text-direction characters can make the "
                           "text look different from what runs (shown as "
                           "<U+XXXX>).\n"), info->bidi_chars);
    if (info->invalid_utf8)
        out_puts(&o, TR("- Some bytes are not valid UTF-8 (shown as ?).\n"));

    out_puts(&o, TR("\nPreview:\n"));
    preview_into(&o, text, length);
    out_puts(&o, "\n\n");

    if (paste_guard_can_insert_without_running(info, bracketed))
        out_puts(&o, TR("Paste inserts the text without pressing Enter. "
                        "Paste and run presses Enter after it."));
    else
        out_puts(&o, TR("This text cannot be inserted here without running: "
                        "Paste and run sends every line."));
    return o.length;
}
