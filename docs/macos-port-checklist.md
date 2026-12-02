# Sidecar on macOS: the Phase 2 checklist

Phase 2 passes when the Pi's feature checklist runs on the Mac, excluding what section 2 of docs/macos-port.md drops
(docs/macos-port.md, Phase 2 "Pass"). The checklist is "What works now" on the documentation site
(<https://trigcondition.github.io/sidecar-expander/introduction/what-works-now/>, Sidecar 0.5.2). Each of its rows is
below, in its order and in short, with the Mac's status.

| Mark | Meaning |
|---|---|
| **Rytm** | Checked on the Rytm with `sidecar-mac` (OS 1.74, Sidecar mods 0.5.2) |
| **fake** | Checked by `make -C mac test` against the fake Rytm only |
| **check** | Not checked yet: the Rytm session at the end of this file covers it |
| **gap** | Checked, does not work as on the Pi: needs a fix (listed under "Gaps") |
| **P3** | Needs the web page (Phase 3) |
| **n/a** | Pi hardware, or dropped in section 2 (touchscreen, Wi-Fi, USB-C gadget, update, SD card) |
| **delta** | Behaves differently by design: listed in docs/macos-port.md 2a |

## Voices, effects, modulation

| Row | Mac |
|---|---|
| EXT machines on every track: PLAITS, DAISYSP, DSP SAMPLE, JUNO, 6-OP FM, MD | Rytm: PLAITS. check: the others |
| Each voice returns on its own track through the Rytm's filter and amp | Rytm |
| SEND FX 1/2: AMPLITUDE 2 sends, TYPE, ROUTE, P2..P5 | Rytm, fake |
| CHORUS, COMB, CRUSH, RINGMOD | Rytm: CRUSH. check: the others |
| HALO | Rytm, fake |
| SIDECAR folder in the sample browser; LOAD TO PROJ | Rytm: the browser. check: LOAD TO PROJ |
| User machines in U1..U5; slot reasons (!ROOM, !CRSH, !TIME) | fake: packages load. check: one played (needs a machine package on the card) |
| LFOs: 8, on voice parameters and FX P2..P5, saved per kit | check |
| DSP SAMPLE MOD: ONE, LOOP, SLICE, GRAIN, STRCH, PLUCK, WAVE | check (was a gap: sample RAM, below) |
| Voices released and FX tails cleared on a reconnect | Rytm: replug runs the link-lost hooks. check: a tail cut on replug |
| Double stop fades the effect tails | Rytm (finding 2 in docs/macos-port-testing.md is an upstream detail) |

## Remote pages

| Row | Mac |
|---|---|
| Pages in the Rytm's font; SIDECAR and SYSTEM status | Rytm (SYSTEM: delta, one load figure) |
| Key pass-through: PLAY / STOP / RECORD, pads, mutes, FILL, tap tempo | Rytm: PLAY / STOP, pads. check: mutes, tap tempo |
| Connect screen at start-up | check: start `sidecar-mac` with the Rytm on, and the other order |
| SCOPE and meters | Rytm |
| REC page: arm, record, stop | Rytm, fake |
| Playback on REC | check |
| REC trig keys pick the recorded channels | check |
| Machine pages on SRC; the SRC view after a USB replug | Rytm: SRC pages. check: after a replug |
| DSP SAMPLE waveform page; FM algorithm, JUNO envelope, GRAIN cloud graphics | check |
| Voice pages named by track, JUNO pages, PAT presets | check |
| LFO page (UP + LFO) with DESIGN | check |
| NO on SIDECAR leaves; unused knobs hatched | check |
| FX return on IN L/R: recorder files FX_L / FX_R, SCOPE source FX | check |

## Recording

| Row | Mac |
|---|---|
| Multitrack recorder to the card, up to 23 sources | Rytm, fake (the card folder: delta) |

## Pi 4B / Pi 5

| Row | Mac |
|---|---|
| RINGS, CLOUDSEED | Rytm |
| STUTTER | check (needs the Rytm's clock: play a pattern) |
| Web page; pool and presets page; file browser with upload | P3 |
| Unplug and replug the Rytm; restart the Rytm or the engine | Rytm: replug. check: Rytm restart while running |
| Touch display, SD boot, USB-C audio and MIDI, Wi-Fi, power warning, one card for two boards, Pi 5 rows | n/a |
| Overbridge through the Sidecar | n/a (USB-C gadget) |

## New in 0.4.x

| Row | Mac |
|---|---|
| Master FX: four slots, POST EQ, limiter, SRC RET, SRC MIX | check (in the build since the send FX commit) |
| SAT insert | check |
| MIDI machine: notes and locks out as MIDI | check: to the Rytm's DIN. USB-C and USB-A: n/a |
| Arpeggiator (UP + FLTR); arp locks per step | check |
| MD's page: ENGINE, TYPE, 30 types | check |
| JUNO / 6-OP FM preset browser on PAT | check |
| DSP SAMPLE: SMP on knob A of SRC | check |
| PAD OCT in POLY CONFIG | check |
| Tonverk `.elmulti` in MULTISAMPLE | check |
| Samples load on first play | check (was a gap: sample RAM, below) |
| USER SLOTS page | check |
| SOPHIE user machine | check (needs its package from the release) |
| Analog Four MKII | delta (Rytm only) |
| Idle sleep on four cores | n/a |

## New in 0.5.x

| Row | Mac |
|---|---|
| User effects UFX1..UFX4 (PHASER, BBD, NIMBUS, GALACTIC) | fake: two test effects load. check: one played (needs the packages) |
| SAMPLER and SAMPLE EDIT | Rytm (new takes after a restart: finding 8, upstream) |
| FILL (UP + RIGHT) | check |
| The Rytm's own parameters on the XY pad; MIDI learn | check |
| MORPH: scenes A / B, the fader, PAGE + T15 / T16 scene edit | Rytm: the page opens. check: a morph heard |
| SIDECHAIN: PUMP, DUCK | Rytm: DUCK (finding 6). check: PUMP |
| WAVETABLE v2; MAKE WT in SAMPLE EDIT | check |
| MIDI page LEARN FADER / SCENE A / SCENE B | check |
| CHORD REC | check |
| SD card image, update from the web page; touchscreen theme | n/a |

## Poly mode, machines, pools

| Row | Mac |
|---|---|
| Poly mode (UP + TRIG), chords, p-locks, step preview; POLY CONFIG | check |
| Seeded randomness, trig conditions, probability | check |
| MULTISAMPLE, WAVETABLE, GRANULAR; chords on CHD / INV / SPR / VOI | Rytm: GRANULAR plays a take. check: the others |
| Pools A..H; FUNC + YES into a row | Rytm |
| Sample library by fingerprint | Rytm (the browser lists it) |
| Projects and bundles from the Rytm | check. From a USB stick: delta. From the web page: P3. Touchscreen: n/a |
| Storage: USB drives, NVMe | delta |
| Stereo and OUT route (UP + AMP) | check |
| Insert FX and buses (UP + FX) | Rytm |
| Sampler; auto-sampler | Rytm: sampler. check: AUTO (UP + T11 twice) |
| Song recorder, UNDO REPLAY (UP + T6) | Rytm: the page opens. check: a recorded song replays |
| UP as the Sidecar key: UP + T1..T14, YES, TRIG, SRC, LFO, FX, AMP; SIDECAR MENU; KEYS | Rytm: T6, T7, T9..T14, FX. check: the rest |
| Recorder: stereo voice files; dated take names; big buffer | check: stereo. Names: delta (P3 sets the clock). Buffer: delta (256 MB) |
| Poly SEQ: NOTE EDIT, per-pattern poly tracks | check |
| MD built in; MD as a user machine | check |
| RAM store, instant saves | check: an edit survives a restart of `sidecar-mac` |
| SPACE send FX | check |
| AMP insert (NAM) | Rytm |
| CHOP: up to 64 slices | check |
| DSP SAMPLE picks with SMP (knob D) | check |
| Projects by the Rytm's slot; project trash | check |
| Pairing code for the web page | P3 |
| Touchscreen pages; Pi thermal | n/a |

## Gaps

1. **No sample RAM, and less pool and instrument RAM, than the Pi.** `sidecar-mac` takes the sizes from the core's
   Mac platform (`core/host/platform_host.cpp`), whose defaults are the test suite's: sample RAM 0 (unset
   `CORE_SAMPLE_RAM_MB`), instruments 64 MB, pool 64 MB. The Pi's defaults (`pi/engine/platform_pi.cpp`) are 256 MB
   (`sampleram=`), 512 MB (`msampram=`) and 1024 MB (`poolram=`, a 2 or 4 GB board). With no sample RAM, DSP SAMPLE
   only streams from the card (`core/pool/sample_ram_pool.cpp`), so the modes that read anywhere in a sample (SLICE,
   GRAIN, STRCH, WAVE) and CHOP cannot work as on the Pi, and the pool holds a sixteenth of what the Pi's does.
   **[read, not yet heard on the Rytm]**
   **Fixed:** `sidecar-mac` sets `CORE_SAMPLE_RAM_MB=256`, `CORE_MSAMP_RAM_MB=512` and `CORE_POOL_RAM_MB=1024` at start
   unless they are set already (`mac/sidecar_mac.cpp`; no shared file changed). The log now says `pcache: 1024 MB of
   pool RAM` and `sample RAM: DSP SAMPLE reads the pool RAM`, where it said `sample RAM: off (DSP SAMPLE streams from
   the card, MOD ignored)` **[measured: fake Rytm]**. Not yet heard on the Rytm (session block 1).

## The Rytm session

Grouped so each block is one sitting. Each needs `sidecar-mac` running, as usual.

1. **Machines:** DAISYSP, DSP SAMPLE (MOD modes, SMP on A and D), JUNO (pages, PAT presets), 6-OP FM (algorithm view),
   MD (ENGINE, TYPE), MULTISAMPLE, WAVETABLE (TBL B, MAKE WT), CHOP; one track in poly mode with a chord.
2. **Effects:** CHORUS, COMB, RINGMOD, STUTTER (pattern playing), SPACE; SAT insert; MASTER FX slots and limiter;
   PUMP; UP + AMP OUT route.
3. **Modulation and performance:** an LFO on a voice parameter (UP + LFO, DESIGN), the arpeggiator (UP + FLTR), FILL
   (UP + RIGHT), the XY pad, a MIDI learn, a morph between scenes A and B, CHORD REC.
4. **Recorder and sampler:** REC trig keys, FX_L / FX_R files, stereo voice files, playback on REC, the auto-sampler,
   the song recorder's replay.
5. **Projects and state:** LOAD TO PROJ, change the Rytm's project slot, the project trash, an edit that survives a
   restart, a Rytm restart and a replug while a tail rings (the SRC view after it).
6. **Start order:** `sidecar-mac` first then the Rytm, and the other way round (the connect screen).
7. **User machines and effects:** needs the release's machine and effect packages in the card folder's `Plugins/`.
