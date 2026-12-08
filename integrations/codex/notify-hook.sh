#!/usr/bin/env sh
# Codex CLI `notify` hook for Termica (Linux / macOS)
SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
# shellcheck source=../lib/termica-agent.sh
. "$SCRIPT_DIR/../lib/termica-agent.sh"

termica_agent_state codex done
termica_notify "Codex CLI" "Turn completed" info
