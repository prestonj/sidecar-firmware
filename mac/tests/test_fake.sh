#!/bin/bash
# mac/tests/test_fake.sh - sidecar-mac against its fake Rytm (no hardware): two trigs on two voices, then checks that
# each played on its own Overbridge channel at its time, that the main pair stayed silent (TRACKS mode), and that the
# FIFO never ran dry; then the send FX, the recorder, a trig sent as the Rytm's own SysEx, and its STOP STOP (CC 120).
# Ends with "MAC FAKE TEST PASS". Run by: make -C mac test
set -euo pipefail
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# A WAV the fake Rytm wrote (--out-wav: 12 channels, int32), and the checks on stdin: Python with this prelude
# (ch, rate, n frames, peak(channel, t0, t1) as 0..1, db(peak)) and the checks after it.
wav_check() {
  { cat <<'PRELUDE'
import array, math, struct, sys
d = open(sys.argv[1], "rb").read()
ch, rate = struct.unpack("<H", d[22:24])[0], struct.unpack("<I", d[24:28])[0]
a = array.array("i"); a.frombytes(d[44:])
n = len(a) // ch
def peak(c, t0, t1):
    s, e = int(t0 * rate), min(int(t1 * rate), n)
    return max((abs(a[i * ch + c]) for i in range(s, e)), default=0) / 2**31
def db(p): return 20 * math.log10(p) if p > 0 else -999
PRELUDE
    cat; } > "$tmp/check.py"
  python3 -I "$tmp/check.py" "$1"
}

# voice 0 (BD) at 0.5 s, voice 2 (SD) at 1.5 s; ob_block.h kVoiceToRytm: voice 0 -> channel 4, voice 2 -> channel 5
./sidecar-mac --fake --card "$tmp/card" --seconds 3 --trig 0.5:0.5:0:48 --trig 1.5:0.5:2:60 --out-wav "$tmp/out.wav" \
  > "$tmp/log" 2>&1
grep -q "stopped after .*, 0 underruns" "$tmp/log" || { echo "FAIL: underruns or no clean stop"; tail -5 "$tmp/log"; exit 1; }

wav_check "$tmp/out.wav" <<'EOF'
checks = [
    ("silence before the first trig, every channel", max(peak(c, 0, 0.45) for c in range(ch)) == 0),
    ("voice 0 sounds on channel 4 after 0.5 s", db(peak(4, 0.5, 0.75)) > -40),
    ("voice 2 silent on channel 5 before 1.5 s", peak(5, 0.5, 1.45) == 0),
    ("voice 2 sounds on channel 5 after 1.5 s", db(peak(5, 1.5, 1.75)) > -40),
    ("MAIN L/R (0, 1) silent: TRACKS mode", max(peak(0, 0, n / rate), peak(1, 0, n / rate)) == 0),
    ("no voice louder than the -12 dBFS limit", max(peak(c, 0, n / rate) for c in range(ch)) <= 10 ** (-12 / 20) + 1e-6),
    # 3 s, and the quit's tail: main's 50 ms loop, the 20 ms fade's 30 ms wait, going_down's 20 ms
    ("about 3 s of audio (the fake clock at 48 kHz)", 3 <= n / rate < 3.25),
]
for name, ok in checks: print(("ok   " if ok else "FAIL ") + name)
sys.exit(0 if all(ok for _, ok in checks) else 1)
EOF

# The send FX: HALO on FX 1, every track's send at 127, a 50 ms tone on the BD stem (IN 2) at 0.5 s. Its
# return (P1 0: PRE) must come back on the MAIN FX pair (OUT 2/3) after the hit and decay, with MAIN (0/1) silent.
./sidecar-mac --fake --verbose --card "$tmp/card" --seconds 3 --cmd sendfx=1:halo --cmd sendlvl=1:all:127 --in-burst 0.5:2 \
  --out-wav "$tmp/fx.wav" > "$tmp/fxlog" 2>&1
grep -q "stopped after .*, 0 underruns" "$tmp/fxlog" || { echo "FAIL: send FX run: underruns or no clean stop"; tail -5 "$tmp/fxlog"; exit 1; }
grep -q "sendfx: fx1 HALO" "$tmp/fxlog" || { echo "FAIL: --cmd sendfx=1:halo not applied"; exit 1; }

wav_check "$tmp/fx.wav" <<'EOF'
fx = lambda t0, t1: max(peak(2, t0, t1), peak(3, t0, t1))
checks = [
    ("no FX return before the hit", fx(0, 0.45) == 0),
    ("HALO's return on the FX pair (2/3) after the hit", db(fx(0.5, 0.8)) > -30),
    ("its tail decays (a second later it is 30 dB down)", db(fx(1.25, 1.5)) < db(fx(0.5, 0.8)) - 30),
    ("both sides of the pair carry it (stereo)", peak(2, 0.5, 0.8) > 0 and peak(3, 0.5, 0.8) > 0),
    ("MAIN (0/1) untouched: a PRE return", max(peak(0, 0, n / rate), peak(1, 0, n / rate)) == 0),
]
for name, ok in checks: print(("ok   " if ok else "FAIL ") + name)
sys.exit(0 if all(ok for _, ok in checks) else 1)
EOF
# The recorder (pi/engine/recorder.cpp through rec_pi.cpp): the BD stem and voice 1 for 8 s, a hit on the
# BD stem at 0.5 s and a trig on voice 1 at 1.0 s. The run quits mid-take: as the Pi 5's power-off, the take ends and
# its files are closed before the program stops, so the next start finds nothing to repair; both files hold their
# sound at its time, the same length (sample-aligned), the whole 8 s.
./sidecar-mac --fake --verbose --card "$tmp/card" --seconds 8 --cmd rec=ch:bd,voice1 --cmd rec=name:t --cmd rec=start \
  --in-burst 0.5:2 --trig 1:0.5:0:60 > "$tmp/reclog" 2>&1
grep -q "stopped after .*, 0 underruns" "$tmp/reclog" || { echo "FAIL: recorder run: underruns or no clean stop"; tail -5 "$tmp/reclog"; exit 1; }
grep -q "t_take-001 stopped" "$tmp/reclog" || { echo "FAIL: the quit did not end the take"; grep "rec:" "$tmp/reclog" | tail -3; exit 1; }
grep -q "the card's work done" "$tmp/reclog" || { echo "FAIL: the quit's drain did not finish"; tail -3 "$tmp/reclog"; exit 1; }
./sidecar-mac --fake --verbose --card "$tmp/card" --seconds 0.5 > "$tmp/reclog2" 2>&1
grep -q "boot scan of /Recordings: 0 fixed" "$tmp/reclog2" || { echo "FAIL: the quit left a take to repair"; grep "rec:" "$tmp/reclog2"; exit 1; }
# A power cut (kill -9 mid-take: nothing ends the take): the next start repairs it, as after a Pi's power cut.
./sidecar-mac --fake --card "$tmp/cutcard" --cmd rec=ch:bd --cmd rec=name:c --cmd rec=start --in-burst 0.5:2 \
  > "$tmp/cutlog" 2>&1 &
cut_pid=$!
sleep 8
kill -KILL "$cut_pid"; wait "$cut_pid" 2>/dev/null || true
./sidecar-mac --fake --verbose --card "$tmp/cutcard" --seconds 0.5 > "$tmp/cutlog2" 2>&1
grep -q "c_take-001: recovered" "$tmp/cutlog2" || { echo "FAIL: the cut take was not repaired at the next start"; grep "rec:" "$tmp/cutlog2"; exit 1; }
python3 -I - "$tmp/card/Recordings/t_take-001/03_BD.wav" "$tmp/card/Recordings/t_take-001/13_VOICE1.wav" <<'EOF2'
import struct, sys
def load(p):
    d = open(p, "rb").read()
    i = d.find(b"data"); n = struct.unpack("<I", d[i + 4:i + 8])[0]; b = d[i + 8:i + 8 + n]
    return [int.from_bytes(b[k:k + 3], "little", signed=True) for k in range(0, len(b) - 2, 3)]
def onset(x): return next((i / 48000 for i, v in enumerate(x) if abs(v) > 8388), None)   # -60 dBFS
bd, v1 = load(sys.argv[1]), load(sys.argv[2])
checks = [
    ("recorder: both files the same length, the whole 8 s", len(bd) == len(v1) and len(bd) > 7.9 * 48000),
    ("recorder: the BD stem's hit at 0.5 s", onset(bd) is not None and abs(onset(bd) - 0.5) < 0.01),
    ("recorder: voice 1's trig at 1.0 s", onset(v1) is not None and abs(onset(v1) - 1.0) < 0.01),
]
for name, ok in checks: print(("ok   " if ok else "FAIL ") + name)
sys.exit(0 if all(ok for _, ok in checks) else 1)
EOF2
# The Rytm's own messages (sim/protocol.py), through the same byte queue CoreMIDI fills and the Pi's MIDI parser: a
# 0x04 TRIG+PARAMS on voice 0 (voice byte 0x00: PLAITS, note 60, velocity 100, P1..P16 at 64) at 0.5 s, its 0x11
# NOTE_OFF at 1.5 s. Voice 0 must sound on channel 4 after the trig only, and decay after the note-off (PLAITS's own
# envelope: not to zero).
p16=$(printf '40 %.0s' {1..16})
./sidecar-mac --fake --card "$tmp/sxcard" --seconds 3 --sysex "0.5:F0 7D 52 54 04 00 3C 64 ${p16}F7" \
  --sysex "1.5:F0 7D 52 54 11 00 F7" --out-wav "$tmp/sx.wav" > "$tmp/sxlog" 2>&1
grep -q "stopped after .*, 0 underruns, 2 SysEx in (0 dropped)" "$tmp/sxlog" || { echo "FAIL: SysEx run: underruns, or the 2 messages not parsed"; tail -5 "$tmp/sxlog"; exit 1; }
wav_check "$tmp/sx.wav" <<'EOF3'
checks = [
    ("SysEx: silence before the 0x04 trig", max(peak(c, 0, 0.45) for c in range(ch)) == 0),
    ("SysEx: the 0x04 trig plays PLAITS on voice 0 (channel 4)", db(peak(4, 0.55, 1.4)) > -40),
    ("SysEx: no other voice channel sounds", max(peak(c, 0, n / rate) for c in range(5, 12)) == 0),
    ("SysEx: it decays after the 0x11 note-off (60 dB down by 2.5 s)", db(peak(4, 2.5, 3.0)) < db(peak(4, 0.55, 1.4)) - 60),
]
for name, ok in checks: print(("ok   " if ok else "FAIL ") + name)
sys.exit(0 if all(ok for _, ok in checks) else 1)
EOF3
# The Rytm's STOP STOP (CC 120, a plain channel message through the same queue and parser): a sequencer note held on
# voice 0 from 0.5 s for 5 s, the CC at 1.0 s. Every note ends (bridge::all_notes_off, as cores.cpp OnChannel does):
# voice 0 silent from 1.1 s on. Without it PLAITS still rings there.
./sidecar-mac --fake --card "$tmp/cccard" --seconds 2 --trig 0.5:5:0:60 --sysex "1.0:B0 78 00" --out-wav "$tmp/cc.wav" \
  > "$tmp/cclog" 2>&1
grep -q "stopped after .*, 0 underruns" "$tmp/cclog" || { echo "FAIL: CC 120 run: underruns or no clean stop"; tail -5 "$tmp/cclog"; exit 1; }
wav_check "$tmp/cc.wav" <<'EOF4'
checks = [
    ("CC 120: voice 0 sounds before it", db(peak(4, 0.55, 0.95)) > -40),
    ("CC 120: voice 0 silent after it (all notes off)", peak(4, 1.1, n / rate) == 0),
]
for name, ok in checks: print(("ok   " if ok else "FAIL ") + name)
sys.exit(0 if all(ok for _, ok in checks) else 1)
EOF4
echo "MAC FAKE TEST PASS"
