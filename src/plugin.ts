// Stream Deck plugin: one pedal, two dictation modes (see dictate.ts), plus a pedal that selects Kai.
import { log, press, release } from "./dictate.ts";

// The Select Kai action posts Companion's select signal straight to it: no key is sent, so no
// keyboard layer can drop it, and dictation is never touched. Companion toggles Kai's field on it.
const SELECT_KAI = "com.lifeos.dictationpedal.selectkai";
const selectKai = () => {
  const p = Bun.spawnSync(["/usr/bin/notifyutil", "-p", "com.danielmiessler.companion.select"]);
  log(`select Kai: ${p.exitCode === 0 ? "signalled" : "notifyutil exit " + p.exitCode}`);
};
import { reconnectGuard } from "./reconnect.ts";

// Stream Deck launches the plugin with: -port P -pluginUUID U -registerEvent E -info JSON
const arg = (name: string) => process.argv[process.argv.indexOf(name) + 1];
const port = arg("-port"), uuid = arg("-pluginUUID"), registerEvent = arg("-registerEvent");

const pressedAt = new Map<string, number>();
const dropped = new Set<string>();
// After a pedal drops and comes back, presses can stop arriving until the plugin is relaunched.
// reconnect.ts decides when to relaunch, so display wakes with nobody at the desk never add up to
// Stream Deck switching the plugin off.
const guard = reconnectGuard({ log, exit: () => setTimeout(() => process.exit(0), 500) });
const ws = new WebSocket(`ws://127.0.0.1:${port}`);
ws.onopen = () => {
  ws.send(JSON.stringify({ event: registerEvent, uuid }));
  log("registered");
};
ws.onmessage = async (m) => {
  const msg = JSON.parse(String(m.data));
  // One line per pedal event, naming the key, so a press that does nothing can be traced to its key.
  if (msg.event === "keyDown" || msg.event === "keyUp") {
    const c = msg.payload?.coordinates;
    log(`${msg.event} ${String(msg.action).split(".").pop()} key ${c ? c.column + "," + c.row : "?"} device ${String(msg.device).slice(0, 8)}`);
  }
  if ((msg.event === "keyDown" || msg.event === "keyUp") && msg.action === SELECT_KAI) {
    if (msg.event === "keyDown") selectKai();
  } else if (msg.event === "keyDown") {
    pressedAt.set(msg.context, Date.now());
    await press("pedal");
  } else if (msg.event === "willAppear" || msg.event === "willDisappear") {
    // Shows whether the action is on the page a pedal is currently showing.
    log(`pedal action ${msg.event === "willAppear" ? "shown" : "hidden"} on device ${msg.device}`);
  } else if (msg.event === "deviceDidDisconnect") {
    dropped.add(msg.device);
    log(`pedal device ${msg.device} disconnected`);
  } else if (msg.event === "deviceDidConnect" && dropped.has(msg.device)) {
    log(`pedal device ${msg.device} reconnected`);
    guard.reconnected();
  } else if (msg.event === "keyUp") {
    const held = Date.now() - (pressedAt.get(msg.context) ?? Date.now());
    pressedAt.delete(msg.context);
    await release("pedal", held);
  }
};
ws.onclose = () => { log("socket closed"); process.exit(0); };
