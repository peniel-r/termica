#!/usr/bin/env sh
# Wrapper for Antigravity-CLI (`agy`) that updates Termica tab state & progress.
SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
# shellcheck source=../lib/termica-agent.sh
. "$SCRIPT_DIR/../lib/termica-agent.sh"

termica_agent_state antigravity thinking
agy "$@"
_rc=$?
if [ "$_rc" -eq 0 ]; then
    termica_agent_state antigravity done
    termica_notify "Antigravity-CLI" "Session completed" info
else
    termica_agent_state antigravity error "exit $_rc"
    termica_notify "Antigravity-CLI" "Exited with code $_rc" error
fi
exit "$_rc"
