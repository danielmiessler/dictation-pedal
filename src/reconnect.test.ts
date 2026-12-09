// bun test ./src/reconnect.test.ts
// What this guards: displays that sleep and wake many times with nobody at the desk made the plugin
// exit on every wake, until Stream Deck switched it off as unstable.
import { expect, test } from "bun:test";
import { readFileSync } from "node:fs";
import { BUDGET, PRESENT_MS, WINDOW_MS, parseIdleMs, reconnectGuard, verdict } from "./reconnect.ts";

// Thirteen display wakes, 90 seconds apart.
const WAKES = Array.from({ length: 13 }, (_, i) => i * 90_000);

function harness(idleAt: (t: number) => number) {
  let t = 0, exits = 0, saved: number[] = [];
  const g = reconnectGuard({ log: () => {}, exit: () => { exits++; }, idleMs: () => idleAt(t), now: () => t, store: { read: () => saved, write: (ts) => { saved = ts; } }, pollMs: 0 });
  // A relaunched plugin is a new process with a new guard; only the saved restart times carry over.
  const fresh = () => reconnectGuard({ log: () => {}, exit: () => { exits++; }, idleMs: () => idleAt(t), now: () => t, store: { read: () => saved, write: (ts) => { saved = ts; } }, pollMs: 0 });
  return { at: (ms: number) => { t = ms; }, g, fresh, exits: () => exits };
}

test("13 reconnects with nobody at the desk cause no exit", () => {
  const h = harness(() => 40 * 60_000); // last input 40 minutes ago
  for (const ms of WAKES) { h.at(ms); expect(h.fresh().reconnected()).toBe("away"); }
  expect(h.exits()).toBe(0);
});

test("a reconnect with someone at the desk restarts at once, and one that waited restarts on the first input", () => {
  const h = harness((t) => (t < 100_000 ? 40 * 60_000 : 2_000));
  h.at(0);
  const g = h.fresh();
  expect(g.reconnected()).toBe("away");
  h.at(200_000);
  expect(g.check()).toBe("restart");
  expect(h.exits()).toBe(1);
  expect(g.check()).toBe("restart"); // a second look while leaving never exits twice
  expect(h.exits()).toBe(1);
});

test("even with someone at the desk throughout, exits stay inside the budget in every window", () => {
  const h = harness(() => 1_000);
  const exitTimes: number[] = [];
  let before = 0;
  for (const ms of WAKES) { h.at(ms); h.fresh().reconnected(); if (h.exits() > before) { exitTimes.push(ms); before = h.exits(); } }
  expect(exitTimes.length).toBe(BUDGET);
  for (const a of exitTimes) expect(exitTimes.filter((b) => b >= a && b - a < WINDOW_MS).length).toBeLessThanOrEqual(BUDGET);
});

test("the policy's edges", () => {
  expect(verdict(0, PRESENT_MS + 1, [])).toBe("away");
  expect(verdict(0, PRESENT_MS, [])).toBe("restart");
  expect(verdict(WINDOW_MS, 0, [1, 2, 3])).toBe("budget");
  expect(verdict(WINDOW_MS + 4, 0, [1, 2, 3])).toBe("restart"); // the window has moved past all three
});

test("the plugin never exits on a reconnect except through the guard", () => {
  const src = readFileSync(import.meta.dir + "/plugin.ts", "utf8");
  const branch = src.slice(src.indexOf("deviceDidConnect"));
  const onReconnect = branch.slice(0, branch.indexOf("ws.onclose"));
  expect(src).toContain("reconnectGuard(");
  expect(onReconnect).toContain("guard.reconnected()"); // without the call a deck that needs the relaunch never gets it
  expect(onReconnect).not.toContain("process.exit");
});

test("a reconnect that waited relaunches by itself on the first input, once, and stops checking", async () => {
  let idle = 40 * 60_000, exits = 0, saved: number[] = [];
  const g = reconnectGuard({ log: () => {}, exit: () => { exits++; }, idleMs: () => idle, store: { read: () => saved, write: (ts) => { saved = ts; } }, pollMs: 5 });
  expect(g.reconnected()).toBe("away");
  expect(g.reconnected()).toBe("away"); // a second deck coming back while one waits starts no second timer
  await Bun.sleep(30);
  expect(exits).toBe(0);
  idle = 1_000;
  await Bun.sleep(40);
  expect(exits).toBe(1);
  expect(saved.length).toBe(1);
  await Bun.sleep(30);
  expect(exits).toBe(1);
});

test("the idle read is nanoseconds from ioreg, and a missing line is not a number", () => {
  expect(parseIdleMs('    | |   "HIDIdleTime" = 549191458')).toBeCloseTo(549.191458, 5);
  expect(parseIdleMs('"HIDIdleTime" = 2400000000000')).toBe(2_400_000);
  expect(parseIdleMs("no such key")).toBeNull();
});
