#!/usr/bin/env bash
# handpeek installer / updater for the Steam Frame.
#
#   curl -fsSL https://raw.githubusercontent.com/ppeau/handpeek/main/scripts/install.sh | bash
#
# Options (environment variables):
#   HANDPEEK_VERSION=v0.1.0   install a given release tag (default: latest)
#   HANDPEEK_TARBALL=/path    install a local tarball instead (used by deploy.ps1)
#   GITHUB_TOKEN=...          needed only while the repository is private
#
# Installs into ~/.local/share/handpeek (no root needed, SteamOS root is read-only):
#   versions/<tag>/   each installed version
#   current -> versions/<tag>
#   ~/.local/bin/handpeek-probe -> current/bin/handpeek-probe
set -euo pipefail

REPO="ppeau/handpeek"
ASSET="handpeek-linux-arm64.tar.gz"
PREFIX="${HOME}/.local/share/handpeek"
BIN="${HOME}/.local/bin"
VERSION="${HANDPEEK_VERSION:-latest}"

say() { printf '[handpeek] %s\n' "$*"; }
die() { printf '[handpeek] error: %s\n' "$*" >&2; exit 1; }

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

DEST="$PREFIX/versions/$TAG"
rm -rf "$DEST"; mkdir -p "$DEST"
tar -xzf "$TMP/$ASSET" -C "$DEST" --strip-components=1
ln -sfn "$DEST" "$PREFIX/current"
mkdir -p "$BIN"
for exe in "$PREFIX"/current/bin/*; do ln -sfn "$PREFIX/current/bin/$(basename "$exe")" "$BIN/$(basename "$exe")"; done

# Vulkan layer for the passthrough holes (loads only into vrcompositor; ~/.config/handpeek/holes-off disables it)
# Leftovers of handpeek's earlier experiments (camera shim, disc overlay): removed, they are no longer shipped.
rm -f "${HOME}/.config/systemd/user/steamvr.service.d/handpeek-camtap.conf"
if [ -f "${HOME}/.config/systemd/user/handpeek.service" ]; then
  systemctl --user disable --now handpeek.service >/dev/null 2>&1 || true
  rm -f "${HOME}/.config/systemd/user/handpeek.service"
fi
systemctl --user daemon-reload >/dev/null 2>&1 || true
find "$BIN" -maxdepth 1 -type l -name 'handpeek*' ! -exec test -e {} \; -delete 2>/dev/null || true

if [ -f "$PREFIX/current/lib/libhandpeek_holes_layer.so" ]; then
  LAYER_DIR="${HOME}/.local/share/vulkan/implicit_layer.d"
  mkdir -p "$LAYER_DIR"
  cat > "$LAYER_DIR/handpeek_holes.json" <<EOF
{
  "file_format_version": "1.2.0",
  "layer": {
    "name": "VK_LAYER_HANDPEEK_HOLES",
    "type": "GLOBAL",
    "library_path": "$PREFIX/current/lib/libhandpeek_holes_layer.so",
    "api_version": "1.3.0",
    "implementation_version": "1",
    "description": "handpeek: passthrough holes around the hands (vrcompositor only)",
    "functions": { "vkNegotiateLoaderLayerInterfaceVersion": "handpeek_holes_NegotiateLoaderLayerInterfaceVersion" },
    "disable_environment": { "HANDPEEK_HOLES_DISABLE": "1" }
  }
}
EOF
fi

# handpeek's variants of the compositor's shaders, made now from this headset's own files: the compositor picks them
# up when it next starts.
if [ -x "$PREFIX/current/bin/handpeek-holes" ]; then
  "$PREFIX/current/bin/handpeek-holes" --make-shaders >/dev/null 2>&1 \
    || say "warning: could not make the shader variants (SteamVR update?): the holes stay off"
fi

# "Handpeek" in the Frame's "Launch a program" menu (SteamOS desktop entry): the user starts it from there.
mkdir -p "${HOME}/.local/share/applications"
cat > "${HOME}/.local/share/applications/handpeek.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=Handpeek
Comment=Passthrough holes around the hands
Exec=/usr/bin/systemd-run --user --unit=handpeek-holes --collect $PREFIX/current/bin/handpeek-holes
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
say "restart SteamVR once, then start Handpeek from the Steam menu: + > Launch a program > Handpeek"
