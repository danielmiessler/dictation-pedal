// bun test ./src/dictate.test.ts
// A held dictation that heard nothing must never press Enter (2026-12-06: Wispr marked a silent hold
// "raw_transcript" with no text, and Enter landed on the focused browser tab).
import { expect, test } from "bun:test";
import { wisprVerdict } from "./dictate.ts";

test("a Wispr row with text pastes; one with no text sends nothing; a running one waits", () => {
  expect(wisprVerdict({ status: "formatted", text: "Hello there" })).toBe("pasted");
  expect(wisprVerdict({ status: "raw_transcript", text: "hello" })).toBe("pasted");
  expect(wisprVerdict({ status: "raw_transcript", text: "" })).toBe("nothing");
  expect(wisprVerdict({ status: "formatted", text: "   " })).toBe("nothing");
  expect(wisprVerdict({ status: "raw_transcript" })).toBe("nothing");
  expect(wisprVerdict({ status: "dismissed", text: "x" })).toBe("nothing");
  expect(wisprVerdict({ status: "processing", text: "" })).toBe("running");
  expect(wisprVerdict({ status: null })).toBe("running");
  expect(wisprVerdict(null)).toBe("running");
});
