#!/usr/bin/env sh
# ghe-usage-poll.sh - Poll GitHub Enterprise / GitHub.com Copilot usage & budget
# and write a non-sensitive JSON snapshot for Termica's `copilot_usage.lua` HUD.
#
# Usage:
#   sh integrations/copilot/ghe-usage-poll.sh --host aptv.ghe.com --once
#   sh integrations/copilot/ghe-usage-poll.sh --host aptv.ghe.com --interval 300

set -eu

HOST="${TERMICA_GHE_HOST:-aptv.ghe.com}"
INTERVAL=300
ONCE=0
CONFIG_BASE="${XDG_CONFIG_HOME:-$HOME/.config}"
OUT_FILE="$CONFIG_BASE/termica/integrations/copilot/copilot-usage.json"

while [ $# -gt 0 ]; do
    case "$1" in
        --host)     HOST="$2"; shift 2 ;;
        --interval) INTERVAL="$2"; shift 2 ;;
        --once)     ONCE=1; shift ;;
        --out)      OUT_FILE="$2"; shift 2 ;;
        *)          shift ;;
    esac
done

resolve_token() {
    if [ -n "${GH_TOKEN:-}" ]; then
        printf '%s' "$GH_TOKEN"
        return 0
    fi
    if [ -n "${GITHUB_TOKEN:-}" ]; then
        printf '%s' "$GITHUB_TOKEN"
        return 0
    fi
    if command -v gh >/dev/null 2>&1; then
        _tok="$(gh auth token --hostname "$HOST" 2>/dev/null || true)"
        if [ -n "$_tok" ]; then
            printf '%s' "$_tok"
            return 0
        fi
    fi
    return 1
}

poll_once() {
    mkdir -p "$(dirname "$OUT_FILE")"
    _now="$(date +%s)"
    _tmp="$OUT_FILE.tmp.$$"

    if ! _token="$(resolve_token)"; then
        printf '{"host":"%s","plan":"","remaining":-1,"entitlement":0,"percent_remaining":-1,"unlimited":false,"overage":0,"reset_date":"","updated_at":%s,"error":"not authenticated (run: gh auth login --hostname %s)"}\n' \
            "$HOST" "$_now" "$HOST" >"$_tmp"
        mv -f "$_tmp" "$OUT_FILE"
        return 0
    fi

    if [ "$HOST" = "github.com" ]; then
        _api="https://api.github.com/copilot_internal/user"
    else
        _api="https://api.$HOST/copilot_internal/user"
    fi

    _raw="$(curl -fsS --max-time 15 \
        -H "Authorization: Bearer $_token" \
        -H "Accept: application/json" \
        -H "X-GitHub-Api-Version: 2022-11-28" \
        -H "User-Agent: termica-copilot-usage/1.0" \
        "$_api" 2>/dev/null || true)"

    if [ -z "$_raw" ]; then
        printf '{"host":"%s","plan":"","remaining":-1,"entitlement":0,"percent_remaining":-1,"unlimited":false,"overage":0,"reset_date":"","updated_at":%s,"error":"API request failed"}\n' \
            "$HOST" "$_now" >"$_tmp"
        mv -f "$_tmp" "$OUT_FILE"
        return 0
    fi

    if command -v jq >/dev/null 2>&1; then
        printf '%s' "$_raw" | jq -c --arg host "$HOST" --argjson now "$_now" '
          (.quota_snapshots.premium_interactions // .quota_snapshots.chat // {}) as $q |
          ($q.unlimited // false) as $unlim |
          ($q.entitlement // .monthly_quotas.chat // 0) as $ent |
          ($q.remaining // .limited_user_quotas.chat // -1) as $rem |
          ($q.percent_remaining // (if $unlim then 100 elif ($ent > 0 and $rem >= 0) then ((100 * $rem / $ent * 10 | round) / 10) else -1 end)) as $pct |
          {
            host: $host,
            plan: (.copilot_plan // "enterprise"),
            remaining: $rem,
            entitlement: $ent,
            percent_remaining: $pct,
            unlimited: $unlim,
            overage: ($q.overage_count // 0),
            reset_date: (.quota_reset_date_utc // .quota_reset_date // ""),
            updated_at: $now,
            error: ""
          }' >"$_tmp"
        mv -f "$_tmp" "$OUT_FILE"
    else
        printf '{"host":"%s","plan":"enterprise","remaining":-1,"entitlement":0,"percent_remaining":-1,"unlimited":false,"overage":0,"reset_date":"","updated_at":%s,"error":"jq is required to parse /copilot_internal/user"}\n' \
            "$HOST" "$_now" >"$_tmp"
        mv -f "$_tmp" "$OUT_FILE"
    fi
}

if [ "$ONCE" -eq 1 ]; then
    poll_once
    exit 0
fi

while true; do
    poll_once
    sleep "$INTERVAL"
done
