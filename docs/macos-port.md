# Sidecar on macOS (`sidecar-mac`)

`sidecar-mac` runs the Sidecar engine on an **Apple Silicon Mac** as the Analog Rytm MKII's Overbridge host, in place of
the Pi. The Rytm side (its OS with the Sidecar mods) is the same as with a Pi. It is a headless command-line program:
start it, and the Rytm shows CONNECTED; Sidecar's machines, effects, sampler, recorder and remote pages work from the
Rytm as they do with a Pi. What it leaves out is in section 2, and every way it differs from the Pi in section 4.

It is built from the same sources as the Pi engine: the core in the Pi kernel's configuration and `pi/engine`'s
device-independent files, unchanged. What is the Mac's own (`mac/`, about 2,600 lines) is the USB transport, CoreMIDI,
the threads and the command line. No file outside `mac/` is changed.

Status against the Pi's feature list ("What works now" on the documentation site), row by row:
docs/macos-port-checklist.md. What hardware testing turned up, most of it for upstream: docs/macos-port-testing.md. What
upstream could move so the port stays cheap to maintain: docs/macos-port-upstream.md.

## 1. Build and run

Needs an Apple Silicon Mac (the user machines' code arena is `MAP_JIT`, as in `core/host/um_host.cpp`) and the Xcode
command-line tools. No other libraries.

```
make -C core engines     # once: fetches the engines' sources at pinned commits (network), builds core/build/libengines.a
make -C mac              # mac/sidecar-mac
make -C mac test         # the fake-Rytm test, no hardware; ends with MAC FAKE TEST PASS
```

With a Rytm:

1. On the Rytm: SETTINGS > SYSTEM > USB CONFIG = OVERBRIDGE. A stock Rytm streams audio but sends no trigs; the Sidecar
   mods must be flashed (by you, from the mods repository's release).
2. Quit Elektron's Overbridge Engine (menu bar icon > Quit): it holds the same USB interfaces. A DAW can keep using the
   Rytm's MIDI port, which CoreMIDI shares.
3. `mac/sidecar-mac`. Ctrl-C quits.

| Option | What |
|---|---|
| `--card DIR` | The folder that stands in for the Pi's SD card. Default `~/Library/Application Support/Sidecar/card` (made if missing). Samples go in its `Samples/`, user machines and effects in `Plugins/`; takes appear in `Recordings/` |
| `--verbose` | A status line a second, every line of the core's log, the USB stall tables. Without it only lines that need attention are printed (warnings, errors, lost data) |
| `--fifo FRAMES` | The output FIFO's target, 24 to 1024 (default 96: 2 ms, the Pi's) |
| `--reads N` | IN transfers queued on USB (default 16, section 6) |
| `--cmd CMD` | A Pi console command at start: the send and master FX commands (`sendfx=1:halo`, `sendlvl=1:all:127`, ...) and the recorder's `rec=` / `play=` (section 4, tech debt) |
| `--fake` | No Rytm: a stand-in for its clock (section 5). With it: `--seconds S`, `--trig AT:LEN:VOICE:NOTE`, `--all-off AT`, `--in-burst AT:CH` (a 50 ms tone on an IN channel), `--sysex AT:HEX` (bytes as if from the Rytm's MIDI port), `--out-wav FILE` (the 12 OUT channels) |

Only one `sidecar-mac` runs with the Rytm at a time (a lock in `$TMPDIR`, released when the process ends, so a crash
leaves none behind). `--fake` takes no lock.

**Quitting.** Ctrl-C does what the Pi 5's power button does: the audio fades out over 20 ms, a take in progress ends,
the Rytm is told the Sidecar is going (`bridge::going_down`), the stream stops, and the card's work drains (the take's
files closed, the edits saved; 3 s at most). A `kill -9` is a power cut: the next start repairs the take, as on a Pi.

**Restart.** When the core asks for a restart (another box's state folder), `sidecar-mac` does the Pi's reboot steps
(`bridge::going_down`, the stream stopped) and starts itself again.

## 2. What a Mac build leaves out

| Pi feature | On the Mac |
|---|---|
| Circle, the four cores' handshake (`cores.cpp`, `kernel.cpp`), the xHCI patches | Threads (section 3) |
| `ob_usb.cpp` (Circle's xHCI driver) | An IOKit transport, `mac/ob_iokit.cpp` |
| The USB-C gadget: audio and MIDI to a computer (`sidecar_gadget.cpp`, `usbc_pi`, `usbnet_pi`) | Not needed: the Mac is the computer. Audio into a DAW: section 7 |
| USB-A devices: keyboards, drives, the MIDI machine's USB outputs | Not there. The card folder is the only storage |
| Wi-Fi, Ethernet, SD card tools, self-update, fan, black box | Dropped |
| The HDMI touchscreen (`pi/ui`, LVGL) | Dropped. The Rytm's own remote pages cover playing and editing |
| The web page (`web.cpp`, `web_ws.cpp`: Circle sockets) | Not yet (section 7) |
| Analog Four MKII, Digitakt | Rytm MKII only |

## 3. How it works

### Threads

The Pi runs the engine on four cores. The Mac runs the same work on three threads, each calling the same functions in
the same order as the Pi code it stands in for.

| Pi | Mac | What |
|---|---|---|
| Core 0's USB interrupt: the IN completion, the OUT fill | The USB thread (`ob_iokit.cpp`), real-time: `transport_in`, `transport_out` (`engine_mac.cpp`) | Each IN block to every consumer in `ob_usb.cpp`'s order (the recorder, the sampler, the scope, GRANULAR, LIVE IN, the sidechain, `stereo=measure`, the latency click, the send FX's stems, SRC MIX); one OUT block per IN block: `Output::Pull`, the send FX's sends and return, the master chain, take playback, the browser's preview, the recorder's and the sampler's copies of the voices. A new stream resets the FIFO and the master chain |
| Core 3, control: the MIDI bytes, the ticks, the idle steps | The engine thread (`engine_mac.cpp`), real-time | The Rytm's MIDI through the Pi's parser (`midi_in.cpp`) into `bridge.cpp` as `cores.cpp` routes it: every byte to the long answers' readers (`rytm_byte`), SysEx to the core, channel messages to the LFOs, poly and (CC 120) `all_notes_off` and the send FX, realtime bytes to the recorder and the MIDI machine. Then the MIDI link's state, `bridge::tick`, the SYSTEM page's status, render, one idle step |
| Render cores 1 and 2 | The same engine thread | All 8 voices (3 to 20 us a 12-frame block; the budget is 250 us), then `sendfx_pi::Render` and `masterfx_pi::Render` after each block, as render core 2 does. `core/engine.h`'s rule (nothing else while a block renders) holds by construction |
| Core 0's loop: the card steps | The card thread (`rec_mac.cpp`), normal priority | In `kernel.cpp`'s order: the card queue's requests (as the Pi's `cardq=1`), `rec_pi::Poll`, a project bundle's step, the sample library's, the sampler's poll. The real-time threads never touch a file |

The engine thread renders until the output FIFO holds its target, then sleeps on a semaphore, as the Pi's control core
waits with `wfe`: the USB thread signals it when the FIFO has room for a block, the MIDI side when bytes come, and it
wakes after 1 ms regardless for the ticks. CoreMIDI's thread only queues bytes (a lock-free ring), so every `core::`
call stays on the engine thread. Both real-time threads use the Mach time-constraint policy (`rt.h`); main watches
whether the kernel keeps them real-time and says when it does not.

### Files

| File | What |
|---|---|
| `sidecar_mac.cpp` | `main`: options, the card folder, the lock, the log, the status and warnings, the quit and restart sequences |
| `engine_mac.{h,cpp}` | The engine thread and the transport's side of the audio (`transport_in`, `transport_out`, `transport_stream_start`, `transport_fade_out`), which both transports call |
| `ob_iokit.{h,cpp}` | The Overbridge stream: interfaces 1 (IN 0x83) and 2 (OUT 0x03) at alt 3, the wire format from `teensy/libraries/RytmHost/ob_block.h`, async event sources on the USB thread's run loop. Waits for the Rytm, streams, and waits again after an unplug |
| `midi_coremidi.{h,cpp}` | The Rytm's MIDI port, found by name; every byte in to the engine's ring, the engine's SysEx and short messages out with `MIDISend`; reconnects when the MIDI setup changes |
| `rec_mac.{h,cpp}` | The card thread |
| `fake_rytm.{h,cpp}` | A stand-in for the Rytm's clock (section 5) |
| `rt.h` | The Mach clock and the real-time requests |
| `shim/` | Circle's and FatFs's interfaces for the Pi files that use them: the logger, timer, string; FatFs over the card folder (`SD:/x` is the card's `x`; no other drive is ever mounted) |
| `tests/test_fake.sh` | `make -C mac test` (section 5) |
| `ob_probe.c`, `ob_probe_iokit.c`, `ob_common.h` | The USB probes behind section 6 (`make -C mac probes`; `ob_probe` needs `brew install libusb`) |

### What is compiled from the rest of the repository

- **The core**, in the Pi kernel's configuration: `CORE_POLY`, `CORE_MSAMP`, the feature switches from
  `core/sidecar_features.h`, into `mac/build/core`. Its source list and flags are read from `core/Makefile` at build
  time, so a new core file needs no change here. Not `core/build/libcore.dylib`: that is the core's test build
  (`CORE_UI_TOOLS`, and the looper and morph forced on). The engines are `core/build/libengines.a` as built.
- **`pi/engine`, unchanged:** `bridge.cpp` and the display views its `tick()` calls (`morph_pi`, `loopview_pi`,
  `xypad_pi`, `song_pi`), `output.cpp`, `midi_in.cpp`, `sendfx_pi.cpp`, `masterfx_pi.cpp`, `spectrum_pi.cpp`,
  `recorder.cpp`, `rec_play.cpp`, `rec_pi.cpp`, `stor_vol.cpp`, `lib_pi.cpp`, `bundle_pi.cpp`; headers such as
  `pwrbtn.h` and `usbmidi_merge.h`.
- Header dependencies are tracked, so after an upstream merge `make -C mac` rebuilds whatever a changed header touches.

The core gets the Pi's memory sizes: 256 MB of sample RAM, 512 MB for instruments, 1024 MB for the pools
(`platform_pi.cpp`'s defaults on a 2 or 4 GB board). They are set as environment variables, which the core's Mac
platform reads (`CORE_SAMPLE_RAM_MB`, `CORE_MSAMP_RAM_MB`, `CORE_POOL_RAM_MB`); set them yourself to override. Memory is
only taken as samples load.

## 4. Deltas from the Pi

**Rule: the Mac port behaves like the Pi engine.** It reuses the Pi's files unchanged where it can and follows the Pi's
code paths where it cannot. A delta is acceptable only when it cannot reasonably be avoided, and every one is listed
here.

Rejected (avoidable): **sending OUT blocks ahead of the Rytm.** The Pi paces OUT strictly, one block per IN block
(`obout=paced`), and never sends ahead; the Mac does the same. Tried and dropped: **a separate thread for the OUT
writes.** When `WritePipeAsync` blocked (up to 1.6 ms), `ReadPipeAsync` blocked at the same moment on the other thread,
so the stalls were neither fewer nor shorter. The 16-read queue is what absorbs them (section 6).

### Behaviour: what a user could notice

| Delta | Pi | Mac | Why |
|---|---|---|---|
| IN transfers queued | 8 (`oburbs=8`) | 16 (`--reads`) | macOS's USB stack sometimes holds both pipes for 1.4 to 2.8 ms; 8 reads (1.2 ms) let the queue run dry, 16 (2.3 ms) absorb it (section 6). No latency added: a block is delivered as soon as it arrives |
| The SYSTEM page's status | Overbridge, underruns, 3 cores' load, the recorder, Ethernet / Wi-Fi, the IP address, U1..U5 | Overbridge, underruns, one load figure (the engine thread; the other two `-`), the recorder, U1..U5; no network | One engine thread; no network |
| A stock Rytm's notes (`notes=on`, off by default) | The note adapter plays PLAITS from them | Not ported | Off by default on the Pi too |
| Restart for another state folder | The Pi reboots (`StopAndReboot`) | The same steps, then `sidecar-mac` starts itself again (`execvp`) | No reboot on a Mac; `sidecar_emu` does the same |
| Quitting | The Pi 5's power button (`StopAndPowerOff`); the Pi 4 has none | Ctrl-C, the same steps (section 1) | The platform |
| The recorder's destinations | The SD card, a USB drive, the Pi 5's NVMe SSD (`rec=vol:`) | The card folder only (`rec=vol:USB` answers that the drive is not mounted) | No drives; the card folder can be anywhere (`--card`) |
| The recorder's space up front | Each file gets a contiguous area (`f_expand`, up to 64 MB) | None: files grow as written | FatFs-specific; the same as a Pi build without `FF_USE_EXPAND` |
| The recorder's ring | `recbuf=MB`, else from the free heap | 256 MB (what a 4 GB Pi gets) | No cmdline on the Mac |
| Take names | `<project>_<date>_<time>` once the web page has set the clock | `<project>_take-NNN` | The Pi's clock comes from its web page (`POST /time`) |
| The MIDI machine's USB outputs; the auto-sampler's EXT outputs | To the computer (USB-C) and to USB-A devices | Not set: the MIDI machine plays to DIN only (through the Rytm); the auto-sampler has no EXT outputs | No USB-C gadget or USB-A host. CoreMIDI ports for them would be a new feature |
| The spectrum's audio tap | `spectrum_pi::FromOut` in the OUT fill | Not called | Its readers are the web page and the touchscreen, which the Mac does not have |
| User machines' slot maps | Queued to a core-0 task | Written on the engine thread (`Exec::write_file` null); the API 3 arena pool is the core's default, not `plugram=` | The core's Mac host |
| A file added to the card while running | The web upload sends `lib=changed` | Seen after a restart | No web page |

### Structure: the same behaviour, arranged differently

| Pi | Mac | Why |
|---|---|---|
| Circle, bare metal, four cores | macOS threads with the Mach time-constraint policy (section 3) | The platform |
| Circle's xHCI driver, patched (URB queue) | IOKit's USB user client | The platform; libusb was measured and dropped (section 6) |
| The Rytm's USB MIDI read and written directly, the sends through `UsbMidiMerge` | CoreMIDI, shared with other apps; the engine's sends go straight to `MIDISend` | CoreMIDI owns the Rytm's MIDI interface on a Mac. The parsing and routing are the Pi's |
| Circle and FatFs under the recorder | `mac/shim/` | The recorder's files compile unchanged |
| The card is an SD card | A folder (`core/host/platform_host.cpp`) | The core's own Mac port |
| `pi/engine/core_port.h` beside the hosted Pi files | The core's Mac `core_port.h`: `lib_pi.cpp`, `bundle_pi.cpp`, `bridge.cpp` and the views are compiled from byte copies in `mac/build/pi`, as `pi/engine/tests/Makefile` does | The include must find the Mac's port first; the sources stay unchanged |

### Tooling: Mac only, no effect on the sound

`--fake` and its options; `--cmd`; the quiet default output and `--verbose`; the USB stall flight recorder, the IOKit
call timings and the real-time check; the Rytm's raw note and CC tracking (a note held for 3 s without a note-off is
reported, to tell a stuck note's cause apart); the send FX watch (each FX's TYPE and the track sends, said when they
change); the single-copy lock. They observe and report, and change nothing the engine does.

### Tech debt

- **Hand-made copies of Pi sequences.** `transport_in` / `transport_out` copy `ob_usb.cpp`'s IN feeds and OUT fill,
  `on_sysex` / `on_channel` / `on_realtime` / `link_tick` copy `cores.cpp`'s callbacks, and the card thread copies
  `kernel.cpp`'s card steps, because those live inline in Circle-only files. A change to one of them on the Pi reaches
  the Mac only if it is copied. docs/macos-port-upstream.md proposes moving each into a hosted file both call.
- **`--cmd` covers only the send and master FX and the recorder.** The Pi's console dispatches every command in
  `CEngineCores::Command`; the handlers are in `bridge.cpp`, which the Mac links, but the dispatch list is in
  `cores.cpp`. Until it moves (the same proposal, D), insert FX (`ins=`) has no automated Mac test.
- **Two stubs** (`mac/shim/shim_mac.cpp`) for Pi parts the Mac lacks: `stor_pi::Transport` (the storage bench) and
  `fsweb::live_take` (the web page's).
- **The Rytm is polled for once a second** after an unplug. IOKit notifications (`IOServiceAddMatchingNotification`)
  would make a replug immediate.

## 5. Tests

`make -C mac test` (`mac/tests/test_fake.sh`) runs `sidecar-mac --fake`: a real-time thread with the Overbridge stream's
timing (7 frames every 145.8 us of wall clock) and no USB, through the same `transport_in` / `transport_out` as the USB
thread. It checks, from the OUT channels written to a WAV:

- Two trigs on two voices, each on its own Overbridge channel at its time; MAIN silent (TRACKS mode); no underruns.
- The send FX: HALO on FX 1, a tone burst on the BD stem comes back on the FX pair (PRE) in stereo and decays.
- The recorder: a take of the BD stem and voice 1, ended cleanly by the quit (nothing to repair at the next start), both
  files the same length with each sound at its time; and a take cut by `kill -9`, repaired at the next start.
- The Rytm's own messages through the MIDI queue and the Pi's parser: a 0x04 trig plays PLAITS, its 0x11 note-off ends
  it, and CC 120 (STOP STOP) ends a held note.

What it does not cover: USB, and the Rytm's OS. The fake Rytm sends nothing of its own; the remote pages, the hello and
the rest of the protocol need a Rytm with the mods, or analog-emu with `tools/sidecar_emu.cpp`.

## 6. Measurements

All on an Apple Silicon MacBook Pro with a Rytm MKII on a direct cable.

**The USB transport (`make -C mac probes`).** The Overbridge stream is one 368-byte block every 7 frames (6857 a second
at 48 kHz) on high-speed interrupt pipes, and the Rytm is the clock. Claiming interfaces 1 and 2 beside CoreMIDI works,
at alt 3, with no detach.

| Probe | Result |
|---|---|
| libusb, 8 x 1 block queued, 60 s | A 6.5 ms stall: 65 blocks missing, 16 late or duplicated. FAIL |
| libusb, 32 x 2 blocks, 10 minutes, normal use | An 18.7 ms stall: 64 blocks missing (the queue's depth). MARGINAL |
| libusb, 8 x 1 block, 120 s | Four bursts of late, duplicated and skipped blocks. FAIL |
| **IOKit, 8 x 1 block, 10 minutes, normal use** | **4,114,309 blocks, nothing missing or out of order, OUT never short, longest gap between completions 614 us. PASS** |

With IOKit's completions on a real-time thread's own run loop, a shallow queue streamed clean, so the transport is
IOKit. After any stall longer than the queue, whatever the library, the first reads alternate between blocks about 16
apart (+119 / -105 frames) for a few milliseconds; the likely cause is the Rytm's own transmit ring of about 16 blocks.

**`sidecar-mac` on the Rytm.** The stream at 6857 blocks a second, render 3 to 5 us a block; 335 s at a FIFO of 96
frames with no underruns (its lowest level, 25 frames, in a second whose engine pass took 1 ms for a track change). With
8 queued reads, completion gaps of up to 1.71 ms appeared under the engine's load, past the 1.2 ms the queue covers;
macOS's USB stack sometimes holds both pipes' calls for 1.4 to 2.8 ms (docs/macos-port-testing.md, 2). 16 reads (2.3 ms)
absorb them; the stall table (`--verbose`) shows each one.

**The engine with the fake Rytm.** 8 voices, a trig every 0.25 s, 30 s: render 15 to 19 us a 12-frame block, no
underruns with the FIFO at 64, 96 or 256 frames.

## 7. Next

- **The web page.** A POSIX HTTP and WebSocket server bound to `127.0.0.1`, routing to the Circle-free handlers
  (`fsweb`, `bundleweb`, `poolweb`, `presetweb`) and serving the `web-next` build: sample upload, presets, user slots,
  the clock for take names. Leaves out the Wi-Fi, update and SD pages.
- **A Mac app.** A small menu-bar app that runs the engine and shows the connection and underruns; prevents idle sleep
  while a Rytm is connected; signed and notarized (with the `allow-jit` entitlement for the plugin arena).
- **Audio into a DAW.** While `sidecar-mac` runs it holds the Rytm's Overbridge interfaces, so Elektron's Overbridge
  cannot run beside it, and the Rytm's channels no longer reach a DAW that way (its MIDI still does). The 12 channels
  are already in the IN stream. In order of cost: the recorder; playing them into an installed loopback device; a
  Sidecar `AudioServerPlugIn` on the Rytm's clock.
- **Testing with the Rytm's OS but no Rytm**: analog-emu runs a stock or patched OS, and `tools/sidecar_emu.cpp` runs
  the engine against it over TCP. A TCP transport for `sidecar-mac` (`pi/engine/tcp_link.h`) would let one host serve
  both (docs/macos-port-upstream.md, E3).
- **Other desktops.** What Linux or Windows would take, and what would move into common code first:
  docs/macos-port-other-platforms.md.

Licensing: the Mac build does not link Circle (GPLv3). The project's code is GPL-2.0-or-later; any library added to
`mac/` must be compatible.
