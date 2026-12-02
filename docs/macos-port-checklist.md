# Sidecar on macOS: the feature checklist

The port is complete when the Pi's feature checklist runs on the Mac, excluding what section 2 of docs/macos-port.md
leaves out. The checklist is "What works now" on the documentation site
(<https://trigcondition.github.io/sidecar-expander/introduction/what-works-now/>, Sidecar 0.5.2). Each of its rows is
below, in its order and in short, with the Mac's status.

| Mark      | Meaning                                                                                  |
| --------- | ---------------------------------------------------------------------------------------- |
| **Rytm**  | Checked on the Rytm with `sidecar-mac` (OS 1.74, Sidecar mods 0.5.2)                     |
| **fake**  | Checked by `make -C mac test` against the fake Rytm only                                 |
| **check** | Not checked yet: the Rytm session at the end of this file covers it                      |
| **web**   | Needs the web page, not on the Mac yet (docs/macos-port.md, section 7)                   |
| **n/a**   | Pi hardware, or dropped in section 2 (touchscreen, Wi-Fi, USB-C gadget, update, SD card) |
| **delta** | Behaves differently by design: listed in docs/macos-port.md, section 4                    |

## Voices, effects, modulation

| Row | Mac |
|---|---|
| EXT machines on every track: PLAITS, DAISYSP, DSP SAMPLE, JUNO, 6-OP FM, MD | Rytm |
| Each voice returns on its own track through the Rytm's filter and amp | Rytm |
| SEND FX 1/2: AMPLITUDE 2 sends, TYPE, ROUTE, P2..P5 | Rytm, fake |
| CHORUS, COMB, CRUSH, RINGMOD | Rytm |
| HALO | Rytm, fake |
| SIDECAR folder in the sample browser; LOAD TO PROJ | Rytm: the browser. check: LOAD TO PROJ |
| User machines in U1..U5; slot reasons (!ROOM, !CRSH, !TIME) | Rytm: a machine from the release's plugins zip played. fake: packages load, one plays. check: the slot reasons |
| LFOs: 8, on voice parameters and FX P2..P5, saved per kit | check |
| DSP SAMPLE MOD: ONE, LOOP, SLICE, GRAIN, STRCH, PLUCK, WAVE | Rytm |
| Voices released and FX tails cleared on a reconnect | Rytm: replug runs the link-lost hooks. check: a tail cut on replug |
| Double stop fades the effect tails | Rytm. Since `dev`'s `a37d124` it ends every note too (fake test: CC 120); check on the Rytm |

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
| DSP SAMPLE waveform page; FM algorithm, JUNO envelope, GRAIN cloud graphics | Rytm: FM algorithm. check: the others |
| Voice pages named by track, JUNO pages, PAT presets | Rytm: PAT presets. check: the pages' names |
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
| STUTTER | Rytm: as designed (core/fx/stutter_fx.h): ENG repeats the slice that just ended (LEN 1/64 sounds like a buzz), D/P decays it to silence; disengaged it passes the voices' sum to MAIN at unity, so tracks still on ROUTE TO MAIN are heard twice, a few ms apart (a comb-like doubling): take them off ROUTE TO MAIN |
| Web page; pool and presets page; file browser with upload | web |
| Unplug and replug the Rytm; restart the Rytm or the engine | Rytm: replug. check: Rytm restart while running |
| Touch display, SD boot, USB-C audio and MIDI, Wi-Fi, power warning, one card for two boards, Pi 5 rows | n/a |
| Overbridge through the Sidecar | n/a (USB-C gadget) |

## New in 0.4.x

| Row | Mac |
|---|---|
| Master FX: four slots, POST EQ, limiter, SRC RET, SRC MIX | Rytm: the slots heard once the chain has input (`docs/MASTER-FX.md`: SRC RET takes PRE / POST voices and the send FX returns, not TRK voices or the Rytm's mix; SRC MIX needs the tracks off ROUTE TO MAIN). The EQ view and the limiter not checked apart |
| SAT insert | Rytm |
| MIDI machine: notes and locks out as MIDI | check: to the Rytm's DIN. USB-C and USB-A: n/a |
| Arpeggiator (UP + FLTR); arp locks per step | Rytm: the arpeggiator. check: locks per step |
| MD's page: ENGINE, TYPE, 30 types | check |
| JUNO / 6-OP FM preset browser on PAT | Rytm |
| DSP SAMPLE: SMP on knob A of SRC | Rytm |
| PAD OCT in POLY CONFIG | check |
| Tonverk `.elmulti` in MULTISAMPLE | check |
| Samples load on first play | check |
| USER SLOTS page | check |
| SOPHIE user machine | check (needs its package from the release) |
| Analog Four MKII | delta (Rytm only) |
| Idle sleep on four cores | n/a |

## New in 0.5.x

| Row | Mac |
|---|---|
| User effects UFX1..UFX4 (PHASER, BBD, NIMBUS, GALACTIC) | fake: two test effects load. check: one played (needs the packages) |
| SAMPLER and SAMPLE EDIT | Rytm (new takes after a restart: finding 3, upstream) |
| FILL (UP + RIGHT) | check |
| The Rytm's own parameters on the XY pad; MIDI learn | check |
| MORPH: scenes A / B, the fader, PAGE + T15 / T16 scene edit | Rytm: the page opens. check: a morph heard |
| SIDECHAIN: PUMP, DUCK | Rytm: DUCK; PUMP, once the Rytm sends the source track's trigs as notes: TRK SEND MIDI on that track (FUNC + TRIG) and OUTPUT CH = TRK CH (GLOBAL > MIDI CONFIG > PORT CONFIG); docs/macos-port-testing.md, 7 |
| WAVETABLE v2; MAKE WT in SAMPLE EDIT | Rytm: TBL B, POS B, MIX; MAKE WT (push knob B on SRC) makes a table the track plays |
| MIDI page LEARN FADER / SCENE A / SCENE B | check |
| CHORD REC | check |
| SD card image, update from the web page; touchscreen theme | n/a |

## Poly mode, machines, pools

| Row | Mac |
|---|---|
| Poly mode (UP + TRIG), chords, p-locks, step preview; POLY CONFIG | Rytm: a poly track with a chord. check: p-locks, step preview, POLY CONFIG |
| Seeded randomness, trig conditions, probability | check |
| MULTISAMPLE, WAVETABLE, GRANULAR; chords on CHD / INV / SPR / VOI | Rytm: GRANULAR plays a take; WAVETABLE; MULTISAMPLE loads an `.sfz` into an INSTRUMENTS row (FUNC + YES) and plays it across the keys (the velocity layers hard to judge from the pads). check: the chords |
| Pools A..H; FUNC + YES into a row | Rytm |
| Sample library by fingerprint | Rytm (the browser lists it) |
| Projects and bundles from the Rytm | check. From a USB stick: delta. From the web page: not yet. Touchscreen: n/a |
| Storage: USB drives, NVMe | delta |
| Stereo and OUT route (UP + AMP) | Rytm: TRK / PRE / POST on the OUT view |
| Insert FX and buses (UP + FX) | Rytm |
| Sampler; auto-sampler | Rytm: sampler. check: AUTO (UP + T11 twice) |
| Song recorder, UNDO REPLAY (UP + T6) | Rytm: the page opens. check: a recorded song replays |
| UP as the Sidecar key: UP + T1..T14, YES, TRIG, SRC, LFO, FX, AMP; SIDECAR MENU; KEYS | Rytm: T6, T7, T9..T14, FX. check: the rest |
| Recorder: stereo voice files; dated take names; big buffer | check: stereo. Names: delta (the web page sets the clock). Buffer: delta (256 MB) |
| Poly SEQ: NOTE EDIT, per-pattern poly tracks | check |
| MD built in; MD as a user machine | Rytm: built in. check: as a user machine |
| RAM store, instant saves | check: an edit survives a restart of `sidecar-mac` |
| SPACE send FX | Rytm |
| AMP insert (NAM) | Rytm |
| CHOP: up to 64 slices | Rytm |
| DSP SAMPLE picks with SMP (knob D) | Rytm: knob D of SMPL is ENG, as designed since rytm-mods 7h (SMP is knob A of SRC, `docs/POOLS.md`); the docs site's row is out of date (docs/macos-port-testing.md, 6) |
| Projects by the Rytm's slot; project trash | check |
| Pairing code for the web page | web |
| Touchscreen pages; Pi thermal | n/a |

## The Rytm session

**Status, 2026-12-02: paused after block 2.** Blocks 1 (machines) and 2 (effects) are done, and the arpeggiator from
block 3. Every problem found so far was upstream (docs/macos-port-testing.md, 5 to 7), not the Mac port. Left: the rest
of block 3, blocks 4 to 7, and the rows still marked "check" above.

Grouped so each block is one sitting. Each needs `sidecar-mac` running, as usual.

1. **Machines:** DAISYSP, DSP SAMPLE (MOD modes; SMP on knob A of the Sidecar's SRC page), JUNO (pages, PAT presets),
   6-OP FM (algorithm view), MD (ENGINE, TYPE), MULTISAMPLE, WAVETABLE (TBL B, MAKE WT), CHOP; one track in poly mode
   with a chord.
2. **Effects:** CHORUS, COMB, RINGMOD, STUTTER (pattern playing), SPACE; SAT insert; MASTER FX slots and limiter; PUMP;
   UP + AMP OUT route.
3. **Modulation and performance:** an LFO on a voice parameter (UP + LFO, DESIGN), the arpeggiator (UP + FLTR),
   FILL (UP + RIGHT), the XY pad, a MIDI learn, a morph between scenes A and B, CHORD REC.
4. **Recorder and sampler:** REC trig keys, FX_L / FX_R files, stereo voice files, playback on REC, the auto-sampler,
   the song recorder's replay.
5. **Projects and state:** LOAD TO PROJ, change the Rytm's project slot, the project trash, an edit that survives a
   restart, a Rytm restart and a replug while a tail rings (the SRC view after it).
6. **Start order:** `sidecar-mac` first then the Rytm, and the other way round (the connect screen).
7. **User effects and the slot reasons:** the release's plugins zip unpacked into the card folder's `Plugins/` (a user
   machine already played from it).
