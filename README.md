# dictation-pedal

A Stream Deck plugin and a Hammerspoon shortcut that give a dictation app two modes, on a foot pedal and on Right Ctrl+J:

- **Tap** starts dictation. Tap again to stop. Good for long, hands-free rambles.
- **Hold** starts dictation, and letting go stops it and presses Enter once the app has pasted the text. Good for quick bursts you want sent.

It drives [Wispr Flow](https://wisprflow.ai) by default, or [Typeless](https://www.typeless.com). Neither app takes a held shortcut from a pedal, so the hold is faked: pressing sends one start, and releasing after 0.4 seconds or more sends the stop.

## Choosing the app

One word in `~/Library/Application Support/DictationPedal/engine` picks the app, read on every press, so switching needs no restart:

```bash
bun src/engine.ts            # prints the current app
bun src/engine.ts wispr      # Wispr Flow (the default)
bun src/engine.ts typeless   # Typeless
```

- **Wispr Flow** reads its shortcuts from the physical keyboard and ignores posted keystrokes, so the plugin drives it through its `wispr-flow://start-hands-free` and `stop-hands-free` links.
- **Typeless** is driven by a posted **Right Ctrl + F19**, so bind its Dictate shortcut to that. Typeless tells Left and Right Control apart, which is why Stream Deck's built-in Hotkey action (a Control flag with no Control key) doesn't work and this plugin posts the real right-side key.

## The keyboard shortcut

`keyboard/dictation_keys.lua` gives Right Ctrl+J the same tap-or-hold behavior. Hammerspoon catches the physical keys, swallows them, and calls `src/keyboard.ts`, which runs the same logic as the pedal. With Typeless, keep its own shortcut off Right Ctrl+J, or it grabs the key before Hammerspoon sees it.

```bash
ln -sf "$PWD/keyboard/dictation_keys.lua" ~/.hammerspoon/dictation_keys.lua
echo 'require("dictation_keys")' >> ~/.hammerspoon/init.lua
```

## Requirements

- macOS, Stream Deck app 6.4 or later, [Bun](https://bun.sh)
- Wispr Flow or Typeless, with Microphone and Accessibility permission.
- Stream Deck needs Accessibility permission in System Settings → Privacy & Security.
- For the keyboard shortcut: [Hammerspoon](https://www.hammerspoon.org) with Accessibility permission.

## Install

```bash
git clone https://github.com/danielmiessler/dictation-pedal
cd dictation-pedal
bun install.ts
```

Restart Stream Deck, then drag **Dictate (tap or hold)** from the LifeOS category onto a pedal or key.

## Your first word gets through (preroll bridge)

Both apps take 0.5 to 1.5 seconds after the start to open the microphone, and anything said before that is lost. `preroll/` builds **DictationPreroll.app**, a small background helper that opens the mic the moment you press (about 30 ms), buffers it, and plays it to the app through [BlackHole](https://github.com/ExistentialAudio/BlackHole) once the app starts listening. Before the stop, it waits until the app has heard everything through your release. To shrink that wait it catches up while you talk: it skips real pauses, and while the app is more than 200 ms behind it plays your speech faster with the pitch kept, 1.3x when a little behind and up to 1.6x when a second or more behind, until it is within 50 ms of live.

1. `brew install --cask blackhole-2ch`, then `sudo killall coreaudiod` (or restart) so macOS loads it.
2. `bun install.ts` builds and starts the helper and creates an input called **Dictation Preroll** (an aggregate of BlackHole; both apps hide BlackHole itself as a virtual device). Building it needs Go.
3. In the dictation app's microphone setting, pick **Dictation Preroll**. Allow DictationPreroll the microphone when macOS asks.

Your real mic still does the recording: the helper captures the Mac's default input. The trade-off is that text arrives a little later after you let go.

## Audio while you dictate

The pedal and Right Ctrl+J do nothing to audio: no muting, no pausing. Anything playing keeps playing while you dictate.

## When the pedal reconnects

A pedal that drops off USB and comes back (a flaky hub does this) reconnects in Stream Deck, but Stream Deck does not reattach the action to the running plugin, so presses stop arriving. The plugin watches for that and restarts itself; Stream Deck relaunches it within a few seconds with the action attached. If a pedal comes back without its serial number (System Information shows "Serial Number: Not Provided"), Stream Deck treats it as a new device with an empty profile: unplug it and plug it back in, ideally straight into the Mac rather than through a monitor or hub.

## Tuning

- `HOLD_MS` in `src/dictate.ts` (default 400) is the press length that counts as a hold.
- `ENTER_AFTER_HOLD` in `src/dictate.ts` (default true) turns the auto-Enter off. The plugin reads the app's local history database to know when the paste is done, and skips Enter if the dictation was cancelled or had no speech.
- Presses are logged to `~/Library/Logs/DictationPedal.log`. Each start press also logs how long the app took to open the mic (`mic live Nms after the tap`); speech before that point is not in the recording.

## One quirk

The plugin doesn't track whether the app is recording, so it can't get out of sync if the app stops on its own. The cost is that when you tap to stop a toggle-mode dictation, the press has to be short. Hold it and let go, and you'll start a new dictation.

## License

MIT
