#!/usr/bin/env bash
# handpeek installer / updater for the Steam Frame.
#
#   curl -fsSL https://raw.githubusercontent.com/ppeau/handpeek/main/scripts/install.sh | bash
#   ... | bash -s -- --uninstall     remove everything handpeek put on the headset
#
# Options (environment variables):
#   HANDPEEK_VERSION=v0.1.0   install a given release tag (default: latest)
#   HANDPEEK_TARBALL=/path    install a local tarball instead (used by deploy.ps1)
#   GITHUB_TOKEN=...          needed only while the repository is private
#
# Installs into ~/.local/share/handpeek (no root needed, SteamOS root is read-only):
#   versions/<tag>/   each installed version
#   current -> versions/<tag>
#   ~/.local/bin/handpeek-* -> current/bin/handpeek-*
# The parts shared with Zonepeek (hand tracker, compositor layer, camera library) go into ~/.local/share/peekengine: see
# share/handpeek/engine-install.sh. The last of the two apps removed takes them away.
set -euo pipefail

REPO="ppeau/handpeek"
ASSET="handpeek-linux-arm64.tar.gz"
PREFIX="${HOME}/.local/share/handpeek"
BIN="${HOME}/.local/bin"
VERSION="${HANDPEEK_VERSION:-latest}"

say() { printf '[handpeek] %s\n' "$*"; }
die() { printf '[handpeek] error: %s\n' "$*" >&2; exit 1; }

VRCMD="/opt/steamvr/bin/linuxarm64/vrcmd"
MARK="${HOME}/.config/handpeek/alpha-blending-on"
# handpeek up to v1.1.0 turned SteamVR's camera/forceSceneAlphaBlending on and left it on (its binary has no
# --unregister): that setting is handpeek's to turn off.
old_handpeek() { [ -x "$PREFIX/current/bin/handpeek-holes" ] && ! grep -qa -- --unregister "$PREFIX/current/bin/handpeek-holes"; }

if [ "${1:-}" = "--uninstall" ]; then
  # Quitting handpeek closes the holes, stops its tracker, starts again a tracker it paused, and turns the setting
  # back off if it turned it on.
  systemctl --user stop handpeek-holes.service >/dev/null 2>&1 || true
  if pkill -TERM -x handpeek-holes 2>/dev/null; then  # started from SteamVR's menu: not that service
    for _ in 1 2 3 4 5 6 7 8 9 10; do pgrep -x handpeek-holes >/dev/null || break; sleep 0.5; done
  fi
  systemctl --user stop handpeek-tracker.service >/dev/null 2>&1 || true
  # "Start with SteamVR", if the user turned it on in the panel
  systemctl --user disable --now handpeek-autostart.service >/dev/null 2>&1 || true
  rm -f "${HOME}/.config/systemd/user/handpeek-autostart.service"
  PEEK_RESTART=1
  ENGINE="$PREFIX/current/share/handpeek/engine-install.sh"
  if [ -f "$ENGINE" ] && grep -q '^peek_unregister()' "$ENGINE"; then  # 2.0 and later
    PEEK_RESTART=0
    . "$ENGINE"
    peek_unregister handpeek       # SteamVR forgets the app; the passthrough setting goes back off if nothing else needs it
    peek_uninstall_engine handpeek  # the shared parts go if Zonepeek doesn't use them
  else  # 1.x
  if old_handpeek; then mkdir -p "$(dirname "$MARK")"; touch "$MARK"; fi
  if pgrep -x vrserver >/dev/null 2>&1; then
    if [ -f "$MARK" ]; then
      "$VRCMD" --set-settings-bool camera.forceSceneAlphaBlending false >/dev/null 2>&1 \
        && say "turned off the SteamVR setting camera/forceSceneAlphaBlending"
    fi
    if [ -x "$PREFIX/current/bin/handpeek-holes" ] && ! old_handpeek; then
      "$PREFIX/current/bin/handpeek-holes" --unregister >/dev/null 2>&1 || true
    fi
  else
    # SteamVR is not running: its files can be edited (it rewrites them while it runs).
    python3 - "$HOME/.config/openvr/config" "$([ -f "$MARK" ] && echo 1 || echo 0)" <<'PY'
import json, os, sys
cfg, alpha = sys.argv[1], sys.argv[2] == "1"
def edit(name, fn):
    p = os.path.join(cfg, name)
    try:
        d = json.load(open(p))
    except (OSError, ValueError):
        return
    if fn(d):
        json.dump(d, open(p, "w"), indent=3)
def alpha_off(d):
    c = d.get("camera", {})
    if alpha and c.get("forceSceneAlphaBlending"):
        c["forceSceneAlphaBlending"] = False
        print("[handpeek] turned off the SteamVR setting camera/forceSceneAlphaBlending")
        return True
    return False
def forget_app(d):
    m = d.get("manifest_paths", [])
    keep = [x for x in m if not x.endswith("/handpeek/handpeek.vrmanifest")]
    d["manifest_paths"] = keep
    return len(keep) != len(m)
edit("steamvr.vrsettings", alpha_off)
edit("appconfig.json", forget_app)
PY
  fi
  UNITS="${HOME}/.config/systemd/user"
  rm -f "${HOME}/.local/share/vulkan/implicit_layer.d/handpeek_holes.json" "${UNITS}/handpeek-tracker.service" \
        "${UNITS}/steamvr.service.d/handpeek-camtap.conf" "${UNITS}/steamvr.service.d/handpeek-camtap.conf.off"
  systemctl --user daemon-reload >/dev/null 2>&1 || true
  fi
  rm -f "${HOME}/.local/share/applications/handpeek.desktop"
  find "$BIN" -maxdepth 1 -name 'handpeek*' -type l -delete 2>/dev/null || true
  rm -rf "${PREFIX:?}" "${HOME:?}/.config/handpeek" "/run/user/$(id -u)"/handpeek-icon-*.png "/run/user/$(id -u)/handpeek-holes"
  if [ "$PEEK_RESTART" = 1 ]; then say "removed. Restart SteamVR once to unload its compositor layer and camera library."
  else say "removed. Zonepeek still uses the hand tracker and the compositor layer: they stay."; fi
  if [ -d "${HOME}/.local/share/vrboot" ]; then
    say "vrboot (set up from handpeek's panel) is kept. To remove it too:"
    say "  curl -fsSL https://raw.githubusercontent.com/ppeau/vrboot/main/scripts/install.sh | bash -s -- --uninstall"
  fi
  exit 0
fi

[ "$(uname -m)" = "aarch64" ] || die "this build is for the Steam Frame (aarch64), not $(uname -m)"

TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT

if [ -n "${HANDPEEK_TARBALL:-}" ]; then
  cp "$HANDPEEK_TARBALL" "$TMP/$ASSET"
  TAG="local-$(date +%Y%m%d-%H%M%S)"
else
  command -v python3 >/dev/null || die "python3 is required"
  AUTH=()
  [ -n "${GITHUB_TOKEN:-}" ] && AUTH=(-H "Authorization: Bearer ${GITHUB_TOKEN}")
  if [ "$VERSION" = "latest" ]; then API="https://api.github.com/repos/${REPO}/releases/latest"
  else API="https://api.github.com/repos/${REPO}/releases/tags/${VERSION}"; fi

  curl -fsSL "${AUTH[@]}" -H "Accept: application/vnd.github+json" "$API" -o "$TMP/release.json" \
    || die "cannot read release info (private repo? set GITHUB_TOKEN)"

  # tag, then "name url" per asset (API url works for private repos too)
  python3 - "$TMP/release.json" > "$TMP/assets.txt" <<'PY'
import json, sys
r = json.load(open(sys.argv[1]))
print(r["tag_name"])
for a in r.get("assets", []):
    print(a["name"], a["url"])
PY
  TAG="$(head -n1 "$TMP/assets.txt")"
  url_of() { awk -v n="$1" 'NR>1 && $1==n {print $2}' "$TMP/assets.txt"; }
  TAR_URL="$(url_of "$ASSET")"; SUM_URL="$(url_of SHA256SUMS)"
  [ -n "$TAR_URL" ] || die "release $TAG has no $ASSET"
  [ -n "$SUM_URL" ] || die "release $TAG has no SHA256SUMS"

  if [ -L "$PREFIX/current" ] && [ "$(basename "$(readlink "$PREFIX/current")")" = "$TAG" ]; then
    say "already up to date ($TAG)"; exit 0
  fi

  say "downloading $TAG"
  for pair in "$ASSET $TAR_URL" "SHA256SUMS $SUM_URL"; do
    set -- $pair
    curl -fsSL "${AUTH[@]}" -H "Accept: application/octet-stream" "$2" -o "$TMP/$1" || die "download failed: $1"
  done
  (cd "$TMP" && grep " ${ASSET}\$" SHA256SUMS | sha256sum -c --quiet -) || die "checksum mismatch"
  say "checksum ok"
fi

# Updating from a handpeek that left the setting on: the new one turns it off when it quits.
if old_handpeek; then mkdir -p "$(dirname "$MARK")"; touch "$MARK"; fi

# A Handpeek that runs is closed: it would go on with its old parts.
systemctl --user stop handpeek-holes.service >/dev/null 2>&1 || true
if pkill -TERM -x handpeek-holes 2>/dev/null; then  # started from SteamVR's menu: not that service
  for _ in 1 2 3 4 5 6 7 8 9 10; do pgrep -x handpeek-holes >/dev/null || break; sleep 0.5; done
fi

DEST="$PREFIX/versions/$TAG"
rm -rf "$DEST"; mkdir -p "$DEST"
tar -xzf "$TMP/$ASSET" -C "$DEST" --strip-components=1
ln -sfn "$DEST" "$PREFIX/current"
mkdir -p "$BIN"
for exe in "$PREFIX"/current/bin/handpeek*; do ln -sfn "$PREFIX/current/bin/$(basename "$exe")" "$BIN/$(basename "$exe")"; done

# Leftovers of handpeek's earlier experiments (disc overlay): removed, no longer shipped.
if [ -f "${HOME}/.config/systemd/user/handpeek.service" ]; then
  systemctl --user disable --now handpeek.service >/dev/null 2>&1 || true
  rm -f "${HOME}/.config/systemd/user/handpeek.service"
fi
systemctl --user daemon-reload >/dev/null 2>&1 || true
find "$BIN" -maxdepth 1 -type l -name 'handpeek*' ! -exec test -e {} \; -delete 2>/dev/null || true

# The parts shared with Zonepeek: the compositor layer for the holes, the hand tracker (started by the apps, never at
# boot, stops by itself) and the camera library it needs (see share/handpeek/engine-install.sh).
. "$PREFIX/current/share/handpeek/engine-install.sh"
peek_install_engine handpeek
# "Start with SteamVR" turned on with an earlier version: its service gets the same clean-up as the menu entry
AUTO="${HOME}/.config/systemd/user/handpeek-autostart.service"
if [ -f "$AUTO" ] && ! grep -q peek-settle "$AUTO"; then
  sed -i 's|--collect |--collect --property=ExecStopPost=%h/.local/share/peekengine/bin/peek-settle |' "$AUTO"
  systemctl --user daemon-reload >/dev/null 2>&1 || true
fi

# handpeek's variants of the compositor's shaders, made now from this headset's own files: the compositor picks them
# up when it next starts.
if [ -x "$PREFIX/current/bin/handpeek-holes" ]; then
  "$PREFIX/current/bin/handpeek-holes" --make-shaders >/dev/null 2>&1 \
    || say "warning: could not make the shader variants (SteamVR update?): the holes stay off"
fi

# "Handpeek" in the Frame's "Launch a program" menu (SteamOS desktop entry): the user starts it from there. It also
# starts with SteamVR only if the user turns on "Start with SteamVR" in its panel (off by default).
mkdir -p "${HOME}/.local/share/applications"
cat > "${HOME}/.local/share/applications/handpeek.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=Handpeek
Comment=Passthrough holes around the hands
Exec=/usr/bin/systemd-run --user --unit=handpeek-holes --collect --property=ExecStopPost=${HOME}/.local/share/peekengine/bin/peek-settle $PREFIX/current/bin/handpeek-holes
Icon=$PREFIX/current/share/handpeek/handpeek.png
Terminal=false
Categories=Utility;
EOF

# The "Handpeek" app in SteamVR's menu (the user starts it; never started automatically). Needs SteamVR running.
if pgrep -x vrserver >/dev/null 2>&1 && [ -x "$PREFIX/current/bin/handpeek-holes" ]; then
  "$PREFIX/current/bin/handpeek-holes" --register || say "could not register the SteamVR app (run: handpeek-holes --register)"
fi

# keep the 3 most recent versions
ls -1dt "$PREFIX"/versions/* 2>/dev/null | tail -n +4 | xargs -r rm -rf

say "installed $TAG -> $DEST"
[ "$PEEK_RESTART" = 1 ] && say "restart SteamVR once so it loads what changed"
say "start Handpeek from the Steam menu: + > Launch a program > Handpeek"
