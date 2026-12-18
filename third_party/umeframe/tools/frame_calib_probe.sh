#!/usr/bin/env bash
# frame_calib_probe.sh: where does the Frame keep its tracking-camera calibration? Read-only.
#
# The camera calibration (lens model + where each camera sits) isn't in ~/.config/openvr/config/cv. Headsets usually
# keep it in a small EEPROM on the camera board, or fetch it from the headset's controller at startup. This looks at:
#   - every I2C device and every nvmem/EEPROM the kernel exposes (copies any that are readable, up to 64 KiB each)
#   - XRService: binary path, the files it has open, and calibration-related strings
#   - XRService / vrserver logs mentioning calibration
#   - calibration-looking files on disk
# Run on the Frame with SteamVR running. Writes ~/fht_calib_<time>/ and a .tar.gz of it. The output can contain
# Valve's factory data: keep it in captures/ (git-ignored), never commit it.
set -u
OUT="$HOME/fht_calib_$(date +%Y%m%d_%H%M%S)"
mkdir -p "$OUT/nvmem"
LOG="$OUT/report.txt"
run() { echo "\$ $1" >>"$LOG"; bash -c "$1" >>"$LOG" 2>&1; echo >>"$LOG"; }
echo "frame_calib_probe $(date)" >"$LOG"

# 1. I2C devices: name, driver, device-tree compatible.
run 'for d in /sys/bus/i2c/devices/[0-9]*; do
  c=$(tr "\0" " " <"$d/of_node/compatible" 2>/dev/null)
  l=$(tr -d "\0" <"$d/of_node/label" 2>/dev/null)
  printf "%-8s name=%-14s driver=%-14s compatible=%s %s\n" "$(basename $d)" "$(cat $d/name 2>/dev/null)" \
    "$(basename "$(readlink $d/driver 2>/dev/null)")" "$c" "${l:+label=$l}"
done'

# 2. nvmem devices (EEPROMs, OTP, fuses). Copy readable ones.
run 'ls -l /sys/bus/nvmem/devices/ 2>&1'
for n in /sys/bus/nvmem/devices/*; do
  [ -e "$n/nvmem" ] || continue
  name=$(basename "$n")
  {
    echo "== $name  ($(readlink -f "$n"))"
    echo "  size: $(stat -c %s "$n/nvmem" 2>/dev/null)  perms: $(stat -c %A "$n/nvmem" 2>/dev/null)"
    of=$(readlink -f "$n/of_node" 2>/dev/null); [ -n "$of" ] && echo "  of_node: $of"
    if head -c 65536 "$n/nvmem" >"$OUT/nvmem/$name.bin" 2>/dev/null && [ -s "$OUT/nvmem/$name.bin" ]; then
      echo "  read $(stat -c %s "$OUT/nvmem/$name.bin") bytes; first 256:"
      od -An -tx1 -v -N256 "$OUT/nvmem/$name.bin" | sed "s/^/   /"
      echo "  strings:"; strings -n 6 "$OUT/nvmem/$name.bin" | head -n 20 | sed "s/^/   /"
    else
      echo "  not readable as this user"; rm -f "$OUT/nvmem/$name.bin"
    fi
  } >>"$LOG" 2>&1
done
# Old-style at24 "eeprom" files. Some are world-readable (and, oddly, world-writable: we only ever read them).
run 'for e in /sys/bus/i2c/devices/*/eeprom; do [ -e "$e" ] && echo "$e $(stat -c "%s %A" "$e")"; done; echo "(end)"'
for e in /sys/bus/i2c/devices/*/eeprom; do
  [ -r "$e" ] || continue
  dev=$(basename "$(dirname "$e")")
  label=$(tr -d "\0" <"/sys/bus/i2c/devices/$dev/of_node/label" 2>/dev/null)
  name="eeprom_${dev}${label:+_$label}"
  if head -c 65536 "$e" >"$OUT/nvmem/$name.bin" 2>/dev/null && [ -s "$OUT/nvmem/$name.bin" ]; then
    {
      echo "== $name: $(stat -c %s "$OUT/nvmem/$name.bin") bytes"
      od -An -tx1 -v -N256 "$OUT/nvmem/$name.bin" | sed "s/^/   /"
      echo "  strings:"; strings -n 5 "$OUT/nvmem/$name.bin" | head -n 40 | sed "s/^/   /"
    } >>"$LOG" 2>&1
  else
    rm -f "$OUT/nvmem/$name.bin"
  fi
done

# Factory calibration file named in XRService's log ("Loaded 'factory' calibration from '/persist/xrservice.json'").
run 'ls -la /persist/ 2>&1 | head -n 60'
mkdir -p "$OUT/persist"
for f in /persist/*.json; do
  [ -r "$f" ] && cp "$f" "$OUT/persist/" && echo "copied $f ($(stat -c %s "$f") bytes)" >>"$LOG"
done

# 3. XRService.
run 'p=$(pidof XRService); echo "pid $p"; readlink /proc/$p/exe; tr "\0" " " </proc/$p/cmdline; echo'
run 'p=$(pidof XRService); for f in /proc/$p/fd/*; do readlink "$f"; done 2>/dev/null | grep -vE "^(socket|pipe|anon_inode):" | sort | uniq -c'
run 'p=$(pidof XRService); grep -vE "\.so|\[" /proc/$p/maps | awk "{print \$6}" | sort -u'
run 'p=$(pidof XRService); exe=$(readlink /proc/$p/exe); d=$(dirname "$exe"); ls -la "$d"; ls -la "$d/.." 2>/dev/null | head -40'
run 'p=$(pidof XRService); exe=$(readlink /proc/$p/exe); for f in "$exe" $(dirname "$exe")/*.so; do
  echo "## $f"; strings -n 5 "$f" 2>/dev/null | grep -iE "calib|otp|eeprom|nvmem|intrinsic|extrinsic|kannala|fisheye|kb4|factory|\.json|cam(era)?(To|From)|imuFrom|FromImu" | sort -u | head -n 150
done'

# 4. Logs that mention calibration.
run 'for f in ~/.local/share/Steam/logs/vrclient_XRService*.txt ~/.local/share/Steam/logs/vrserver*.txt; do
  [ -r "$f" ] && grep -iE "calib|otp|eeprom|intrinsic|extrinsic" "$f" | tail -n 40 | sed "s|^|$(basename $f): |"
done'

run 'for f in ~/.local/share/Steam/logs/XRService-*/*.log; do
  [ -r "$f" ] && grep -iE "calib|otp|eeprom|intrinsic|extrinsic|KB " "$f" | head -n 60 | sed "s|^|$(basename $f): |"
done 2>/dev/null | tail -n 200'

# 5. Calibration-looking files on disk.
run 'find /opt /usr/share /var/lib /etc "$HOME/.config" "$HOME/.local/share/Steam/config" -xdev \( -iname "*calib*" -o -iname "*otp*" -o -iname "*eeprom*" -o -iname "*intrinsic*" \) 2>/dev/null | head -n 80'

tar -czf "$OUT.tar.gz" -C "$(dirname "$OUT")" "$(basename "$OUT")"
echo "Done. Results in $OUT (and $OUT.tar.gz)"
