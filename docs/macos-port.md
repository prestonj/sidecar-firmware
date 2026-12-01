# Sidecar on macOS: a porting plan

Goal: run the Sidecar engine as a macOS program on an **Apple Silicon Mac**, connected to an Analog Rytm MKII over USB.
The Mac takes the Pi's place as the Rytm's Overbridge host. The Rytm side (the patched OS, rytm-mods) stays the same.

**Why:** to launch Sidecar on a Mac and play it, and find out whether it is fun to use before buying a Pi for it. So the
target is a Mac build that is good enough to play with, not a polished product. **Done** means: start it, the Rytm
shows CONNECTED, Sidecar machines and effects play from the Rytm's sequencer without dropouts, and samples and user
machines can be added (phases 1 and 2). The web page and a Mac app (phases 3 and 4) make it nicer; anything past that
is a bonus (section 6).

Status: Phase 0 is done and passed (section 3). Phase 0a: the core builds and its tests pass on an Apple Silicon Mac.
Phase 0b: a 10-minute Overbridge stream over IOKit was clean. Nothing past that has been built yet. Claims are tagged
**[read]** (seen in the source), **[inferred]** (reasoned from it), **[measured]** or **[unknown]** (must be measured).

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
| `ob_usb.cpp` (Circle xHCI driver) | Replaced by a libusb transport |
| USB-C gadget: computer audio and MIDI (`sidecar_gadget.cpp`, `usbc_pi`, `usbnet_pi`) | Not needed: the Mac *is* the computer. See phase 5 for audio into a DAW |
| Wi-Fi, SD card tools, self-update, fan, blackbox | Dropped |
| HDMI touchscreen UI (`pi/ui`, LVGL) | Dropped at first. The Rytm's own remote pages (core/ui) and the web page cover editing |
| Web server (`web.cpp`, `web_ws.cpp`: Circle sockets) | A small POSIX HTTP/WebSocket server reusing the Circle-free handlers (phase 3) |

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
make -C mac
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
from libusb's internal run-loop thread, not from the USB stack below it **[measured comparison]**. The back-15 /
forward-17 bursts appear only with libusb, so they are probably libusb's too **[inferred]**.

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

### Phase 1: `sidecar-mac`, a headless engine. About 1 to 2 weeks.

A command-line program that makes sound on a real Rytm.

- New folder `mac/`, with its own `Makefile` that reuses `core/`'s `CORE_SRC` and `libengines.a`, as `sidecar-emu` does.
- Factor `tools/sidecar_emu.cpp`'s engine loop (`render_block`, `control_tick`, `screen_tick`, `pull`) into a
  transport-independent unit. Keep `sidecar-emu` working on top of it, so the emulator tests still cover the shared
  code.
- `mac/ob_iokit.cpp`: the transport from 0b (`ob_probe_iokit.c`, not libusb: see the results), feeding
  `Output::Pull` from the IN completion on the real-time thread (one OUT block per IN block, as `ob_usb.cpp` does).
- `mac/midi_coremidi.cpp`: SysEx in to `engine_sysex`, `hooks.to_rytm` out through a lock-free queue.
- Choose the device profile from the real USB ID: `device::by_usb(0x1935, 0x0b48)`. `sidecar_emu` hard-codes the A4.
- Threads: a USB thread (time-constraint), a render thread that keeps `Output`'s FIFO at its target, and a control
  thread (ticks, `idle_prepare` / `idle_save` / `idle_stream`, file I/O). Start with FIFO target 256 frames (5.3 ms,
  `sidecar_emu`'s value) and raise it if 0b's jitter calls for it.
- Card folder: `~/Library/Application Support/Sidecar/card` by default, `--card DIR` to override. Unzip the release's
  starter zip into it for samples and content.
- **Pass:** a Rytm on the patched OS shows CONNECTED. PLAITS on a track plays from the Rytm's sequencer. No
  underruns over 30 minutes. The remote pages open on the Rytm's screen.

### Phase 2: the rest of the engine. About 1 to 2 weeks.

- Compile the Circle-free Pi files into `sidecar-mac`: send FX, master FX, insert FX, the recorder and playback, the
  XY pad, morph, song, the remote views. For each Pi-only header they need, add a small Mac shim in `mac/` rather than
  editing the shared file.
- User machines and user effects: point `core/host/um_host.cpp`'s loader at the card's plugin folder (Apple Silicon
  only).
- Hot-plug: IOKit matching and termination notifications (`IOServiceAddMatchingNotification`) for unplug and replug.
  Handle the `device_restart` hook by restarting the engine in-process.
- **Pass:** the Pi's feature checklist (`What works now` on the docs site) runs on the Mac, excluding section 2's
  dropped items.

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
| Scheduling jitter (not a real-time OS) | Underruns at FIFO target 256 | Time-constraint threads; a bigger FIFO at the cost of latency |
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
