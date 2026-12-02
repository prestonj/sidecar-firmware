# Sidecar on macOS: a porting plan

Goal: run the Sidecar engine as a macOS program on an **Apple Silicon Mac**, connected to an Analog Rytm MKII over USB.
The Mac takes the Pi's place as the Rytm's Overbridge host. The Rytm side (the patched OS, rytm-mods) stays the same.

**Why:** to launch Sidecar on a Mac and play it, and find out whether it is fun to use before buying a Pi for it. So the
target is a Mac build that is good enough to play with, not a polished product. **Done** means: start it, the Rytm
shows CONNECTED, Sidecar machines and effects play from the Rytm's sequencer without dropouts, and samples and user
machines can be added (phases 1 and 2). The web page and a Mac app (phases 3 and 4) make it nicer; anything past that
is a bonus (section 6).

Status: Phase 0 is done and passed (section 3); Phase 1 is built and passes its tests without a Rytm, and waits for a Rytm with the Sidecar mods. Phase 0a: the core builds and its tests pass on an Apple Silicon Mac.
Phase 0b: a 10-minute Overbridge stream over IOKit was clean. Claims are tagged
**[read]** (seen in the source), **[inferred]** (reasoned from it), **[measured]** or **[unknown]** (must be measured).

Hardware testing turned up issues for upstream too (a CHRO note the Rytm keeps re-triggering, the double stop
skipping the pads' channel): docs/macos-port-testing.md has them, with draft bug reports.

## 1. Why this is feasible

| What exists | Where | Why it matters |
|---|---|---|
| The engine core builds and tests on macOS | `core/`, `core/host/` (POSIX `platform_host.cpp`, card = a folder) | The DSP, sequencer, sampler and remote pages need no port **[read]** |
| A Mac "Sidecar emulator" | `tools/sidecar_emu.cpp` (`make -C core sidecar-emu`) | Already wires the core to the Pi's real output stage and drives it in a loop. It just speaks TCP to analog-emu instead of USB to a Rytm **[read]** |
| A clean platform seam | `core/hooks.h` (`to_rytm`, `device_restart`, `transport`, ...) | The Mac host fills the same hooks the Pi's `bridge.cpp` fills **[read]** |
| A libusb Overbridge host | `pi/linux/engine/engine.c` (335 lines) | VID 1935 / PID 0b48, interfaces 1 and 2 at alt 3, interrupt EP 0x83 / 0x03, 368-byte blocks, gap counters. A working start for the USB transport **[read]** |
| Most of the Pi layer is Circle-free | `pi/engine/`: `output`, `bridge`, `sendfx_pi`, `masterfx_pi`, `insfx_pi`, `recorder`, `rec_play`, `remote_srv`, `xypad_pi`, `fsweb`, `bundleweb`, `poolweb`, `presetweb` and others have no `circle/` include | Send, master and insert FX and the recorder can be compiled for the Mac rather than rewritten **[read]**, though some may lean on Pi-only headers such as `shared.h` or `simd.h` **[unknown]** |
| Pi plugins run natively on Apple Silicon | `core/host/um_host.cpp` (MAP_JIT arena, `sys_icache_invalidate`) | The same `.a64.rmp` user machines and effects the Pi loads, with no rebuild **[read]** |

How the Rytm talks to a host **[read]**:

- **Audio:** Overbridge 2 on vendor interfaces 1 (IN, 0x83) and 2 (OUT, 0x03), alt 3, high-speed interrupt pipes with
  one 368-byte block every 7 frames. That is 6857 blocks a second at 48 kHz. The Rytm is the clock: the host sends one
  OUT block per IN block received, so there is no drift to correct.
- **Control:** trigs, parameters and the remote pages travel as SysEx `F0 7D 52 54 ...` over the Rytm's standard
  class-compliant USB-MIDI interface (5). On macOS, **CoreMIDI already owns that interface**, so the Mac host uses
  CoreMIDI for control and libusb only for interfaces 1 and 2 **[inferred]**.

## 2. What a Mac build leaves out

| Pi feature | On the Mac |
|---|---|
| Circle, multicore handshake (`cores.cpp`), xHCI patches | Replaced by threads (section 4) |
| `ob_usb.cpp` (Circle xHCI driver) | Replaced by an IOKit transport (`mac/ob_iokit.cpp`; libusb was measured and dropped in Phase 0) |
| USB-C gadget: computer audio and MIDI (`sidecar_gadget.cpp`, `usbc_pi`, `usbnet_pi`) | Not needed: the Mac *is* the computer. See phase 5 for audio into a DAW |
| Wi-Fi, SD card tools, self-update, fan, blackbox | Dropped |
| HDMI touchscreen UI (`pi/ui`, LVGL) | Dropped at first. The Rytm's own remote pages (core/ui) and the web page cover editing |
| Web server (`web.cpp`, `web_ws.cpp`: Circle sockets) | A small POSIX HTTP/WebSocket server reusing the Circle-free handlers (phase 3) |

## 2a. Deltas from the Pi

**Rule: the Mac port behaves like the Pi engine.** It reuses the Pi's files unchanged where it can (`output.cpp`,
`midi_in.cpp`, `sendfx_pi.cpp`, `masterfx_pi.cpp`, `spectrum_pi.cpp`) and follows the Pi's code paths where it cannot.
A delta is acceptable only when it cannot reasonably be avoided, and every one is listed here. Proposing a new one
means adding it to this list and getting an OK first.

Rejected so far (avoidable): **sending OUT blocks ahead of the Rytm** (`--out-lead`). The Pi paces OUT strictly, one
block per IN block (`obout=paced`), and never sends ahead; the Mac does the same.

Tried and dropped (not needed): **a separate thread for the OUT writes**. On hardware, when `WritePipeAsync` blocked
(up to 1.6 ms), `ReadPipeAsync` blocked at the same moment on the other thread, so the IN side stalled just the same;
the stalls were neither fewer nor shorter. The 16-read queue is what absorbs them.

### Behaviour: what a user could notice

| Delta | Pi | Mac | Why |
|---|---|---|---|
| IN transfers queued | 8 (`oburbs=8`) | 16 (`--reads`) | Measured on macOS: its USB stack sometimes holds both pipes' calls for 1.4 to 2.8 ms; 8 reads (1.2 ms) let the queue run dry, 16 (2.3 ms) absorbed every stall since. Adds no latency (a block is delivered as soon as it arrives) |
| The SYSTEM page's status | Overbridge, underruns, 3 cores' load, the recorder, Ethernet / Wi-Fi, the IP address, U1..U5 | Overbridge, underruns, one load figure (the engine thread, which does the three cores' work; the other two `-`), the recorder, U1..U5; no network | One engine thread; no web page or network on the Mac yet |
| Boxes | Rytm MKII, Analog Four MKII, Digitakt (`device::by_usb`) | Rytm MKII only | Phase 1 scope |
| A stock Rytm's notes (`notes=on`, off by default) | the note adapter plays PLAITS from them | not ported | Off by default on the Pi too, so no difference at the defaults |
| Restart for another state folder | the Pi reboots (StopAndReboot: `bridge::going_down`, the stream stopped) | the same steps, then `sidecar-mac` restarts itself (`execv`) | No reboot on a Mac; the same as `sidecar_emu` |
| The recorder's destinations | the SD card, a USB drive, the Pi 5's NVMe SSD (`rec=vol:`) | the card folder only (`rec=vol:USB` answers that the drive is not mounted) | No drives on the Mac's side of the port; the card folder can be anywhere (`--card`) |
| The recorder's space up front | each file gets a contiguous area (`f_expand`, up to 64 MB) | none: files grow as written | FatFs-specific (fewer FAT writes); as a Pi tree built without `FF_USE_EXPAND` |
| The recorder's ring | `recbuf=MB` on the cmdline, else from the free heap | 256 MB (what a 4 GB Pi gets) | No cmdline on the Mac |
| Take names | `<project>_<date>_<time>` once the web page has set the clock | `<project>_take-NNN` | The Pi's clock comes from its web page (`POST /time`), which the Mac does not have yet |
| Quitting | (the Pi 5's power button: StopAndPowerOff) | Ctrl-C does what the Pi 5's power-off does: the audio fades out over 20 ms, a take ends, the Rytm is told (`bridge::going_down`: FILL's key claim dropped), the stream stops, then the card's work drains (the take's files closed, the edits saved; 3 s at most, `pwrbtn::Drain`). A `kill -9` is a power cut: the next start repairs the take | The same steps; the Pi 4 has no power button (a power cut there). An earlier version of this table said the Pi has no quit and left Ctrl-C as a power cut: wrong, corrected |
| The MIDI machine's USB outputs; the auto-sampler's EXT outputs | to the computer (USB-C) and to USB-A devices (`bridge::midim_set_out`, `asamp_set_midi_out`) | not set: the MIDI machine plays to DIN only (through the Rytm, the core's own path); the auto-sampler has no EXT outputs | No USB-C gadget or USB-A host on the Mac. CoreMIDI ports for them would be a new feature |
| The spectrum's audio tap | `spectrum_pi::FromOut` in the OUT fill | not called | Its readers are the web page and the touchscreen, which the Mac does not have; Phase 3 would add the call |
| Not ported yet | the web page, the touchscreen, USB-C to a computer, Wi-Fi | - | Phase 2 and later (section 3); section 2 lists what the Mac will not have |

### Structure: the same behaviour, arranged differently

| Pi | Mac | Why |
|---|---|---|
| Circle, bare metal, four cores | macOS threads with the Mach time-constraint policy | The platform |
| Render cores 1 and 2 render half the voices each; core 3 runs control | One engine thread renders all 8 voices and runs control | Rendering takes 3 to 20 us a block on the Mac, far under the budget; `core/engine.h`'s single-thread rule holds by construction |
| Core 0's USB interrupt handles IN and fills OUT in the same context | One USB thread handles IN and fills OUT in the same completion | The same arrangement on a thread. (A separate OUT thread was tried and dropped: it did not reduce the stalls, see the IN transfers row) |
| Circle's xHCI driver, patched (URB queue) | IOKit's USB user client | The platform |
| USB MIDI read and written directly on the Rytm's endpoints, the sends through `UsbMidiMerge` | CoreMIDI (shared with other apps); the engine's sends go straight to `MIDISend` | The platform: CoreMIDI owns the Rytm's MIDI interface on a Mac. The parsing and routing are the Pi's (`midi_in.cpp`, `cores.cpp`'s callbacks) |
| Core 0's loop: the card's steps (the card queue, `rec_pi::Poll`, the looper's KEEP, bundles, the library, `samp_poll`) | A card thread (`mac/rec_mac.cpp`, normal priority): the card queue's service (`cardq::set_worker`, as the Pi's `cardq=1` default), `rec_pi::Poll`, the sampler's poll, a bundle's step (`bundle_pi`), the sample library's (`lib_pi`), the console's `rec=` / `play=` | Core 0's other job, the USB stream, is the real-time USB thread, which must never wait on a file. The looper's KEEP is not there: the looper is off in 0.5.2 |
| Circle and FatFs under `rec_pi.cpp` | `mac/shim/`: Circle's logger, timer, string, memory and options; FatFs over the card folder (`SD:/x` is the card's `x`, other drives never mounted) | `rec_pi.cpp`, `recorder.cpp`, `rec_play.cpp` and `stor_vol.cpp` compile unchanged |
| The card is an SD card (FatFs, `cardq` on core 0) | A folder (`core/host/platform_host.cpp`) | The core's own Mac port |
| The kernel compiles the core with `CORE_POLY`, `CORE_MSAMP`; `core/sidecar_features.h` sets the rest (0.5.2: the looper off, the morph on) | `mac/Makefile` compiles the core the same way into `mac/build/core` | Not `core/build/libcore.dylib`: that is the core's test build (`CORE_UI_TOOLS`: text-fit and overlap checks on every remote frame; `SIDECAR_LOOPER` and `SIDECAR_MORPH` forced on). Until this change the Mac linked it, so its core had the looper switched on, unlike the Pi release. The looper (`loop_pi`) is not ported: it is off in 0.5.2 (`docs/looper.md`) |

### Tooling: Mac only, no effect on the sound

`--fake` (a stand-in for the Rytm's clock) with `--trig`, `--in-burst`, `--sysex` (the Rytm's own messages at set times, through the queue CoreMIDI fills) and `--out-wav`; `--cmd` (a subset of the Pi
console: the send and master FX commands, and `rec=` / `play=` on the card thread); the quiet default output and `--verbose`; the stall flight recorder, the
IOKit call timings and the real-time check; the raw note and CC tracking; the send FX watch; the single-copy lock.
They observe and report, and change nothing the engine does.

### Tech debt: for later

- **`--cmd` covers only the send and master FX commands.** The Pi's console dispatches every command in
  `CEngineCores::Command` (`pi/engine/cores.cpp`, Circle): `fxin`, `lfo`, `mod`, `scene`, `loop`, `xy`, `learn`, the send and
  master FX, `rui`, `samp`, then `poly_command` (`ins=`, `out=`, `mfx=`, `amp=`, `livein=` and the rest). The handlers
  themselves are in `bridge.cpp`, which the Mac now links, so a full `--cmd` would be a copy of that one dispatch list.
  Better: move the list into `bridge.cpp` upstream (docs/macos-port-upstream.md, D), and both ports call it. Until then,
  insert FX (`ins=`) has no automated Mac test; it is checked on the Rytm's INSERT page.
- **Stubs for `rec_pi.cpp`** (`mac/shim/shim_mac.cpp`): for Pi parts the Mac lacks (`stor_pi::Transport`, the storage
  bench; `fsweb::live_take`, the web page's). The `bridge::` functions it once copied now come from `bridge.cpp` itself.
- **Hosted Pi files compiled from copies** (`mac/build/pi/`: `lib_pi.cpp`, `bundle_pi.cpp`, `bridge.cpp` and the
  display views its `tick()` calls: `morph_pi.cpp`, `loopview_pi.cpp`, `xypad_pi.cpp`, `song_pi.cpp`): byte copies made at build
  time, so their `#include "core_port.h"` finds the core's Mac port instead of `pi/engine/core_port.h` beside them, as
  `pi/engine/tests/Makefile` does for `ob_usb.cpp`. The sources are unchanged; a Pi file added this way needs the same.

## 3. Phases

Each phase ends with something that runs and a test that says whether it worked.

### Phase 0: spikes (go / no-go). A few days.

The two biggest risks are USB, not DSP. Test them before writing the port.

**0a. Build and test the core on this Mac.**

```
make -C core engines && make -C core test        # last line: ALL CORE TESTS PASS
make -C core sidecar-emu
```

Done when the tests pass and `core/build/sidecar_emu` links.

**0b. Overbridge over libusb on macOS.** This is the go/no-go step. It does **not** need the patched Rytm OS: a stock
Rytm in OVERBRIDGE mode streams the same blocks.

- Port `pi/linux/engine/engine.c` to a `mac/ob_probe.c`. Drop or replace the Linux-only parts (`SCHED_FIFO`,
  `mlockall`, CPU affinity) with a Mach time-constraint thread (`thread_policy_set`,
  `THREAD_TIME_CONSTRAINT_POLICY`). Build it against Homebrew `libusb`.
- **Quit Elektron's Overbridge Engine first.** It also wants interfaces 1 and 2. If an Overbridge driver extension is
  installed and claims the device by itself, document how to turn it off **[unknown]**.
- Open the device without seizing it: CoreMIDI holds interface 5, so `libusb_open` may fall back to non-exclusive
  access. That is fine as long as interfaces 1 and 2 can be claimed **[unknown]**. Then `libusb_claim_interface` on
  1 and 2 and `libusb_set_interface_alt_setting(..., 3)`.
- Keep 4 to 8 IN transfers of 2 to 4 blocks each in flight. Echo silence on OUT, one block per IN block.
- **Pass:** IN at about 6857 blocks a second, frame-counter gaps near zero for 10 minutes, with the Mac under a normal
  load (browser, DAW idle). Log the same counters `ob_usb.cpp` prints.
- **If it fails:** try Apple's `IOUSBHost` framework directly (Objective-C or Swift), which gives more control over
  interrupt pipe queuing than libusb's Darwin backend. If that also misses blocks, a Mac port is not viable as a
  real-time host. Stop here.

**0c. CoreMIDI.** With the patched OS, the mods' SysEx (`F0 7D 52 54 ...`) should arrive through CoreMIDI while
the probe holds the Overbridge interfaces: hellos (0x35) when the Rytm's USB comes up, trigs (0x04) when a track on a
Sidecar machine plays. `ob_probe --midi` counts them.

#### Running the probe (`mac/ob_probe.c`)

```
brew install libusb
make -C mac probes
```

1. On the Rytm: SETTINGS > SYSTEM > USB CONFIG set to OVERBRIDGE. Plug it straight into the Mac, without a hub.
2. Quit Elektron's Overbridge Engine (menu bar icon > Quit) and any DAW using the Rytm.
3. Run the tests below, one at a time. Each prints one line a second and a verdict at the end.

| Run | What it shows |
|---|---|
| `mac/ob_probe --seconds 60` | The baseline: 32 transfers of 2 blocks in flight (9.3 ms), a real-time event thread |
| `mac/ob_probe --seconds 600` | Ten minutes, while you use the Mac normally (browser, video). The pass test for 0b |
| `mac/ob_probe --seconds 60 --no-rt` | How much the real-time thread policy matters |
| `mac/ob_probe --seconds 60 --xfers 8 --blocks 1` | The Linux prototype's shallow queue, for comparison (fails, see below) |
| `mac/ob_probe --seconds 30 --tone` | A quiet 440 Hz tone (-24 dBFS) on MAIN L/R: proves OUT reaches the Rytm. Turn the volume down first |
| `mac/ob_probe --seconds 60 --midi` | 0c, on a patched Rytm: SysEx counts by command while audio streams |

Verdicts: **PASS** is the full rate (about 6857 blocks a second), every block once and in order, no errors, and OUT
kept up. **MARGINAL** is the full rate with fewer than 1 block in 10,000 missing, out of order or unanswered. **FAIL**
is anything else. A claim error almost always means Overbridge Engine is still running. Each anomaly is printed with
the counters around it (`! GAP`, `! LATE`, `! DUP`).

#### Results so far (Apple Silicon MacBook Pro, Homebrew libusb 1.0.30, a stock Rytm MKII, direct cable)

| Setup | Result |
|---|---|
| Claiming interfaces 1 and 2 beside CoreMIDI, alt 3 | Works: high speed, no detach and no `set_configuration` needed **[measured]** |
| 8 x 1 block, real-time policy refused (30 us computation is below the kernel's minimum) | 60 s, one 2.8 ms stall: blocks out of order, OUT short 6 times. FAIL **[measured]** |
| 8 x 1 block, real-time policy accepted (146 / 100 / 146 us) | 60 s, one 6.5 ms stall: 65 blocks missing, 16 late or duplicated, OUT short 31 times. FAIL **[measured]** |
| 32 x 2 blocks, real-time policy accepted | 90 s clean: 617,166 blocks, nothing missing or out of order, OUT never short, one 5.25 ms stall absorbed. PASS **[measured]** |
| 32 x 2 blocks, 10 minutes, normal use | One 18.7 ms stall at 299 s: 64 blocks missing (exactly the queue's depth), OUT short once; a 9.0 ms stall before it just fit. 65 of 4,114,240 blocks. MARGINAL **[measured]** |
| **IOKit** (`ob_probe_iokit`), 8 x 1 block, 120 s | Clean: 822,974 blocks, nothing missing or out of order, OUT never short, longest gap between completions 545 us. PASS **[measured]** |
| libusb, 8 x 1 block, 120 s, right after the IOKit run | Four incidents (34, 41, 94 and 104 s), each a burst of late, duplicated and skipped blocks. FAIL **[measured]** |
| **IOKit, 8 x 1 block, 10 minutes, normal use** | **Clean: 4,114,309 blocks, nothing missing or out of order, OUT never short, longest gap between completions 614 us (p99.99 410 us). PASS: the pass test for 0b [measured]** |

**Conclusion: Phase 0b passes, and the port's USB transport is IOKit, not libusb.** With the completions on our own
real-time thread, a shallow queue (8 x 1, 1.2 ms) streamed for 10 minutes without a fault, and its worst completion gap
(0.61 ms) is half the queue. libusb, with a queue eight times deeper, lost 64 blocks to an 18.7 ms stall in its own
10 minutes, and failed the shallow queue four times in 2 minutes. That supports the inference that the stalls come
from libusb's internal run-loop thread, not from the USB stack below it **[measured comparison]**.

**Correction (Phase 1, on hardware):** the back-15 / forward-17 bursts are **not** libusb's. `sidecar-mac` on IOKit
showed the same pattern after a 5.07 ms stall: six alternating steps of +119 and -105 frames within 7 ms, then a clean
stream **[measured]**. They follow any stall longer than the queue, whatever the host library. The likely cause is
the Rytm's own transmit buffer: while the host stops reading, the Rytm keeps writing a ring of about 16 blocks, and the
first reads afterwards alternate between old and new blocks 16 apart **[inferred from the pattern: +17 and -15 blocks
average to +1]**.

How `ob_probe_iokit` works: `IOUSBInterfaceInterface942` opens interfaces 1 and 2 beside CoreMIDI (matching needs
`bConfigurationValue` with the vendor, product and interface number), selects alt 3, and puts both interfaces' async
event sources on a run loop owned by a thread with the Mach time-constraint policy. Every completion and resubmission
happens on that thread.

What this means for Phase 1:

- **Transport:** IOKit, with the async event sources on a time-constraint thread's run loop, as `ob_probe_iokit.c`
  does. Start with 8 x 1 IN reads.
- **Sizing:** with completions at most 0.61 ms apart, `sidecar_emu`'s output FIFO target of 256 frames (5.3 ms) has
  plenty of margin. Start there and measure down.
- **Robustness:** the engine should still check each IN block's counter and treat a step other than +7 as a gap
  rather than play blocks blindly. libusb showed what a stalled stream looks like when it comes back.

### Phase 1: `sidecar-mac`, a headless engine.

A command-line program that makes sound on a real Rytm.

**Status: built, passing its no-hardware tests, and playing on a real Rytm.** First hardware run (Rytm MKII, OS 1.74
with the Rytm firmware 0.5.2): the Rytm's hello arrived, SysEx flowed both ways, the stream ran at 6857 blocks a second
with 0 gaps, 0 errors and 0 underruns (completion gaps under 0.42 ms), and PLAITS played from the Rytm's sequencer with
no dropouts heard **[measured]**. After 11 minutes of a sequenced PLAITS track: 872 trigs, 0 underruns, 0 USB errors,
OUT never short, render 3 to 5 us a block, the voice back on the Rytm's main mix at about -15 dBFS. But `gaps 2 late 2`:
completion gaps reached 1.71 ms a few times, past the 1.2 ms that 8 queued reads cover (the 10-minute probe's worst
was 0.61 ms; the engine, CoreMIDI and the terminal log add load) **[measured]**. Changes made after it: 16 reads by
default (2.3 ms; no latency added: a block is delivered as soon as it arrives), each gap or late block printed with its
time and the completion gap before it, and the core's log moved off the real-time engine thread (it printed to the
terminal from it on every trig) through a lock-free ring, with the per-second and per-trig lines hidden unless
`--verbose`. Still to check for the pass below: a 30-minute session at 16 reads, the remote pages, both start orders
and a replug.

```
make -C core engines                          # once: the engines' sources and core/build/libengines.a
make -C mac sidecar-mac && make -C mac test   # ends with MAC FAKE TEST PASS
mac/sidecar-mac                               # with a Rytm: OVERBRIDGE mode, Overbridge Engine quit
mac/sidecar-mac --fake --seconds 5 --trig 0.5:1:0:48 --out-wav /tmp/out.wav   # no Rytm: a stand-in clock
```

What is in `mac/` **[read: the code]**:

| File | What |
|---|---|
| `sidecar_mac.cpp` | `main`: options, the card folder (`~/Library/Application Support/Sidecar/card` unless `--card`), a status line a second, Ctrl-C, the restart the core asks for (`execv`, as `sidecar_emu`) |
| `engine_mac.{h,cpp}` | The engine thread: the Pi control core's pass (`pi/engine/cores.cpp`), calling the same `bridge::` entry points (`pi/engine/bridge.cpp`, linked): the MIDI bytes, the link flags, `bridge::tick`, render to the FIFO's target, one idle step (`idle_prepare` / `idle_save` / `idle_stream`, `um::idle`, `lists::idle`). The IN and OUT feeds in `ob_usb.cpp`'s order, through the same `bridge::` calls. The Rytm MKII's profile (`device::by_usb(0x1935, 0x0b48)`), TRACKS mode, `out::control`. SysEx from CoreMIDI arrives through a lock-free byte ring, so every `core::` call stays on this one thread (`core/engine.h`'s rule) |
| `ob_iokit.{h,cpp}` | The Overbridge stream: Phase 0's IOKit design (8 reads of 1 block, a real-time run loop), OUT frames from `Output::Pull`, `Output::Reset` at each new stream. Waits for the Rytm, streams, and goes back to waiting when it is unplugged (a replug reopens it) |
| `midi_coremidi.{h,cpp}` | The Rytm's USB MIDI by name: SysEx in to the engine's ring, the engine's SysEx and plain MIDI out. Reconnects when the MIDI setup changes |
| `fake_rytm.{h,cpp}` | A stand-in for the Rytm's clock: a real-time thread takes 7 frames every 145.8 us; `--out-wav` writes the 12 channels |
| `rt.h` | The clock and the time-constraint requests (USB thread: a block's period; engine thread: 1.33 ms) |
| `tests/test_fake.sh` | `make -C mac test`: two trigs through the fake Rytm, checked on their channels in the WAV |

Built from the core's sources in the Pi's configuration (`mac/Makefile` compiles them into `mac/build/core`; see "Deltas
from the Pi", Structure) with `core/build/libengines.a` and `pi/engine/output.cpp`. The source list and the other flags
are read from `core/Makefile` at build time, so the list cannot drift. (Until Phase 2 it linked `core/build/libcore.dylib`,
the core's test build: see the Structure table.) No shared
file outside `mac/` changed. One change from the plan above: `tools/sidecar_emu.cpp` was **not** refactored. Its loop
is synchronous on the emulator's clock, the Mac's is threaded on the Rytm's; sharing it would have changed a file the
emulator suites depend on, which cannot be run here.

Measured with the fake Rytm (Apple Silicon MacBook Pro) **[measured]**:

| Run | Result |
|---|---|
| 2 trigs, 4 s, WAV checked | Voice 0 on channel 4 at 0.5 s, voice 2 on channel 5 at 2.0 s (the Rytm's voice table), MAIN silent, 0 underruns |
| 8 voices, a trig every 0.25 s, 30 s, FIFO 256 (5.3 ms) | 0 underruns; render 15 to 19 us a 12-frame block (the budget is 250 us); FIFO never below 231 |
| The same, FIFO 64 (1.3 ms) | 0 underruns; FIFO never below 39 |
| The same, FIFO 96 (2 ms, the Pi's `FifoUsb`) | 0 underruns; FIFO never below 71 |
| USB mode, Rytm off, 3 s | "waiting for an Analog Rytm MKII in OVERBRIDGE mode", no MIDI port, clean stop |

Not covered yet: the real Rytm. The fake Rytm sends no hello and no SysEx; only a Rytm with the Sidecar mods (or
analog-emu running a patched OS through `sidecar_emu`) exercises the protocol. The trigs above went in through
`inst::seq_on`, as `sidecar_emu --trig` does, which plays each voice's default machine.

**Pass (needs a patched Rytm):** the Rytm shows CONNECTED. PLAITS on a track plays from the Rytm's sequencer. No
underruns over 30 minutes. The remote pages open on the Rytm's screen. Start order: both (Rytm first and Sidecar first;
the core asks for a hello again, `ui::rehello_tick`). Unplug and replug the Rytm while running.

Left for Phase 2, found while building Phase 1 **[read]**:

- ~~The Rytm's audio into the engine~~ **The send FX and the master chain: done in Phase 2** (below). LIVE IN, the
  sampler, the recorder and the other IN consumers still to come.
- ~~Plain MIDI from the Rytm~~ **Done in Phase 1** after a held note on hardware: with only the SysEx passed on, the
  pads' note-offs never reached the engine, so a PLAITS track kept an old note (its pitch came back when a pad was
  released), and the double stop (CC 120 / 123) cleared nothing. CoreMIDI now hands the whole byte stream to the
  engine thread, which parses it with the Pi's own `pi/engine/midi_in.cpp` and routes it as the Pi's control core
  does: every byte to `rytm_dump`, `patwrite` and `song` first, channel messages to `lfo::midi_in`, `learn::midi` and
  `poly::midi` (which releases a channel's held notes on CC 120 / 123), realtime bytes to `midim::realtime`. Still
  Phase 2: the send FX's own all-sound-off on CC 120 (`sendfx_pi`) and the recorder's transport (`rec_pi`).
- **The Rytm's transport for the recorder** (`hooks.transport`) is not set.

### Phase 2: the rest of the engine. About 1 to 2 weeks.

**Status: the send FX, the master chain and the insert FX are in, and the send and insert FX play on hardware.** On the Rytm (OS 1.74, the Sidecar mods): TYPE and P2..P5 changes from the kit reached the core (SysEx 0x20), HALO, RINGS, CLOUDSEED and CRUSH ran at 0.6 to 0.9 % of one core, no underruns or ring drops, and HALO's return came back at about -13.5 dBFS (212/1000) from stems peaking at -13 dBFS **[measured]**. The effect is fed by each track's SFX1 / SFX2 send on its AMPLITUDE 2 page (AMP twice), not by the stock DELAY / REVERB sends.

**Done: the send FX and the master chain** (`pi/engine/sendfx_pi.cpp`, `masterfx_pi.cpp`, `spectrum_pi.cpp`, compiled
unchanged). The Pi splits their work between core 0 (the USB side: cheap ring pushes and pops) and render core 2 (the
DSP), with SPSC rings between them. The Mac keeps that split, with its own threads in the Pi cores' places
**[read: pi/engine/ob_usb.cpp, cores.cpp]**:

| Pi | Mac | What |
|---|---|---|
| core 0, IN completion | USB thread, `transport_in` | The voice stems (IN 2..9) to `sendfx_pi::FromRytm`, and to `masterfx_pi::Stems` for SRC MIX |
| core 0, OUT fill | USB thread, `transport_out` | `Output::Pull` with the taps, `sendfx_pi::FromVoices`, `AddReturn`, `masterfx_pi::Process` (FillOut's order) |
| core 0, new stream | `transport_stream_start` | `Output::Reset`, `masterfx_pi::Reset` |
| render core 2, after each block | engine thread, after `render_block` | `sendfx_pi::Render`, `masterfx_pi::Render` |
| core 3, MIDI | engine thread, `on_channel`, `on_realtime` | CC 120 to `sendfx_pi::AllSoundOff`; clock to `sendfx_pi::Clock` (STUTTER) |
| kernel, boot | `engine_start` | `sendfx_pi::Init` on a 64-byte aligned block (about 5.9 MB), so the engine thread never allocates it |

The fake Rytm calls the same `transport_*` functions, so the test covers this path. `--cmd` runs the Pi console's
send / master FX commands at start, and `--in-burst AT:CH` puts a 50 ms tone on an IN channel (a drum hit on a stem).
`make -C mac test` now also checks: HALO on FX 1 (`sendfx=1:halo`, `sendlvl=1:all:127`), a hit on the BD stem at
0.5 s comes back on the MAIN FX pair (OUT 2/3, PRE) in stereo at about -17 dBFS, decays by more than 30 dB within a
second, and leaves MAIN (0/1) untouched **[measured: fake Rytm]**.

**Insert FX: no new code.** The voice chains (slots A, B, POST EQ) run inside the core's `render_voices`
(`core/voices.cpp`), the bus chains in `sendfx_pi` and the master chain in `masterfx_pi`, all already in the build; the
DELAY lines are static arrays on the Mac (`core/heap_buffers.h`: only the Pi places them). Checked on the Rytm: UP + FX
opens the INSERT page, and a TYPE set on the PLAITS track is heard **[measured]**. AMP plays an A2-Lite capture from the
card folder's `NAM/` **[measured]**. SIDECHAIN needed one call: the Pi feeds every IN block to the key bus
(`ob_usb.cpp`, `bridge::sidechain_in` -> `sc::in_block`); the Mac's `transport_in` now does the same on the USB thread.
DUCK keyed by BD then reacted on the Rytm **[measured]**; whether its sound matches the Pi's was not checked (the user
heard a vibrato-like wobble, not followed up: see docs/macos-port-testing.md, 6). PUMP (keyed by MIDI trigs) was not
tried separately. No automated test (see "Tech debt").

To check on hardware: a SEND FX TYPE on the Rytm's kit, the tracks' FX1 send levels up, and the effect heard on the
Rytm's tracks (its analog voices and the Sidecar's); the console's `sendfx` stats are not on the Mac yet.

**The other audio feeds: done.** `transport_in` now feeds every IN consumer `ob_usb.cpp` feeds, in its order and each
only while it wants audio: the sampler and auto-sampler (`bridge::samp_in`), the remote UI's scope tap, GRANULAR's live
sources, LIVE IN, the sidechain, `stereo=measure`, the sequencer's latency click. `transport_out` gives the sampler the
voices and each send FX's own return (`bridge::samp_voices`), and `engine_start` gives LIVE IN the FIFO target
(`bridge::livein_fifo`). Checked on the Rytm: UP + T9 SCOPE shows the signal, no dropouts **[measured]**. Not checked: LIVE IN
(nothing on AUDIO IN). The browser's preview is mixed onto POST after playback, as `ob_usb.cpp` does (`core::preview::mix`; heard on the Rytm
while browsing with FUNC + YES **[measured]**). The looper is off in 0.5.2 and not ported.

**The recorder and the takes' playback: done.** `pi/engine/recorder.cpp`, `rec_play.cpp`, `rec_pi.cpp` and `stor_vol.cpp`
compile unchanged against `mac/shim/` (Circle, FatFs over the card folder, the Pi parts above); `mac/rec_mac.cpp` runs
core 0's card steps on a card thread: `rec_pi::Poll` and the sampler's `samp_poll` (without the latter, a sampled take
stayed at SAVING). `transport_in` / `transport_out` feed the recorder and mix playback in `ob_usb.cpp`'s order, and the
realtime callback is `rec_pi::Transport` as on the Pi (which also gives the sampler the Rytm's PLAY / STOP: missing
before). `make -C mac test` records the BD stem and voice 1 for 8 s, stops mid-take, and checks that the next start
repairs the take and that both files hold their sound at its time **[measured: fake Rytm]**. On the Rytm: UP + T7 REC
records a take into `Recordings/`; UP + T11 SAMPLE (shown now that a recorder reports) samples and saves; UP + T13 POOL
opens **[measured]**. A sampled take plays on SAMPLER / DSP SAMPLE only after a restart, as on the Pi after a reboot (`docs/SAMPLING.md`: their
card index of `/Samples` is built at start-up; `core/pool/pool.cpp pool_sync` finds no file for a newer one) **[measured]**.
GRANULAR plays it at once.

Still to do in Phase 2:

- Compile the remaining Circle-free Pi files into `sidecar-mac`: the XY pad,
  morph, song, the remote views. For each Pi-only header they need, add a small Mac shim in `mac/` rather than
  editing the shared file.
- **The sample memory: as on the Pi.** The core's Mac platform (`core/host/platform_host.cpp`) takes its sizes from
  environment variables with the test suite's defaults: no sample RAM (DSP SAMPLE only streamed from the card and
  ignored MOD), 64 MB for instruments and the pool. `sidecar-mac` now sets the Pi's defaults (`platform_pi.cpp`:
  256, 512 and 1024 MB) unless they are set. Found by the checklist pass (docs/macos-port-checklist.md)
  **[measured: fake Rytm, the core's log]**.
- **User machines and user effects: done.** `engine_start` calls `um::begin(host_um_exec(), "/Plugins")` after
  `engine_begin`, as `um_pi.cpp` does at boot; the code arena is the core's own Mac one (`core/host/um_host.cpp`, MAP_JIT,
  Apple Silicon). The same `.a64.rmp` packages the Pi runs load here: with the repo's prebuilt test packages in the card's
  `Plugins/`, `um: 2 packages in /Plugins` (two user effects) and `1 for the Rytm's list` (a test machine)
  **[measured: fake Rytm]**. Not played on the Rytm yet (no musical package here: building one needs `aarch64-none-elf-gcc`
  or Docker). Differences: the slot maps are written on the engine thread (`Exec::write_file` null), where the Pi queues
  them to a core-0 task; the API 3 arena pool is the core's default, not `plugram=`.
- **The sample library and project bundles: done.** `pi/engine/lib_pi.cpp` and `bundle_pi.cpp` (hosted: compiled with the
  core) run on the card thread in core 0's order (`bundle_pi::poll`, then `lib_pi::poll` when no bundle job ran), started
  at boot as the kernel does. Without the library's walk the file browser (FUNC + YES on SMP / SRC) had no files: the
  bank list opened and YES closed it. Checked on the Rytm: FUNC + YES shows `/Samples`, a file sets a row and plays
  **[measured]**. A file added to the card folder while `sidecar-mac` runs is seen after a restart (the Pi's web upload
  sends `lib=changed`; there is no web page here yet).
- **The Rytm's MIDI link: done.** As the Pi's control pass reads it (`cores.cpp`: `g_bRytmGone`, `g_bRytmOff`,
  `g_bRytmResync`): CoreMIDI's Rytm destination going away calls `bridge::rytm_gone`'s five link-lost hooks (MIDI machine,
  arpeggiator, master FX report, Rytm params, host link), the link state goes to `midim` every pass, and lost records
  (no destination, a failed `MIDISend`) ask the remote UI to resync through the Pi's own `DropResync`
  (`pi/engine/usbmidi_merge.h`). Checked on the Rytm: an unplug and replug while running **[measured]**.
- Hot-plug: Phase 1 polls for the Rytm once a second and reopens after an unplug. IOKit notifications
  (`IOServiceAddMatchingNotification`) would make that immediate. The `device_restart` hook restarts the program
  (`execv`), as `sidecar_emu` does; an in-process restart can come later.
- Testing with the Rytm's OS but no Rytm: analog-emu (github.com/trigcondition/analog-emu, MIT) boots your own OS
  file, stock or patched, and `core/build/sidecar_emu` runs the real engine against it over TCP. That is the way to
  try the patched OS before flashing it.
- **Pass:** the Pi's feature checklist (`What works now` on the docs site) runs on the Mac, excluding section 2's
  dropped items. Row by row, with each row's status: docs/macos-port-checklist.md.

### Phase 3: the web page. About 1 week.

- A POSIX HTTP and WebSocket server in `mac/web_posix.cpp`. Use an MIT-licensed single-file library (for example
  cpp-httplib) or a small hand-written server. Bind to `127.0.0.1` only.
- Route requests to the existing Circle-free handlers (`fsweb`, `bundleweb`, `poolweb`, `presetweb`). Serve the
  `web-next` build. Leave out the Wi-Fi, update and SD pages.
- Pairing: drop it for a localhost-only server, or keep it if you serve on the LAN.
- **Pass:** `http://localhost:<port>` uploads samples, edits presets and manages user slots.

### Phase 4: a Mac app. About 1 week.

- A small SwiftUI menu-bar app that runs the engine as a library and shows connection, CPU and underrun status.
- Prevent App Nap and idle sleep while a Rytm is connected (`IOPMAssertionCreateWithName`).
- Code signing and notarization. Needs the `com.apple.security.cs.allow-jit` entitlement for the plugin arena's
  `MAP_JIT`, and USB access.

Section 6 has what comes after phase 4: bonus work, not needed to judge whether Sidecar is fun to use.

## 4. Risks

| Risk | How it shows | Mitigation |
|---|---|---|
| macOS cannot service a high-speed interrupt pipe every 125 µs from user space | Gaps in 0b | **Retired:** IOKit on a real-time run loop streamed 10 minutes clean (section 3). libusb could not |
| Overbridge software or a driver extension claims interfaces 1 and 2 | An exclusive-access error when opening them | Quit Overbridge Engine. The app says so when it sees the error, as the probes do |
| Scheduling jitter (not a real-time OS) | Underruns at FIFO target 96 | Time-constraint threads; `--fifo 256` at the cost of latency. **Measured:** 335 s on the Rytm at 96 frames, 0 underruns; the lowest level was 25 frames, in one second whose engine pass took 1 ms (a track change) |
| Higher latency than the Pi | Trigs feel late | Measure end-to-end with the recorder's MIDI marker (`CaptureMarkMIDI` in `ob_usb.cpp`) |
| Upstream moves fast (0.5.x releases weekly) | Merge conflicts | Keep the port additive: new `mac/` folder, one shared-loop refactor, no edits to Pi files. Propose it upstream early |
| Intel Macs | `.a64.rmp` plugins cannot run | Apple Silicon only. The built-in machines would still work on Intel |
| The Rytm still needs the patched OS | — | Same risk and recovery steps as with the Pi |

## 5. Before starting

- Open an issue on trigcondition/sidecar-firmware describing this plan. The maintainer knows the timing margins on
  the Pi and may have reasons, or a preference for where a `mac/` target lives.
- Licensing: the Mac build does not link Circle (GPLv3). The project's own code is GPL-2.0-or-later. Keep any added
  library GPL-compatible.

## 6. Later: bonus goals

Not needed to judge whether Sidecar is fun on a Mac. Pick these up only after phases 1 and 2 are in use.

### Multichannel audio into a DAW

While the Mac Sidecar runs, it holds the Rytm's Overbridge audio interfaces, so Elektron's Overbridge cannot run at the
same time, and with it go the Rytm's channels into a DAW and the plugin editor. USB MIDI is unaffected: it stays
CoreMIDI's, which shares it, so a DAW can still sequence the Rytm and send it clock.

The audio a DAW would want is already in Sidecar's hands: the Rytm's 12 Overbridge output channels (main L/R, one per
track, the audio inputs) are what the IN stream carries. A Sidecar voice comes back on them after the Rytm's analog
filter, overdrive and amp, the reason to use Sidecar at all. Per-track channels are probably before the Rytm's send FX
and main compressor, and main L/R the whole mix **[inferred: check with a recording once phase 1 plays]**.

The Pi offers this as a USB audio device on its USB-C port. On a Mac there is no USB link between Sidecar and the DAW,
so the equivalent is a virtual CoreAudio device. Steps, from cheapest:

1. **The existing recorder**: write the 12 channels to disk (no new code beyond phase 2).
2. **An existing virtual device**: Sidecar plays the 12 channels into an installed loopback driver such as BlackHole
   (16 ch). The DAW records from it. A few days of work.
3. **A Sidecar virtual device**: an `AudioServerPlugIn` in `/Library/Audio/Plug-Ins/HAL`, fed by the app through
   shared memory, so the DAW sees "Sidecar" with named channels. Roughly 1,000 to 2,000 lines, plus signing and an
   installer that needs an admin password. The hard part is the clock: the device must report time on the Rytm's
   clock, and recording it beside another interface needs an aggregate device with drift correction.

A virtual MIDI port to the DAW, if wanted, is a few lines of CoreMIDI (`MIDISourceCreate`).

A recording through any of these lags by Sidecar's output buffer plus the Overbridge round trip (a few milliseconds),
which a DAW's latency compensation covers.
