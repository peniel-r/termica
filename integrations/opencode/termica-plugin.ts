// OpenCode plugin for Termica
// Install: copy to ~/.config/opencode/plugins/termica-plugin.ts (or .opencode/plugins/)
//
// Emits OSC 1337 SetUserVar (AGENT_NAME, AGENT_STATE, AGENT_TASK),
// OSC 9;4 taskbar/Dock progress, and OSC 777 notifications on permission/idle/error.

function emitOsc(seq: string): void {
  try {
    process.stdout.write(seq);
  } catch {
    // ignore when stdout is not a TTY
  }
}

function setUserVar(name: string, value: string): void {
  const b64 = Buffer.from(value, "utf8").toString("base64");
  emitOsc(`\x1b]1337;SetUserVar=${name}=${b64}\x07`);
}

function setProgress(state: "none" | "normal" | "error" | "indeterminate" | "paused", pct?: number): void {
  const codes = { none: 0, normal: 1, error: 2, indeterminate: 3, paused: 4 };
  const code = codes[state];
  emitOsc(pct !== undefined ? `\x1b]9;4;${code};${pct}\x07` : `\x1b]9;4;${code}\x07`);
}

function notify(title: string, body: string): void {
  emitOsc(`\x1b]777;notify;${title};${body}\x07`);
}

function updateState(state: string, task = ""): void {
  setUserVar("AGENT_NAME", "opencode");
  setUserVar("AGENT_STATE", state);
  setUserVar("AGENT_TASK", task);
  if (state === "thinking" || state === "tool") {
    setProgress("indeterminate");
  } else if (state === "approval" || state === "waiting") {
    setProgress("paused", 100);
  } else if (state === "error") {
    setProgress("error", 100);
  } else {
    setProgress("none");
  }
}

export const TermicaPlugin = async () => {
  updateState("idle");

  return {
    event: async ({ event }: { event: { type: string; properties?: Record<string, unknown> } }) => {
      switch (event.type) {
        case "session.status": {
          const status = (event.properties?.status as { type?: string } | undefined)?.type;
          if (status === "busy") {
            updateState("thinking");
          } else if (status === "idle") {
            updateState("done");
            notify("OpenCode", "Turn completed");
          }
          break;
        }
        case "session.idle":
          updateState("done");
          notify("OpenCode", "Session idle");
          break;
        case "permission.updated":
          updateState("approval", "permission requested");
          notify("OpenCode", "Permission approval required");
          break;
        case "session.error":
          updateState("error", "session error");
          notify("OpenCode", "Session encountered an error");
          break;
        default:
          break;
      }
    },
    "tool.execute.before": async (input: { tool?: string }) => {
      updateState("tool", input?.tool ?? "tool");
    },
    "tool.execute.after": async () => {
      updateState("thinking");
    },
  };
};

export default TermicaPlugin;
