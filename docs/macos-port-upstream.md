# Sidecar on macOS: what would keep the port cheap to maintain (a proposal for upstream)

For the maintainer's consideration. It comes from building `sidecar-mac` (docs/macos-port.md): the Sidecar engine on an
Apple Silicon Mac, hosting a Rytm MKII over Overbridge with no Pi. Nothing here changes what the Pi does. Each item is a
move of existing code, so the Pi and the Mac call the same functions. Each would be its own issue and pull request to
`dev`, in the order below.

## Where the port stands

`mac/` adds about 2,600 lines and changes no shared file. It compiles, unchanged:

- the whole core, in the Pi kernel's configuration (`CORE_POLY`, `CORE_MSAMP`, `core/sidecar_features.h`; the source
  list is read from `core/Makefile`);
- `pi/engine`'s hosted files: `bridge.cpp` and the display views its `tick()` calls, `output.cpp`, `midi_in.cpp`,
  `sendfx_pi.cpp`, `masterfx_pi.cpp`, `spectrum_pi.cpp`, `recorder.cpp`, `rec_play.cpp`, `rec_pi.cpp`, `stor_vol.cpp`,
  `lib_pi.cpp`, `bundle_pi.cpp` (Circle's logger, timer and FatFs come from small shims in `mac/shim`);
- `teensy/libraries/RytmHost/ob_block.h` for the wire format.

What is the Mac's own: the USB transport (IOKit), CoreMIDI, the threads (one real-time USB thread, one engine thread, one
card thread), and the command line.

## The problem: Pi logic that the Mac has to copy

Some of the engine's per-block and per-pass logic is written inline in files that need Circle (`ob_usb.cpp`,
`cores.cpp`, `kernel.cpp`). The Mac cannot compile those, so it keeps a hand-made copy of each sequence:

| Pi, inline in a Circle file | What it does | Mac copy |
|---|---|---|
| `ob_usb.cpp`, the IN completion (about lines 1175-1243) | Feeds every IN consumer in a fixed order: the looper, the recorder, the sampler, the scope tap, GRANULAR live, LIVE IN, the sidechain, `stereo=measure`, the latency click, the send FX stems, SRC MIX | `transport_in` in `mac/engine_mac.cpp` |
| `ob_usb.cpp`, the OUT fill (about lines 983-1019) | After `Output::Pull`: the send FX's sends and return, the master chain, the looper's mix, the spectrum tap, take playback, the browser preview, the recorder's and the sampler's copies of the voices | `transport_out` |
| `cores.cpp`: `FromRytm`, `OnChannel`, `OnRealtime`, the link flags in `Control` | What the control core does with each MIDI byte, channel message and realtime byte from the Rytm | `on_sysex`, `on_channel`, `on_realtime`, `link_tick` |
| `cores.cpp`: `CEngineCores::Command` | The console's dispatch: `fxin`, `lfo`, `mod`, `scene`, `loop`, `xy`, `learn`, the send and master FX, `rui`, `samp`, `poly_command` | Only the send and master FX (`--cmd`) |
| `kernel.cpp`, core 0's loop (about lines 2780-2810) | The card steps in order: the card queue, `rec_pi::Poll`, `loop_pi::Poll`, a bundle's step, else the library's, `stor_pi::Poll`, `samp_poll` | The card thread in `mac/rec_mac.cpp` |

A feature added inside one of these sequences reaches the Mac only if someone copies it there too. While the port was
built, most of the bugs found on hardware were exactly that: the sidechain's IN feed, the other IN feeds, the browser's
preview mix, the sampler's poll and the library's walk had each been added on the Pi inline, and were missing on the
Mac until a feature was tried and stayed silent.

It happened again while the port was rebased onto `dev`: `a37d124` (#81) added `bridge::all_notes_off()` to
`OnChannel`'s CC 120 branch in `cores.cpp`. The Mac compiled and passed its tests without it; only reading the diff
showed that its copy of `OnChannel` needed the same line (now there, with a fake-Rytm test).

## C. The audio feeds as a hosted file

Move the two sequences out of `ob_usb.cpp` into a hosted `pi/engine/ob_feed.{h,cpp}`, called by `ob_usb.cpp` exactly
where they are now:

```cpp
namespace ob_feed {
// One Rytm -> host block, decoded once (kFramesPerBlock frames of the box's channels, int32 full scale).
// lost: frames the counter says were skipped (the looper's ring keeps its time).
void In(const int32_t (*f)[ob::kChannels], int n, unsigned lost);

// One host -> Rytm block after Output::Pull: F (the channels as sent), V / LR / FD / PR (Output::Taps), the
// block's render frame. hooks: the Pi-only steps between the shared ones (null on the Mac).
struct OutHooks {
  void (*after_pull)(int32_t (*F)[ob::kChannels], int16_t (*V)[ob::kVoices], int n);   // the USB-C gadget's ToRytm
  void (*before_master)(int32_t (*F)[ob::kChannels], int n);                          // CObFollow::Mix (a4=1)
};
void Out(int32_t (*F)[ob::kChannels], int16_t (*V)[ob::kVoices], int16_t (*LR)[2 * ob::kVoices],
         float (*FD)[ob::kVoices], float (*PR)[4], int n, uint64_t render_frame, const OutHooks* hooks);
}
```

- What stays in `ob_usb.cpp`: the transfers, the counter checks, `s_bActive`, the USB-C gadget's IN copy, the mirror,
  the capture markers, the Pi 5's fade-out.
- A small gain on the Pi: the IN side decodes the block once instead of once per consumer (each consumer now converts
  its own copy with `block_sample`).
- The Mac's `transport_in` / `transport_out` become a call each.
- Cost to check on the Pi: the OUT fill and IN completion are core 0's interrupt path. Compile `ob_feed.cpp` at `-O3`, as the render loops are (`HOT_O3`),
  and compare the IN completion's handling time on a Pi 4 before and after.

## D. The control pass's pieces into `bridge.cpp`

D1. **The Rytm's MIDI.** `bridge::rytm_sysex`, `rytm_channel` and `rytm_realtime` with the bodies of
`FromRytm`, `OnChannel` and `OnRealtime`. That covers the modded check, the note adapter (`core/notes.h`), the LFOs' and
poly's MIDI, and the send FX's CC 120. `rec_pi::Transport` and the diagnostics (`s_Rx`, the note counters) stay in
`cores.cpp` as a hook or around the call. `cores.cpp` keeps the `MidiIn` parser and passes these three as its callbacks.

D2. **The console's dispatch.** `bridge::command(const char* p, char* out, int cap)`, holding the chain that is in
`CEngineCores::Command` today for every handler that already lives in `bridge.cpp`. `cores.cpp` keeps what needs the Pi
(the display's `seqed_pi::Command`, the SD test's busy check, logging) and calls `bridge::command` for the rest. The
Mac's `--cmd` then runs every console command the Pi has, with no copy.

D3. **Core 0's card steps.** A hosted `card_step()` in the order of `kernel.cpp`'s loop:

```cpp
struct CardHooks {
  void (*between)();        // the Pi: CardPass's MIDI turns (AsampMidiSend, the USB merge's Poll)
  void (*rec_poll)();       // rec_pi::Poll
  void (*loop_poll)();      // loop_pi::Poll
  void (*stor_poll)();      // stor_pi::Poll (the Pi's drives)
};
bool card_step(const CardHooks& h);   // true: it did something
```

The Pi's loop keeps what is not card work (the transport's poll, the console, the black box, the remote views) around
the call. The Mac's card thread calls the same function with its own hooks.

After C and D, the Mac's own code would be the transport, CoreMIDI, scheduling (one engine thread instead of three cores;
a semaphore instead of `wfe`) and the command line.

## E. The port upstream, under CI

1. **`mac/` in the repository**, as it is: additive, no shared file changed, Apple Silicon only (the plugin arena uses
   `MAP_JIT`, as `core/host/um_host.cpp` already does). docs/macos-port.md lists every difference from the Pi.
2. **A CI step.** `core.yml` already runs on `macos-15` and builds the engines. One more step runs the fake-Rytm test
   with no hardware: voices on their channels, the send FX's return, the recorder's take and its repair after a cut, a
   trig sent as the Rytm's own SysEx.

   ```yaml
         - name: macOS port (fake Rytm)
           run: make -C mac test
   ```

   The workflow's `paths` would add `pi/engine/**` and `mac/**`. A pull request that breaks the Mac port would then fail
   its own check, and the person changing the code fixes it in the same pull request, with the context in hand.
3. **Possibly: one Mac host instead of two.** `tools/sidecar_emu.cpp` (against analog-emu's `--ob-link`) is an older,
   smaller copy of the same loop: one thread, no send FX, recorder or card thread, and a stream top-up before every block
   that the Pi does not have. `sidecar-mac` already separates its transport (`transport_in` / `transport_out`), so a TCP
   transport speaking `pi/engine/tcp_link.h` would let it serve analog-emu too. One difference to keep: `sidecar_emu`
   runs on the emulator's clock (time moves by the frames sent), so its runs do not depend on the Mac's speed, while
   `sidecar-mac --fake` runs on the wall clock.

## Order and size

| Step | Touches | Size | Risk to the Pi |
|---|---|---|---|
| C | `ob_usb.cpp`, new `ob_feed.*`, the Pi Makefile | Medium: a move, plus the hooks | Core 0's interrupt path: measure the completion time |
| D1 + D2 | `cores.cpp`, `bridge.*` | Small: moves | Low: the control core, same order |
| D3 | `kernel.cpp`, new hosted file | Small | Low: core 0's loop, same order |
| E1 + E2 | `mac/`, `core.yml` | The port as it is, one CI step | None |
| E3 | `mac/`, `tools/sidecar_emu.cpp` | Medium | None (a host tool) |

E can come before C and D: with the port in CI, C and D then show their effect in the same check, as the Mac's copies
are removed.

Per the repository's rules (AGENTS.md section 9), each step starts as an issue for the maintainer to accept or reshape.
