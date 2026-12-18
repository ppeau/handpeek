#!/usr/bin/env bash
# frame_cam4_test.sh: does the 4th tracking camera (upper_right, og0ve10 5-003e) actually work?
#
# The Frame has 4 tracking cameras but only 3 receivers free for them, and upper_right is the one left unrouted.
# This test borrows slam_right's receiver (csid3 -> /dev/video9) for a moment, points it at upper_right, grabs a few
# frames, and puts the original routing back.
#
# SteamVR must be stopped first (XRService holds the cameras):   systemctl --user stop steamvr
# Afterwards, start it again (or reboot):                         systemctl --user start steamvr
# Only the camera routing table is touched, it is restored on exit, and a reboot resets it anyway.
#
# Step 1 (control): grab frames from slam_right on its normal route, to prove capture works without XRService.
# Step 2: reroute csid3 to upper_right and grab frames.
# Writes ~/fht_cam4_<time>/ (report.txt, PNGs) and a .tar.gz of it.
set -u
OUT="$HOME/fht_cam4_$(date +%Y%m%d_%H%M%S)"
mkdir -p "$OUT"
LOG="$OUT/report.txt"
say() { echo "$*" | tee -a "$LOG"; }
MC="media-ctl -d /dev/media0"
NODE=/dev/video9

if pidof XRService >/dev/null; then
    echo "XRService is running. Stop SteamVR first:  systemctl --user stop steamvr"
    exit 1
fi

restore() {
    say "--- restoring slam_right routing"
    $MC -l '"msm_csiphy1":3 -> "msm_csid3":0 [0]' >>"$LOG" 2>&1
    $MC -l '"msm_csiphy1":1 -> "msm_csid3":0 [1]' >>"$LOG" 2>&1
    $MC -V '"msm_csid3":0 [fmt:Y8_1X8/1056x1024]' >>"$LOG" 2>&1
    $MC -V '"msm_csid3":1 [fmt:Y8_1X8/1056x1024]' >>"$LOG" 2>&1
    $MC -V '"msm_vfe3_rdi0":0 [fmt:Y8_1X8/1056x1024]' >>"$LOG" 2>&1
    $MC -p 2>/dev/null | awk '/^- entity/{e=$0} /ENABLED/{print e"  ::  "$0}' | grep -E "csiphy1|csid3" >>"$LOG"
}

# grab <name> <width> <height>
grab() {
    local name=$1 w=$2 h=$3
    say "--- capture $name (${w}x${h}) from $NODE"
    v4l2-ctl -d $NODE --set-fmt-video-mplane=width=$w,height=$h,pixelformat=GREY >>"$LOG" 2>&1 ||
        v4l2-ctl -d $NODE --set-fmt-video=width=$w,height=$h,pixelformat=GREY >>"$LOG" 2>&1
    local fmt bpl
    fmt=$(v4l2-ctl -d $NODE --get-fmt-video-mplane 2>/dev/null || v4l2-ctl -d $NODE --get-fmt-video 2>/dev/null)
    echo "$fmt" >>"$LOG"
    bpl=$(echo "$fmt" | grep -m1 -iE "Bytes per Line" | grep -oE "[0-9]+$")
    [ -n "$bpl" ] || bpl=$w
    rm -f "$OUT/$name.raw"
    timeout 8 v4l2-ctl -d $NODE --stream-mmap=4 --stream-count=12 --stream-to="$OUT/$name.raw" >>"$LOG" 2>&1
    say "  exit $? , bytes captured: $(stat -c %s "$OUT/$name.raw" 2>/dev/null || echo 0) (one frame = $((bpl * h)))"
    python3 - "$OUT/$name.raw" "$bpl" "$w" "$h" "$OUT/$name" <<'EOF' 2>&1 | tee -a "$LOG"
import sys, struct, zlib
raw, bpl, w, h, base = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), int(sys.argv[4]), sys.argv[5]
try:
    data = open(raw, "rb").read()
except OSError:
    print("  no data"); sys.exit()
fs = bpl * h
n = len(data) // fs
print(f"  frames: {n}")
def png(path, rows):
    body = b"".join(b"\0" + r for r in rows)
    ch = lambda t, d: struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    open(path, "wb").write(b"\x89PNG\r\n\x1a\n" + ch(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 0, 0, 0, 0))
                           + ch(b"IDAT", zlib.compress(body)) + ch(b"IEND", b""))
for i in range(n):
    f = data[i * fs:(i + 1) * fs]
    rows = [f[y * bpl:y * bpl + w] for y in range(h)]
    mean = sum(f[::97]) / len(f[::97])
    print(f"  frame {i:2d}: mean brightness {mean:6.1f}")
    if i in (n - 2, n - 1):
        png(f"{base}_{i}.png", rows)
EOF
}

say "frame_cam4_test $(date)"
$MC -p 2>/dev/null | awk '/^- entity/{e=$0} /ENABLED/{print e"  ::  "$0}' | grep -E "csiphy1|csid3" >>"$LOG"

# Step 1: control.
grab slam_right 1056 1024

# Step 2: reroute to upper_right.
trap restore EXIT
say "--- rerouting csid3 to upper_right (og0ve10 5-003e)"
$MC -l '"msm_csiphy1":1 -> "msm_csid3":0 [0]' >>"$LOG" 2>&1
$MC -l '"msm_csiphy1":3 -> "msm_csid3":0 [1]' >>"$LOG" 2>&1 || say "  link failed"
for p in '"og0ve10 5-003e":0' '"msm_csiphy1":2' '"msm_csiphy1":3' '"msm_csid3":0' '"msm_csid3":1' \
         '"msm_vfe3_rdi0":0'; do
    $MC -V "$p [fmt:Y8_1X8/640x480]" >>"$LOG" 2>&1 || say "  format failed on $p"
done
$MC -p 2>/dev/null | awk '/^- entity/{e=$0} /ENABLED/{print e"  ::  "$0}' | grep -E "csiphy1|csid3" >>"$LOG"
grab upper_right 640 480
(dmesg 2>/dev/null || journalctl -k -b --no-pager 2>/dev/null) | tail -n 40 >"$OUT/dmesg_tail.txt"

restore
trap - EXIT
rm -f "$OUT"/*.raw
tar -czf "$OUT.tar.gz" -C "$(dirname "$OUT")" "$(basename "$OUT")"
echo "Done. Results in $OUT (and $OUT.tar.gz). Start SteamVR again:  systemctl --user start steamvr"
