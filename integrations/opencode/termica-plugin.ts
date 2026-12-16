// OpenCode plugin for Termica
// Install: copy to ~/.config/opencode/plugins/termica-plugin.ts (or .opencode/plugins/)
//
// Emits OSC 1337 SetUserVar (AGENT_NAME, AGENT_STATE, AGENT_TASK),
// OSC 9;4 taskbar/Dock progress, and OSC 777 notifications on permission/idle/error.
// With Termica's agent approval on, asks the user in Termica before each bash
// call (IP-306).

// ---- IP-306: Termica approval queue -------------------------------------
// Before a shell command runs, ask the user in Termica (`termica ctl approve`).
// Approved: it runs. Denied, or nobody answered in time: it is blocked with
// Termica's reason (this harness has no prompt of its own to fall back to).
// Termica closed or approvals off: nothing changes. An error never becomes
// an approval.

import { execFile } from "node:child_process";

type TermicaAnswer = { code: number; message: string; requestId?: number };

function askTermica(agent: string, command: string, cwd?: string, signal?: AbortSignal): Promise<TermicaAnswer> {
  return new Promise((resolve) => {
    const args = ["ctl", "approve", "--json", "--agent", agent];
    if (cwd) args.push("--cwd", cwd);
    args.push("--", command);
    execFile("termica", args, { windowsHide: true, signal, maxBuffer: 1 << 20 }, (err, stdout) => {
      let message = "";
      let requestId: number | undefined;
      try {
        const answer = JSON.parse(String(stdout).trim());
        message = typeof answer.message === "string" ? answer.message : "";
        requestId = typeof answer.request_id === "number" ? answer.request_id : undefined;
      } catch {
        // no JSON: treated as unavailable below
      }
      const status = (err as { code?: unknown } | null)?.code;
      const code = !err ? 0 : typeof status === "number" ? status : 3;
      resolve({ code, message, requestId });
    });
  });
}

function reportToTermica(requestId: number, exitCode: number, durationMs: number): void {
  execFile("termica", ["ctl", "approval-report", String(requestId), String(exitCode), String(Math.max(0, Math.round(durationMs)))],
    { windowsHide: true }, () => {});
}

// Returns a reason to block, or undefined to let the command run.
async function termicaGate(agent: string, command: string, cwd?: string, signal?: AbortSignal,
                           approved?: (requestId: number) => void): Promise<string | undefined> {
  if (!command.trim()) return undefined;
  const answer = await askTermica(agent, command, cwd, signal);
  if (signal?.aborted) return "Cancelled while waiting for approval in Termica";
  if (answer.code === 0) {
    if (answer.requestId !== undefined) approved?.(answer.requestId);
    return undefined;
  }
  if (answer.code === 1) return `Termica: ${answer.message || "denied by the user"}`;
  if (answer.code === 2) return `Termica: ${answer.message || "not approved in time"}`;
  return undefined; // Termica unavailable or approvals off
}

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

export const TermicaPlugin = async (context?: { directory?: string }) => {
  updateState("idle");
  // callID -> approved request, so the result can be reported back.
  const approvedRuns = new Map<string, { requestId: number; started: number }>();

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
    "tool.execute.before": async (input: { tool?: string; callID?: string },
                                  output?: { args?: Record<string, unknown> }) => {
      updateState("tool", input?.tool ?? "tool");
      if (input?.tool !== "bash") return;
      const args = output?.args ?? {};
      const command = typeof args.command === "string" ? args.command : "";
      const cwd = typeof args.workdir === "string" ? args.workdir : context?.directory;
      updateState("approval", command.slice(0, 80));
      const reason = await termicaGate("opencode", command, cwd, undefined, (requestId) => {
        if (input.callID) approvedRuns.set(input.callID, { requestId, started: Date.now() });
      });
      updateState("tool", "bash");
      // Throwing is how an OpenCode plugin stops a tool call.
      if (reason) throw new Error(reason);
    },
    "tool.execute.after": async (input?: { callID?: string },
                                 output?: { metadata?: Record<string, unknown> }) => {
      const run = input?.callID ? approvedRuns.get(input.callID) : undefined;
      if (run && input?.callID) {
        approvedRuns.delete(input.callID);
        const exit = output?.metadata?.exit;
        if (typeof exit === "number") reportToTermica(run.requestId, exit, Date.now() - run.started);
      }
      updateState("thinking");
    },
  };
};

export default TermicaPlugin;
