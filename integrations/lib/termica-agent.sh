#!/usr/bin/env sh
# termica-agent.sh - Portable Termica signaling helper for POSIX shells / LLM hooks.
#
# Works in two modes automatically:
#   1. Always emits VT OSC sequences (OSC 1337 SetUserVar, OSC 9;4 progress,
#      OSC 9 notifications) directly to /dev/tty or stdout — works over SSH & WSL
#      even when local IPC is disabled.
#   2. When TERMICA_IPC_SOCKET is set and `termica` is on PATH, also updates the
#      tab via `termica ctl` (useful when a hook runs without a controlling TTY).
#
# `approve <harness> <pre|post|post-failure> [timeout_s]` (IP-306) passes the
# harness's hook payload on stdin to `termica ctl hook`, which asks the user in
# Termica's approval queue and prints the decision in the harness's format.
# Harnesses: claude, codex, copilot, antigravity. When Termica is not
# running, approvals are off or nobody answers in time, it prints nothing
# and the harness's own permission flow applies. It never prints an allow
# the user or a project rule did not give.

_termica_tty() {
    if [ -w /dev/tty ] 2>/dev/null; then
        printf '/dev/tty'
    else
        printf '/dev/stdout'
    fi
}

_termica_b64() {
    printf '%s' "$1" | base64 | tr -d '\r\n'
}

# termica_set_var <NAME> [VALUE]
termica_set_var() {
    _name="$1"
    _val="${2:-}"
    if [ -n "${TERMICA_IPC_SOCKET:-}" ] && command -v termica >/dev/null 2>&1; then
        termica ctl set-var "$_name" "$_val" >/dev/null 2>&1 && return 0
    fi
    _b64="$(_termica_b64 "$_val")"
    printf '\033]1337;SetUserVar=%s=%s\007' "$_name" "$_b64" >"$(_termica_tty)" 2>/dev/null || true
}

# termica_progress <none|normal|error|indeterminate|paused> [0-100]
termica_progress() {
    _state="${1:-none}"
    _pct="${2:-}"
    if [ -n "${TERMICA_IPC_SOCKET:-}" ] && command -v termica >/dev/null 2>&1; then
        if [ -n "$_pct" ]; then
            termica ctl progress "$_state" "$_pct" >/dev/null 2>&1 && return 0
        else
            termica ctl progress "$_state" >/dev/null 2>&1 && return 0
        fi
    fi
    case "$_state" in
        normal|set)    _code=1 ;;
        error)         _code=2 ;;
        indeterminate) _code=3 ;;
        paused)        _code=4 ;;
        *)             _code=0 ;;
    esac
    if [ -n "$_pct" ]; then
        printf '\033]9;4;%s;%s\007' "$_code" "$_pct" >"$(_termica_tty)" 2>/dev/null || true
    else
        printf '\033]9;4;%s\007' "$_code" >"$(_termica_tty)" 2>/dev/null || true
    fi
}

# termica_notify <title> <body> [level]
termica_notify() {
    _title="${1:-Termica}"
    _body="${2:-}"
    _level="${3:-info}"
    if [ -n "${TERMICA_IPC_SOCKET:-}" ] && command -v termica >/dev/null 2>&1; then
        termica ctl notify --title "$_title" --level "$_level" --desktop "$_body" >/dev/null 2>&1 && return 0
    fi
    printf '\033]777;notify;%s;%s\007' "$_title" "$_body" >"$(_termica_tty)" 2>/dev/null || true
}

# termica_agent_state <agent> <state> [task] [model]
termica_agent_state() {
    _agent="$1"
    _state="$2"
    _task="${3:-}"
    _model="${4:-}"
    termica_set_var AGENT_NAME "$_agent"
    termica_set_var AGENT_STATE "$_state"
    [ -n "$_task" ]  && termica_set_var AGENT_TASK "$_task"
    [ -n "$_model" ] && termica_set_var AGENT_MODEL "$_model"
    case "$_state" in
        thinking|running|tool) termica_progress indeterminate ;;
        waiting|approval)      termica_progress paused 100 ;;
        error)                 termica_progress error 100 ;;
        *)                     termica_progress none ;;
    esac
}

# termica_approve_hook <harness> [phase] [timeout_s]   (payload on stdin)
termica_approve_hook() {
    _harness="$1"
    _phase="${2:-pre}"
    _timeout="${3:-}"
    if ! command -v termica >/dev/null 2>&1; then
        cat >/dev/null
        return 0
    fi
    if [ -n "$_timeout" ]; then
        termica ctl hook "$_harness" "$_phase" --timeout "$_timeout" 2>/dev/null || true
    else
        termica ctl hook "$_harness" "$_phase" 2>/dev/null || true
    fi
    return 0
}

# Allow direct CLI invocation: termica-agent.sh state <agent> <state> [task] [model]
if [ "${1:-}" = "approve" ]; then
    shift
    termica_approve_hook "$@"
    exit 0
elif [ "${1:-}" = "state" ]; then
    shift
    termica_agent_state "$@"
elif [ "${1:-}" = "notify" ]; then
    shift
    termica_notify "$@"
elif [ "${1:-}" = "progress" ]; then
    shift
    termica_progress "$@"
elif [ "${1:-}" = "clear" ]; then
    termica_set_var AGENT_STATE ""
    termica_set_var AGENT_TASK ""
    termica_progress none
fi
