# Sidecar on other desktops: what Linux or Windows would take

An assessment, from reading the code (nothing here has been built or run): how much of the macOS port
(docs/macos-port.md) would carry over to a Linux or Windows host for the Rytm MKII, and what would have to move into
common code first. Claims are tagged **[read]** (seen in the source) or **[inferred]**.

## Where the Mac-specific code is

Most of `mac/` is not Mac-specific: it is the Pi engine hosted on a desktop OS. Of its roughly 1,900 lines without the
USB probes **[read]**:

| Part | Lines | Platform-bound? |
|---|---|---|
| `ob_iokit` (the USB transport) | ~400 | Fully: IOKit |
| `midi_coremidi` | ~190 | Fully: CoreMIDI |
| `rt.h` (the clock, the real-time policy) | ~60 | Fully: Mach |
| `engine_mac` | ~535 | Barely: a dispatch semaphore, a Mach thread port, the real-time request. The rest is the engine pass, `transport_in` / `transport_out`, the MIDI routing, the status tick |
| `rec_mac` (the card thread) | ~125 | pthreads only |
| `fake_rytm` | ~135 | One call (`mach_wait_until`) |
| `shim/` (Circle and FatFs stand-ins) | ~360 | POSIX: fine on Linux, work on Windows |
| `sidecar_mac.cpp` | ~410 | Partly: the lock, `execvp`, CoreFoundation's run loop for MIDI notifications, `os_unfair_lock`, the `~/Library` default path. The options, log rings and filter, status, quit and restart sequences are portable |

About 650 lines are platform code; about 1,250 are portable or nearly. The seam already exists: both transports (USB
and the fake Rytm) call the same `transport_in` / `transport_out` **[read]**.

## What could move into common code

1. **The copies of Pi logic**: `transport_in` / `transport_out` (`ob_usb.cpp`'s IN feeds and OUT fill), the MIDI
   callbacks and `link_tick` (`cores.cpp`), the card thread's steps (`kernel.cpp`). A second desktop host would make a
   third copy of sequences that already drift (#81's `all_notes_off` had to be copied by hand). Their place is upstream,
   in `pi/engine` itself: proposals C (`ob_feed`) and D (`bridge::rytm_*`, `card_step`) in
   docs/macos-port-upstream.md. Then the Pi, every desktop host and `sidecar_emu` call the same functions. **Do C and D
   before a second platform.**
2. **A common desktop host layer** for what is left after C and D: the engine thread's loop (render to the FIFO
   target, the idle steps, sleep and wake), the card thread, the log rings and filter, the options, the quit and restart
   sequences, the fake transport and the fake-Rytm test, the USB stall flight recorder (generic but for its
   timestamps). The `mac::` namespace and file names would become host-neutral.
3. **The Circle and FatFs shims**, for every POSIX host. Check first whether `pi/engine/tests` has overlapping stubs.

What stays per platform, behind small interfaces:

| Interface | What it covers |
|---|---|
| Transport | Start, stop, stats; calls `transport_in` / `transport_out` per block |
| MIDI | Send SysEx, send short messages, the link's state, rescan after a change; bytes in to the engine's queue |
| Real time | The clock, the policy request, "still real-time?" |
| Wake | The engine thread's sleep and wake (C++17 has no `std::binary_semaphore`) |
| Process | The single-copy lock, the restart, the default card folder |

Already shared, no work: the core (its SIMD has a scalar fallback, `core/simd.h`), `pi/engine`'s hosted files,
`ob_block.h` **[read]**. `core/host/um_host.cpp` already has a Linux path for arm64 (`tools/golden_a64.sh`) **[read]**.

## Linux

Moderate: about 1 to 2 weeks plus hardware testing, after the refactor **[inferred]**.

- **USB:** libusb. It failed on macOS because of its Darwin backend (docs/macos-port.md, section 6); on Linux it talks
  to usbfs directly, and Overwitch streams Overbridge that way. A starting point is in the repository:
  `pi/linux/engine/engine.c`, a libusb Overbridge host. The vendor interfaces are not class-compliant, so no kernel
  driver should hold them while ALSA keeps the MIDI interface **[inferred: to confirm]**. libusb's stall behaviour on
  Linux needs measuring as the probes did on the Mac.
- **MIDI:** the ALSA sequencer or rawmidi (about 200 lines), or RtMidi (MIT) for one library on all three OSes.
- **Real time:** `SCHED_FIFO` and `mlockall` (rtkit, or raised limits).
- **The core:** POSIX already.
- **User machines and effects:** they run on arm64 Linux (a Pi on Linux, Asahi). On x86 they cannot: the `.a64.rmp`
  packages are arm64 code, so an x86 host has the built-in machines only.

## Windows

Large: several weeks, with one blocker that may decide it **[inferred]**.

- **USB, the blocker:** Elektron's Overbridge driver owns the vendor interfaces. Using them from libusb means swapping
  the driver to WinUSB per interface (Zadig), which breaks Elektron's Overbridge until it is swapped back. Talking to
  Elektron's driver is not an option.
- **MIDI:** classic WinMM ports are often single-client, so a DAW could not share the Rytm's port as CoreMIDI allows.
  Windows MIDI Services on Windows 11 improves this.
- **The core is not portable there:** `platform_host.cpp` uses dirent and statvfs; `um_host.cpp` uses `mmap` and
  catches plugin faults with signals and `ucontext` (Windows needs `VirtualAlloc` and SEH); the shims are POSIX.
  MinGW or clang-cl covers part of it.
- **User machines:** Windows on ARM only.
- WSL is not an answer for real-time USB.

## Suggested order

1. Upstream C and D, so the Pi's sequences exist once in `pi/engine`. This shrinks every host.
2. Split `mac/` into a common host and a Mac backend: about 1 to 3 days, mostly moving code, with the fake-Rytm test as
   the safety net.
3. Linux, with the fake-Rytm test on a Linux CI runner: it needs no USB, so it becomes the cross-platform test.
4. Optionally a TCP transport for analog-emu (docs/macos-port-upstream.md, E3), so `sidecar_emu` can retire.
5. Windows as a separate decision, gated on the USB driver question.
