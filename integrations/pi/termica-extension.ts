// Pi (pi-coding-agent) extension for Termica
// Install: copy to ~/.pi/agent/extensions/termica.ts (or .pi/extensions/termica.ts)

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

function report(state: string, task = ""): void {
  setUserVar("AGENT_NAME", "pi");
  setUserVar("AGENT_STATE", state);
  setUserVar("AGENT_TASK", task);
  if (state === "thinking" || state === "tool") setProgress(3);
  else if (state === "waiting" || state === "approval") setProgress(4, 100);
  else if (state === "error") setProgress(2, 100);
  else setProgress(0);
}

export default function termicaPiExtension(pi: {
  on: (event: string, handler: (ev: Record<string, unknown>) => void) => void;
}) {
  report("idle");

  pi.on("agent_start", () => report("thinking"));
  pi.on("turn_start", () => report("thinking"));
  pi.on("tool_call", (ev) => {
    const tool = typeof ev?.toolName === "string" ? ev.toolName : "tool";
    report("tool", tool);
  });
  pi.on("tool_result", (ev) => {
    report(ev?.isError ? "error" : "thinking");
  });
  pi.on("agent_end", () => {
    report("done");
    notify("Pi", "Agent finished");
  });
  pi.on("session_shutdown", () => {
    setUserVar("AGENT_STATE", "");
    setUserVar("AGENT_TASK", "");
    setProgress(0);
  });
}
