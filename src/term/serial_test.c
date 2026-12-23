/*
 * termica - serial console self tests. No hardware: the transport runs on an
 * overlapped named pipe (Windows) or a pseudoterminal (POSIX), which carry
 * the same reads and writes a COM port would.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE /* posix_openpt, grantpt, unlockpt, ptsname, cfmakeraw */
#endif
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif

#include "pty.h"
#include "serial.h"
#include "session.h"

#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#define TEST_PORT "COM3"
#define TEST_RING_BYTES (1024u * 1024u) /* PTY_RING_BYTES */
#else
#include <fcntl.h>
#include <termios.h>
#include <unistd.h>
#define TEST_PORT "/dev/ttyUSB0"
#define TEST_RING_BYTES (256u * 1024u) /* OUTPUT_CAPACITY */
#endif

static int failures;

static void check(bool ok, const char *name)
{
    printf("%s  serial: %s\n", ok ? "PASS" : "FAIL", name);
    if (!ok)
        failures++;
}

/* ------------------------------------------------------------------------- */
/* Settings and text                                                          */
/* ------------------------------------------------------------------------- */

static SerialConfig test_config(void)
{
    SerialConfig config;

    serial_config_default(&config);
    snprintf(config.port, sizeof config.port, "%s", TEST_PORT);
    return config;
}

static void test_validate(void)
{
    static const char *const bad_ports[] = {
        "", "COM3\x1b[31m", "a b",
#ifdef _WIN32
        "..\\x", "/dev/ttyS0", "C:",
#else
        "COM3", "/dev/", "/dev/../etc/passwd", "/etc/passwd",
#endif
    };
    SerialConfig config = test_config();
    char text[200] = "";
    bool refused = true;

    check(serial_config_validate(&config, text, sizeof text), "the defaults are valid");
    serial_config_describe(&config, text, sizeof text);
    check(strcmp(text, TEST_PORT " 115200 8N1") == 0, "a line is described as 115200 8N1");

    for (size_t i = 0; i < sizeof bad_ports / sizeof bad_ports[0]; i++) {
        snprintf(config.port, sizeof config.port, "%s", bad_ports[i]);
        if (serial_config_validate(&config, text, sizeof text)) {
            printf("      accepted port %zu\n", i);
            refused = false;
        }
    }
    check(refused && strstr(text, "port"), "names that are not ports are refused");

    config = test_config();
    config.baud = 0;
    refused = !serial_config_validate(&config, text, sizeof text);
    config = test_config();
    config.data_bits = 9;
    refused = refused && !serial_config_validate(&config, text, sizeof text);
    config = test_config();
    config.stop_bits = SERIAL_STOP_1_5;
    refused = refused && !serial_config_validate(&config, text, sizeof text);
    config.stop_bits = SERIAL_STOP_2;
    config.data_bits = 5;
    refused = refused && !serial_config_validate(&config, nullptr, 0);
    check(refused, "speeds and frames no UART has are refused");
}

static bool encodes(SerialNewline newline, const char *in, const char *want)
{
    uint8_t out[64];
    size_t used = serial_encode_input(newline, (const uint8_t *)in, strlen(in), out);

    return used == strlen(want) && memcmp(out, want, used) == 0;
}

static bool echoes(const char *in, const char *want)
{
    uint8_t out[64];
    size_t used = serial_encode_echo((const uint8_t *)in, strlen(in), out);

    return used == strlen(want) && memcmp(out, want, used) == 0;
}

static void test_text(void)
{
    check(encodes(SERIAL_NEWLINE_CR, "a\rb\r", "a\rb\r") &&
              encodes(SERIAL_NEWLINE_LF, "a\rb\r", "a\nb\n") &&
              encodes(SERIAL_NEWLINE_CRLF, "a\r\r", "a\r\n\r\n"),
          "Enter sends the configured line ending");
    check(encodes(SERIAL_NEWLINE_CR, "AT\r\n", "AT\r\n") &&
              encodes(SERIAL_NEWLINE_LF, "AT\r\n", "AT\r\n") &&
              encodes(SERIAL_NEWLINE_CRLF, "x\ny", "x\ny"),
          "an explicit CR LF or LF is sent as written");
    check(echoes("ls\r", "ls\r\n") && echoes("\x7f", "\b \b") &&
              echoes("\x1b[A", "") && echoes("\x03", "") && echoes("\xc3\xa9", "\xc3\xa9"),
          "local echo shows text, new lines and erasing, not key codes");
}

#ifdef _WIN32
static void test_dcb(void)
{
    SerialConfig config = test_config();
    DCB dcb = { .DCBlength = sizeof dcb, .fAbortOnError = TRUE, .fNull = TRUE };

    serial_fill_dcb(&config, &dcb);
    check(dcb.BaudRate == 115200 && dcb.ByteSize == 8 && dcb.Parity == NOPARITY &&
              dcb.StopBits == ONESTOPBIT && dcb.fBinary && !dcb.fAbortOnError && !dcb.fNull &&
              !dcb.fOutxCtsFlow && !dcb.fOutX && dcb.fDtrControl == DTR_CONTROL_ENABLE &&
              dcb.fRtsControl == RTS_CONTROL_ENABLE,
          "8N1 fills the device control block");
    config.data_bits = 7;
    config.parity = SERIAL_PARITY_EVEN;
    config.stop_bits = SERIAL_STOP_2;
    config.flow = SERIAL_FLOW_RTSCTS;
    config.dtr = false;
    config.rts = false;
    serial_fill_dcb(&config, &dcb);
    check(dcb.ByteSize == 7 && dcb.Parity == EVENPARITY && dcb.fParity &&
              dcb.StopBits == TWOSTOPBITS && dcb.fOutxCtsFlow &&
              dcb.fRtsControl == RTS_CONTROL_HANDSHAKE && dcb.fDtrControl == DTR_CONTROL_DISABLE,
          "7E2 with RTS/CTS fills the device control block");
    config.flow = SERIAL_FLOW_XONXOFF;
    serial_fill_dcb(&config, &dcb);
    check(dcb.fOutX && dcb.fInX && !dcb.fOutxCtsFlow && dcb.fRtsControl == RTS_CONTROL_DISABLE,
          "XON/XOFF leaves RTS to the user");
}
#endif

/* ------------------------------------------------------------------------- */
/* The other end of the line                                                  */
/* ------------------------------------------------------------------------- */

/* A connected pair: device goes to pty_attach_serial, peer plays the part of
 * the hardware. */
typedef struct Line {
    intptr_t device;
    intptr_t peer;
} Line;

#ifdef _WIN32

static bool line_open(Line *line)
{
    static unsigned serial;
    wchar_t name[96];
    HANDLE server, client;

    swprintf(name, 96, L"\\\\.\\pipe\\termica-serial-test-%lu-%u",
             (unsigned long)GetCurrentProcessId(), ++serial);
    server = CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED |
                                        FILE_FLAG_FIRST_PIPE_INSTANCE,
                              PIPE_TYPE_BYTE | PIPE_REJECT_REMOTE_CLIENTS, 1, 4096, 4096, 0,
                              nullptr);
    if (server == INVALID_HANDLE_VALUE)
        return false;
    client = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0,
                         nullptr);
    if (client == INVALID_HANDLE_VALUE) {
        CloseHandle(server);
        return false;
    }
    *line = (Line){ (intptr_t)server, (intptr_t)client };
    return true;
}

static bool peer_write(const Line *line, const void *data, size_t length)
{
    DWORD written = 0;

    return WriteFile((HANDLE)line->peer, data, (DWORD)length, &written, nullptr) &&
           written == length;
}

static size_t peer_read(const Line *line, char *out, size_t want)
{
    size_t used = 0;
    Uint64 deadline = SDL_GetTicks() + 5000;

    while (used < want && SDL_GetTicks() < deadline) {
        DWORD ready = 0, got = 0;

        if (!PeekNamedPipe((HANDLE)line->peer, nullptr, 0, nullptr, &ready, nullptr))
            break;
        if (!ready) {
            SDL_Delay(1);
            continue;
        }
        if (!ReadFile((HANDLE)line->peer, out + used, (DWORD)(want - used), &got, nullptr))
            break;
        used += got;
    }
    return used;
}

static void peer_close(Line *line)
{
    CloseHandle((HANDLE)line->peer);
}

#else

static bool line_open(Line *line)
{
    int master = posix_openpt(O_RDWR | O_NOCTTY);
    const char *name = nullptr;
    int slave = -1;
    SerialConfig config = test_config();

    if (master >= 0 && grantpt(master) == 0 && unlockpt(master) == 0)
        name = ptsname(master);
    if (name)
        slave = open(name, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (slave < 0 || !serial_port_apply(slave, &config, nullptr, 0) ||
        fcntl(master, F_SETFL, O_NONBLOCK) < 0) {
        if (slave >= 0)
            close(slave);
        if (master >= 0)
            close(master);
        return false;
    }
    *line = (Line){ slave, master };
    return true;
}

static bool peer_write(const Line *line, const void *data, size_t length)
{
    size_t used = 0;
    Uint64 deadline = SDL_GetTicks() + 5000;

    while (used < length && SDL_GetTicks() < deadline) {
        ssize_t n = write((int)line->peer, (const char *)data + used, length - used);

        if (n > 0)
            used += (size_t)n;
        else
            SDL_Delay(1);
    }
    return used == length;
}

static size_t peer_read(const Line *line, char *out, size_t want)
{
    size_t used = 0;
    Uint64 deadline = SDL_GetTicks() + 5000;

    while (used < want && SDL_GetTicks() < deadline) {
        ssize_t n = read((int)line->peer, out + used, want - used);

        if (n > 0)
            used += (size_t)n;
        else
            SDL_Delay(1);
    }
    return used;
}

static void peer_close(Line *line)
{
    close((int)line->peer);
}

#endif

static size_t collect(Pty *pty, char *out, size_t want)
{
    size_t used = 0;
    Uint64 deadline = SDL_GetTicks() + 5000;

    while (used < want && SDL_GetTicks() < deadline) {
        size_t got = pty_read(pty, out + used, want - used);

        used += got;
        if (!got)
            (void)pty_wait(pty, 20);
    }
    return used;
}

static bool wait_disconnected(Pty *pty)
{
    Uint64 deadline = SDL_GetTicks() + 5000;

    while (!pty_disconnected(pty) && SDL_GetTicks() < deadline)
        SDL_Delay(1);
    return pty_disconnected(pty);
}

static bool closes_promptly(Pty *pty)
{
    Uint64 start = SDL_GetTicks();

    pty_close(pty);
    return SDL_GetTicks() - start < 2000;
}

/* ------------------------------------------------------------------------- */
/* Transport                                                                  */
/* ------------------------------------------------------------------------- */

static void test_transport(void)
{
    static const char apc[] = "\x1b_Gi=1;OK\x1b\\";
    char error[256] = "", text[64] = "";
    uint32_t code;
    Line line;
    Pty *pty;

    if (!line_open(&line)) {
        check(false, "open a test line");
        return;
    }
    pty = pty_attach_serial(line.device, nullptr, nullptr, error, sizeof error);
    check(pty != nullptr, "the transport starts on an open device");
    if (!pty) {
        peer_close(&line);
        return;
    }
    /* The reader is idle in a pending read here. A synchronous handle would
     * hold this write back until the device sent something. */
    SDL_Delay(30);
    check(pty_write(pty, "AT\r", 3) && peer_read(&line, text, 3) == 3 &&
              memcmp(text, "AT\r", 3) == 0,
          "a write goes out while a read is waiting");
    check(peer_write(&line, "OK\r\n", 4) && collect(pty, text, 4) == 4 &&
              memcmp(text, "OK\r\n", 4) == 0,
          "bytes from the device arrive");
    check(pty_write_reply(pty, apc, sizeof apc - 1) &&
              peer_read(&line, text, sizeof apc - 1) == sizeof apc - 1 &&
              memcmp(text, apc, sizeof apc - 1) == 0,
          "terminal replies are sent byte for byte");
    pty_inject(pty, "echo", 4);
    check(collect(pty, text, 4) == 4 && memcmp(text, "echo", 4) == 0,
          "injected bytes are read back like device output");
    check(!pty_exit_code(pty, &code) && !pty_disconnected(pty) &&
              !pty_has_child_processes(pty) && !pty_owns_process(pty, 1),
          "a serial line has no process and no exit code");

    peer_write(&line, "bye", 3);
    peer_close(&line);
    check(wait_disconnected(pty), "a lost device is noticed");
#ifdef _WIN32
    /* Closing a pseudoterminal master discards what it had sent. */
    check(collect(pty, text, 3) == 3 && memcmp(text, "bye", 3) == 0,
          "output from before the loss is kept");
#endif
    check(!pty_exit_code(pty, &code) && !pty_write(pty, "x", 1),
          "a lost device refuses writes and still reports no exit");
    check(closes_promptly(pty), "a lost line closes");
}

static void test_close(void)
{
    size_t size = 4u * 1024u * 1024u;
    char *block = SDL_malloc(size);
    char error[256] = "";
    Line line;
    Pty *pty;

    if (line_open(&line)) {
        pty = pty_attach_serial(line.device, nullptr, nullptr, error, sizeof error);
        SDL_Delay(20);
        check(pty && closes_promptly(pty), "an idle line closes promptly");
        peer_close(&line);
    } else {
        check(false, "open a test line");
    }
    if (block && line_open(&line)) {
        SDL_memset(block, 'x', size);
        pty = pty_attach_serial(line.device, nullptr, nullptr, error, sizeof error);
        /* Nobody reads the other end: flow control never lets this out. */
        check(pty && pty_write(pty, block, size), "a large write is queued at once");
        SDL_Delay(30);
        /* The break request must not disturb the stalled write. A pipe has no
         * break state, so only the wake-up is exercised. */
        check(pty_serial_break(pty, 10), "a break can be asked for during a stalled write");
        SDL_Delay(30);
        check(!pty_disconnected(pty), "a stalled write is not a lost device");
        check(closes_promptly(pty), "a line with a stalled write closes promptly");
        peer_close(&line);
    } else {
        check(false, "open a test line");
    }
    if (block && line_open(&line)) {
        pty = pty_attach_serial(line.device, nullptr, nullptr, error, sizeof error);
        /* Nobody drains the ring. One KiB more than it holds leaves the
         * reader waiting for room, and still fits in the line itself. */
        for (size_t sent = 0; pty && sent < TEST_RING_BYTES + 1024; sent += 1024)
            if (!peer_write(&line, block, 1024))
                break;
        for (int i = 0; pty && i < 5000 && pty_pending(pty) < TEST_RING_BYTES; i++)
            SDL_Delay(1);
        check(pty && pty_pending(pty) == TEST_RING_BYTES, "unread output fills the ring");
        pty_inject(pty, block, 4096);
        check(closes_promptly(pty), "a line with a full ring closes promptly");
        peer_close(&line);
    } else {
        check(false, "open a test line");
    }
    SDL_free(block);
}

/* ------------------------------------------------------------------------- */
/* Session                                                                    */
/* ------------------------------------------------------------------------- */

static bool session_line(Session *s, Line *line)
{
    SerialConfig config = test_config();
    char error[256] = "";

    if (!session_init(s, 80, 24, nullptr, nullptr))
        return false;
    spawn_profile_set_serial(&s->profile, &config);
    if (!line_open(line)) {
        session_free(s);
        return false;
    }
    s->pty = pty_attach_serial(line->device, nullptr, nullptr, error, sizeof error);
    if (s->pty)
        return true;
    session_free(s);
    peer_close(line);
    return false;
}

static bool screen_has(Session *s, const char *want)
{
    Uint64 deadline = SDL_GetTicks() + 5000;
    bool found = false;

    while (!found && SDL_GetTicks() < deadline) {
        bool exited = false, more = false;
        char *text;

        (void)session_pump(s, &exited, &more);
        if (exited)
            return false;
        text = term_screen_text(&s->term, 0, nullptr);
        found = text && strstr(text, want);
        free(text);
        if (!found)
            SDL_Delay(1);
    }
    return found;
}

static void test_session(void)
{
    char text[64] = "";
    SerialConfig config;
    Session s;
    Line line;

    if (!session_line(&s, &line)) {
        check(false, "a session runs on a serial line");
        return;
    }
    s.profile.serial.newline = SERIAL_NEWLINE_CRLF;
    s.profile.serial.local_echo = true;
    s.profile.serial.implicit_cr = true;

    session_send(&s, "ver\r", 4);
    check(peer_read(&line, text, 5) == 5 && memcmp(text, "ver\r\n", 5) == 0,
          "typed text uses the configured line ending");
    check(screen_has(&s, "ver"), "local echo shows typed text");

    check(session_paste_text(&s, "paste", 5) && peer_read(&line, text, 5) == 5 &&
              memcmp(text, "paste", 5) == 0 && screen_has(&s, "paste"),
          "a paste is sent and echoed like typing");
    session_send(&s, "\r", 1);
    (void)peer_read(&line, text, 2);

    peer_write(&line, "one\ntwo\r", 8);
    (void)screen_has(&s, "two");
    peer_write(&line, "\nthree", 6);
    check(screen_has(&s, "one\ntwo\nthree"),
          "a bare LF returns the carriage, and a split CR LF stays one line");

    config = s.profile.serial;
    config.baud = 0;
    check(!session_serial_configure(&s, &config, text, sizeof text) &&
              s.profile.serial.baud == 115200,
          "refused settings change nothing");

    peer_close(&line);
    check(screen_has(&s, "Disconnected") || screen_has(&s, "Desconectado"),
          "a lost device is announced in the pane");
    check(!s.pty && !s.shell_exited && s.serial_changed && screen_has(&s, "three"),
          "the pane and its text stay after the device is gone");
    session_send(&s, "x", 1);
    check(!s.pty, "typing in a disconnected pane does nothing");
    session_free(&s);
}

int serial_selftest(void)
{
    failures = 0;
    test_validate();
    test_text();
#ifdef _WIN32
    test_dcb();
#endif
    test_transport();
    test_close();
    test_session();
    return failures;
}
