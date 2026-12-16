/* termica - mux attach over SSH. See ssh_mux.h. */
#include "ssh_mux.h"

#include "mux_ipc.h"
#include "ssh_config.h"

#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include "pty.h"
#endif

/* Control frames between relay and proxy; mux frame types are small. */
#define SSH_MUX_READY 0xFFFFFFF0u
#define SSH_MUX_ERROR 0xFFFFFFF1u
#define SSH_MUX_FRAME_MAX (32u * 1024u * 1024u)

void ssh_mux_put_header(uint8_t out[8], uint32_t type, uint32_t length)
{
    for (int i = 0; i < 4; i++) {
        out[i] = (uint8_t)(type >> (8 * i));
        out[4 + i] = (uint8_t)(length >> (8 * i));
    }
}

void ssh_mux_get_header(const uint8_t in[8], uint32_t *type, uint32_t *length)
{
    *type = *length = 0;
    for (int i = 0; i < 4; i++) {
        *type |= (uint32_t)in[i] << (8 * i);
        *length |= (uint32_t)in[4 + i] << (8 * i);
    }
}

static bool session_valid(const char *s)
{
    size_t n = s ? strlen(s) : 0;
    if (n == 0 || n >= MUX_IPC_NAME_CAP)
        return false;
    for (size_t i = 0; i < n; i++)
        if (!SDL_isalnum((unsigned char)s[i]) && s[i] != '_' && s[i] != '-')
            return false;
    return true;
}

bool ssh_mux_relay_name(const char *host, const char *session, uint32_t salt, char *out, size_t cap)
{
    char h[24], s[24];
    size_t n = 0;

    if (!ssh_host_valid(host) || !session_valid(session))
        return false;
    /* Keep letters and digits of the host (after any user@). */
    const char *at = strrchr(host, '@');
    for (const char *p = at ? at + 1 : host; *p && n + 1 < sizeof h; p++)
        h[n++] = SDL_isalnum((unsigned char)*p) ? *p : '-';
    h[n] = '\0';
    snprintf(s, sizeof s, "%.16s", session);
    return snprintf(out, cap, "ssh-%s-%s-%08x", h, s, (unsigned)salt) < (int)cap &&
           strlen(out) < MUX_IPC_NAME_CAP;
}

bool ssh_mux_remote_command(const char *termica, const char *verb, const char *session,
                            char *out, size_t cap)
{
    const char *exe = termica && termica[0] ? termica : "termica";
    bool quote = strchr(exe, ' ') != NULL;

    for (const char *p = exe; *p; p++)
        if ((unsigned char)*p < ' ' || strchr("\"'`;&|<>$%!^()", *p))
            return false;
    if (session && !session_valid(session))
        return false;
    return snprintf(out, cap, "%s%s%s mux %s%s%s", quote ? "\"" : "", exe, quote ? "\"" : "",
                    verb, session ? " " : "", session ? session : "") < (int)cap;
}

#ifdef _WIN32

/* ---- handle I/O ----------------------------------------------------------- */

static bool write_all(HANDLE h, const void *data, size_t n)
{
    const uint8_t *p = data;
    while (n) {
        DWORD wrote = 0, chunk = n > 1u << 20 ? 1u << 20 : (DWORD)n;
        if (!WriteFile(h, p, chunk, &wrote, NULL) || wrote == 0)
            return false;
        p += wrote;
        n -= wrote;
    }
    return true;
}

static bool read_exact(HANDLE h, void *data, size_t n)
{
    uint8_t *p = data;
    while (n) {
        DWORD got = 0, chunk = n > 1u << 20 ? 1u << 20 : (DWORD)n;
        if (!ReadFile(h, p, chunk, &got, NULL) || got == 0)
            return false;
        p += got;
        n -= got;
    }
    return true;
}

static bool write_frame(HANDLE h, uint32_t type, const void *payload, uint32_t length)
{
    uint8_t head[8];
    ssh_mux_put_header(head, type, length);
    return write_all(h, head, sizeof head) && (!length || write_all(h, payload, length));
}

/* 1 frame, 0 end of stream, -1 broken. */
static int read_frame(HANDLE h, uint32_t *type, void **payload, uint32_t *length)
{
    uint8_t head[8];
    *payload = NULL;
    if (!read_exact(h, head, sizeof head))
        return 0;
    ssh_mux_get_header(head, type, length);
    if (*length > SSH_MUX_FRAME_MAX)
        return -1;
    if (*length) {
        *payload = malloc(*length);
        if (!*payload || !read_exact(h, *payload, *length)) {
            free(*payload);
            *payload = NULL;
            return -1;
        }
    }
    return 1;
}

/* ---- the far side: termica mux proxy SESSION ----------------------------- */

typedef struct Pump {
    HANDLE   in, out;      /* stream side */
    MuxConn *conn;
} Pump;

static int SDLCALL conn_to_stream(void *userdata)
{
    Pump *p = userdata;
    for (;;) {
        uint32_t type = 0, length = 0;
        void *payload = NULL;
        if (mux_ipc_recv(p->conn, &type, &payload, &length, -1) != 1)
            break;
        bool ok = write_frame(p->out, type, payload, length);
        free(payload);
        if (!ok)
            break;
    }
    mux_ipc_conn_shutdown(p->conn);
    CloseHandle(p->out);          /* tells the other side we are done */
    p->out = INVALID_HANDLE_VALUE;
    return 0;
}

int ssh_mux_proxy_main(const char *session)
{
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE), out = GetStdHandle(STD_OUTPUT_HANDLE);
    char message[256];
    Pump pump = { in, out, NULL };
    uint32_t type = 0, length = 0;
    void *payload = NULL;
    SDL_Thread *thread;

    if (!in || in == INVALID_HANDLE_VALUE || !out || out == INVALID_HANDLE_VALUE)
        return 2;
    if (!session_valid(session)) {
        snprintf(message, sizeof message, "'%s' is not a mux session name", session ? session : "");
        write_frame(out, SSH_MUX_ERROR, message, (uint32_t)strlen(message));
        return 1;
    }
    if (!mux_ipc_is_listening(session)) {
        snprintf(message, sizeof message,
                 "no mux session '%s' is running there; start it with `termica mux start %s`",
                 session, session);
        write_frame(out, SSH_MUX_ERROR, message, (uint32_t)strlen(message));
        return 1;
    }
    if (!write_frame(out, SSH_MUX_READY, NULL, 0))
        return 1;
    /* The server wants HELLO within two seconds of a connection, so connect
     * only when the client's first frame arrives. */
    if (read_frame(in, &type, &payload, &length) != 1)
        return 0;
    pump.conn = mux_ipc_connect(session, 2000);
    if (!pump.conn || !mux_ipc_send(pump.conn, type, payload, length)) {
        free(payload);
        if (pump.conn)
            mux_ipc_conn_close(pump.conn);
        return 1;
    }
    free(payload);
    thread = SDL_CreateThread(conn_to_stream, "mux-proxy-out", &pump);
    for (;;) {
        int r = read_frame(in, &type, &payload, &length);
        if (r != 1)
            break;
        bool ok = mux_ipc_send(pump.conn, type, payload, length);
        free(payload);
        if (!ok)
            break;
    }
    mux_ipc_conn_shutdown(pump.conn);
    if (thread)
        SDL_WaitThread(thread, NULL);
    mux_ipc_conn_close(pump.conn);
    return 0;
}

/* ---- the near side: the relay -------------------------------------------- */

static bool find_ssh(wchar_t *out, DWORD cap)
{
    wchar_t sys[MAX_PATH];
    if (SearchPathW(NULL, L"ssh.exe", NULL, cap, out, NULL))
        return true;
    if (GetSystemDirectoryW(sys, MAX_PATH)) {
        _snwprintf(out, cap, L"%ls\\OpenSSH\\ssh.exe", sys);
        out[cap - 1] = 0;
        return GetFileAttributesW(out) != INVALID_FILE_ATTRIBUTES;
    }
    return false;
}

static void log_path(const char *relay, char *out, size_t cap)
{
    char tmp[MAX_PATH];
    DWORD n = GetTempPathA(MAX_PATH, tmp);
    snprintf(out, cap, "%stermica-%s.log", n ? tmp : ".\\", relay);
}

static bool loopback(void)
{
    const char *a = SDL_getenv("TERMICA_AUTOMATION"), *l = SDL_getenv("TERMICA_TEST_SSH_LOOPBACK");
    return a && !strcmp(a, "1") && l && !strcmp(l, "1");
}

/* Starts ssh (or, in the verifier's loopback mode, `termica mux proxy`)
 * with pipes for stdin and stdout and stderr into `err`. */
static bool spawn_transport(const char *host, const char *remote, const char *verb, const char *session,
                            HANDLE err, HANDLE *child_in, HANDLE *child_out, PROCESS_INFORMATION *pi,
                            bool pipes)
{
    char exe_utf8[MAX_PATH * 3], command[600];
    wchar_t ssh[MAX_PATH], exe[MAX_PATH];
    const char *argv[12];
    int argc = 0;
    wchar_t *line;
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE in_r = NULL, in_w = NULL, out_r = NULL, out_w = NULL;
    STARTUPINFOW si = { .cb = sizeof si };
    bool ok;

    if (!ssh_mux_remote_command(remote, verb, session, command, sizeof command))
        return false;
    if (loopback()) {
        GetModuleFileNameW(NULL, exe, MAX_PATH);
        WideCharToMultiByte(CP_UTF8, 0, exe, -1, exe_utf8, sizeof exe_utf8, NULL, NULL);
        argv[argc++] = exe_utf8;
        argv[argc++] = "mux";
        argv[argc++] = verb;
        if (session)
            argv[argc++] = session;
    } else {
        if (!find_ssh(ssh, MAX_PATH))
            return false;
        WideCharToMultiByte(CP_UTF8, 0, ssh, -1, exe_utf8, sizeof exe_utf8, NULL, NULL);
        argv[argc++] = exe_utf8;
        argv[argc++] = "-T";
        argv[argc++] = "-o";
        argv[argc++] = "BatchMode=yes";
        argv[argc++] = "-o";
        argv[argc++] = "ServerAliveInterval=15";
        argv[argc++] = "--";
        argv[argc++] = host;
        argv[argc++] = command;
    }
    argv[argc] = NULL;
    line = pty_build_command_line(argv, argc);
    if (!line)
        return false;
    if (pipes) {
        if (!CreatePipe(&in_r, &in_w, &sa, 0) || !CreatePipe(&out_r, &out_w, &sa, 0)) {
            free(line);
            return false;
        }
        SetHandleInformation(in_w, HANDLE_FLAG_INHERIT, 0);
        SetHandleInformation(out_r, HANDLE_FLAG_INHERIT, 0);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = in_r;
        si.hStdOutput = out_w;
        si.hStdError = err;
    }
    if (!pipes) {
        /* mux ls: ssh writes straight to our (possibly redirected) output. */
        HANDLE std[3] = { GetStdHandle(STD_INPUT_HANDLE), GetStdHandle(STD_OUTPUT_HANDLE),
                          GetStdHandle(STD_ERROR_HANDLE) };
        for (int i = 0; i < 3; i++)
            if (std[i] && std[i] != INVALID_HANDLE_VALUE)
                SetHandleInformation(std[i], HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = std[0];
        si.hStdOutput = std[1];
        si.hStdError = std[2];
    }
    ok = CreateProcessW(NULL, line, NULL, NULL, TRUE, pipes ? CREATE_NO_WINDOW : 0, NULL, NULL, &si, pi);
    free(line);
    if (pipes) {
        CloseHandle(in_r);
        CloseHandle(out_w);
        if (!ok) {
            CloseHandle(in_w);
            CloseHandle(out_r);
            return false;
        }
        *child_in = in_w;
        *child_out = out_r;
    }
    return ok;
}

static void relay_log(HANDLE log, const char *text)
{
    if (log && log != INVALID_HANDLE_VALUE)
        (void)write_all(log, text, strlen(text));
}

/* Waits for the proxy's first frame for up to `ms`. */
static int first_frame(HANDLE h, HANDLE process, int ms, uint32_t *type, void **payload, uint32_t *length)
{
    uint64_t deadline = SDL_GetTicks() + (uint64_t)ms;
    for (;;) {
        DWORD avail = 0;
        if (PeekNamedPipe(h, NULL, 0, NULL, &avail, NULL) && avail >= 8)
            return read_frame(h, type, payload, length);
        if (WaitForSingleObject(process, 0) == WAIT_OBJECT_0 && !avail)
            return 0;
        if (SDL_GetTicks() > deadline)
            return -1;
        SDL_Delay(20);
    }
}

typedef struct Relay {
    HANDLE   to_child, from_child;
    MuxConn *conn;
} Relay;

static int SDLCALL child_to_conn(void *userdata)
{
    Relay *r = userdata;
    for (;;) {
        uint32_t type = 0, length = 0;
        void *payload = NULL;
        if (read_frame(r->from_child, &type, &payload, &length) != 1)
            break;
        bool ok = mux_ipc_send(r->conn, type, payload, length);
        free(payload);
        if (!ok)
            break;
    }
    mux_ipc_conn_shutdown(r->conn);
    return 0;
}

int ssh_mux_relay_main(int argc, char **argv)
{
    /* termica mux relay NAME --ssh HOST --session S [--remote-termica P] */
    const char *name = argc > 3 ? argv[3] : NULL, *host = NULL, *session = "default", *remote = NULL;
    char logfile[MAX_PATH + 64], message[512];
    HANDLE log;
    PROCESS_INFORMATION pi = { 0 };
    Relay relay = { 0 };
    MuxListener *listener = NULL;
    uint32_t type = 0, length = 0;
    void *payload = NULL;
    int rc = 1, first;

    for (int i = 4; i + 1 < argc; i += 2) {
        if (!strcmp(argv[i], "--ssh")) host = argv[i + 1];
        else if (!strcmp(argv[i], "--session")) session = argv[i + 1];
        else if (!strcmp(argv[i], "--remote-termica")) remote = argv[i + 1];
    }
    if (!name || !session_valid(name) || !ssh_host_valid(host) || !session_valid(session))
        return 2;
    log_path(name, logfile, sizeof logfile);
    {
        SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
        log = CreateFileA(logfile, GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS,
                          FILE_ATTRIBUTE_NORMAL, NULL);
    }
    if (!spawn_transport(host, remote, "proxy", session, log, &relay.to_child, &relay.from_child, &pi, true)) {
        relay_log(log, "termica: could not start ssh (is the OpenSSH client installed?)\n");
        goto done;
    }
    first = first_frame(relay.from_child, pi.hProcess, 30000, &type, &payload, &length);
    if (first != 1 || type != SSH_MUX_READY) {
        if (first == 1 && type == SSH_MUX_ERROR) {
            snprintf(message, sizeof message, "termica on %s: %.*s\n", host, (int)length, (const char *)payload);
            relay_log(log, message);
        } else if (first == -1) {
            relay_log(log, "termica: ssh did not answer within 30 seconds\n");
        } else {
            snprintf(message, sizeof message,
                     "termica: %s did not start `termica mux proxy`; check that ssh %s works without a "
                     "password prompt (keys or an agent) and that termica is on its PATH "
                     "(or pass --remote-termica)\n", host, host);
            relay_log(log, message);
        }
        free(payload);
        goto done;
    }
    free(payload);
    listener = mux_ipc_listen(name);
    if (!listener) {
        relay_log(log, "termica: cannot listen on the local relay pipe\n");
        goto done;
    }
    relay.conn = mux_ipc_accept(listener, 30000);
    mux_ipc_listener_close(listener);
    listener = NULL;
    if (!relay.conn) {
        relay_log(log, "termica: no window attached to the relay\n");
        goto done;
    }
    {
        SDL_Thread *thread = SDL_CreateThread(child_to_conn, "ssh-relay-in", &relay);
        for (;;) {
            if (mux_ipc_recv(relay.conn, &type, &payload, &length, -1) != 1)
                break;
            bool ok = write_frame(relay.to_child, type, payload, length);
            free(payload);
            if (!ok)
                break;
        }
        mux_ipc_conn_shutdown(relay.conn);
        CloseHandle(relay.to_child);         /* the proxy sees end of input */
        relay.to_child = NULL;
        if (WaitForSingleObject(pi.hProcess, 3000) != WAIT_OBJECT_0)
            TerminateProcess(pi.hProcess, 1);
        if (thread)
            SDL_WaitThread(thread, NULL);
        mux_ipc_conn_close(relay.conn);
        relay.conn = NULL;
    }
    rc = 0;
done:
    if (pi.hProcess) {
        if (WaitForSingleObject(pi.hProcess, 0) != WAIT_OBJECT_0)
            TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
    if (relay.to_child)
        CloseHandle(relay.to_child);
    if (relay.from_child)
        CloseHandle(relay.from_child);
    if (log && log != INVALID_HANDLE_VALUE)
        CloseHandle(log);
    if (rc == 0)
        DeleteFileA(logfile);
    return rc;
}

static int parse_ssh_args(int argc, char **argv, int first, const char **host, const char **session,
                          const char **remote)
{
    *host = NULL;
    *remote = NULL;
    for (int i = first; i < argc; i++) {
        if (!strcmp(argv[i], "--ssh") && i + 1 < argc)
            *host = argv[++i];
        else if (!strcmp(argv[i], "--remote-termica") && i + 1 < argc)
            *remote = argv[++i];
        else if (argv[i][0] != '-' && session)
            *session = argv[i];
    }
    if (!ssh_host_valid(*host)) {
        fprintf(stderr, "termica mux: --ssh needs a host from ~/.ssh/config or user@host\n");
        return 2;
    }
    if (session && !session_valid(*session)) {
        fprintf(stderr, "termica mux: '%s' is not a session name\n", *session);
        return 2;
    }
    {
        char command[600];
        if (!ssh_mux_remote_command(*remote, "proxy", session ? *session : NULL, command, sizeof command)) {
            fprintf(stderr, "termica mux: --remote-termica has characters a remote shell would interpret\n");
            return 2;
        }
    }
    return 0;
}

int ssh_mux_attach_prepare(const char *exe, int argc, char **argv, char *relay, size_t cap)
{
    const char *host, *session = "default", *remote;
    const char *args[12];
    int n = 0, rc = parse_ssh_args(argc, argv, 3, &host, &session, &remote);
    wchar_t *line;
    STARTUPINFOW si = { .cb = sizeof si };
    PROCESS_INFORMATION pi = { 0 };
    char logfile[MAX_PATH + 64];
    bool ready = false;

    if (rc)
        return rc;
    if (!ssh_mux_relay_name(host, session, (uint32_t)GetCurrentProcessId() ^ (uint32_t)SDL_GetTicks(),
                            relay, cap)) {
        fprintf(stderr, "termica mux: cannot name the relay for %s\n", host);
        return 2;
    }
    args[n++] = exe;
    args[n++] = "mux";
    args[n++] = "relay";
    args[n++] = relay;
    args[n++] = "--ssh";
    args[n++] = host;
    args[n++] = "--session";
    args[n++] = session;
    if (remote) {
        args[n++] = "--remote-termica";
        args[n++] = remote;
    }
    args[n] = NULL;
    line = pty_build_command_line(args, n);
    if (!line || !CreateProcessW(NULL, line, NULL, NULL, FALSE, DETACHED_PROCESS, NULL, NULL, &si, &pi)) {
        free(line);
        fprintf(stderr, "termica mux: cannot start the SSH relay\n");
        return 1;
    }
    free(line);
    CloseHandle(pi.hThread);
    {
        uint64_t deadline = SDL_GetTicks() + 35000;
        while (SDL_GetTicks() < deadline) {
            if (mux_ipc_is_listening(relay)) {
                ready = true;
                break;
            }
            if (WaitForSingleObject(pi.hProcess, 50) == WAIT_OBJECT_0)
                break;
        }
    }
    CloseHandle(pi.hProcess);
    if (ready)
        return 0;
    log_path(relay, logfile, sizeof logfile);
    {
        size_t len = 0;
        char *text = SDL_LoadFile(logfile, &len);
        fprintf(stderr, "termica mux: could not reach session '%s' on %s\n%s", session, host,
                text ? text : "");
        SDL_free(text);
    }
    return 1;
}

int ssh_mux_ls(const char *exe, int argc, char **argv)
{
    const char *host, *remote;
    PROCESS_INFORMATION pi = { 0 };
    DWORD code = 1;
    int rc = parse_ssh_args(argc, argv, 3, &host, NULL, &remote);

    (void)exe;
    if (rc)
        return rc;
    if (!spawn_transport(host, remote, "ls", NULL, NULL, NULL, NULL, &pi, false)) {
        fprintf(stderr, "termica mux: could not start ssh (is the OpenSSH client installed?)\n");
        return 1;
    }
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return (int)code;
}

#else /* !_WIN32 */

int ssh_mux_attach_prepare(const char *exe, int argc, char **argv, char *relay, size_t cap)
{
    (void)exe; (void)argc; (void)argv; (void)relay; (void)cap;
    fprintf(stderr, "termica mux: --ssh is only built for Windows so far; use "
                    "`ssh -t HOST termica mux attach SESSION`\n");
    return 1;
}

int ssh_mux_ls(const char *exe, int argc, char **argv)
{
    return ssh_mux_attach_prepare(exe, argc, argv, NULL, 0);
}

int ssh_mux_relay_main(int argc, char **argv)
{
    (void)argc; (void)argv;
    return 1;
}

int ssh_mux_proxy_main(const char *session)
{
    (void)session;
    fprintf(stderr, "termica mux proxy: only built for Windows so far\n");
    return 1;
}

#endif

/* ---- self-test ----------------------------------------------------------- */

static int failures;

static void check(bool ok, const char *what)
{
    printf("%s  ssh mux: %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        failures++;
}

int ssh_mux_selftest(void)
{
    char out[256];
    uint8_t head[8];
    uint32_t type, length;

    failures = 0;
    check(ssh_mux_relay_name("deploy@web.example.com", "work", 0xabcdef01u, out, sizeof out) &&
          !strcmp(out, "ssh-web-example-com-work-abcdef01") && strlen(out) < MUX_IPC_NAME_CAP,
          "the relay pipe name is a valid session name derived from host and session");
    check(ssh_mux_relay_name("a-very-long-host-name-that-goes-on.example.com", "a-very-long-session-name-too",
                             1, out, sizeof out) && strlen(out) < MUX_IPC_NAME_CAP,
          "long hosts and sessions are shortened");
    check(!ssh_mux_relay_name("-oProxyCommand=calc", "work", 1, out, sizeof out) &&
          !ssh_mux_relay_name("web", "bad name", 1, out, sizeof out),
          "option-like hosts and bad session names are refused");
    check(ssh_mux_remote_command(NULL, "proxy", "work", out, sizeof out) && !strcmp(out, "termica mux proxy work"),
          "the remote command");
    check(ssh_mux_remote_command("C:/Program Files/termica/termica.exe", "ls", NULL, out, sizeof out) &&
          !strcmp(out, "\"C:/Program Files/termica/termica.exe\" mux ls"),
          "a remote path with spaces is quoted");
    check(!ssh_mux_remote_command("termica; rm -rf ~", "proxy", "work", out, sizeof out) &&
          !ssh_mux_remote_command("$(evil)", "proxy", "work", out, sizeof out) &&
          !ssh_mux_remote_command(NULL, "proxy", "a;b", out, sizeof out),
          "shell characters in the remote path or session are refused");
    ssh_mux_put_header(head, 0xFFFFFFF0u, 0x01020304u);
    ssh_mux_get_header(head, &type, &length);
    check(type == 0xFFFFFFF0u && length == 0x01020304u && head[4] == 0x04,
          "frame headers are little endian and round-trip");
    return failures;
}
