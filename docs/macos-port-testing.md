# Sidecar on macOS: testing findings

What hardware testing of the Mac port (`mac/sidecar-mac`, docs/macos-port.md) turned up. Each item says whether it
belongs to Sidecar upstream (and which repository) or to the Mac port, with the evidence. Claims are tagged
**[measured]** (seen in a log on hardware) or **[inferred]**.

Setup for every item below: an Analog Rytm MKII on OS 1.74 with the Sidecar mods flashed, connected straight to an
Apple Silicon MacBook Pro over USB (USB CONFIG = OVERBRIDGE, Elektron's Overbridge Engine not running).
`sidecar-mac` built from this repository's `macos-port-plan` branch on top of `f098384` (Sidecar 0.5.2). Before filing
upstream, fill in the Rytm firmware build actually flashed (the Rytm's SYSTEM page or the patcher's build name, for
example `rel0-5-2-os1.74`).

| # | Finding | Where it belongs | Status |
|---|---|---|---|
| 1 | The Rytm re-triggers an old CHRO note after every pad release | sidecar-mods (or stock Rytm behaviour) | Draft report below, not filed |
| 2 | The double stop's all-sound-off skips the pads' auto channel | sidecar-firmware (core) | Draft report below, not filed |
| 3 | The Mac port dropped the Rytm's plain MIDI (note-offs, CCs) | Mac port | Fixed |
| 4 | Occasional USB completion stalls of 1.4 to 2.8 ms on macOS | Mac port | In macOS's USB stack; absorbed by 16 queued reads |
| 5 | HALO sounds quiet even with the sends at 127 | Probably neither (by design, or the Rytm's PRE path) | Measured, open question |

---

## 1. Draft report: the Rytm re-triggers an old CHRO note after every pad release

**For:** trigcondition/sidecar-mods (first confirm whether a stock Rytm does the same; see "Still to check").

### Summary

After fast playing ("hammering") on the CHRO pads of a track playing a Sidecar machine (PLAITS), one note stays
"held". From then on, every time a pad is released, the Rytm sends a new trig for that old note, so the track's
pitch jumps back to it. Restarting the Sidecar does not clear it, and neither does the double stop.

### Environment

- Analog Rytm MKII, OS 1.74, Rytm firmware: `<fill in: the build flashed, e.g. 0.5.2 / rel0-5-2-os1.74>`
- Sidecar 0.5.2 engine (`f098384`), run as the macOS port (`mac/sidecar-mac`). Not yet tried with a Pi.
- Track 1 (voice 0) on PLAITS (engine 13), pads in CHRO mode, the sequencer stopped.

### Steps to reproduce

1. Put a track on PLAITS and the pads in CHRO mode.
2. Play the CHRO pads fast for a while, several pads overlapping.
3. Then play single pads slowly, releasing each before the next.

### Expected

Each pad plays its own note. Releasing a pad does not start another note.

### Actual

Each pad plays its note, and each release is followed by a new trig for one fixed earlier note (63 here). Trigs the
Rytm sent to voice 0, as the Sidecar engine logged them on receipt (`sidecar-mac --verbose`, one line per 0x04 trig
report), with the Sidecar freshly restarted and nothing held in it **[measured]**:

```
trig voice 0 note 62 engine 13
trig voice 0 note 63 engine 13
trig voice 0 note 66 engine 13
trig voice 0 note 63 engine 13
trig voice 0 note 65 engine 13
trig voice 0 note 63 engine 13
trig voice 0 note 67 engine 13
trig voice 0 note 63 engine 13
```

Pads 62, 66, 65, 67 were played; note 63 was not touched in this run.

### Why this points at the Rytm, not the Sidecar

- **The trigs come from the Rytm.** Each line is a 0x04 TRIG report the Rytm sent; the Sidecar plays what it is told.
- **The Sidecar held nothing.** It had just been restarted. The Rytm's hello made the core silence every voice
  (`link hello: voices silenced, send FX cleared` in the same log). The note 63 trigs came after that.
- **Every pad note was released at the MIDI level.** The Mac port tracks the Rytm's raw note-ons and note-offs
  separately from the core and logs any note left without a note-off for 3 s. Nothing was logged in this run or the
  hammering run before it. The core's own "mono steal" rule (core/poly.h `kStealMs`, a note-off kept as the Rytm's
  steal) did not fire either (logged when it does: zero) **[measured]**.

So the Rytm itself keeps a pad (or its note) as held and returns to it on each release, as CHRO's mono pads return
to a still-held pad **[inferred]**.

### Still to check before filing

- **Is a pad physically stuck?** The pads are pressure-sensitive. Look for a pad lit in CHRO mode with nothing on it,
  and press and release it once. If the 63s stop, it was the pad, not the firmware.
- **Does a power cycle of the Rytm clear it?** If yes and hammering brings it back, it is the Rytm's pad state.
- **Stock or mods?** Repeat on Elektron's stock OS 1.74 with a MIDI monitor on the Rytm's USB MIDI out (watch the pad
  notes' note-offs). If stock behaves, the mods' trig and CHRO handling is the place to look.
- **The Pi:** the same steps with a Sidecar on a Pi would confirm the host does not matter.

### Workaround

None found yet in software: the double stop does not clear it (see 2), and restarting the Sidecar does not either.

---

## 2. Draft report: the double stop's all-sound-off skips the pads' auto channel

**For:** trigcondition/sidecar-firmware (core/poly.cpp). The Pi behaves the same way **[inferred: the same core code]**.

### Summary

The Rytm's double stop sends CC 120 (All Sound Off) on MIDI channels 1 to 13, once per stop press. The CHRO pads play
on the auto channel (14 by default, core/keys.h `auto_channel`). The core clears held notes per channel
(`poly::midi`: CC 120 / 123 releases that channel's held notes and its live notes), so a note held on the auto channel
is never cleared by the double stop.

### Evidence

Double stop pressed with the Sidecar running; the Mac port logs every CC 120 / 123 from the Rytm **[measured]**:

```
midi: CC 120 (all sound off) on channel 1 from the Rytm
midi: CC 120 (all sound off) on channel 2 from the Rytm
...
midi: CC 120 (all sound off) on channel 13 from the Rytm
midi: CC 120 (all sound off) on channel 1 from the Rytm
...
midi: CC 120 (all sound off) on channel 13 from the Rytm
```

26 messages, channels 1 to 13 twice, none on 14, 15 or 16. In an earlier run the core logged
`poly: MIDI channel 14 plays voice 7 live (note offset 37)`: the pads were bound on channel 14.

### Expected

The double stop releases everything the Sidecar holds, the pads' live notes included.

### Suggested fix

In `poly::midi`, when CC 120 or 123 arrives on the Rytm's track channels, also release the auto channel's held and
live notes. Alternatively, release every channel on the first CC 120 of a burst. Either way the Pi's send FX
all-sound-off (`sendfx_pi::AllSoundOff`) already reacts to CC 120 on any channel.

Note: this would not have cleared finding 1, where the Rytm keeps sending new trigs.

---

## 3. Fixed in the Mac port: the Rytm's plain MIDI was dropped

`sidecar-mac`'s first build passed the Rytm's SysEx to the engine and only counted its channel messages. The pads'
note-offs and the CCs never reached the core: a PLAITS track kept an old note, and CC 120 / 123 did nothing. Now the
whole MIDI byte stream goes to the engine thread through the Pi's parser (`pi/engine/midi_in.cpp`) and is routed as on
the Pi (`rytm_dump`, `patwrite`, `song`, then `lfo::midi_in`, `learn::midi`, `poly::midi`, `midim::realtime`).
Not an upstream issue. Details: docs/macos-port.md, Phase 1.

## 4. Mac port: USB completion stalls

A few times in a session (about one every two minutes), the USB thread gets no Overbridge completion for 1.4 to 2.8
ms, then a burst of them. What the flight recorder showed on hardware **[measured]**:

- **The pause is inside macOS's USB stack.** Afterwards the completions arrive 6 to 20 us apart, faster than the bus
  can carry them: the transfers had completed and were held. In the same second, both IOKit calls blocked for about
  the stall's length, `WritePipeAsync` and `ReadPipeAsync`, even when they ran on separate threads (1,628 and 1,583 us
  at one 1.64 ms stall). Our own handling of each completion took 1 to 2 us around it. No thread lost real time.
- **Not MIDI.** The earlier guess (the Rytm's MIDI bursts contending on the same USB device) did not hold: in captured
  stalls almost no MIDI arrived, and they came with nothing being played.
- **Tried and dropped: a separate thread for the OUT writes.** It kept a blocked write out of the IN completion, but
  the IN thread then blocked in its own `ReadPipeAsync` instead: 3 stalls in 5 minutes (1.4 to 1.6 ms) against about 2
  before. As a delta from the Pi with no benefit, it was not kept.
- **What absorbs them: 16 queued reads (2.3 ms).** With 8 (the Pi's default, 1.2 ms) a stall ran the queue dry and
  blocks came back out of order. With 16, every stall since was absorbed: no gaps, late blocks, underruns or lost OUT
  blocks.

A stall longer than 2.3 ms would still lose blocks. None has been seen with 16 reads; the longest seen at all was
2.8 ms (with 16 reads, before the logging moved off the real-time thread). Not an upstream issue.

## 5. Open question: HALO sounds quiet with the sends at 127

On hardware, with SEND FX 2 = HALO (ROUTE PRE, P2..P5 as the kit had them) and a track's SFX2 send at 127, the effect
was audible but quieter than expected. Measured in the same session: the Rytm's voice stems peaked at about -13 dBFS
(the send FX's input), and HALO's return left the Sidecar at 212/1000, about -13.5 dBFS (sendfx_pi's `peak`)
**[measured]**. So the Mac port loses nothing on the way: the return comes back at about the input's peak level. A
reverb's diffuse tail sounds quieter than its input at the same peak, and the send FX have no mix knob by design
(docs: the sends set the level).

Still to try before asking upstream: ROUTE = POST (the return after the Rytm's distortion and compressor instead of into
its MAIN FX input, so the Rytm's compressor cannot pull it down), other HALO settings, and the same kit on a Pi. If POST
is clearly louder, the PRE return's level into the Rytm's MAIN FX input is the question for the maintainer.

## 6. Open question: SIDECHAIN DUCK sounds like a vibrato

With the Mac feeding the stems to the key bus (Phase 2, insert FX), DUCK on the PLAITS voice keyed by BD reacted, but the
user heard something like a vibrato rather than a plain dip on each kick. A gain stage cannot change pitch, so either
it is the expected ducking on a held note (a dip and recovery every kick), or the key reaches the detector badly on the
Mac. Not followed up. To check: mute BD (the wobble should stop), and MON (T1) should play a clean filtered kick;
a wobble faster than the kicks, or a choppy MON key, points at the Mac's IN path. Then compare with a Pi.

## 7. Open question: no popup for a page that is not here

On the Mac (no recorder yet), UP + T11 / T12 / T13 do nothing visible. The Rytm sends them (`49 01 01 0B` / `0C` / `0D`
seen on its MIDI port), and the core hides SAMPLE, POOL and PROJECT as it should without a recorder or the bundle feed
(`page_samp.cpp samp_shown`, `page_pool.cpp pool_shown`, `page_project.cpp project_shown`). But `display_remote_page`
should then pop up `SAMPLE: NOT HERE NOW`, and nothing showed. Not followed up: check whether the popup reaches the Rytm
on the Mac, and on a Pi without a recorder.

## 8. Noted, left as is: a new sampled take plays on SAMPLER / DSP SAMPLE only after a restart

Found while checking the recorder port on the Rytm. A take sampled on the SAMPLE page (UP + T11) is saved and put in the
SAMPLES pool (`TAKE -> A0nn`), but SAMPLER on that row shows an empty slot and plays nothing until `sidecar-mac` is
restarted; then it plays. The Pi behaves the same, after a reboot: `docs/SAMPLING.md` says DSP SAMPLE plays a new take
"after the next boot", because the card index of `/Samples` is built at start-up in scratch memory that Plaits uses once
the voices run, so it is not rebuilt at run time (`core/pool/pool.cpp pool_sync` finds no file for a newer path).
SAMPLER reports with DSP SAMPLE's voice flag and finds its files the same way. GRANULAR plays a new take at once.

Not a Mac port issue. It would be nice to fix upstream (for example: add the one saved file to the index when a take
is written, or give the index memory of its own), but the user decided to leave it as is for now.

## 9. Feature idea for upstream: a zoomed SAMPLER view for STRT / END / LOOP

Found while trying SAMPLER on the Mac port; the Pi's Rytm pages are the same (drawn by the shared core). On a SAMPLER
track's SRC page, STRT, END and LOOP are absolute positions 0..120 over the whole file (`docs/SAMPLER.md`), and the
waveform there has no zoom, so on a long break one step is about 1/120 of the file and a start or a loop point is hard
to place. SAMPLE EDIT zooms (knob C, X1..X256) and places its markers finely, but its markers only set the region for
its functions and SAVE; they do not move the track's playback. The way round today: SAMPLE EDIT, markers, SAVE + USE,
so the track's 0..120 covers only the cut. The Pi's touchscreen has a larger wave view; the Rytm's screen does not.

Idea: a zoomed view on the SRC page (or finer STRT / END / LOOP steps) so start, end and loop can be set where they
play. Probably a feasibility question: the values are the Rytm's sample words (0..120), and the page is the Rytm's
screen. Left for the maintainer.

## 10. Draft report: a WAVETABLE note held for good after a pattern switch, and the double stop cannot end it

**For:** two parts, one issue each. (a) trigcondition/sidecar-mods: the Rytm sends no NOTE_OFF (0x11) for a trig that
sounds across a pattern switch to another kit **[inferred]**. (b) trigcondition/sidecar-firmware (the core, the Pi's
`cores.cpp`): with the mods on, the double stop's CC 120 does not silence the Sidecar's voices, so nothing ends such a
note but a machine change **[read: the code]**. The Pi behaves the same: the Mac runs these files unchanged.

### Summary

Switching between two patterns on different kits, with a WAVETABLE track sounding, left the WAVETABLE note playing
for good (twice, 2026-12-01). The Rytm's sequencer stopped, the sound went on. The double stop did not stop it;
changing the track's machine did.

### Environment

- Analog Rytm MKII, OS 1.74, Rytm firmware: `<fill in: the build flashed>`
- Sidecar 0.5.2 engine (`f098384`) as the macOS port (`mac/sidecar-mac`); not yet tried with a Pi
- Two patterns on kits 1 and 2; track 8 (voice 7) plays WAVETABLE (a preset with sustain, P11 SUS)

### Evidence

`sidecar-mac --verbose`, the core's own lines **[measured]**:

```
[core] ins: 4 lines from /.rytm/ins/@017/k002.txt        <- 12 s: the switch to the kit 2 pattern
  ... trig count steady at 44 for 4 s ...
[core] trig voice 7 WAVETABLE VOCAL note 74 (1 now, peak 3)   <- 16 s: voice 7's trig ...
[core] ins: 2 lines from /.rytm/ins/@017/k001.txt        <- ... in the same instant as the switch back to kit 1
  ... 21 s on: trigs steady at 69 (stopped), the Rytm's MAIN still at -25 to -30 dBFS: the held note
```

Voice 7's trig at 16 s is its last: no later trig and, from the sound, no NOTE_OFF. The Mac port does not log 0x11,
so the missing NOTE_OFF is inferred from the note sounding on.

### Why nothing ends it (the code)

- WAVETABLE holds a note at P11 SUS until `wt::note_off`, which the core calls on the Rytm's 0x11
  (`host_link.cpp` `cmd == 0x11` -> `voice_note_off`).
- CC 120 reaches `voice_silence` only through the note adapter (`core/notes.cpp`), which runs only for a stock Rytm:
  `pi/engine/cores.cpp` `OnChannel` passes a modded Rytm's CC 120 to the send FX alone (`sendfx_pi::AllSoundOff`).
  `voice_silence` (every machine's notes, `nm::silence_all`) is otherwise called only by `link_reset`.
- So with the mods on, the double stop clears the send FX's tails (as documented: "Double stop fades the Sidecar's
  effect tails") but not a voice's held notes.

### Expected

(a) A trig's gate closes with a NOTE_OFF even when a pattern or kit switch comes before its LEN ends. (b) The double
stop silences every Sidecar voice, as it does for a stock Rytm, so a lost NOTE_OFF can always be recovered.

### Suggested fix (b)

In `OnChannel` (or in the core, so every host gets it), on the first CC 120 of a double stop from a modded Rytm, call
`voice_silence` for each voice, as `link_reset` does. Related: finding 2 (the pads' auto channel is skipped).

### Next time

Log the Rytm's 0x11 per voice to confirm (a) directly; not added to the Mac port (tooling not asked for).

## 11. Docs site: a stale row in "What works now" (DSP SAMPLE's SMP on knob D)

**For:** the documentation site (trigcondition/sidecar-expander, "What works now"). The row "DSP SAMPLE picks the sample
with SMP (knob D)" describes the layout before rytm-mods 7h. Since 7h, SMP is knob A of DSP SAMPLE's SRC page and knob D
of the SMPL page is ENG (`docs/POOLS.md`, "Every sample machine picks the same way"). Checked on the Rytm: knob A of SRC
picks the sample, knob D of SMPL changes ENG **[measured]**. Suggested: drop the row, or reword it as SMP on knob A of SRC.
