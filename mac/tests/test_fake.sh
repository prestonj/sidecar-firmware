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
echo "MAC FAKE TEST PASS"
