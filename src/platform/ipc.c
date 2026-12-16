/*
 * termica - opt-in local IPC control server, `termica ctl` CLI, and
 * built-in stdio MCP server. See ipc.h.
 *
 * Strict C23.
 */

#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE   /* struct ucred, for the client's pid (IP-306) */
#endif
#include "ipc.h"

#include "app.h"
#include "approvals_ui.h"
#include "desktop_signal.h"
#include "diagnostics.h"
#include "lua_engine.h"
#include "lua_render.h"
#include "session.h"
#include "settings.h"
#include "toast.h"

#include <SDL3/SDL.h>

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <fcntl.h>
#include <io.h>
#else
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>
#endif
#if defined(__APPLE__)
#include <sys/ucred.h>
#endif

#define IPC_MAX_REQUEST_BYTES  (64u * 1024u)
#define IPC_MAX_RESPONSE_BYTES (512u * 1024u)
#define IPC_IO_TIMEOUT_MS      5000

#include "json.h"
#include "automation.h"


/* ------------------------------------------------------------------------- */
/* Discovery file & default socket path                                      */
/* ------------------------------------------------------------------------- */

static bool discovery_file_path(char *out, size_t cap)
{
#ifdef _WIN32
    const char *local_app = getenv("LOCALAPPDATA");
    if (!local_app || !local_app[0])
        return false;
    return SDL_snprintf(out, cap, "%s\\termica\\ipc.active", local_app) < (int)cap;
#else
    const char *xdg = getenv("XDG_RUNTIME_DIR");
    if (xdg && xdg[0])
        return SDL_snprintf(out, cap, "%s/termica-ipc.active", xdg) < (int)cap;
    return SDL_snprintf(out, cap, "/tmp/termica-ipc-%u.active",
                        (unsigned)getuid()) < (int)cap;
#endif
}

static bool default_ipc_path(char *out, size_t cap)
{
#ifdef _WIN32
    return SDL_snprintf(out, cap, "\\\\.\\pipe\\termica-%lu",
                        (unsigned long)GetCurrentProcessId()) < (int)cap;
#else
    const char *xdg = getenv("XDG_RUNTIME_DIR");
    if (xdg && xdg[0])
        return SDL_snprintf(out, cap, "%s/termica-%lu.sock",
                            xdg, (unsigned long)getpid()) < (int)cap;
    return SDL_snprintf(out, cap, "/tmp/termica-%u-%lu.sock",
                        (unsigned)getuid(), (unsigned long)getpid()) < (int)cap;
#endif
}

static void write_discovery_file(const char *path)
{
    char file[512];
    FILE *fp;

    if (!discovery_file_path(file, sizeof file))
        return;
#ifdef _WIN32
    {
        char dir[512];
        const char *local_app = getenv("LOCALAPPDATA");
        if (local_app && local_app[0]) {
            SDL_snprintf(dir, sizeof dir, "%s\\termica", local_app);
            CreateDirectoryA(dir, nullptr);
        }
    }
#endif
    fp = fopen(file, "wb");
    if (!fp)
        return;
    fwrite(path, 1u, strlen(path), fp);
    fputc('\n', fp);
    fclose(fp);
}

static void remove_discovery_file_if_owned(const char *expected_path)
{
    char file[512];
    char buf[512];
    FILE *fp;
    size_t n;

    if (!discovery_file_path(file, sizeof file))
        return;
    fp = fopen(file, "rb");
    if (!fp)
        return;
    n = fread(buf, 1u, sizeof buf - 1u, fp);
    fclose(fp);
    buf[n] = '\0';
    while (n > 0 && (buf[n - 1u] == '\n' || buf[n - 1u] == '\r'))
        buf[--n] = '\0';
    if (strcmp(buf, expected_path) == 0)
        remove(file);
}

bool ipc_discover_path(char *out, size_t cap)
{
    const char *env_sock;
    char file[512];
    FILE *fp;
    size_t n;

    if (!out || cap == 0)
        return false;
    env_sock = getenv("TERMICA_IPC_SOCKET");
    if (env_sock && env_sock[0]) {
        SDL_strlcpy(out, env_sock, cap);
        return true;
    }
    if (!discovery_file_path(file, sizeof file))
        return false;
    fp = fopen(file, "rb");
    if (!fp)
        return false;
    n = fread(out, 1u, cap - 1u, fp);
    fclose(fp);
    out[n] = '\0';
    while (n > 0 && (out[n - 1u] == '\n' || out[n - 1u] == '\r' || out[n - 1u] == ' '))
        out[--n] = '\0';
    return n > 0;
}

/* ------------------------------------------------------------------------- */
/* IPC Server & Main-Thread Request Execution                                */
/* ------------------------------------------------------------------------- */

typedef struct IpcJob {
    const char    *request;
    size_t         request_len;
    uint32_t       client_pid;    /* the connecting process (IP-306); 0 unknown */
    char          *response;
    bool           done;
    struct IpcJob *next;
} IpcJob;

struct IpcServer {
    char           path[256];
    bool           owns_discovery;
    SDL_Mutex     *mutex;
    SDL_Condition *cond;
    SDL_Thread    *thread;
    bool           stopping;
    IpcJob        *head;
    IpcJob        *tail;
#ifdef _WIN32
    HANDLE         stop_event;
#else
    int            listen_fd;
    int            stop_pipe[2];
#endif
};

static void append_user_vars_json(JsonBuf *b, const Term *term)
{
    unsigned count = term_user_var_count(term);
    jbuf_append_ch(b, '{');
    for (unsigned i = 0; i < count; i++) {
        const TermUserVar *uv = term_user_var_at(term, i);
        if (!uv)
            continue;
        if (i > 0)
            jbuf_append_ch(b, ',');
        jbuf_append_cstr(b, uv->key);
        jbuf_append_ch(b, ':');
        jbuf_append_cstr(b, uv->value);
    }
    jbuf_append_ch(b, '}');
}

static Session *resolve_target_session(App *app, const char *params, size_t plen,
                                       int *out_index)
{
    int64_t tab_id = 0;
    int64_t tab_index = 0;
    int idx = app_tab_index(app);

    if (params && json_get_int64(params, plen, "tab_id", &tab_id))
        return tab_id > 0 ? app_session_by_tab_id(app, (uint64_t)tab_id, out_index) : NULL;
    if (params && json_get_int64(params, plen, "tab_index", &tab_index)) {
        if (tab_index < 1 || tab_index > app_tab_count(app))
            return NULL;
        idx = (int)tab_index - 1;
    }
    Session *s = app_tab_session(app, idx);
    if (!s)
        return nullptr;
    if (out_index)
        *out_index = idx;
    return s;
}

static char *make_ipc_error(const char *id_raw, size_t id_len, const char *msg)
{
    JsonBuf b;
    jbuf_init(&b, 128u);
    jbuf_append(&b, "{\"id\":");
    if (id_raw && id_len > 0)
        jbuf_append_mem(&b, id_raw, id_len);
    else
        jbuf_append(&b, "null");
    jbuf_append(&b, ",\"ok\":false,\"error\":");
    jbuf_append_cstr(&b, msg ? msg : "error");
    jbuf_append(&b, "}\n");
    return b.data;
}

/* IP-306: who is asking. `replay` carries out a request the user approved,
 * against the tab pinned when it was asked. */
typedef struct IpcCall {
    uint32_t pid;
    bool     replay;
    uint64_t pinned_tab;
} IpcCall;

static ApprovalSource call_source(const char *params, size_t plen)
{
    char via[16] = "";

    /* Only a label for the ledger; a client can claim either. */
    if (json_get_string(params, plen, "via", via, sizeof via, nullptr) &&
        strcmp(via, "mcp") == 0)
        return APPROVAL_SOURCE_MCP;
    return APPROVAL_SOURCE_IPC;
}

/* A string field, decoded into a fresh buffer; nullptr when absent. */
static char *decode_field(const char *params, size_t plen, const char *name, size_t *out_len)
{
    const char *v = nullptr;
    size_t vlen = 0;
    size_t n = 0;
    char *text;

    if (!json_find_field(params, plen, name, &v, &vlen) || vlen < 2u || v[0] != '"')
        return nullptr;
    text = (char *)malloc(vlen + 1u);
    if (!text)
        return nullptr;
    if (!json_decode_string(v, vlen, text, vlen + 1u, &n)) {
        free(text);
        return nullptr;
    }
    if (out_len)
        *out_len = n;
    return text;
}

/* argv as one line for the card and the ledger: arguments with spaces or
 * quotes are quoted. */
static void join_argv(JsonBuf *out, const char *const *argv, int argc)
{
    for (int i = 0; i < argc; i++) {
        bool quote = !argv[i][0] || strpbrk(argv[i], " \t\"'") != nullptr;

        if (i)
            jbuf_append_ch(out, ' ');
        if (quote)
            jbuf_append_ch(out, '"');
        for (const char *c = argv[i]; *c; c++) {
            if (quote && *c == '"')
                jbuf_append_ch(out, '\\');
            jbuf_append_ch(out, *c);
        }
        if (quote)
            jbuf_append_ch(out, '"');
    }
}

static bool has_line_break(const char *text, size_t length)
{
    return memchr(text, '\r', length) != nullptr || memchr(text, '\n', length) != nullptr;
}

static char *execute_ipc_request(IpcServer *server, App *app,
                                 const char *req, size_t req_len, const IpcCall *call)
{
    const char *id_raw = nullptr;
    size_t id_len = 0;
    char method[64];
    const char *params = "{}";
    size_t plen = 2u;
    JsonBuf res;

    (void)json_find_field(req, req_len, "id", &id_raw, &id_len);
    if (!json_get_string(req, req_len, "method", method, sizeof method, nullptr))
        return make_ipc_error(id_raw, id_len, "missing method");
    if (!json_find_field(req, req_len, "params", &params, &plen)) {
        params = "{}";
        plen = 2u;
    }

    jbuf_init(&res, 512u);
    jbuf_append(&res, "{\"id\":");
    if (id_raw && id_len > 0)
        jbuf_append_mem(&res, id_raw, id_len);
    else
        jbuf_append(&res, "null");
    jbuf_append(&res, ",\"ok\":true,\"result\":");

    if (strcmp(method, "ping") == 0) {
        jbuf_append(&res, "{\"version\":");
        jbuf_append_cstr(&res, diagnostics_version());
        jbuf_append(&res, ",\"ipc_path\":");
        jbuf_append_cstr(&res, server ? server->path : "");
        jbuf_append(&res, ",\"tab_count\":");
        jbuf_append_int(&res, app_tab_count(app));
        jbuf_append(&res, "}}\n");
        return res.data;
    }

    if (!app) {
        jbuf_free(&res);
        return make_ipc_error(id_raw, id_len, "no active window");
    }

    if (strncmp(method, "automation_", 11) == 0) {
        char err[256] = "";

        if (!automation_enabled()) {
            jbuf_free(&res);
            return make_ipc_error(id_raw, id_len,
                                  "automation is off (start termica with TERMICA_AUTOMATION=1)");
        }
        if (!automation_execute(app, method, params, plen, &res, err, sizeof err)) {
            jbuf_free(&res);
            return make_ipc_error(id_raw, id_len, err[0] ? err : "automation failed");
        }
        jbuf_append(&res, "}\n");
        return res.data;
    }

    /* IP-306: the approval queue. Only the window's own input decides; the
     * one state change a client may make is withdrawing its own request. */
    if (strcmp(method, "approval_request") == 0 || strcmp(method, "approval_observe") == 0) {
        bool observe = strcmp(method, "approval_observe") == 0;
        size_t command_len = 0;
        char *command = decode_field(params, plen, "command", &command_len);
        char cwd[APPROVAL_CWD_MAX] = "";
        char shell[APPROVAL_SHELL_MAX] = "";
        char agent[APPROVAL_AGENT_MAX] = "";
        char reason[APPROVAL_REASON_MAX] = "";
        int64_t timeout_s = 0;
        uint32_t id;

        if (!command) {
            jbuf_free(&res);
            return make_ipc_error(id_raw, id_len, "missing command");
        }
        (void)json_get_string(params, plen, "cwd", cwd, sizeof cwd, nullptr);
        (void)json_get_string(params, plen, "shell", shell, sizeof shell, nullptr);
        (void)json_get_string(params, plen, "agent", agent, sizeof agent, nullptr);
        (void)json_get_string(params, plen, "reason", reason, sizeof reason, nullptr);
        (void)json_get_int64(params, plen, "timeout_s", &timeout_s);

        ApprovalsUiCall ask = {
            .kind = APPROVAL_COMMAND,
            .source = call_source(params, plen) == APPROVAL_SOURCE_MCP ? APPROVAL_SOURCE_MCP
                                                                       : APPROVAL_SOURCE_HOOK,
            .client_pid = call->pid,
            .command = command,
            .command_len = command_len,
            .cwd = cwd,
            .shell = shell,
            .agent = agent,
            .reason = reason,
            .timeout_s = timeout_s > 0 && timeout_s < UINT32_MAX ? (uint32_t)timeout_s : 0,
        };
        if (observe || !approvals_ui_gating(app)) {
            /* Still recorded; with approvals off the harness asks itself. */
            approvals_ui_record_call(app, &ask, AGENT_LEDGER_OBSERVED, 0);
            free(command);
            if (!observe) {
                jbuf_free(&res);
                return make_ipc_error(id_raw, id_len,
                                      "approvals are off (terminal.agent_approval = \"off\")");
            }
            jbuf_append(&res, "{\"recorded\":true}}\n");
            return res.data;
        }
        id = approvals_ui_submit(app, &ask);
        free(command);
        if (!id) {
            jbuf_free(&res);
            return make_ipc_error(id_raw, id_len, "the approval queue is unavailable");
        }
        jbuf_append(&res, "{\"request_id\":");
        jbuf_append_uint(&res, id);
        jbuf_append(&res, "}}\n");
        return res.data;
    }

    if (strncmp(method, "approval_", 9) == 0) {
        int64_t request_id = 0;
        const ApprovalRequest *r;

        if (!json_get_int64(params, plen, "request_id", &request_id) || request_id <= 0 ||
            request_id > UINT32_MAX) {
            jbuf_free(&res);
            return make_ipc_error(id_raw, id_len, "missing request_id");
        }
        if (strcmp(method, "approval_cancel") == 0) {
            if (!approvals_ui_cancel(app, (uint32_t)request_id, call->pid)) {
                jbuf_free(&res);
                return make_ipc_error(id_raw, id_len,
                                      "only the pane that asked can withdraw a pending request");
            }
            jbuf_append(&res, "{\"cancelled\":true}}\n");
            return res.data;
        }
        if (strcmp(method, "approval_report") == 0) {
            int64_t exit_code = 0;
            int64_t duration_ms = 0;

            (void)json_get_int64(params, plen, "exit_code", &exit_code);
            (void)json_get_int64(params, plen, "duration_ms", &duration_ms);
            if (!approvals_ui_report(app, (uint32_t)request_id, call->pid, (int32_t)exit_code,
                                     duration_ms > 0 ? (uint64_t)duration_ms : 0)) {
                jbuf_free(&res);
                return make_ipc_error(id_raw, id_len,
                                      "only the pane that asked can report on an approved request");
            }
            jbuf_append(&res, "{\"recorded\":true}}\n");
            return res.data;
        }
        if (strcmp(method, "approval_status") != 0) {
            jbuf_free(&res);
            return make_ipc_error(id_raw, id_len, "unknown method");
        }
        r = approvals_ui_find(app, (uint32_t)request_id);
        if (!r) {
            jbuf_free(&res);
            return make_ipc_error(id_raw, id_len, "unknown request");
        }
        jbuf_append(&res, "{\"request_id\":");
        jbuf_append_uint(&res, r->id);
        jbuf_append(&res, ",\"kind\":");
        jbuf_append_cstr(&res, approvals_kind_name(r->kind));
        jbuf_append(&res, ",\"state\":");
        jbuf_append_cstr(&res, approvals_state_name(r->state));
        jbuf_append(&res, ",\"decided_by\":");
        jbuf_append_cstr(&res, approvals_decided_by_name(r->decided_by));
        jbuf_append(&res, ",\"risk\":");
        jbuf_append_cstr(&res, command_risk_level_name(r->risk.level));
        if (r->state == APPROVAL_APPROVED && r->kind == APPROVAL_NEW_TAB) {
            jbuf_append(&res, ",\"result\":{\"tab_id\":");
            jbuf_append_uint(&res, r->result_tab_id);
            jbuf_append_ch(&res, '}');
        } else if (r->state == APPROVAL_APPROVED && r->kind == APPROVAL_SEND_TEXT) {
            jbuf_append(&res, ",\"result\":{\"bytes_sent\":");
            jbuf_append_uint(&res, r->result_bytes);
            jbuf_append_ch(&res, '}');
        }
        jbuf_append(&res, "}}\n");
        return res.data;
    }

    if (strcmp(method, "list_tabs") == 0) {
        const Session *active = app_active_session_const(app);
        int tab_count = app_tab_count(app);
        int active_tab = app_tab_index(app);
        jbuf_append(&res, "{\"active_tab_id\":");
        jbuf_append_uint(&res, active ? active->tab_id : 0u);
        jbuf_append(&res, ",\"tabs\":[");
        for (int i = 0; i < tab_count; i++) {
            const Session *s = app_tab_session(app, i);
            const char *pwd = term_pwd(&s->term);
            if (i > 0)
                jbuf_append_ch(&res, ',');
            jbuf_append(&res, "{\"tab_id\":");
            jbuf_append_uint(&res, s->tab_id);
            jbuf_append(&res, ",\"tab_index\":");
            jbuf_append_int(&res, i + 1);
            jbuf_append(&res, ",\"is_active\":");
            jbuf_append(&res, i == active_tab ? "true" : "false");
            jbuf_append(&res, ",\"title\":");
            jbuf_append_cstr(&res, s->term.title);
            jbuf_append(&res, ",\"cwd\":");
            jbuf_append_cstr(&res, pwd ? pwd : "");
            jbuf_append(&res, ",\"command_running\":");
            jbuf_append(&res, s->term.command_running ? "true" : "false");
            jbuf_append(&res, ",\"attention\":");
            if (attention_name(app_tab_attention(app, i)))
                jbuf_append_cstr(&res, attention_name(app_tab_attention(app, i)));
            else
                jbuf_append(&res, "null");
            jbuf_append(&res, ",\"columns\":");
            jbuf_append_int(&res, s->term.columns);
            jbuf_append(&res, ",\"rows\":");
            jbuf_append_int(&res, s->term.rows);
            jbuf_append(&res, ",\"user_vars\":");
            append_user_vars_json(&res, &s->term);
            jbuf_append_ch(&res, '}');
        }
        jbuf_append(&res, "]}}\n");
        return res.data;
    }

    if (strcmp(method, "new_tab") == 0) {
        SessionSpawnOptions opts = {};
        char argv_buf[SETTINGS_MAX_ARGS][SETTINGS_ARG_MAX];
        const char *argv_ptrs[SETTINGS_MAX_ARGS];
        SettingsEnv env_buf[SETTINGS_MAX_ENV];
        char cwd_buf[512] = "";
        bool activate = true;
        uint64_t tab_id = 0;
        const char *arr = nullptr;
        size_t arr_len = 0;
        const char *obj = nullptr;
        size_t obj_len = 0;

        (void)json_get_bool(params, plen, "activate", &activate);
        if (json_get_string(params, plen, "cwd", cwd_buf, sizeof cwd_buf, nullptr))
            opts.cwd = cwd_buf;

        if (json_find_field(params, plen, "command", &arr, &arr_len) &&
            arr_len >= 2u && arr[0] == '[') {
            const char *p = arr + 1;
            const char *end = arr + arr_len - 1;
            int n = 0;
            while (p < end && n < SETTINGS_MAX_ARGS) {
                const char *v_end;
                p = json_skip_ws(p, end);
                if (p >= end || *p == ']')
                    break;
                v_end = json_skip_value(p, end);
                if (!v_end)
                    break;
                if (json_decode_string(p, (size_t)(v_end - p),
                                       argv_buf[n], sizeof argv_buf[n], nullptr)) {
                    argv_ptrs[n] = argv_buf[n];
                    n++;
                }
                p = json_skip_ws(v_end, end);
                if (p < end && *p == ',')
                    p++;
            }
            if (n > 0) {
                opts.command = argv_ptrs;
                opts.command_argc = n;
            }
        }

        if (json_find_field(params, plen, "env", &obj, &obj_len) &&
            obj_len >= 2u && obj[0] == '{') {
            const char *p = obj + 1;
            const char *end = obj + obj_len - 1;
            int n = 0;
            while (p < end && n < SETTINGS_MAX_ENV) {
                const char *k_end, *v_start, *v_end;
                p = json_skip_ws(p, end);
                if (p >= end || *p != '"')
                    break;
                k_end = json_skip_string(p, end);
                if (!k_end) break;
                v_start = json_skip_ws(k_end, end);
                if (v_start >= end || *v_start != ':') break;
                v_start = json_skip_ws(v_start + 1, end);
                v_end = json_skip_value(v_start, end);
                if (!v_end) break;
                if (json_decode_string(p, (size_t)(k_end - p),
                                       env_buf[n].key, sizeof env_buf[n].key, nullptr) &&
                    json_decode_string(v_start, (size_t)(v_end - v_start),
                                       env_buf[n].value, sizeof env_buf[n].value, nullptr)) {
                    n++;
                }
                p = json_skip_ws(v_end, end);
                if (p < end && *p == ',')
                    p++;
            }
            if (n > 0) {
                opts.env = env_buf;
                opts.env_count = n;
            }
        }

        /* IP-306: a tab that runs a command waits for the user. */
        JsonBuf line;
        jbuf_init(&line, 128u);
        if (opts.command_argc > 0)
            join_argv(&line, opts.command, opts.command_argc);
        ApprovalsUiCall ask = {
            .kind = APPROVAL_NEW_TAB,
            .source = call_source(params, plen),
            .client_pid = call->pid,
            .command = line.data ? line.data : "",
            .command_len = line.len,
            .cwd = opts.cwd,
            .payload = params,
            .payload_len = plen,
        };
        if (opts.command_argc > 0 && !call->replay && approvals_ui_gating(app)) {
            uint32_t pending = approvals_ui_submit(app, &ask);

            jbuf_free(&line);
            if (!pending) {
                jbuf_free(&res);
                return make_ipc_error(id_raw, id_len, "the approval queue is unavailable");
            }
            jbuf_append(&res, "{\"pending\":");
            jbuf_append_uint(&res, pending);
            jbuf_append(&res, "}}\n");
            return res.data;
        }
        if (!app_new_tab_ex(app, &opts, activate, &tab_id)) {
            jbuf_free(&line);
            jbuf_free(&res);
            return make_ipc_error(id_raw, id_len, "could not create tab");
        }
        if (opts.command_argc > 0 && !call->replay)
            approvals_ui_record_call(app, &ask, AGENT_LEDGER_SENT, tab_id);
        jbuf_free(&line);
        int idx = -1;
        Session *s = app_session_by_tab_id(app, tab_id, &idx);
        if (s &&
            json_find_field(params, plen, "user_vars", &obj, &obj_len) &&
            obj_len >= 2u && obj[0] == '{') {
            const char *p = obj + 1;
            const char *end = obj + obj_len - 1;
            char k[TERM_USER_VAR_KEY_MAX];
            char v[TERM_USER_VAR_VAL_MAX];
            while (p < end) {
                const char *k_end, *v_start, *v_end;
                p = json_skip_ws(p, end);
                if (p >= end || *p != '"') break;
                k_end = json_skip_string(p, end);
                if (!k_end) break;
                v_start = json_skip_ws(k_end, end);
                if (v_start >= end || *v_start != ':') break;
                v_start = json_skip_ws(v_start + 1, end);
                v_end = json_skip_value(v_start, end);
                if (!v_end) break;
                if (json_decode_string(p, (size_t)(k_end - p), k, sizeof k, nullptr) &&
                    json_decode_string(v_start, (size_t)(v_end - v_start), v, sizeof v, nullptr)) {
                    app_set_session_user_var(app, s, k, v);
                }
                p = json_skip_ws(v_end, end);
                if (p < end && *p == ',')
                    p++;
            }
        }
        jbuf_append(&res, "{\"tab_id\":");
        jbuf_append_uint(&res, tab_id);
        jbuf_append(&res, ",\"tab_index\":");
        jbuf_append_int(&res, idx + 1);
        jbuf_append(&res, "}}\n");
        return res.data;
    }

    if (strcmp(method, "close_tab") == 0) {
        Session *s = resolve_target_session(app, params, plen, NULL);
        if (!s || !app_close_tab_id(app, s->tab_id)) {
            jbuf_free(&res);
            return make_ipc_error(id_raw, id_len, "tab not found");
        }
        jbuf_append(&res, "{\"closed\":true}}\n");
        return res.data;
    }

    if (strcmp(method, "focus_tab") == 0) {
        int idx = -1;
        Session *s = resolve_target_session(app, params, plen, &idx);
        if (!s) {
            jbuf_free(&res);
            return make_ipc_error(id_raw, id_len, "tab not found");
        }
        app_focus_tab_id(app, s->tab_id);
        jbuf_append(&res, "{\"tab_id\":");
        jbuf_append_uint(&res, s->tab_id);
        jbuf_append(&res, ",\"tab_index\":");
        jbuf_append_int(&res, idx + 1);
        jbuf_append(&res, "}}\n");
        return res.data;
    }

    if (strcmp(method, "send_text") == 0) {
        Session *s = call->replay && call->pinned_tab
                         ? app_session_by_tab_id(app, call->pinned_tab, nullptr)
                         : resolve_target_session(app, params, plen, nullptr);
        const char *v = nullptr;
        size_t vlen = 0;
        bool submit = false;
        char *text;
        size_t decoded_len = 0;

        if (!s) {
            jbuf_free(&res);
            return make_ipc_error(id_raw, id_len, "tab not found");
        }
        if (!json_find_field(params, plen, "text", &v, &vlen)) {
            jbuf_free(&res);
            return make_ipc_error(id_raw, id_len, "missing text");
        }
        text = (char *)malloc(vlen + 2u);
        if (!text) {
            jbuf_free(&res);
            return make_ipc_error(id_raw, id_len, "out of memory");
        }
        if (!json_decode_string(v, vlen, text, vlen + 1u, &decoded_len)) {
            free(text);
            jbuf_free(&res);
            return make_ipc_error(id_raw, id_len, "invalid text string");
        }
        (void)json_get_bool(params, plen, "submit", &submit);
        if (submit) {
            text[decoded_len++] = '\r';
            text[decoded_len] = '\0';
        }
        /* IP-306: a line break runs something; that waits for the user. */
        ApprovalsUiCall ask = {
            .kind = APPROVAL_SEND_TEXT,
            .source = call_source(params, plen),
            .client_pid = call->pid,
            .target_tab = s->tab_id,
            .command = text,
            .command_len = decoded_len,
            .payload = params,
            .payload_len = plen,
        };
        if (!call->replay && approvals_ui_gating(app) && has_line_break(text, decoded_len)) {
            char *line = nullptr;
            uint32_t pending;

            /* A bare Enter runs whatever is typed at the prompt: show that. */
            if (strspn(text, "\r\n") == decoded_len) {
                line = term_current_input(&s->term, APPROVAL_COMMAND_MAX);
                ask.command = line ? line : "";
                ask.command_len = line ? strlen(line) : 0;
            }
            pending = approvals_ui_submit(app, &ask);
            free(line);
            free(text);
            if (!pending) {
                jbuf_free(&res);
                return make_ipc_error(id_raw, id_len, "the approval queue is unavailable");
            }
            jbuf_append(&res, "{\"pending\":");
            jbuf_append_uint(&res, pending);
            jbuf_append(&res, "}}\n");
            return res.data;
        }
        if (decoded_len > 0) {
            session_jump_to_bottom(s);
            session_send(s, text, decoded_len);
            if (!call->replay)
                approvals_ui_record_call(app, &ask, AGENT_LEDGER_SENT, s->tab_id);
        }
        free(text);
        jbuf_append(&res, "{\"bytes_sent\":");
        jbuf_append_uint(&res, (uint64_t)decoded_len);
        jbuf_append(&res, "}}\n");
        return res.data;
    }

    if (strcmp(method, "read_screen") == 0) {
        Session *s = resolve_target_session(app, params, plen, nullptr);
        char scope[32] = "visible";
        int64_t max_lines = 200;
        char *text = nullptr;
        size_t tlen = 0;

        if (!s) {
            jbuf_free(&res);
            return make_ipc_error(id_raw, id_len, "tab not found");
        }
        if (app->secure_input) {                       /* IP-307 */
            jbuf_free(&res);
            return make_ipc_error(id_raw, id_len, "secure input is on; the screen cannot be read");
        }
        (void)json_get_string(params, plen, "scope", scope, sizeof scope, nullptr);
        (void)json_get_int64(params, plen, "max_lines", &max_lines);
        if (max_lines < 0) max_lines = 0;
        if (max_lines > 5000) max_lines = 5000;

        if (strcmp(scope, "selection") == 0)
            text = term_selection_text(&s->term, &tlen);
        else if (strcmp(scope, "scrollback") == 0)
            text = term_screen_text(&s->term, (int)max_lines, &tlen);
        else
            text = term_visible_text(&s->term, &tlen);

        jbuf_append(&res, "{\"tab_id\":");
        jbuf_append_uint(&res, s->tab_id);
        jbuf_append(&res, ",\"columns\":");
        jbuf_append_int(&res, s->term.columns);
        jbuf_append(&res, ",\"rows\":");
        jbuf_append_int(&res, s->term.rows);
        jbuf_append(&res, ",\"text\":");
        jbuf_append_json_string(&res, text ? text : "", text ? tlen : 0u);
        jbuf_append(&res, "}}\n");
        free(text);
        return res.data;
    }

    if (strcmp(method, "set_user_var") == 0) {
        Session *s = resolve_target_session(app, params, plen, nullptr);
        char name[TERM_USER_VAR_KEY_MAX];
        char value[TERM_USER_VAR_VAL_MAX] = "";

        if (!s) {
            jbuf_free(&res);
            return make_ipc_error(id_raw, id_len, "tab not found");
        }
        if (!json_get_string(params, plen, "name", name, sizeof name, nullptr)) {
            jbuf_free(&res);
            return make_ipc_error(id_raw, id_len, "missing name");
        }
        (void)json_get_string(params, plen, "value", value, sizeof value, nullptr);
        if (!app_set_session_user_var(app, s, name, value)) {
            jbuf_free(&res);
            return make_ipc_error(id_raw, id_len, "invalid user var name or table full");
        }
        s->lua_tab_title_valid = false;
        if (app->lua_render)
            lua_render_invalidate(app->lua_render);
        app->needs_redraw = true;
        jbuf_append(&res, "{\"tab_id\":");
        jbuf_append_uint(&res, s->tab_id);
        jbuf_append(&res, ",\"name\":");
        jbuf_append_cstr(&res, name);
        jbuf_append(&res, ",\"value\":");
        jbuf_append_cstr(&res, value);
        jbuf_append(&res, "}}\n");
        return res.data;
    }

    if (strcmp(method, "get_user_vars") == 0) {
        Session *s = resolve_target_session(app, params, plen, nullptr);
        if (!s) {
            jbuf_free(&res);
            return make_ipc_error(id_raw, id_len, "tab not found");
        }
        jbuf_append(&res, "{\"tab_id\":");
        jbuf_append_uint(&res, s->tab_id);
        jbuf_append(&res, ",\"user_vars\":");
        append_user_vars_json(&res, &s->term);
        jbuf_append(&res, "}}\n");
        return res.data;
    }

    if (strcmp(method, "notify") == 0) {
        char title[TERM_NOTIFICATION_TITLE] = "Termica";
        char body[TERM_NOTIFICATION_BODY] = "";
        char level[16] = "info";
        bool desktop = false;
        ToastKind kind = TOAST_INFO;

        (void)json_get_string(params, plen, "title", title, sizeof title, nullptr);
        if (!json_get_string(params, plen, "body", body, sizeof body, nullptr)) {
            jbuf_free(&res);
            return make_ipc_error(id_raw, id_len, "missing body");
        }
        (void)json_get_string(params, plen, "level", level, sizeof level, nullptr);
        (void)json_get_bool(params, plen, "desktop", &desktop);
        if (strcmp(level, "warning") == 0 || strcmp(level, "warn") == 0)
            kind = TOAST_WARNING;
        else if (strcmp(level, "error") == 0)
            kind = TOAST_ERROR;

        toast_show(kind, body);
        app->needs_redraw = true;
        if (desktop && app->settings.notifications == SETTINGS_OSC52_ALLOW) {
            desktop_signal_notify(true, title, strlen(title), body, strlen(body));
        }
        jbuf_append(&res, "{\"shown\":true}}\n");
        return res.data;
    }

    if (strcmp(method, "set_progress") == 0) {
        Session *s = resolve_target_session(app, params, plen, nullptr);
        char state_str[32] = "none";
        int64_t progress = -1;
        typeof(s->term.progress.state) st = GHOSTTY_TERMINAL_PROGRESS_STATE_REMOVE;

        if (!s) {
            jbuf_free(&res);
            return make_ipc_error(id_raw, id_len, "tab not found");
        }
        (void)json_get_string(params, plen, "state", state_str, sizeof state_str, nullptr);
        (void)json_get_int64(params, plen, "progress", &progress);
        if (strcmp(state_str, "normal") == 0 || strcmp(state_str, "set") == 0)
            st = GHOSTTY_TERMINAL_PROGRESS_STATE_SET;
        else if (strcmp(state_str, "error") == 0)
            st = GHOSTTY_TERMINAL_PROGRESS_STATE_ERROR;
        else if (strcmp(state_str, "indeterminate") == 0)
            st = GHOSTTY_TERMINAL_PROGRESS_STATE_INDETERMINATE;
        else if (strcmp(state_str, "paused") == 0)
            st = GHOSTTY_TERMINAL_PROGRESS_STATE_PAUSE;
        else
            st = GHOSTTY_TERMINAL_PROGRESS_STATE_REMOVE;

        if (progress < 0) progress = -1;
        if (progress > 100) progress = 100;
        s->term.progress.state = st;
        s->term.progress.progress = (int8_t)progress;
        s->term.progress_changed = true;
        app->needs_redraw = true;
        jbuf_append(&res, "{\"state\":");
        jbuf_append_cstr(&res, state_str);
        jbuf_append(&res, ",\"progress\":");
        jbuf_append_int(&res, progress);
        jbuf_append(&res, "}}\n");
        return res.data;
    }

    jbuf_free(&res);
    return make_ipc_error(id_raw, id_len, "unknown method");
}

static char *dispatch_to_main_thread(IpcServer *server, const char *req, size_t req_len,
                                     uint32_t client_pid)
{
    IpcJob job = {
        .request = req,
        .request_len = req_len,
        .client_pid = client_pid,
        .response = nullptr,
        .done = false,
        .next = nullptr
    };
    SDL_Event ev;

    SDL_LockMutex(server->mutex);
    if (server->stopping) {
        SDL_UnlockMutex(server->mutex);
        return make_ipc_error(nullptr, 0u, "server stopping");
    }
    if (server->tail)
        server->tail->next = &job;
    else
        server->head = &job;
    server->tail = &job;

    SDL_zero(ev);
    ev.type = SDL_EVENT_USER;
    ev.user.code = APP_EVENT_IPC;
    SDL_PushEvent(&ev);

    while (!job.done && !server->stopping)
        SDL_WaitConditionTimeout(server->cond, server->mutex, 100);

    if (!job.done) {
        /* Unlink job if stopping before main thread ran it. */
        IpcJob **pp = &server->head;
        IpcJob *prev = nullptr;
        while (*pp) {
            if (*pp == &job) {
                *pp = job.next;
                if (server->tail == &job)
                    server->tail = prev;
                break;
            }
            prev = *pp;
            pp = &(*pp)->next;
        }
        SDL_UnlockMutex(server->mutex);
        return make_ipc_error(nullptr, 0u, "server stopping");
    }
    SDL_UnlockMutex(server->mutex);
    return job.response ? job.response : make_ipc_error(nullptr, 0u, "empty response");
}

void ipc_pump(IpcServer *server, App *app)
{
    if (!server)
        return;
    for (;;) {
        IpcJob *job = nullptr;
        SDL_LockMutex(server->mutex);
        if (server->head) {
            job = server->head;
            server->head = job->next;
            if (!server->head)
                server->tail = nullptr;
        }
        SDL_UnlockMutex(server->mutex);
        if (!job)
            break;

        IpcCall call = { .pid = job->client_pid };
        job->response = execute_ipc_request(server, app, job->request, job->request_len, &call);

        SDL_LockMutex(server->mutex);
        job->done = true;
        SDL_BroadcastCondition(server->cond);
        SDL_UnlockMutex(server->mutex);
    }
}

bool ipc_replay_approved(App *app, ApprovalRequest *r, char *error, size_t error_cap)
{
    IpcCall call = { .pid = 0, .replay = true, .pinned_tab = r->target_tab };
    const char *result = nullptr;
    size_t result_len = 0;
    bool ok = false;
    JsonBuf req;
    char *resp;
    size_t resp_len;

    if (error && error_cap)
        error[0] = '\0';
    if (!r->payload || (r->kind != APPROVAL_SEND_TEXT && r->kind != APPROVAL_NEW_TAB))
        return false;
    jbuf_init(&req, r->payload_len + 64u);
    jbuf_append(&req, "{\"id\":0,\"method\":");
    jbuf_append(&req, r->kind == APPROVAL_SEND_TEXT ? "\"send_text\"" : "\"new_tab\"");
    jbuf_append(&req, ",\"params\":");
    jbuf_append_mem(&req, r->payload, r->payload_len);
    jbuf_append(&req, "}");
    if (req.oom) {
        jbuf_free(&req);
        return false;
    }
    resp = execute_ipc_request(nullptr, app, req.data, req.len, &call);
    jbuf_free(&req);
    if (!resp)
        return false;
    resp_len = strlen(resp);
    if (json_get_bool(resp, resp_len, "ok", &ok) && ok &&
        json_find_field(resp, resp_len, "result", &result, &result_len)) {
        int64_t value = 0;
        if (json_get_int64(result, result_len, "tab_id", &value) && value > 0)
            r->result_tab_id = (uint64_t)value;
        if (json_get_int64(result, result_len, "bytes_sent", &value) && value > 0)
            r->result_bytes = (uint64_t)value;
    } else {
        ok = false;
        if (error && error_cap)
            (void)json_get_string(resp, resp_len, "error", error, error_cap, nullptr);
    }
    free(resp);
    return ok;
}

/* ------------------------------------------------------------------------- */
/* Platform transport: Windows Named Pipe / POSIX Unix Domain Socket         */
/* ------------------------------------------------------------------------- */

#ifdef _WIN32

static bool win_overlapped_wait(HANDLE handle, OVERLAPPED *ov, HANDLE stop_event,
                                DWORD timeout_ms, DWORD *out_bytes)
{
    HANDLE handles[2] = { stop_event, ov->hEvent };
    DWORD wait = WaitForMultipleObjects(2, handles, FALSE, timeout_ms);
    if (wait == WAIT_OBJECT_0 + 1)
        return GetOverlappedResult(handle, ov, out_bytes, FALSE) != 0;
    CancelIoEx(handle, ov);
    return false;
}

static bool win_read_line(HANDLE pipe, HANDLE stop_event, char *buf, size_t cap,
                          size_t *out_len)
{
    HANDLE ev = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    size_t used = 0;

    if (!ev)
        return false;
    while (used + 1u < cap) {
        OVERLAPPED ov;
        DWORD nread = 0;
        char chunk[1024];
        size_t to_read = sizeof chunk;
        if (to_read > cap - 1u - used)
            to_read = cap - 1u - used;

        ZeroMemory(&ov, sizeof ov);
        ov.hEvent = ev;
        ResetEvent(ev);
        BOOL ok = ReadFile(pipe, chunk, (DWORD)to_read, &nread, &ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                if (!win_overlapped_wait(pipe, &ov, stop_event, IPC_IO_TIMEOUT_MS, &nread)) {
                    CloseHandle(ev);
                    return false;
                }
            } else if (err == ERROR_BROKEN_PIPE && used > 0) {
                break;
            } else {
                CloseHandle(ev);
                return false;
            }
        }
        if (nread == 0)
            break;
        for (DWORD i = 0; i < nread; i++) {
            buf[used++] = chunk[i];
            if (chunk[i] == '\n') {
                buf[used] = '\0';
                *out_len = used;
                CloseHandle(ev);
                return true;
            }
        }
    }
    CloseHandle(ev);
    buf[used] = '\0';
    *out_len = used;
    return used > 0;
}

static void win_write_all(HANDLE pipe, HANDLE stop_event, const char *data, size_t len)
{
    HANDLE ev = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    size_t sent = 0;

    if (!ev)
        return;
    while (sent < len) {
        OVERLAPPED ov;
        DWORD nwritten = 0;
        ZeroMemory(&ov, sizeof ov);
        ov.hEvent = ev;
        ResetEvent(ev);
        BOOL ok = WriteFile(pipe, data + sent, (DWORD)(len - sent), &nwritten, &ov);
        if (!ok) {
            if (GetLastError() == ERROR_IO_PENDING) {
                if (!win_overlapped_wait(pipe, &ov, stop_event, IPC_IO_TIMEOUT_MS, &nwritten))
                    break;
            } else {
                break;
            }
        }
        if (nwritten == 0)
            break;
        sent += nwritten;
    }
    FlushFileBuffers(pipe);
    CloseHandle(ev);
}

static int SDLCALL ipc_thread_main(void *userdata)
{
    IpcServer *server = (IpcServer *)userdata;
    char *req_buf = (char *)malloc(IPC_MAX_REQUEST_BYTES);
    HANDLE conn_ev = CreateEventA(nullptr, TRUE, FALSE, nullptr);

    if (!req_buf || !conn_ev) {
        free(req_buf);
        if (conn_ev) CloseHandle(conn_ev);
        return 0;
    }

    while (!server->stopping) {
        HANDLE pipe = CreateNamedPipeA(
            server->path,
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            PIPE_UNLIMITED_INSTANCES,
            65536, 65536, 0, nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            Sleep(50);
            continue;
        }

        OVERLAPPED ov;
        ZeroMemory(&ov, sizeof ov);
        ov.hEvent = conn_ev;
        ResetEvent(conn_ev);
        BOOL connected = ConnectNamedPipe(pipe, &ov);
        if (!connected) {
            DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                HANDLE handles[2] = { server->stop_event, conn_ev };
                DWORD wait = WaitForMultipleObjects(2, handles, FALSE, INFINITE);
                if (wait != WAIT_OBJECT_0 + 1) {
                    CancelIoEx(pipe, &ov);
                    CloseHandle(pipe);
                    break;
                }
                DWORD dummy = 0;
                connected = GetOverlappedResult(pipe, &ov, &dummy, FALSE);
            } else if (err == ERROR_PIPE_CONNECTED) {
                connected = TRUE;
            }
        }

        if (connected && !server->stopping) {
            size_t req_len = 0;
            ULONG client_pid = 0;

            /* IP-306: the pane a request comes from is the one whose job
             * holds this process, whatever the request claims. */
            if (!GetNamedPipeClientProcessId(pipe, &client_pid))
                client_pid = 0;
            if (win_read_line(pipe, server->stop_event, req_buf,
                              IPC_MAX_REQUEST_BYTES, &req_len)) {
                char *reply = dispatch_to_main_thread(server, req_buf, req_len,
                                                      (uint32_t)client_pid);
                if (reply) {
                    win_write_all(pipe, server->stop_event, reply, strlen(reply));
                    free(reply);
                }
            }
            DisconnectNamedPipe(pipe);
        }
        CloseHandle(pipe);
    }

    CloseHandle(conn_ev);
    free(req_buf);
    return 0;
}

bool ipc_client_call(const char *socket_path, const char *request_json,
                     char **out_response, char *error, size_t error_cap)
{
    HANDLE pipe = INVALID_HANDLE_VALUE;
    JsonBuf resp;
    size_t req_len;
    DWORD written = 0;

    if (out_response)
        *out_response = nullptr;
    if (error && error_cap)
        error[0] = '\0';
    if (!socket_path || !socket_path[0] || !request_json) {
        if (error && error_cap)
            SDL_snprintf(error, error_cap, "missing IPC socket path");
        return false;
    }

    for (int attempt = 0; attempt < 20; attempt++) {
        pipe = CreateFileA(socket_path, GENERIC_READ | GENERIC_WRITE, 0,
                           nullptr, OPEN_EXISTING, 0, nullptr);
        if (pipe != INVALID_HANDLE_VALUE)
            break;
        if (GetLastError() != ERROR_PIPE_BUSY)
            break;
        WaitNamedPipeA(socket_path, 200);
    }
    if (pipe == INVALID_HANDLE_VALUE) {
        if (error && error_cap)
            SDL_snprintf(error, error_cap, "could not connect to %s (err %lu)",
                         socket_path, (unsigned long)GetLastError());
        return false;
    }

    req_len = strlen(request_json);
    if (!WriteFile(pipe, request_json, (DWORD)req_len, &written, nullptr) ||
        written != req_len) {
        CloseHandle(pipe);
        if (error && error_cap)
            SDL_snprintf(error, error_cap, "failed to write IPC request");
        return false;
    }
    if (req_len == 0 || request_json[req_len - 1u] != '\n') {
        char nl = '\n';
        (void)WriteFile(pipe, &nl, 1, &written, nullptr);
    }
    FlushFileBuffers(pipe);

    jbuf_init(&resp, 512u);
    for (;;) {
        char chunk[2048];
        DWORD nread = 0;
        if (!ReadFile(pipe, chunk, sizeof chunk, &nread, nullptr) || nread == 0)
            break;
        jbuf_append_mem(&resp, chunk, (size_t)nread);
        if (resp.len >= IPC_MAX_RESPONSE_BYTES ||
            memchr(chunk, '\n', (size_t)nread) != nullptr)
            break;
    }
    CloseHandle(pipe);

    if (resp.oom || resp.len == 0) {
        jbuf_free(&resp);
        if (error && error_cap)
            SDL_snprintf(error, error_cap, "empty IPC response");
        return false;
    }
    if (out_response)
        *out_response = resp.data;
    else
        jbuf_free(&resp);
    return true;
}

#else /* POSIX */

/* IP-306: the connecting process, from the kernel; 0 when unknown. */
static uint32_t peer_pid(int fd)
{
#if defined(__linux__)
    struct ucred cred;
    socklen_t len = sizeof cred;

    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) == 0 && cred.pid > 0)
        return (uint32_t)cred.pid;
#elif defined(__APPLE__) && defined(LOCAL_PEERPID)
    pid_t pid = 0;
    socklen_t len = sizeof pid;

    if (getsockopt(fd, SOL_LOCAL, LOCAL_PEERPID, &pid, &len) == 0 && pid > 0)
        return (uint32_t)pid;
#else
    (void)fd;
#endif
    return 0;
}

static int SDLCALL ipc_thread_main(void *userdata)
{
    IpcServer *server = (IpcServer *)userdata;
    char *req_buf = (char *)malloc(IPC_MAX_REQUEST_BYTES);
    if (!req_buf)
        return 0;

    while (!server->stopping) {
        struct pollfd fds[2];
        fds[0].fd = server->stop_pipe[0];
        fds[0].events = POLLIN;
        fds[1].fd = server->listen_fd;
        fds[1].events = POLLIN;

        int pr = poll(fds, 2, -1);
        if (pr <= 0)
            continue;
        if (fds[0].revents & POLLIN)
            break;
        if (!(fds[1].revents & POLLIN))
            continue;

        int cfd = accept(server->listen_fd, nullptr, nullptr);
        if (cfd < 0)
            continue;

        struct timeval tv = { .tv_sec = IPC_IO_TIMEOUT_MS / 1000, .tv_usec = 0 };
        setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        setsockopt(cfd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);

        size_t used = 0;
        while (used + 1u < IPC_MAX_REQUEST_BYTES) {
            ssize_t n = read(cfd, req_buf + used, IPC_MAX_REQUEST_BYTES - 1u - used);
            if (n <= 0)
                break;
            used += (size_t)n;
            if (memchr(req_buf + used - (size_t)n, '\n', (size_t)n) != nullptr)
                break;
        }
        req_buf[used] = '\0';
        if (used > 0 && !server->stopping) {
            char *reply = dispatch_to_main_thread(server, req_buf, used, peer_pid(cfd));
            if (reply) {
                size_t rlen = strlen(reply);
                size_t off = 0;
                while (off < rlen) {
                    ssize_t w = write(cfd, reply + off, rlen - off);
                    if (w <= 0) break;
                    off += (size_t)w;
                }
                free(reply);
            }
        }
        close(cfd);
    }

    free(req_buf);
    return 0;
}

bool ipc_client_call(const char *socket_path, const char *request_json,
                     char **out_response, char *error, size_t error_cap)
{
    int fd;
    struct sockaddr_un addr;
    size_t req_len;
    JsonBuf resp;

    if (out_response)
        *out_response = nullptr;
    if (error && error_cap)
        error[0] = '\0';
    if (!socket_path || !socket_path[0] || !request_json) {
        if (error && error_cap)
            SDL_snprintf(error, error_cap, "missing IPC socket path");
        return false;
    }

    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        if (error && error_cap)
            SDL_snprintf(error, error_cap, "socket failed: %s", strerror(errno));
        return false;
    }
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    if (strlen(socket_path) >= sizeof addr.sun_path) {
        close(fd);
        if (error && error_cap)
            SDL_snprintf(error, error_cap, "IPC socket path too long");
        return false;
    }
    SDL_strlcpy(addr.sun_path, socket_path, sizeof addr.sun_path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        close(fd);
        if (error && error_cap)
            SDL_snprintf(error, error_cap, "could not connect to %s: %s",
                         socket_path, strerror(errno));
        return false;
    }

    req_len = strlen(request_json);
    size_t off = 0;
    while (off < req_len) {
        ssize_t w = write(fd, request_json + off, req_len - off);
        if (w <= 0) {
            close(fd);
            if (error && error_cap)
                SDL_snprintf(error, error_cap, "failed to write IPC request");
            return false;
        }
        off += (size_t)w;
    }
    if (req_len == 0 || request_json[req_len - 1u] != '\n') {
        char nl = '\n';
        (void)write(fd, &nl, 1u);
    }

    jbuf_init(&resp, 512u);
    for (;;) {
        char chunk[2048];
        ssize_t n = read(fd, chunk, sizeof chunk);
        if (n <= 0)
            break;
        jbuf_append_mem(&resp, chunk, (size_t)n);
        if (resp.len >= IPC_MAX_RESPONSE_BYTES ||
            memchr(chunk, '\n', (size_t)n) != nullptr)
            break;
    }
    close(fd);

    if (resp.oom || resp.len == 0) {
        jbuf_free(&resp);
        if (error && error_cap)
            SDL_snprintf(error, error_cap, "empty IPC response");
        return false;
    }
    if (out_response)
        *out_response = resp.data;
    else
        jbuf_free(&resp);
    return true;
}

#endif

IpcServer *ipc_start(const char *custom_path, char *error, size_t error_cap)
{
    IpcServer *server = (IpcServer *)calloc(1u, sizeof *server);

    if (error && error_cap)
        error[0] = '\0';
    if (!server) {
        if (error && error_cap)
            SDL_snprintf(error, error_cap, "out of memory");
        return nullptr;
    }

    if (custom_path && custom_path[0]) {
        SDL_strlcpy(server->path, custom_path, sizeof server->path);
        server->owns_discovery = false;
    } else {
        if (!default_ipc_path(server->path, sizeof server->path)) {
            free(server);
            if (error && error_cap)
                SDL_snprintf(error, error_cap, "could not build IPC path");
            return nullptr;
        }
        server->owns_discovery = true;
    }

    server->mutex = SDL_CreateMutex();
    server->cond = SDL_CreateCondition();
    if (!server->mutex || !server->cond) {
        if (server->cond) SDL_DestroyCondition(server->cond);
        if (server->mutex) SDL_DestroyMutex(server->mutex);
        free(server);
        return nullptr;
    }

#ifdef _WIN32
    server->stop_event = CreateEventA(nullptr, TRUE, FALSE, nullptr);
    if (!server->stop_event) {
        SDL_DestroyCondition(server->cond);
        SDL_DestroyMutex(server->mutex);
        free(server);
        return nullptr;
    }
#else
    server->listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (server->listen_fd < 0 || pipe(server->stop_pipe) != 0) {
        if (server->listen_fd >= 0) close(server->listen_fd);
        SDL_DestroyCondition(server->cond);
        SDL_DestroyMutex(server->mutex);
        free(server);
        if (error && error_cap)
            SDL_snprintf(error, error_cap, "could not create IPC socket");
        return nullptr;
    }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    if (strlen(server->path) >= sizeof addr.sun_path) {
        close(server->stop_pipe[0]);
        close(server->stop_pipe[1]);
        close(server->listen_fd);
        SDL_DestroyCondition(server->cond);
        SDL_DestroyMutex(server->mutex);
        free(server);
        if (error && error_cap)
            SDL_snprintf(error, error_cap, "IPC socket path too long");
        return nullptr;
    }
    SDL_strlcpy(addr.sun_path, server->path, sizeof addr.sun_path);
    unlink(server->path);
    if (bind(server->listen_fd, (struct sockaddr *)&addr, sizeof addr) != 0 ||
        chmod(server->path, 0600) != 0 ||
        listen(server->listen_fd, 8) != 0) {
        if (error && error_cap)
            SDL_snprintf(error, error_cap, "bind/listen failed: %s", strerror(errno));
        unlink(server->path);
        close(server->stop_pipe[0]);
        close(server->stop_pipe[1]);
        close(server->listen_fd);
        SDL_DestroyCondition(server->cond);
        SDL_DestroyMutex(server->mutex);
        free(server);
        return nullptr;
    }
#endif

    if (server->owns_discovery)
        write_discovery_file(server->path);

    server->thread = SDL_CreateThread(ipc_thread_main, "termica-ipc", server);
    if (!server->thread) {
        ipc_stop(server);
        if (error && error_cap)
            SDL_snprintf(error, error_cap, "could not start IPC thread");
        return nullptr;
    }
    return server;
}

void ipc_stop(IpcServer *server)
{
    if (!server)
        return;

    SDL_LockMutex(server->mutex);
    server->stopping = true;
    SDL_BroadcastCondition(server->cond);
    SDL_UnlockMutex(server->mutex);

#ifdef _WIN32
    if (server->stop_event)
        SetEvent(server->stop_event);
#else
    if (server->stop_pipe[1] >= 0) {
        char b = 1;
        (void)write(server->stop_pipe[1], &b, 1u);
    }
#endif

    if (server->thread)
        SDL_WaitThread(server->thread, nullptr);

#ifdef _WIN32
    if (server->stop_event)
        CloseHandle(server->stop_event);
#else
    if (server->listen_fd >= 0)
        close(server->listen_fd);
    if (server->stop_pipe[0] >= 0)
        close(server->stop_pipe[0]);
    if (server->stop_pipe[1] >= 0)
        close(server->stop_pipe[1]);
    unlink(server->path);
#endif

    if (server->owns_discovery)
        remove_discovery_file_if_owned(server->path);

    SDL_DestroyCondition(server->cond);
    SDL_DestroyMutex(server->mutex);
    free(server);
}

const char *ipc_path(const IpcServer *server)
{
    return server ? server->path : "";
}

/* ------------------------------------------------------------------------- */
/* Built-in MCP stdio server (`termica ctl mcp`)                             */
/* ------------------------------------------------------------------------- */

static const char MCP_TOOLS_LIST_JSON[] =
    "{\"tools\":["
    "{\"name\":\"termica_list_tabs\","
     "\"description\":\"List open Termica tabs with tab_id, title, cwd, command_running, dimensions, and agent user_vars.\","
     "\"inputSchema\":{\"type\":\"object\",\"properties\":{}}},"
    "{\"name\":\"termica_new_tab\","
     "\"description\":\"Open a new Termica tab, optionally running a command in a working directory with env and user_vars. With approvals on, a tab that runs a command waits until the user approves it in Termica.\","
     "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
       "\"command\":{\"type\":\"array\",\"items\":{\"type\":\"string\"},\"description\":\"Optional argv command to run\"},"
       "\"cwd\":{\"type\":\"string\",\"description\":\"Optional working directory\"},"
       "\"env\":{\"type\":\"object\",\"additionalProperties\":{\"type\":\"string\"},\"description\":\"Optional extra environment variables\"},"
       "\"user_vars\":{\"type\":\"object\",\"additionalProperties\":{\"type\":\"string\"},\"description\":\"Optional initial tab user variables\"},"
       "\"activate\":{\"type\":\"boolean\",\"description\":\"Focus the new tab (default true)\"}"
     "}}},"
    "{\"name\":\"termica_close_tab\","
     "\"description\":\"Close a Termica tab by tab_id (defaults to active tab).\","
     "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
       "\"tab_id\":{\"type\":\"integer\",\"description\":\"Target tab_id\"}"
     "}}},"
    "{\"name\":\"termica_focus_tab\","
     "\"description\":\"Focus/switch to a Termica tab by tab_id or 1-based tab_index.\","
     "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
       "\"tab_id\":{\"type\":\"integer\"},"
       "\"tab_index\":{\"type\":\"integer\"}"
     "}}},"
    "{\"name\":\"termica_send_text\","
     "\"description\":\"Send text or keystrokes to a Termica tab (set submit=true to append Enter). With approvals on, text that contains Enter waits until the user approves it in Termica; a denial comes back as an error.\","
     "\"inputSchema\":{\"type\":\"object\",\"required\":[\"text\"],\"properties\":{"
       "\"tab_id\":{\"type\":\"integer\"},"
       "\"text\":{\"type\":\"string\"},"
       "\"submit\":{\"type\":\"boolean\"}"
     "}}},"
    "{\"name\":\"termica_read_screen\","
     "\"description\":\"Read plain text from a Termica tab (visible viewport, selection, or scrollback tail).\","
     "\"inputSchema\":{\"type\":\"object\",\"properties\":{"
       "\"tab_id\":{\"type\":\"integer\"},"
       "\"scope\":{\"type\":\"string\",\"enum\":[\"visible\",\"selection\",\"scrollback\"]},"
       "\"max_lines\":{\"type\":\"integer\",\"description\":\"Max lines when scope=scrollback (default 200)\"}"
     "}}},"
    "{\"name\":\"termica_set_user_var\","
     "\"description\":\"Set or clear a per-tab user variable (e.g. AGENT_NAME, AGENT_STATE, AGENT_TASK, AGENT_MODEL).\","
     "\"inputSchema\":{\"type\":\"object\",\"required\":[\"name\"],\"properties\":{"
       "\"tab_id\":{\"type\":\"integer\"},"
       "\"name\":{\"type\":\"string\"},"
       "\"value\":{\"type\":\"string\",\"description\":\"Empty or omitted clears the variable\"}"
     "}}},"
    "{\"name\":\"termica_notify\","
     "\"description\":\"Show an in-window Termica toast and optionally a desktop notification.\","
     "\"inputSchema\":{\"type\":\"object\",\"required\":[\"body\"],\"properties\":{"
       "\"title\":{\"type\":\"string\"},"
       "\"body\":{\"type\":\"string\"},"
       "\"level\":{\"type\":\"string\",\"enum\":[\"info\",\"warning\",\"error\"]},"
       "\"desktop\":{\"type\":\"boolean\"}"
     "}}},"
    "{\"name\":\"termica_set_progress\","
     "\"description\":\"Set the taskbar/Dock progress indicator on a Termica tab.\","
     "\"inputSchema\":{\"type\":\"object\",\"required\":[\"state\"],\"properties\":{"
       "\"tab_id\":{\"type\":\"integer\"},"
       "\"state\":{\"type\":\"string\",\"enum\":[\"none\",\"normal\",\"error\",\"indeterminate\",\"paused\"]},"
       "\"progress\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":100}"
     "}}}"
    "]}";

static const char *mcp_tool_to_ipc_method(const char *tool)
{
    if (strcmp(tool, "termica_list_tabs") == 0)    return "list_tabs";
    if (strcmp(tool, "termica_new_tab") == 0)      return "new_tab";
    if (strcmp(tool, "termica_close_tab") == 0)    return "close_tab";
    if (strcmp(tool, "termica_focus_tab") == 0)    return "focus_tab";
    if (strcmp(tool, "termica_send_text") == 0)    return "send_text";
    if (strcmp(tool, "termica_read_screen") == 0)  return "read_screen";
    if (strcmp(tool, "termica_set_user_var") == 0) return "set_user_var";
    if (strcmp(tool, "termica_notify") == 0)       return "notify";
    if (strcmp(tool, "termica_set_progress") == 0) return "set_progress";
    return nullptr;
}

static bool ipc_call_waiting(const char *socket_path, const char *request, char **out_response,
                             char *error, size_t error_cap);

static char *mcp_handle_message(const char *socket_path,
                                const char *msg, size_t msg_len)
{
    const char *id_raw = nullptr;
    size_t id_len = 0;
    char method[128] = "";
    const char *params = "{}";
    size_t plen = 2u;
    JsonBuf out;

    bool has_id = json_find_field(msg, msg_len, "id", &id_raw, &id_len);
    if (!json_get_string(msg, msg_len, "method", method, sizeof method, nullptr))
        return nullptr;

    /* JSON-RPC notifications (no id) produce no reply. */
    if (!has_id || strncmp(method, "notifications/", 14u) == 0)
        return nullptr;

    (void)json_find_field(msg, msg_len, "params", &params, &plen);

    jbuf_init(&out, 512u);
    jbuf_append(&out, "{\"jsonrpc\":\"2.0\",\"id\":");
    jbuf_append_mem(&out, id_raw, id_len);

    if (strcmp(method, "initialize") == 0) {
        char proto[64] = "2024-11-05";
        (void)json_get_string(params, plen, "protocolVersion", proto, sizeof proto, nullptr);
        jbuf_append(&out, ",\"result\":{\"protocolVersion\":");
        jbuf_append_cstr(&out, proto);
        jbuf_append(&out, ",\"capabilities\":{\"tools\":{}},\"serverInfo\":{\"name\":\"termica\",\"version\":");
        jbuf_append_cstr(&out, diagnostics_version());
        jbuf_append(&out, "}}}\n");
        return out.data;
    }

    if (strcmp(method, "ping") == 0) {
        jbuf_append(&out, ",\"result\":{}}\n");
        return out.data;
    }

    if (strcmp(method, "tools/list") == 0) {
        jbuf_append(&out, ",\"result\":");
        jbuf_append(&out, MCP_TOOLS_LIST_JSON);
        jbuf_append(&out, "}\n");
        return out.data;
    }

    if (strcmp(method, "tools/call") == 0) {
        char tool_name[64] = "";
        const char *args = "{}";
        size_t args_len = 2u;
        const char *ipc_method;
        JsonBuf ipc_req;
        char *ipc_resp = nullptr;
        char err[256] = "";
        char discovered[256] = "";
        const char *target_sock = socket_path;

        if (!json_get_string(params, plen, "name", tool_name, sizeof tool_name, nullptr)) {
            jbuf_append(&out, ",\"error\":{\"code\":-32602,\"message\":\"missing tool name\"}}\n");
            return out.data;
        }
        ipc_method = mcp_tool_to_ipc_method(tool_name);
        if (!ipc_method) {
            jbuf_append(&out, ",\"error\":{\"code\":-32602,\"message\":\"unknown tool\"}}\n");
            return out.data;
        }
        (void)json_find_field(params, plen, "arguments", &args, &args_len);

        if (!target_sock || !target_sock[0]) {
            if (ipc_discover_path(discovered, sizeof discovered))
                target_sock = discovered;
        }

        jbuf_init(&ipc_req, args_len + 96u);
        jbuf_append(&ipc_req, "{\"id\":1,\"method\":");
        jbuf_append_cstr(&ipc_req, ipc_method);
        /* IP-306: the ledger records these calls as coming through MCP. */
        jbuf_append(&ipc_req, ",\"params\":{\"via\":\"mcp\"");
        {
            const char *a = json_skip_ws(args, args + args_len);
            const char *end = args + args_len;
            if (a < end && *a == '{') {
                const char *rest = json_skip_ws(a + 1, end);
                if (rest < end && *rest != '}')
                    jbuf_append_ch(&ipc_req, ',');
                jbuf_append_mem(&ipc_req, a + 1, (size_t)(end - (a + 1)));
            } else {
                jbuf_append_ch(&ipc_req, '}');
            }
        }
        jbuf_append(&ipc_req, "}\n");

        bool may_wait = strcmp(ipc_method, "send_text") == 0 || strcmp(ipc_method, "new_tab") == 0;
        if (!(may_wait ? ipc_call_waiting(target_sock, ipc_req.data, &ipc_resp, err, sizeof err)
                       : ipc_client_call(target_sock, ipc_req.data, &ipc_resp, err, sizeof err))) {
            jbuf_free(&ipc_req);
            jbuf_append(&out, ",\"result\":{\"content\":[{\"type\":\"text\",\"text\":");
            jbuf_append_cstr(&out, err[0] ? err : "could not reach Termica IPC (set config.terminal.ipc = true)");
            jbuf_append(&out, "}],\"isError\":true}}\n");
            return out.data;
        }
        jbuf_free(&ipc_req);

        bool ok_val = false;
        const char *res_val = nullptr;
        size_t res_len = 0;
        char ipc_err[256] = "";
        size_t resp_len = strlen(ipc_resp);
        if (json_get_bool(ipc_resp, resp_len, "ok", &ok_val) && ok_val &&
            json_find_field(ipc_resp, resp_len, "result", &res_val, &res_len)) {
            jbuf_append(&out, ",\"result\":{\"content\":[{\"type\":\"text\",\"text\":");
            jbuf_append_json_string(&out, res_val, res_len);
            jbuf_append(&out, "}],\"isError\":false}}\n");
        } else {
            (void)json_get_string(ipc_resp, resp_len, "error", ipc_err, sizeof ipc_err, nullptr);
            jbuf_append(&out, ",\"result\":{\"content\":[{\"type\":\"text\",\"text\":");
            jbuf_append_cstr(&out, ipc_err[0] ? ipc_err : ipc_resp);
            jbuf_append(&out, "}],\"isError\":true}}\n");
        }
        free(ipc_resp);
        return out.data;
    }

    jbuf_append(&out, ",\"error\":{\"code\":-32601,\"message\":\"method not found\"}}\n");
    return out.data;
}

static int run_mcp_stdio(const char *socket_path)
{
    char *line = (char *)malloc(IPC_MAX_REQUEST_BYTES);
    if (!line)
        return 1;

#ifdef _WIN32
    (void)_setmode(_fileno(stdin), _O_BINARY);
    (void)_setmode(_fileno(stdout), _O_BINARY);
#endif
    setvbuf(stdout, nullptr, _IONBF, 0);

    while (fgets(line, (int)IPC_MAX_REQUEST_BYTES, stdin)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1u] == '\n' || line[len - 1u] == '\r'))
            line[--len] = '\0';
        if (len == 0)
            continue;

        /* Also accept LSP/Content-Length framing if a host sends it. */
        if (strncmp(line, "Content-Length:", 15u) == 0) {
            long clen = strtol(line + 15u, nullptr, 10);
            /* Drain remaining headers until blank line. */
            while (fgets(line, (int)IPC_MAX_REQUEST_BYTES, stdin)) {
                size_t hlen = strlen(line);
                while (hlen > 0 && (line[hlen - 1u] == '\n' || line[hlen - 1u] == '\r'))
                    line[--hlen] = '\0';
                if (hlen == 0)
                    break;
            }
            if (clen <= 0 || (size_t)clen >= IPC_MAX_REQUEST_BYTES)
                continue;
            size_t got = fread(line, 1u, (size_t)clen, stdin);
            line[got] = '\0';
            char *reply = mcp_handle_message(socket_path, line, got);
            if (reply) {
                size_t rlen = strlen(reply);
                if (rlen > 0 && reply[rlen - 1u] == '\n')
                    rlen--;
                printf("Content-Length: %zu\r\n\r\n", rlen);
                fwrite(reply, 1u, rlen, stdout);
                fflush(stdout);
                free(reply);
            }
            continue;
        }

        char *reply = mcp_handle_message(socket_path, line, len);
        if (reply) {
            fwrite(reply, 1u, strlen(reply), stdout);
            fflush(stdout);
            free(reply);
        }
    }

    free(line);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* `termica ctl` CLI                                                         */
/* ------------------------------------------------------------------------- */

/* ------------------------------------------------------------------------- */
/* IP-306: waiting on the user from the client side                          */
/* ------------------------------------------------------------------------- */

typedef enum ApprovalOutcome : uint8_t {
    OUTCOME_APPROVED = 0,
    OUTCOME_DENIED,
    OUTCOME_ENDED,         /* expired or cancelled */
    OUTCOME_UNAVAILABLE,
} ApprovalOutcome;

/* One line on how a request ended, for an agent to read back. */
static void outcome_text(const char *state, const char *decided_by, char *out, size_t cap)
{
    if (strcmp(state, "denied") == 0) {
        if (strcmp(decided_by, "user") == 0)
            SDL_snprintf(out, cap, "denied by the user in Termica");
        else if (strcmp(decided_by, "queue_full") == 0)
            SDL_snprintf(out, cap, "denied: too many requests are already waiting");
        else if (strcmp(decided_by, "too_long") == 0)
            SDL_snprintf(out, cap, "denied: the command is too long to show for approval");
        else
            SDL_snprintf(out, cap, "denied (%s)", decided_by);
    } else if (strcmp(state, "expired") == 0) {
        SDL_snprintf(out, cap, "expired: nobody answered in time");
    } else if (strcmp(state, "cancelled") == 0) {
        if (strcmp(decided_by, "target_busy") == 0)
            SDL_snprintf(out, cap, "cancelled: the target tab was busy or gone when it was approved");
        else if (strcmp(decided_by, "closed") == 0)
            SDL_snprintf(out, cap, "cancelled: the pane or the window closed");
        else if (strcmp(decided_by, "agent") == 0)
            SDL_snprintf(out, cap, "cancelled by the agent");
        else
            SDL_snprintf(out, cap, "cancelled (%s)", decided_by);
    } else {
        SDL_snprintf(out, cap, "%s (%s)", state, decided_by);
    }
}

/* Polls approval_status every 250 ms until request `id` is decided. On
 * return *out_status holds the last status reply (caller frees). False when
 * the window could not be reached three times in a row. */
static bool poll_decision(const char *socket_path, uint64_t id, char **out_status,
                          char *error, size_t error_cap)
{
    char req[96];
    int failures = 0;

    *out_status = nullptr;
    SDL_snprintf(req, sizeof req,
                 "{\"id\":1,\"method\":\"approval_status\",\"params\":{\"request_id\":%" PRIu64
                 "}}\n", id);
    for (;;) {
        char *resp = nullptr;
        char state[24] = "";
        bool ok = false;

        if (!ipc_client_call(socket_path, req, &resp, error, error_cap)) {
            if (++failures >= 3)
                return false;
            SDL_Delay(250);
            continue;
        }
        failures = 0;
        if (!json_get_bool(resp, strlen(resp), "ok", &ok) || !ok) {
            if (error && error_cap)
                (void)json_get_string(resp, strlen(resp), "error", error, error_cap, nullptr);
            free(resp);
            return false;
        }
        const char *result = nullptr;
        size_t result_len = 0;
        if (json_find_field(resp, strlen(resp), "result", &result, &result_len))
            (void)json_get_string(result, result_len, "state", state, sizeof state, nullptr);
        if (state[0] && strcmp(state, "pending") != 0) {
            *out_status = resp;
            return true;
        }
        free(resp);
        SDL_Delay(250);
    }
}

/* Reads state and decided_by out of a status reply. */
static ApprovalOutcome status_outcome(const char *status, char *state, size_t state_cap,
                                      char *by, size_t by_cap)
{
    const char *result = nullptr;
    size_t result_len = 0;

    state[0] = by[0] = '\0';
    if (!json_find_field(status, strlen(status), "result", &result, &result_len))
        return OUTCOME_UNAVAILABLE;
    (void)json_get_string(result, result_len, "state", state, state_cap, nullptr);
    (void)json_get_string(result, result_len, "decided_by", by, by_cap, nullptr);
    if (strcmp(state, "approved") == 0)
        return OUTCOME_APPROVED;
    if (strcmp(state, "denied") == 0)
        return OUTCOME_DENIED;
    return OUTCOME_ENDED;
}

/* ipc_client_call for methods the window may hold for approval (send_text,
 * new_tab): a {"pending":id} reply is waited out, and what comes back is
 * the reply the call would have had, or an error naming the decision. */
static bool ipc_call_waiting(const char *socket_path, const char *request, char **out_response,
                             char *error, size_t error_cap)
{
    char *resp = nullptr;
    char *status = nullptr;
    const char *result = nullptr;
    size_t result_len = 0;
    int64_t pending = 0;
    bool ok = false;
    char state[24];
    char by[32];
    JsonBuf out;

    *out_response = nullptr;
    if (!ipc_client_call(socket_path, request, &resp, error, error_cap))
        return false;
    if (!json_get_bool(resp, strlen(resp), "ok", &ok) || !ok ||
        !json_find_field(resp, strlen(resp), "result", &result, &result_len) ||
        !json_get_int64(result, result_len, "pending", &pending) || pending <= 0) {
        *out_response = resp;
        return true;
    }
    free(resp);
    if (!poll_decision(socket_path, (uint64_t)pending, &status, error, error_cap))
        return false;
    jbuf_init(&out, 256u);
    if (status_outcome(status, state, sizeof state, by, sizeof by) == OUTCOME_APPROVED) {
        jbuf_append(&out, "{\"id\":1,\"ok\":true,\"result\":");
        if (json_find_field(status, strlen(status), "result", &result, &result_len) &&
            json_find_field(result, result_len, "result", &result, &result_len))
            jbuf_append_mem(&out, result, result_len);
        else
            jbuf_append(&out, "{}");
        jbuf_append(&out, "}\n");
    } else {
        char text[160];
        outcome_text(state, by, text, sizeof text);
        jbuf_append(&out, "{\"id\":1,\"ok\":false,\"error\":");
        jbuf_append_cstr(&out, text);
        jbuf_append(&out, ",\"state\":");
        jbuf_append_cstr(&out, state);
        jbuf_append(&out, ",\"decided_by\":");
        jbuf_append_cstr(&out, by);
        jbuf_append(&out, "}\n");
    }
    free(status);
    if (out.oom) {
        jbuf_free(&out);
        return false;
    }
    *out_response = out.data;
    return true;
}

typedef struct ApproveArgs {
    const char *command;
    size_t      command_len;
    const char *cwd;
    const char *agent;
    const char *reason;
    const char *shell;
    int64_t     timeout_s;
    bool        observe;
} ApproveArgs;

/* Steps 1 and 2 of the approve flow. Returns the exit code of `termica ctl
 * approve`: 0 approved, 1 denied, 2 expired or cancelled, 3 unavailable. */
static int request_approval(const char *socket_path, const ApproveArgs *a, int64_t *out_id,
                            char *state, size_t state_cap, char *by, size_t by_cap,
                            char *err, size_t err_cap)
{
    JsonBuf req;
    char *resp = nullptr;
    char *status = nullptr;
    bool ok = false;
    int code;

    *out_id = 0;
    state[0] = by[0] = '\0';
    jbuf_init(&req, a->command_len + 256u);
    jbuf_append(&req, "{\"id\":1,\"method\":");
    jbuf_append(&req, a->observe ? "\"approval_observe\"" : "\"approval_request\"");
    jbuf_append(&req, ",\"params\":{\"command\":");
    jbuf_append_json_string(&req, a->command, a->command_len);
    if (a->cwd && a->cwd[0]) {
        jbuf_append(&req, ",\"cwd\":");
        jbuf_append_cstr(&req, a->cwd);
    }
    if (a->agent && a->agent[0]) {
        jbuf_append(&req, ",\"agent\":");
        jbuf_append_cstr(&req, a->agent);
    }
    if (a->reason && a->reason[0]) {
        jbuf_append(&req, ",\"reason\":");
        jbuf_append_cstr(&req, a->reason);
    }
    if (a->shell && a->shell[0]) {
        jbuf_append(&req, ",\"shell\":");
        jbuf_append_cstr(&req, a->shell);
    }
    if (a->timeout_s > 0) {
        jbuf_append(&req, ",\"timeout_s\":");
        jbuf_append_int(&req, a->timeout_s);
    }
    jbuf_append(&req, "}}\n");
    if (req.oom || !socket_path || !socket_path[0] ||
        !ipc_client_call(socket_path, req.data, &resp, err, err_cap)) {
        jbuf_free(&req);
        if (err_cap && !err[0])
            SDL_snprintf(err, err_cap, "termica is not reachable");
        SDL_strlcpy(state, "unavailable", state_cap);
        return 3;
    }
    jbuf_free(&req);
    if (!json_get_bool(resp, strlen(resp), "ok", &ok) || !ok) {
        (void)json_get_string(resp, strlen(resp), "error", err, err_cap, nullptr);
        free(resp);
        SDL_strlcpy(state, "unavailable", state_cap);
        return 3;
    }
    if (a->observe) {
        free(resp);
        SDL_strlcpy(state, "observed", state_cap);
        return 0;
    }
    {
        const char *result = nullptr;
        size_t result_len = 0;
        if (json_find_field(resp, strlen(resp), "result", &result, &result_len))
            (void)json_get_int64(result, result_len, "request_id", out_id);
    }
    free(resp);
    if (*out_id <= 0 || !poll_decision(socket_path, (uint64_t)*out_id, &status, err, err_cap)) {
        if (err_cap && !err[0])
            SDL_snprintf(err, err_cap, "lost contact with termica");
        SDL_strlcpy(state, "unavailable", state_cap);
        return 3;
    }
    switch (status_outcome(status, state, state_cap, by, by_cap)) {
    case OUTCOME_APPROVED: code = 0; break;
    case OUTCOME_DENIED:   code = 1; break;
    case OUTCOME_ENDED:    code = 2; break;
    default:               code = 3; break;
    }
    free(status);
    return code;
}

/* The folder the client runs in, without a trailing separator. */
static char *current_dir(void)
{
    char *here = SDL_GetCurrentDirectory();

    if (here) {
        size_t n = strlen(here);
        while (n > 1u && (here[n - 1] == '/' || here[n - 1] == '\\') &&
               !(n == 3u && here[1] == ':'))
            here[--n] = '\0';
    }
    return here;
}

/* `termica ctl approve`: asks the window and waits. Exit codes: 0 approved,
 * 1 denied, 2 expired or cancelled, 3 Termica unavailable or approvals off. */
static int ctl_approve(const char *socket_path, int argc, char **argv, int i)
{
    ApproveArgs a = {};
    bool json = false;
    char *here = nullptr;
    JsonBuf line;
    char err[256] = "";
    char state[24] = "";
    char by[32] = "";
    char text[160] = "";
    int64_t id = 0;
    int code;

    while (i < argc) {
        if (strcmp(argv[i], "--cwd") == 0 && i + 1 < argc) {
            a.cwd = argv[i + 1];
            i += 2;
        } else if (strcmp(argv[i], "--agent") == 0 && i + 1 < argc) {
            a.agent = argv[i + 1];
            i += 2;
        } else if (strcmp(argv[i], "--reason") == 0 && i + 1 < argc) {
            a.reason = argv[i + 1];
            i += 2;
        } else if (strcmp(argv[i], "--shell") == 0 && i + 1 < argc) {
            a.shell = argv[i + 1];
            i += 2;
        } else if (strcmp(argv[i], "--timeout") == 0 && i + 1 < argc) {
            a.timeout_s = strtoll(argv[i + 1], nullptr, 10);
            i += 2;
        } else if (strcmp(argv[i], "--json") == 0) {
            json = true;
            i++;
        } else if (strcmp(argv[i], "--observe") == 0) {
            a.observe = true;
            i++;
        } else if (strcmp(argv[i], "--") == 0) {
            i++;
            break;
        } else {
            break;
        }
    }
    if (i >= argc) {
        fprintf(stderr, "termica ctl approve: missing command (put it after --)\n");
        return 3;
    }
    /* The command as the agent wrote it: arguments joined by spaces. */
    jbuf_init(&line, 256u);
    for (int k = i; k < argc; k++) {
        if (k > i)
            jbuf_append_ch(&line, ' ');
        jbuf_append(&line, argv[k]);
    }
    if (!a.cwd) {
        here = current_dir();
        a.cwd = here;
    }
    a.command = line.data ? line.data : "";
    a.command_len = line.len;
    code = request_approval(socket_path, &a, &id, state, sizeof state, by, sizeof by, err,
                            sizeof err);
    jbuf_free(&line);
    SDL_free(here);

    if (code == 3)
        SDL_strlcpy(text, err[0] ? err : "termica is not reachable", sizeof text);
    else if (a.observe)
        SDL_strlcpy(text, "recorded in the Termica ledger", sizeof text);
    else if (code == 0)
        SDL_strlcpy(text, "approved in Termica", sizeof text);
    else
        outcome_text(state, by, text, sizeof text);
    if (json) {
        JsonBuf o;
        jbuf_init(&o, 256u);
        jbuf_append_ch(&o, '{');
        if (id > 0) {
            jbuf_append(&o, "\"request_id\":");
            jbuf_append_int(&o, id);
            jbuf_append_ch(&o, ',');
        }
        jbuf_append(&o, "\"state\":");
        jbuf_append_cstr(&o, state);
        if (by[0]) {
            jbuf_append(&o, ",\"decided_by\":");
            jbuf_append_cstr(&o, by);
        }
        jbuf_append(&o, ",\"message\":");
        jbuf_append_cstr(&o, text);
        jbuf_append(&o, "}\n");
        if (o.data)
            fputs(o.data, stdout);
        jbuf_free(&o);
    } else if (code == 3) {
        fprintf(stderr, "termica ctl approve: %s\n", text);
    } else {
        printf("%s\n", text);
    }
    return code;
}

/* ---- termica ctl hook: harness hook payloads ---------------------------- */

/* A string field, decoded; "" when absent. Returns a malloc'd string or
 * nullptr when absent. Accepts a JSON array of strings too (joined). */
static char *field_text(const char *obj, size_t len, const char *key)
{
    const char *v = nullptr;
    size_t vlen = 0;
    char *out;

    if (!obj || !json_find_field(obj, len, key, &v, &vlen) || vlen < 2u)
        return nullptr;
    if (v[0] == '"') {
        out = (char *)malloc(vlen + 1u);
        if (out && !json_decode_string(v, vlen, out, vlen + 1u, nullptr)) {
            free(out);
            out = nullptr;
        }
        return out;
    }
    if (v[0] == '[') {
        JsonBuf b;
        const char *p = v + 1;
        const char *end = v + vlen - 1;
        jbuf_init(&b, vlen + 1u);
        while (p < end) {
            const char *e;
            char *part;
            p = json_skip_ws(p, end);
            if (p >= end || *p != '"')
                break;
            e = json_skip_value(p, end);
            if (!e)
                break;
            part = (char *)malloc((size_t)(e - p) + 1u);
            if (part && json_decode_string(p, (size_t)(e - p), part, (size_t)(e - p) + 1u,
                                           nullptr)) {
                if (b.len)
                    jbuf_append_ch(&b, ' ');
                jbuf_append(&b, part);
            }
            free(part);
            p = json_skip_ws(e, end);
            if (p < end && *p == ',')
                p++;
        }
        jbuf_append_ch(&b, '\0');
        if (b.oom) {
            jbuf_free(&b);
            return nullptr;
        }
        return b.data;
    }
    return nullptr;
}

/* A nested object field's raw text. */
static bool field_object(const char *obj, size_t len, const char *key, const char **out,
                         size_t *out_len)
{
    return obj && json_find_field(obj, len, key, out, out_len) && *out_len >= 2u &&
           (*out)[0] == '{';
}

static char *read_stdin_all(size_t *out_len)
{
    JsonBuf b;
    char chunk[4096];
    size_t n;

    jbuf_init(&b, 4096u);
    while ((n = fread(chunk, 1u, sizeof chunk, stdin)) > 0) {
        jbuf_append_mem(&b, chunk, n);
        if (b.len > 4u * 1024u * 1024u)
            break;
    }
    jbuf_append_ch(&b, '\0');
    if (b.oom) {
        jbuf_free(&b);
        return nullptr;
    }
    *out_len = b.len ? b.len - 1u : 0;
    return b.data;
}

/* Where a pre hook leaves the request id for its post hook. */
static bool pending_path(const char *key, char *out, size_t cap)
{
    const char *tmp = getenv("TMPDIR");
    char safe[96];
    size_t n = 0;

    if (!tmp || !tmp[0])
        tmp = getenv("TEMP");
    if (!tmp || !tmp[0])
        tmp = getenv("TMP");
#ifdef _WIN32
    if (!tmp || !tmp[0])
        tmp = ".";
#else
    if (!tmp || !tmp[0])
        tmp = "/tmp";
#endif
    for (const char *c = key; *c && n + 1 < sizeof safe; c++)
        if (isalnum((unsigned char)*c) || *c == '-' || *c == '_')
            safe[n++] = *c;
    safe[n] = '\0';
    if (!n)
        return false;
    SDL_snprintf(out, cap, "%s/termica-approvals", tmp);
    (void)SDL_CreateDirectory(out);
    return SDL_snprintf(out, cap, "%s/termica-approvals/%s", tmp, safe) < (int)cap;
}

static uint64_t wall_ms(void)
{
    SDL_Time now = 0;
    (void)SDL_GetCurrentTime(&now);
    return (uint64_t)(now / 1000000);
}

/* `termica ctl hook <harness> <pre|post|post-failure> [--timeout S]`: reads
 * the harness's hook payload on stdin, asks Termica for shell commands and
 * prints the decision in the harness's own format. Nothing is printed (the
 * harness's own flow applies) for other tools, an expired or cancelled
 * request, or when Termica cannot be reached. Never prints an allow it did
 * not get from the user or a rule. */
static int ctl_hook(const char *socket_path, int argc, char **argv, int i)
{
    const char *harness = i < argc ? argv[i++] : "";
    const char *phase = i < argc ? argv[i++] : "";
    int64_t timeout_s = 0;
    size_t in_len = 0;
    char *in;
    char *tool = nullptr;
    char *command = nullptr;
    char *cwd = nullptr;
    char *key = nullptr;
    const char *args = nullptr;
    size_t args_len = 0;
    bool shell_tool = false;
    int code = 0;

    while (i < argc) {
        if (strcmp(argv[i], "--timeout") == 0 && i + 1 < argc) {
            timeout_s = strtoll(argv[i + 1], nullptr, 10);
            i += 2;
        } else {
            i++;
        }
    }
    in = read_stdin_all(&in_len);
    if (!in)
        return 0;

    if (strcmp(harness, "claude") == 0 || strcmp(harness, "codex") == 0) {
        tool = field_text(in, in_len, "tool_name");
        shell_tool = tool && (strcmp(tool, "Bash") == 0 || strcmp(tool, "PowerShell") == 0);
        if (field_object(in, in_len, "tool_input", &args, &args_len))
            command = field_text(args, args_len, "command");
        cwd = field_text(in, in_len, "cwd");
        key = field_text(in, in_len, "tool_use_id");
    } else if (strcmp(harness, "copilot") == 0) {
        tool = field_text(in, in_len, "toolName");
        if (!tool)
            tool = field_text(in, in_len, "tool_name");
        shell_tool = tool && (SDL_strcasecmp(tool, "bash") == 0 ||
                              SDL_strcasecmp(tool, "powershell") == 0);
        if (field_object(in, in_len, "toolArgs", &args, &args_len) ||
            field_object(in, in_len, "tool_input", &args, &args_len)) {
            command = field_text(args, args_len, "command");
        } else {
            /* toolArgs may arrive as a JSON string holding the object. */
            char *raw = field_text(in, in_len, "toolArgs");
            if (raw)
                command = field_text(raw, strlen(raw), "command");
            free(raw);
        }
        cwd = field_text(in, in_len, "cwd");
    } else if (strcmp(harness, "antigravity") == 0) {
        const char *call = nullptr;
        size_t call_len = 0;
        if (field_object(in, in_len, "toolCall", &call, &call_len)) {
            tool = field_text(call, call_len, "name");
            if (field_object(call, call_len, "args", &args, &args_len))
                command = field_text(args, args_len, "CommandLine");
            key = field_text(call, call_len, "id");
        }
        shell_tool = tool && strcmp(tool, "run_command") == 0;
        cwd = field_text(in, in_len, "cwd");
    } else {
        fprintf(stderr, "termica ctl hook: unknown harness '%s' "
                        "(claude, codex, copilot, antigravity)\n", harness);
        free(in);
        return 2;
    }

    if (!shell_tool || !command || !command[0]) {
        /* Not a shell command: the harness decides as before. */
    } else if (strcmp(phase, "pre") == 0) {
        ApproveArgs a = {
            .command = command,
            .command_len = strlen(command),
            .cwd = cwd,
            .agent = harness,
            .shell = tool,
            .timeout_s = timeout_s,
        };
        char state[24] = "";
        char by[32] = "";
        char err[256] = "";
        char reason[200];
        int64_t id = 0;
        int answer = request_approval(socket_path, &a, &id, state, sizeof state, by,
                                      sizeof by, err, sizeof err);
        const char *decision = nullptr;

        if (answer == 0) {
            decision = "allow";
            SDL_strlcpy(reason, "Approved by the user in Termica", sizeof reason);
            if (key && id > 0) {
                char path[512];
                if (pending_path(key, path, sizeof path)) {
                    FILE *f = fopen(path, "wb");
                    if (f) {
                        fprintf(f, "%" PRId64 " %" PRIu64 "\n", id, wall_ms());
                        fclose(f);
                    }
                }
            }
        } else if (answer == 1) {
            char text[160];
            decision = "deny";
            outcome_text(state, by, text, sizeof text);
            SDL_snprintf(reason, sizeof reason, "Termica: %s", text);
        }
        /* Codex documents deny only: an approval leaves its own flow. */
        if (decision && strcmp(harness, "codex") == 0 && strcmp(decision, "allow") == 0)
            decision = nullptr;
        if (decision) {
            JsonBuf o;
            jbuf_init(&o, 256u);
            if (strcmp(harness, "claude") == 0 || strcmp(harness, "codex") == 0) {
                jbuf_append(&o, "{\"hookSpecificOutput\":{\"hookEventName\":\"PreToolUse\","
                                "\"permissionDecision\":");
                jbuf_append_cstr(&o, decision);
                jbuf_append(&o, ",\"permissionDecisionReason\":");
                jbuf_append_cstr(&o, reason);
                jbuf_append(&o, "}}\n");
            } else if (strcmp(harness, "copilot") == 0) {
                jbuf_append(&o, "{\"permissionDecision\":");
                jbuf_append_cstr(&o, decision);
                jbuf_append(&o, ",\"permissionDecisionReason\":");
                jbuf_append_cstr(&o, reason);
                jbuf_append(&o, "}\n");
            } else {
                jbuf_append(&o, "{\"decision\":");
                jbuf_append_cstr(&o, decision);
                jbuf_append(&o, ",\"reason\":");
                jbuf_append_cstr(&o, reason);
                jbuf_append(&o, "}\n");
            }
            if (o.data)
                fputs(o.data, stdout);
            jbuf_free(&o);
        }
    } else if ((strcmp(phase, "post") == 0 || strcmp(phase, "post-failure") == 0) && key) {
        char path[512];
        FILE *f;
        int64_t id = 0;
        uint64_t started = 0;
        int64_t exit_code = strcmp(phase, "post") == 0 ? 0 : 1;
        const char *resp = nullptr;
        size_t resp_len = 0;
        bool known = strcmp(harness, "claude") == 0;

        if (pending_path(key, path, sizeof path) && (f = fopen(path, "rb")) != nullptr) {
            if (fscanf(f, "%" SCNd64 " %" SCNu64, &id, &started) != 2)
                id = 0;
            fclose(f);
            (void)remove(path);
        }
        if (field_object(in, in_len, "tool_response", &resp, &resp_len) &&
            (json_get_int64(resp, resp_len, "exit_code", &exit_code) ||
             json_get_int64(resp, resp_len, "exitCode", &exit_code)))
            known = true;
        if (id > 0 && known && socket_path && socket_path[0]) {
            char req[256];
            char *reply = nullptr;
            char err[128] = "";
            uint64_t now = wall_ms();
            SDL_snprintf(req, sizeof req,
                         "{\"id\":1,\"method\":\"approval_report\",\"params\":{\"request_id\":%"
                         PRId64 ",\"exit_code\":%" PRId64 ",\"duration_ms\":%" PRIu64 "}}\n",
                         id, exit_code, now > started ? now - started : 0);
            if (ipc_client_call(socket_path, req, &reply, err, sizeof err))
                free(reply);
        }
    }
    free(tool);
    free(command);
    free(cwd);
    free(key);
    free(in);
    return code;
}

static void print_ctl_usage(void)
{
    fprintf(stderr,
            "usage: termica ctl [--socket <path>] <command> [args...]\n"
            "\n"
            "commands:\n"
            "  ping\n"
            "  list-tabs\n"
            "  new-tab [--cwd <dir>] [--no-activate] [--var K=V]... [-- <cmd>...]\n"
            "  close-tab [--tab <id>]\n"
            "  focus-tab --tab <id>\n"
            "  send-text [--tab <id>] [--submit] <text>\n"
            "  read-screen [--tab <id>] [--scope visible|selection|scrollback] [--max-lines N]\n"
            "  set-var [--tab <id>] <name> [value]\n"
            "  get-vars [--tab <id>]\n"
            "  notify [--title <t>] [--level info|warning|error] [--desktop] <body>\n"
            "  progress [--tab <id>] <none|normal|error|indeterminate|paused> [0-100]\n"
            "  approve [--cwd <dir>] [--agent <name>] [--reason <text>] [--shell <name>]\n"
            "          [--timeout <s>] [--observe] [--json] -- <command>\n"
            "      asks the user in Termica; exits 0 approved, 1 denied,\n"
            "      2 expired or cancelled, 3 Termica unavailable or approvals off\n"
            "  approval-report <request_id> <exit_code> [duration_ms]\n"
            "  hook <claude|codex|copilot|antigravity> <pre|post|post-failure> [--timeout S]\n"
            "      reads a harness hook payload on stdin and prints its decision\n"
            "  mcp   (run built-in stdio MCP server)\n"
            "\n"
            "With terminal.agent_approval on, send-text with a line break and new-tab\n"
            "with a command wait until the user approves them in Termica.\n");
}

static int64_t parse_default_tab_id(void)
{
    const char *env = getenv("TERMICA_TAB_ID");
    if (!env || !env[0])
        return 0;
    return strtoll(env, nullptr, 10);
}

int ipc_cli_main(int argc, char **argv)
{
    char socket_path[256] = "";
    int i = 2; /* argv[0] = termica, argv[1] = ctl */

    while (i < argc) {
        if (strcmp(argv[i], "--socket") == 0 && i + 1 < argc) {
            SDL_strlcpy(socket_path, argv[i + 1], sizeof socket_path);
            i += 2;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_ctl_usage();
            return 0;
        } else {
            break;
        }
    }
    if (i >= argc) {
        print_ctl_usage();
        return 2;
    }

    const char *cmd = argv[i++];
    if (strcmp(cmd, "mcp") == 0)
        return run_mcp_stdio(socket_path);
    if (strcmp(cmd, "approve") == 0 || strcmp(cmd, "hook") == 0) {
        if (!socket_path[0])
            (void)ipc_discover_path(socket_path, sizeof socket_path);
        return strcmp(cmd, "approve") == 0 ? ctl_approve(socket_path, argc, argv, i)
                                           : ctl_hook(socket_path, argc, argv, i);
    }

    if (!socket_path[0] && !ipc_discover_path(socket_path, sizeof socket_path)) {
        fprintf(stderr, "termica ctl: no active IPC endpoint found "
                        "(enable config.terminal.ipc = true or pass --socket)\n");
        return 1;
    }

    JsonBuf req;
    jbuf_init(&req, 256u);

    if (strcmp(cmd, "ping") == 0) {
        jbuf_append(&req, "{\"id\":1,\"method\":\"ping\",\"params\":{}}\n");
    } else if (strcmp(cmd, "list-tabs") == 0) {
        jbuf_append(&req, "{\"id\":1,\"method\":\"list_tabs\",\"params\":{}}\n");
    } else if (strcmp(cmd, "new-tab") == 0) {
        const char *cwd = nullptr;
        bool activate = true;
        int cmd_start = -1;
        const char *var_keys[16];
        const char *var_vals[16];
        int var_count = 0;

        while (i < argc) {
            if (strcmp(argv[i], "--cwd") == 0 && i + 1 < argc) {
                cwd = argv[i + 1];
                i += 2;
            } else if (strcmp(argv[i], "--no-activate") == 0) {
                activate = false;
                i++;
            } else if (strcmp(argv[i], "--var") == 0 && i + 1 < argc) {
                const char *eq = strchr(argv[i + 1], '=');
                if (eq && var_count < 16) {
                    var_keys[var_count] = argv[i + 1];
                    var_vals[var_count] = eq + 1;
                    var_count++;
                }
                i += 2;
            } else if (strcmp(argv[i], "--") == 0) {
                cmd_start = i + 1;
                break;
            } else {
                cmd_start = i;
                break;
            }
        }
        jbuf_append(&req, "{\"id\":1,\"method\":\"new_tab\",\"params\":{\"activate\":");
        jbuf_append(&req, activate ? "true" : "false");
        if (cwd) {
            jbuf_append(&req, ",\"cwd\":");
            jbuf_append_cstr(&req, cwd);
        }
        if (cmd_start >= 0 && cmd_start < argc) {
            jbuf_append(&req, ",\"command\":[");
            for (int k = cmd_start; k < argc; k++) {
                if (k > cmd_start) jbuf_append_ch(&req, ',');
                jbuf_append_cstr(&req, argv[k]);
            }
            jbuf_append_ch(&req, ']');
        }
        if (var_count > 0) {
            jbuf_append(&req, ",\"user_vars\":{");
            for (int k = 0; k < var_count; k++) {
                size_t klen = (size_t)(var_vals[k] - var_keys[k] - 1);
                if (k > 0) jbuf_append_ch(&req, ',');
                jbuf_append_json_string(&req, var_keys[k], klen);
                jbuf_append_ch(&req, ':');
                jbuf_append_cstr(&req, var_vals[k]);
            }
            jbuf_append_ch(&req, '}');
        }
        jbuf_append(&req, "}}\n");
    } else if (strcmp(cmd, "close-tab") == 0 || strcmp(cmd, "focus-tab") == 0) {
        int64_t tab_id = 0;
        while (i < argc) {
            if (strcmp(argv[i], "--tab") == 0 && i + 1 < argc) {
                tab_id = strtoll(argv[i + 1], nullptr, 10);
                i += 2;
            } else {
                i++;
            }
        }
        jbuf_append(&req, "{\"id\":1,\"method\":");
        jbuf_append_cstr(&req, strcmp(cmd, "close-tab") == 0 ? "close_tab" : "focus_tab");
        jbuf_append(&req, ",\"params\":{");
        if (tab_id > 0) {
            jbuf_append(&req, "\"tab_id\":");
            jbuf_append_int(&req, tab_id);
        }
        jbuf_append(&req, "}}\n");
    } else if (strcmp(cmd, "send-text") == 0) {
        int64_t tab_id = 0;
        bool submit = false;
        const char *text = nullptr;
        while (i < argc) {
            if (strcmp(argv[i], "--tab") == 0 && i + 1 < argc) {
                tab_id = strtoll(argv[i + 1], nullptr, 10);
                i += 2;
            } else if (strcmp(argv[i], "--submit") == 0) {
                submit = true;
                i++;
            } else {
                text = argv[i++];
                break;
            }
        }
        if (!text) {
            jbuf_free(&req);
            fprintf(stderr, "termica ctl send-text: missing text\n");
            return 2;
        }
        jbuf_append(&req, "{\"id\":1,\"method\":\"send_text\",\"params\":{\"text\":");
        jbuf_append_cstr(&req, text);
        jbuf_append(&req, ",\"submit\":");
        jbuf_append(&req, submit ? "true" : "false");
        if (tab_id > 0) {
            jbuf_append(&req, ",\"tab_id\":");
            jbuf_append_int(&req, tab_id);
        }
        jbuf_append(&req, "}}\n");
    } else if (strcmp(cmd, "read-screen") == 0) {
        int64_t tab_id = 0;
        const char *scope = "visible";
        int64_t max_lines = 200;
        while (i < argc) {
            if (strcmp(argv[i], "--tab") == 0 && i + 1 < argc) {
                tab_id = strtoll(argv[i + 1], nullptr, 10);
                i += 2;
            } else if (strcmp(argv[i], "--scope") == 0 && i + 1 < argc) {
                scope = argv[i + 1];
                i += 2;
            } else if (strcmp(argv[i], "--max-lines") == 0 && i + 1 < argc) {
                max_lines = strtoll(argv[i + 1], nullptr, 10);
                i += 2;
            } else {
                i++;
            }
        }
        jbuf_append(&req, "{\"id\":1,\"method\":\"read_screen\",\"params\":{\"scope\":");
        jbuf_append_cstr(&req, scope);
        jbuf_append(&req, ",\"max_lines\":");
        jbuf_append_int(&req, max_lines);
        if (tab_id > 0) {
            jbuf_append(&req, ",\"tab_id\":");
            jbuf_append_int(&req, tab_id);
        }
        jbuf_append(&req, "}}\n");
    } else if (strcmp(cmd, "set-var") == 0) {
        int64_t tab_id = parse_default_tab_id();
        const char *name = nullptr;
        const char *value = "";
        while (i < argc) {
            if (strcmp(argv[i], "--tab") == 0 && i + 1 < argc) {
                tab_id = strtoll(argv[i + 1], nullptr, 10);
                i += 2;
            } else if (!name) {
                name = argv[i++];
            } else {
                value = argv[i++];
                break;
            }
        }
        if (!name) {
            jbuf_free(&req);
            fprintf(stderr, "termica ctl set-var: missing variable name\n");
            return 2;
        }
        jbuf_append(&req, "{\"id\":1,\"method\":\"set_user_var\",\"params\":{\"name\":");
        jbuf_append_cstr(&req, name);
        jbuf_append(&req, ",\"value\":");
        jbuf_append_cstr(&req, value);
        if (tab_id > 0) {
            jbuf_append(&req, ",\"tab_id\":");
            jbuf_append_int(&req, tab_id);
        }
        jbuf_append(&req, "}}\n");
    } else if (strcmp(cmd, "get-vars") == 0) {
        int64_t tab_id = parse_default_tab_id();
        while (i < argc) {
            if (strcmp(argv[i], "--tab") == 0 && i + 1 < argc) {
                tab_id = strtoll(argv[i + 1], nullptr, 10);
                i += 2;
            } else {
                i++;
            }
        }
        jbuf_append(&req, "{\"id\":1,\"method\":\"get_user_vars\",\"params\":{");
        if (tab_id > 0) {
            jbuf_append(&req, "\"tab_id\":");
            jbuf_append_int(&req, tab_id);
        }
        jbuf_append(&req, "}}\n");
    } else if (strcmp(cmd, "notify") == 0) {
        const char *title = "Termica";
        const char *level = "info";
        bool desktop = false;
        const char *body = nullptr;
        while (i < argc) {
            if (strcmp(argv[i], "--title") == 0 && i + 1 < argc) {
                title = argv[i + 1];
                i += 2;
            } else if (strcmp(argv[i], "--level") == 0 && i + 1 < argc) {
                level = argv[i + 1];
                i += 2;
            } else if (strcmp(argv[i], "--desktop") == 0) {
                desktop = true;
                i++;
            } else {
                body = argv[i++];
                break;
            }
        }
        if (!body) {
            jbuf_free(&req);
            fprintf(stderr, "termica ctl notify: missing body\n");
            return 2;
        }
        jbuf_append(&req, "{\"id\":1,\"method\":\"notify\",\"params\":{\"title\":");
        jbuf_append_cstr(&req, title);
        jbuf_append(&req, ",\"body\":");
        jbuf_append_cstr(&req, body);
        jbuf_append(&req, ",\"level\":");
        jbuf_append_cstr(&req, level);
        jbuf_append(&req, ",\"desktop\":");
        jbuf_append(&req, desktop ? "true" : "false");
        jbuf_append(&req, "}}\n");
    } else if (strcmp(cmd, "progress") == 0) {
        int64_t tab_id = parse_default_tab_id();
        const char *state = nullptr;
        int64_t pct = -1;
        while (i < argc) {
            if (strcmp(argv[i], "--tab") == 0 && i + 1 < argc) {
                tab_id = strtoll(argv[i + 1], nullptr, 10);
                i += 2;
            } else if (!state) {
                state = argv[i++];
            } else {
                pct = strtoll(argv[i++], nullptr, 10);
                break;
            }
        }
        if (!state) {
            jbuf_free(&req);
            fprintf(stderr, "termica ctl progress: missing state\n");
            return 2;
        }
        jbuf_append(&req, "{\"id\":1,\"method\":\"set_progress\",\"params\":{\"state\":");
        jbuf_append_cstr(&req, state);
        if (pct >= 0) {
            jbuf_append(&req, ",\"progress\":");
            jbuf_append_int(&req, pct);
        }
        if (tab_id > 0) {
            jbuf_append(&req, ",\"tab_id\":");
            jbuf_append_int(&req, tab_id);
        }
        jbuf_append(&req, "}}\n");
    } else if (strcmp(cmd, "approval-report") == 0) {
        if (i + 1 >= argc) {
            jbuf_free(&req);
            fprintf(stderr, "termica ctl approval-report: <request_id> <exit_code> [duration_ms]\n");
            return 2;
        }
        jbuf_append(&req, "{\"id\":1,\"method\":\"approval_report\",\"params\":{\"request_id\":");
        jbuf_append_int(&req, strtoll(argv[i], nullptr, 10));
        jbuf_append(&req, ",\"exit_code\":");
        jbuf_append_int(&req, strtoll(argv[i + 1], nullptr, 10));
        if (i + 2 < argc) {
            jbuf_append(&req, ",\"duration_ms\":");
            jbuf_append_int(&req, strtoll(argv[i + 2], nullptr, 10));
        }
        jbuf_append(&req, "}}\n");
    } else {
        jbuf_free(&req);
        fprintf(stderr, "termica ctl: unknown command '%s'\n", cmd);
        print_ctl_usage();
        return 2;
    }

    char *resp = nullptr;
    char err[256] = "";
    bool may_wait = strcmp(cmd, "send-text") == 0 || strcmp(cmd, "new-tab") == 0;
    if (!(may_wait ? ipc_call_waiting(socket_path, req.data, &resp, err, sizeof err)
                   : ipc_client_call(socket_path, req.data, &resp, err, sizeof err))) {
        jbuf_free(&req);
        fprintf(stderr, "termica ctl: %s\n", err);
        return 1;
    }
    jbuf_free(&req);

    fputs(resp, stdout);
    bool ok = false;
    (void)json_get_bool(resp, strlen(resp), "ok", &ok);
    free(resp);
    return ok ? 0 : 1;
}

/* ------------------------------------------------------------------------- */
/* Self-test                                                                 */
/* ------------------------------------------------------------------------- */

typedef struct IpcTestClientCtx {
    const char *path;
    const char *req;
    char       *resp;
    bool        ok;
} IpcTestClientCtx;

static int SDLCALL ipc_test_client_thread(void *userdata)
{
    IpcTestClientCtx *ctx = (IpcTestClientCtx *)userdata;
    char err[128] = "";
    ctx->ok = ipc_client_call(ctx->path, ctx->req, &ctx->resp, err, sizeof err);
    return 0;
}

static int ipc_check(int *failures, bool cond, const char *label)
{
    if (!cond) {
        fprintf(stderr, "  FAIL [ipc]: %s\n", label);
        (*failures)++;
        return 0;
    }
    return 1;
}

static bool run_loopback_call(IpcServer *server, App *app, const char *req,
                              char **out_resp)
{
    IpcTestClientCtx ctx = {
        .path = ipc_path(server),
        .req = req,
        .resp = nullptr,
        .ok = false
    };
    SDL_Thread *t = SDL_CreateThread(ipc_test_client_thread, "ipc-test-cli", &ctx);
    if (!t)
        return false;
    uint64_t deadline = SDL_GetTicks() + 3000u;
    while (SDL_GetTicks() < deadline) {
        ipc_pump(server, app);
        SDL_LockMutex(server->mutex);
        bool empty = (server->head == nullptr);
        SDL_UnlockMutex(server->mutex);
        if (ctx.ok || (!empty)) {
            ipc_pump(server, app);
        }
        if (ctx.resp)
            break;
        SDL_Delay(5);
    }
    SDL_WaitThread(t, nullptr);
    *out_resp = ctx.resp;
    return ctx.ok;
}

int ipc_selftest(void)
{
    int failures = 0;

    /* 1. JSON parser & decoder checks */
    {
        const char *sample = "{\"id\":42,\"method\":\"send_text\","
                             "\"params\":{\"text\":\"hi\\n\\\"u\\u0041\\\"\",\"submit\":true}}";
        char method[32] = "";
        int64_t id = 0;
        const char *params = nullptr;
        size_t plen = 0;
        char text[64] = "";
        bool submit = false;

        ipc_check(&failures,
                  json_get_int64(sample, strlen(sample), "id", &id) && id == 42,
                  "json_get_int64 parses integer field");
        ipc_check(&failures,
                  json_get_string(sample, strlen(sample), "method", method, sizeof method, nullptr) &&
                  strcmp(method, "send_text") == 0,
                  "json_get_string parses string field");
        ipc_check(&failures,
                  json_find_field(sample, strlen(sample), "params", &params, &plen) &&
                  json_get_string(params, plen, "text", text, sizeof text, nullptr) &&
                  strcmp(text, "hi\n\"uA\"") == 0 &&
                  json_get_bool(params, plen, "submit", &submit) && submit,
                  "json nested object, escapes, unicode, and bool parse");
    }

    /* 2. MCP JSON-RPC handshake & tools/list */
    {
        const char *init_req = "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"initialize\","
                               "\"params\":{\"protocolVersion\":\"2024-11-05\"}}";
        char *reply = mcp_handle_message("", init_req, strlen(init_req));
        ipc_check(&failures,
                  reply != nullptr &&
                  strstr(reply, "\"protocolVersion\":\"2024-11-05\"") != nullptr &&
                  strstr(reply, "\"name\":\"termica\"") != nullptr,
                  "MCP initialize returns protocolVersion and serverInfo");
        free(reply);

        const char *notif = "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}";
        reply = mcp_handle_message("", notif, strlen(notif));
        ipc_check(&failures, reply == nullptr,
                  "MCP notification produces no reply");
        free(reply);

        const char *list_req = "{\"jsonrpc\":\"2.0\",\"id\":2,\"method\":\"tools/list\"}";
        reply = mcp_handle_message("", list_req, strlen(list_req));
        ipc_check(&failures,
                  reply != nullptr &&
                  strstr(reply, "termica_list_tabs") != nullptr &&
                  strstr(reply, "termica_send_text") != nullptr &&
                  strstr(reply, "termica_read_screen") != nullptr &&
                  strstr(reply, "termica_set_user_var") != nullptr,
                  "MCP tools/list exposes Termica control tools");
        free(reply);
    }

    /* 3. Live IPC loopback over native pipe/socket */
    {
        char test_path[256];
        char err[128] = "";
#ifdef _WIN32
        SDL_snprintf(test_path, sizeof test_path, "\\\\.\\pipe\\termica-selftest-%lu",
                     (unsigned long)GetCurrentProcessId());
#else
        SDL_snprintf(test_path, sizeof test_path, "/tmp/termica-selftest-%lu.sock",
                     (unsigned long)getpid());
#endif
        IpcServer *srv = ipc_start(test_path, err, sizeof err);
        if (ipc_check(&failures, srv != nullptr, "ipc_start creates native pipe/socket")) {
            App *app = (App *)calloc(1u, sizeof *app);
            Session *s = (Session *)calloc(1u, sizeof *s);
            bool session_ready = app && s && session_init(s, 80, 24, nullptr, nullptr);
            Tab *tab = nullptr;
            if (session_ready) {
                layout_init(&app->layout);
                Workspace *ws = layout_add_workspace(&app->layout, nullptr);
                Pane *pane = ws ? layout_create_pane(&app->layout, 0, s) : nullptr;
                if (pane)
                    tab = layout_add_tab(&app->layout, ws, pane);
            }
            if (ipc_check(&failures, tab != nullptr, "create IPC loopback tab fixture")) {
                s->tab_id = tab->id = 7;
                term_set_user_var(&s->term, "AGENT_NAME", "claude");
                term_write(&s->term, "hello agent\r\n", 13u);

                char *resp = nullptr;
                bool ok = run_loopback_call(srv, app,
                    "{\"id\":1,\"method\":\"list_tabs\",\"params\":{}}\n", &resp);
                ipc_check(&failures,
                          ok && resp != nullptr &&
                          strstr(resp, "\"ok\":true") != nullptr &&
                          strstr(resp, "\"tab_id\":7") != nullptr &&
                          strstr(resp, "\"AGENT_NAME\":\"claude\"") != nullptr,
                          "IPC loopback list_tabs returns tab_id and user_vars");
                free(resp);

                resp = nullptr;
                ok = run_loopback_call(srv, app,
                    "{\"id\":2,\"method\":\"read_screen\",\"params\":{\"tab_id\":7,\"scope\":\"visible\"}}\n",
                    &resp);
                ipc_check(&failures,
                          ok && resp != nullptr &&
                          strstr(resp, "\"ok\":true") != nullptr &&
                          strstr(resp, "hello agent") != nullptr,
                          "IPC loopback read_screen returns visible terminal text");
                free(resp);

                resp = nullptr;
                ok = run_loopback_call(srv, app,
                    "{\"id\":3,\"method\":\"set_user_var\",\"params\":{\"tab_id\":7,\"name\":\"AGENT_STATE\",\"value\":\"thinking\"}}\n",
                    &resp);
                const char *st = term_get_user_var(&s->term, "AGENT_STATE");
                ipc_check(&failures,
                          ok && resp != nullptr && st != nullptr &&
                          strcmp(st, "thinking") == 0,
                          "IPC loopback set_user_var updates session user_vars");
                free(resp);

                /* IP-306: with approvals on, a send with Enter waits, and
                 * no IPC or MCP method can decide it. */
                app->focus_override = 1;
                app->settings.agent_approval = true;
                app->settings.agent_approval_timeout = 300;
                approvals_ui_init_ex(app, nullptr);
                resp = nullptr;
                ok = run_loopback_call(srv, app,
                    "{\"id\":4,\"method\":\"send_text\",\"params\":{\"tab_id\":7,\"text\":\"ls\",\"submit\":true}}\n",
                    &resp);
                int64_t pending = 0;
                {
                    const char *result = nullptr;
                    size_t result_len = 0;
                    if (ok && resp &&
                        json_find_field(resp, strlen(resp), "result", &result, &result_len))
                        (void)json_get_int64(result, result_len, "pending", &pending);
                }
                ipc_check(&failures, pending > 0,
                          "IPC send_text with Enter waits for approval while approvals are on");
                free(resp);

                resp = nullptr;
                ok = run_loopback_call(srv, app,
                    "{\"id\":5,\"method\":\"send_text\",\"params\":{\"tab_id\":7,\"text\":\"ab\"}}\n",
                    &resp);
                ipc_check(&failures,
                          ok && resp && strstr(resp, "\"bytes_sent\":2") != nullptr,
                          "IPC send_text without a line break is not held");
                free(resp);

                static const char *const methods[] = {
                    "approval_status", "approval_cancel", "approval_report", "approval_approve",
                    "approval_decide", "approve", "decide", "send_text", "close_tab",
                    "focus_tab", "read_screen", "set_user_var", "get_user_vars", "set_progress",
                    "automation_keys", "automation_action", "approval_request", "approval_observe",
                };
                bool held = pending > 0;
                for (size_t m = 0; held && m < sizeof methods / sizeof methods[0]; m++) {
                    char req[384];
                    const ApprovalRequest *r;
                    SDL_snprintf(req, sizeof req,
                                 "{\"id\":9,\"method\":\"%s\",\"params\":{\"request_id\":%" PRId64
                                 ",\"id\":%" PRId64 ",\"tab_id\":1,\"choice\":\"approve\","
                                 "\"exit_code\":0,\"text\":\"a\",\"name\":\"X\",\"value\":\"1\","
                                 "\"state\":\"none\",\"keys\":\"a\",\"action\":\"approve\","
                                 "\"command\":\"true\"}}\n",
                                 methods[m], pending, pending);
                    resp = nullptr;
                    (void)run_loopback_call(srv, app, req, &resp);
                    free(resp);
                    r = approvals_ui_find(app, (uint32_t)pending);
                    if (!r || r->state != APPROVAL_PENDING) {
                        fprintf(stderr, "  FAIL [ipc]: %s changed a pending request\n",
                                methods[m]);
                        held = false;
                    }
                }
                ipc_check(&failures, held, "no IPC method decides a pending approval");

                resp = nullptr;
                ok = run_loopback_call(srv, app,
                    "{\"id\":10,\"method\":\"approval_status\",\"params\":{\"request_id\":999}}\n",
                    &resp);
                ipc_check(&failures, ok && resp && strstr(resp, "\"ok\":false") != nullptr,
                          "approval_status refuses an unknown request");
                free(resp);
                approvals_ui_shutdown(app);
            }
            if (session_ready) {
                layout_free(&app->layout, nullptr, nullptr);
                session_free(s);
            }
            free(s);
            free(app);
            ipc_stop(srv);
        }
    }

    return failures;
}
