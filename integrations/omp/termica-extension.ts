// OMP (Oh My Pi) extension for Termica
// Install: copy to ~/.omp/agent/extensions/termica.ts (or .omp/extensions/termica.ts)
//
// Hooks agent/turn/tool lifecycle events and reports live status to Termica
// via OSC 1337 SetUserVar + OSC 9;4 progress + OSC 777 notifications, and,
// with Termica's agent approval on, asks the user in Termica before each
// bash call (IP-306).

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
    // ignore non-TTY
  }
}

function setUserVar(name: string, value: string): void {
  const b64 = Buffer.from(value, "utf8").toString("base64");
  emitOsc(`\x1b]1337;SetUserVar=${name}=${b64}\x07`);
}

function setProgress(code: 0 | 1 | 2 | 3 | 4, pct?: number): void {
  emitOsc(pct !== undefined ? `\x1b]9;4;${code};${pct}\x07` : `\x1b]9;4;${code}\x07`);
}

function notify(title: string, body: string): void {
  emitOsc(`\x1b]777;notify;${title};${body}\x07`);
}

function report(state: string, task = "", model = ""): void {
  setUserVar("AGENT_NAME", "omp");
  setUserVar("AGENT_STATE", state);
  setUserVar("AGENT_TASK", task);
  if (model) setUserVar("AGENT_MODEL", model);

  if (state === "thinking" || state === "tool") setProgress(3);
  else if (state === "waiting" || state === "approval") setProgress(4, 100);
  else if (state === "error") setProgress(2, 100);
  else setProgress(0);
}

export default function termicaExtension(pi: {
  on: (event: string, handler: (ev: any, ctx?: any) => unknown) => void;
}) {
  // toolCallId -> approved request, so the result can be reported back.
  const approvedRuns = new Map<string, { requestId: number; started: number }>();

  report("idle");

  pi.on("agent_start", () => {
    report("thinking");
  });

  pi.on("turn_start", () => {
    report("thinking");
  });

  pi.on("tool_call", async (ev, ctx) => {
    const tool = typeof ev?.toolName === "string" ? ev.toolName : "tool";
    report("tool", tool);
    if (tool !== "bash") return undefined;
    const command = typeof ev?.input?.command === "string" ? ev.input.command : "";
    const cwd = typeof ctx?.cwd === "string" ? ctx.cwd : process.cwd();
    const callId = typeof ev?.toolCallId === "string" ? ev.toolCallId : "";
    report("approval", command.slice(0, 80));
    const reason = await termicaGate("omp", command, cwd, ctx?.signal, (requestId) => {
      if (callId) approvedRuns.set(callId, { requestId, started: Date.now() });
    });
    report(reason ? "thinking" : "tool", tool);
    return reason ? { block: true, reason } : undefined;
  });

  pi.on("tool_result", (ev) => {
    const run = typeof ev?.toolCallId === "string" ? approvedRuns.get(ev.toolCallId) : undefined;
    if (run) {
      approvedRuns.delete(ev.toolCallId);
      const exit = ev?.details?.exitCode;
      if (typeof exit === "number") reportToTermica(run.requestId, exit, Date.now() - run.started);
    }
    if (ev?.isError) {
      report("error", typeof ev?.toolName === "string" ? ev.toolName : "tool error");
    } else {
      report("thinking");
    }
  });

  pi.on("agent_end", () => {
    report("done");
    notify("OMP", "Turn completed");
  });
}
