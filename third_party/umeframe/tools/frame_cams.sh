#!/usr/bin/env bash
# frame_cams.sh: read-only look at the Frame's tracking cameras, to find out why only 3 of the 4 stream.
# Run on the Frame while SteamVR is running. Changes nothing. Writes ~/fht_cams_<time>/ and a .tar.gz of it.
#
# What it collects:
#   - the live camera pipeline (media-ctl), which sensor is routed to which video node
#   - each sensor's format, controls and power state (is the 4th one powered / probed at all?)
#   - which camera nodes and sub-devices XRService holds open
#   - kernel messages about the sensors and the CSI receivers
#   - the device-tree entries for the sensors (enabled? lanes? clocks?)
set -u
OUT="$HOME/fht_cams_$(date +%Y%m%d_%H%M%S)"
mkdir -p "$OUT"
run() { echo "\$ $1" >>"$OUT/report.txt"; bash -c "$1" >>"$OUT/report.txt" 2>&1; echo >>"$OUT/report.txt"; }
save() { bash -c "$2" >"$OUT/$1" 2>&1; }

echo "frame_cams $(date)" >"$OUT/report.txt"
run 'uname -a; cat /etc/os-release | grep -E "^(NAME|VERSION_ID|BUILD_ID)="'

# 1. Live pipeline. Compact view: every enabled link, plus the formats on the sensor-facing pads.
save media_live.txt 'media-ctl -d /dev/media0 -p'
run 'media-ctl -d /dev/media0 -p | awk "/^- entity/{e=\$0} /ENABLED/{print e\"  ::  \"\$0}" | grep -E "og0|og01|csiphy|csid|rdi" '
for s in og01a1b og0ve10; do
  for dev in $(grep -l "$s" /sys/class/video4linux/v4l-subdev*/name 2>/dev/null); do
    node=/dev/$(basename "$(dirname "$dev")")
    run "echo '== $(cat "$dev") ($node)'; v4l2-ctl -d $node --get-subdev-fmt pad=0; v4l2-ctl -d $node --list-ctrls"
  done
done
# PHY / CSID pad formats: an unconfigured path reads unknown/0x0.
for n in msm_csiphy0 msm_csiphy1 msm_csid2 msm_csid3 msm_csid4; do
  f=$(grep -lx "$n" /sys/class/video4linux/v4l-subdev*/name 2>/dev/null | head -1)
  [ -n "$f" ] && run "echo '== $n'; for p in 0 1 2 3; do v4l2-ctl -d /dev/$(basename "$(dirname "$f")") --get-subdev-fmt pad=\$p 2>&1 | grep -E 'Width|Mediabus|Pad' ; done"
done

# 2. Sensors on the I2C buses: bound to a driver? powered?
run 'for d in /sys/bus/i2c/devices/4-0036 /sys/bus/i2c/devices/4-0060 /sys/bus/i2c/devices/5-0060 /sys/bus/i2c/devices/5-003e; do
  [ -e "$d" ] || { echo "$d: missing"; continue; }
  printf "%s name=%s driver=%s runtime=%s active_ms=%s suspended_ms=%s\n" "$d" "$(cat $d/name)" \
    "$(basename "$(readlink $d/driver 2>/dev/null)")" "$(cat $d/power/runtime_status 2>/dev/null)" \
    "$(cat $d/power/runtime_active_time 2>/dev/null)" "$(cat $d/power/runtime_suspended_time 2>/dev/null)"
done'
run 'ls /sys/bus/i2c/devices/ | sort'

# 3. What XRService holds open (camera nodes, sub-devices, media).
run 'p=$(pidof XRService); echo "XRService pid: $p"; for f in /proc/$p/fd/*; do readlink "$f"; done 2>/dev/null | grep -E "^/dev/(video|v4l-subdev|media)" | sort -V | uniq -c'

# 4. Kernel messages (dmesg may need sudo; try without, then journalctl).
run '(dmesg 2>/dev/null || journalctl -k -b --no-pager 2>/dev/null) | grep -iE "og0ve10|og01a1b|5-003e|5-0060|4-0036|4-0060|csiphy|camss|csid" | grep -v "Unexpected CSID CSI2 RX status" | tail -n 120'
run '(dmesg 2>/dev/null || journalctl -k -b --no-pager 2>/dev/null) | grep -c "Unexpected CSID CSI2 RX status"; (dmesg 2>/dev/null || journalctl -k -b --no-pager 2>/dev/null) | grep "Unexpected CSID CSI2 RX status" | sed -E "s/^\[[^]]*\] //" | sort | uniq -c'

# 5. Device tree entries for the sensors and their CSI endpoints.
run 'for n in $(grep -rlsE "og0ve10|og01a1b" /sys/firmware/devicetree/base --include=compatible 2>/dev/null); do
  d=$(dirname "$n"); echo "== $d"
  for p in compatible status reg clock-frequency; do [ -e "$d/$p" ] && printf "  %s: %s\n" "$p" "$(tr "\0" " " <"$d/$p" | tr -cd "[:print:] ")"; done
  find "$d" -name data-lanes -o -name bus-type -o -name link-frequencies 2>/dev/null | while read -r q; do printf "  %s: %s\n" "${q#$d/}" "$(od -An -tx1 "$q" | tr -s " ")"; done
done'

tar -czf "$OUT.tar.gz" -C "$(dirname "$OUT")" "$(basename "$OUT")"
echo "Done. Results in $OUT (and $OUT.tar.gz)"
