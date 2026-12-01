#!/bin/bash
# mac/tests/test_fake.sh - sidecar-mac against its fake Rytm (no hardware): two trigs on two voices, then checks that
# each played on its own Overbridge channel at its time, that the main pair stayed silent (TRACKS mode), and that the
# FIFO never ran dry. Ends with "MAC FAKE TEST PASS". Run by: make -C mac test
set -euo pipefail
cd "$(dirname "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

# voice 0 (BD) at 0.5 s, voice 2 (SD) at 1.5 s; ob_block.h kVoiceToRytm: voice 0 -> channel 4, voice 2 -> channel 5
./sidecar-mac --fake --card "$tmp/card" --seconds 3 --trig 0.5:0.5:0:48 --trig 1.5:0.5:2:60 --out-wav "$tmp/out.wav" \
  > "$tmp/log" 2>&1
grep -q "stopped after .*, 0 underruns" "$tmp/log" || { echo "FAIL: underruns or no clean stop"; tail -5 "$tmp/log"; exit 1; }

python3 -I - "$tmp/out.wav" <<'EOF'
import array, math, struct, sys
d = open(sys.argv[1], "rb").read()
ch, rate = struct.unpack("<H", d[22:24])[0], struct.unpack("<I", d[24:28])[0]
a = array.array("i"); a.frombytes(d[44:])
n = len(a) // ch
def peak(c, t0, t1):
    s, e = int(t0 * rate), min(int(t1 * rate), n)
    return max((abs(a[i * ch + c]) for i in range(s, e)), default=0) / 2**31
def db(p): return 20 * math.log10(p) if p > 0 else -999
checks = [
    ("silence before the first trig, every channel", max(peak(c, 0, 0.45) for c in range(ch)) == 0),
    ("voice 0 sounds on channel 4 after 0.5 s", db(peak(4, 0.5, 0.75)) > -40),
    ("voice 2 silent on channel 5 before 1.5 s", peak(5, 0.5, 1.45) == 0),
    ("voice 2 sounds on channel 5 after 1.5 s", db(peak(5, 1.5, 1.75)) > -40),
    ("MAIN L/R (0, 1) silent: TRACKS mode", max(peak(0, 0, n / rate), peak(1, 0, n / rate)) == 0),
    ("no voice louder than the -12 dBFS limit", max(peak(c, 0, n / rate) for c in range(ch)) <= 10 ** (-12 / 20) + 1e-6),
    ("about 3 s of audio", abs(n / rate - 3) < 0.1),
]
bad = [name for name, ok in checks if not ok]
for name, ok in checks: print(("ok   " if ok else "FAIL ") + name)
sys.exit(1 if bad else 0)
EOF

# The send FX (Phase 2): HALO on FX 1, every track's send at 127, a 50 ms tone on the BD stem (IN 2) at 0.5 s. Its
# return (P1 0: PRE) must come back on the MAIN FX pair (OUT 2/3) after the hit and decay, with MAIN (0/1) silent.
./sidecar-mac --fake --verbose --card "$tmp/card" --seconds 3 --cmd sendfx=1:halo --cmd sendlvl=1:all:127 --in-burst 0.5:2 \
  --out-wav "$tmp/fx.wav" > "$tmp/fxlog" 2>&1
grep -q "stopped after .*, 0 underruns" "$tmp/fxlog" || { echo "FAIL: send FX run: underruns or no clean stop"; tail -5 "$tmp/fxlog"; exit 1; }
grep -q "sendfx: fx1 HALO" "$tmp/fxlog" || { echo "FAIL: --cmd sendfx=1:halo not applied"; exit 1; }

python3 -I - "$tmp/fx.wav" <<'EOF'
import array, math, struct, sys
d = open(sys.argv[1], "rb").read()
ch, rate = struct.unpack("<H", d[22:24])[0], struct.unpack("<I", d[24:28])[0]
a = array.array("i"); a.frombytes(d[44:])
n = len(a) // ch
def peak(c, t0, t1):
    s, e = int(t0 * rate), min(int(t1 * rate), n)
    return max((abs(a[i * ch + c]) for i in range(s, e)), default=0) / 2**31
def db(p): return 20 * math.log10(p) if p > 0 else -999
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
# The recorder (Phase 2, pi/engine/recorder.cpp through rec_pi.cpp): the BD stem and voice 1 for 8 s (long enough
# for the first 768 KB chunk of each file to reach the card), a hit on the BD stem at 0.5 s and a trig on voice 1 at
# 1.0 s. The run stops mid-take, so the next start must repair the files (the boot scan, as after a Pi's power cut);
# then both files hold their sound at its time, the same length (sample-aligned).
./sidecar-mac --fake --card "$tmp/card" --seconds 8 --cmd rec=ch:bd,voice1 --cmd rec=name:t --cmd rec=start \
  --in-burst 0.5:2 --trig 1:0.5:0:60 > "$tmp/reclog" 2>&1
grep -q "stopped after .*, 0 underruns" "$tmp/reclog" || { echo "FAIL: recorder run: underruns or no clean stop"; tail -5 "$tmp/reclog"; exit 1; }
./sidecar-mac --fake --verbose --card "$tmp/card" --seconds 0.5 > "$tmp/reclog2" 2>&1
grep -q "t_take-001: recovered" "$tmp/reclog2" || { echo "FAIL: the cut take was not repaired at the next start"; grep "rec:" "$tmp/reclog2"; exit 1; }
python3 -I - "$tmp/card/Recordings/t_take-001/03_BD.wav" "$tmp/card/Recordings/t_take-001/13_VOICE1.wav" <<'EOF2'
import struct, sys
def load(p):
    d = open(p, "rb").read()
    i = d.find(b"data"); n = struct.unpack("<I", d[i + 4:i + 8])[0]; b = d[i + 8:i + 8 + n]
    return [int.from_bytes(b[k:k + 3], "little", signed=True) for k in range(0, len(b) - 2, 3)]
def onset(x): return next((i / 48000 for i, v in enumerate(x) if abs(v) > 8388), None)   # -60 dBFS
bd, v1 = load(sys.argv[1]), load(sys.argv[2])
checks = [
    ("recorder: both files the same length, over 5 s", len(bd) == len(v1) and len(bd) > 5 * 48000),
    ("recorder: the BD stem's hit at 0.5 s", onset(bd) is not None and abs(onset(bd) - 0.5) < 0.01),
    ("recorder: voice 1's trig at 1.0 s", onset(v1) is not None and abs(onset(v1) - 1.0) < 0.01),
]
for name, ok in checks: print(("ok   " if ok else "FAIL ") + name)
sys.exit(0 if all(ok for _, ok in checks) else 1)
EOF2
echo "MAC FAKE TEST PASS"
