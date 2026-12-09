// When a pedal or deck comes back after Stream Deck dropped it, presses can stop arriving until
// the plugin is relaunched, so the plugin exits and Stream Deck starts it again. Stream Deck counts
// every such exit as a crash and switches the plugin off after a run of them, and it stays off until
// the Stream Deck app restarts. Displays that sleep and wake repeatedly with nobody at the desk can
// cause that run. So the exit waits until someone is at the desk (keyboard or mouse input within the
// last minute, which a display woken by software does not produce), and never happens more than
// BUDGET times in WINDOW_MS.
import { mkdirSync, readFileSync, writeFileSync } from "node:fs";
import { homedir } from "node:os";
import { dirname } from "node:path";

export const PRESENT_MS = 60_000;
export const BUDGET = 3;
export const WINDOW_MS = 30 * 60_000;
export type Verdict = "restart" | "away" | "budget";

/** The whole policy: restart only with someone at the desk and room left in the budget. */
export function verdict(now: number, idleMs: number, restarts: number[]): Verdict {
  if (idleMs > PRESENT_MS) return "away";
  if (restarts.filter((t) => now - t < WINDOW_MS).length >= BUDGET) return "budget";
  return "restart";
}

/** Milliseconds since the last keyboard or mouse input. 0 when it cannot be read, so a failed read never strands a dead deck. */
export function hidIdleMs(): number {
  try {
    // The timeout keeps a hung ioreg from freezing the plugin, since this read blocks.
    const out = Bun.spawnSync(["/usr/sbin/ioreg", "-c", "IOHIDSystem", "-d", "4"], { stdout: "pipe", stderr: "ignore", env: { ...process.env }, timeout: 2000 }).stdout.toString();
    return parseIdleMs(out) ?? 0;
  } catch { return 0; }
}

/** ioreg prints HIDIdleTime in nanoseconds; null when the line is not there. */
export function parseIdleMs(ioreg: string): number | null {
  const m = ioreg.match(/"HIDIdleTime" = (\d+)/);
  return m ? Number(m[1]) / 1e6 : null;
}

const FILE = homedir() + "/Library/Caches/com.lifeos.dictationpedal/restarts.json";
function fileStore() {
  return {
    read: (): number[] => { try { const v = JSON.parse(readFileSync(FILE, "utf8")); return Array.isArray(v) ? v.filter((n) => typeof n === "number") : []; } catch { return []; } },
    write: (ts: number[]) => { try { mkdirSync(dirname(FILE), { recursive: true }); writeFileSync(FILE, JSON.stringify(ts) + "\n"); } catch {} },
  };
}

export type GuardDeps = { log: (s: string) => void; exit: () => void; idleMs?: () => number; now?: () => number; store?: { read: () => number[]; write: (ts: number[]) => void }; pollMs?: number };

/** Call reconnected() when a dropped device comes back. It restarts now if the policy allows, else keeps checking until it does. */
export function reconnectGuard(d: GuardDeps) {
  const idle = d.idleMs ?? hidIdleMs, now = d.now ?? Date.now, store = d.store ?? fileStore();
  let timer: ReturnType<typeof setInterval> | undefined;
  let said = "", leaving = false;
  const check = (): Verdict => {
    const t = now();
    const recent = store.read().filter((x) => t - x < WINDOW_MS);
    const v = verdict(t, idle(), recent);
    if (v === "restart") {
      if (leaving) return v;
      leaving = true;
      store.write([...recent, t]);
      if (timer) clearInterval(timer);
      d.log("reconnect: restarting plugin");
      d.exit();
    } else if (v !== said) {
      said = v;
      d.log(v === "away" ? "reconnect: nobody at the desk, restart waits for keyboard or mouse input" : "reconnect: " + BUDGET + " restarts in the last " + WINDOW_MS / 60_000 + " min, waiting for room");
    }
    return v;
  };
  return {
    reconnected(): Verdict {
      const v = check();
      if (v !== "restart" && !timer && d.pollMs !== 0) timer = setInterval(check, d.pollMs ?? 3000);
      return v;
    },
    check,
  };
}
