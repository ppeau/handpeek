#!/usr/bin/env bash
# Exercises the camtap shim against a fake V4L2 camera (no Frame needed), with the camera's own buffers (mmap) and
# with buffers XRService queues as dma-bufs, alternating between two sets (dmabuf). Each saved frame's metadata must
# hold that frame's sequence number, so a buffer the daemon has but XRService no longer uses fails the test. The fake
# camera lives at /dev/video77: with no writable /dev, the test reruns itself in a private mount namespace with its
# own /dev and /run/user (needs unprivileged user namespaces). FHT_CAMTAP_TEST=1 lets the shim take the fake's memfds
# for dma-bufs. Usage: tests/camtap/run_test.sh <build-dir>
set -euo pipefail
B=$(cd "${1:-build}" && pwd)
SRC=$(cd "$(dirname "$0")" && pwd)
if ! touch /dev/video77 2>/dev/null; then
    if [ -z "${FHT_CAMTAP_NS:-}" ] && unshare -rm true 2>/dev/null; then
        NS=$(mktemp -d); mkdir -p "$NS/dev" "$NS/run"; touch "$NS/dev/null"
        exec unshare -rm env FHT_CAMTAP_NS=1 sh -c 'mount --bind /dev/null "$1/dev/null" && mount --rbind "$1/dev" /dev &&
            mount --bind "$1/run" /run/user && exec bash "$2" "$3"' _ "$NS" "$SRC/run_test.sh" "$B"
    fi
    echo "skip: can't create /dev/video77"; exit 0
fi
g++ -std=c++17 -O2 -shared -fPIC -fvisibility=hidden "$SRC/fake_v4l2.cpp" -o "$B/libfake_v4l2.so" -ldl
g++ -std=c++17 -O2 "$SRC/fake_xrservice.cpp" -o "$B/XRService"
mkdir -p "/run/user/$(id -u)"
fail=0
for mode in mmap dmabuf; do
    OUT=$(mktemp -d)
    HOME=$OUT "$B/fht_camtap_dump" 3 > "$OUT/dump.log" 2>&1 &
    sleep 0.5
    FHT_CAMTAP_TEST=1 LD_PRELOAD="$B/libfht_camtap.so $B/libfake_v4l2.so" "$B/XRService" 4 "$mode"
    wait
    cat "$OUT/dump.log"
    seq=$(sed -n 's/.*saved video77_b.png (seq \([0-9]*\)).*/\1/p' "$OUT/dump.log")
    meta=""
    if read -r b0 b1 b2 b3 _ < "$(ls "$OUT"/fht_camtap_*/video77_meta.txt 2>/dev/null | head -1)"; then meta=$((16#$b3$b2$b1$b0)); fi
    if grep -q "video77  frames" "$OUT/dump.log" && ls "$OUT"/fht_camtap_*/video77_a.png >/dev/null && [ -n "$seq" ] &&
       [ "$seq" = "$meta" ]; then
        echo "camtap test ($mode): PASS (frame $seq, metadata $meta)"
    else
        echo "camtap test ($mode): FAIL (saved frame seq '$seq', its buffer's metadata says '$meta')"; fail=1
    fi
done
rm -f /dev/video77
exit $fail
