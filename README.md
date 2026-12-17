# handpeek

See your hands — and the keyboard, mouse or HOTAS under them — through a small
passthrough circle around each hand while you play in VR on the **Steam Frame**.
Everything runs on the headset, so it costs the game on your PC no VRAM and no FPS.

> Status: **phase 0** — feasibility probe. No camera or hand tracking yet.
> Unofficial; not affiliated with Valve.

## Install / update on the Steam Frame

From a terminal on the headset (or over SSH):

```bash
curl -fsSL https://raw.githubusercontent.com/ppeau/handpeek/main/scripts/install.sh | bash
```

Run it again to update. Everything goes in `~/.local/share/handpeek` (no root).
While the repository is private, prefix the command with `GITHUB_TOKEN=<token>`.

## Phase 0 test: is our overlay visible over everything?

`handpeek-probe` shows a cyan disc with a magenta ring, below and in front of your
eyes (where your hands rest on a desk). Run it, then check:

1. In the SteamVR dashboard / home, with global passthrough **off**.
2. In a game streamed from the PC (Star Citizen).

```bash
handpeek-probe                    # Ctrl+C to stop
handpeek-probe --drop 0.4 --distance 0.5 --size 0.3
```

The Windows build (`handpeek-windows-x64.zip` in the releases) does the same from the
PC side, to compare.

## Development

- Build for the Frame: `scripts/build-arm64.sh` (x86_64 Linux / WSL; needs
  `cmake ninja-build g++-aarch64-linux-gnu`).
- Build, copy and install on the headset in one step from Windows:
  `.\scripts\deploy.ps1 -Target user@frame-host -Run`
- CI builds Linux ARM64 and Windows x64 on every push; pushing a `v*` tag publishes
  a release with `SHA256SUMS`, which `install.sh` verifies.

## Credits

Planned camera capture and hand detection are based on
[UmeFrame](https://github.com/Minty245/UmeFrame) (MIT). Third-party notices will be
listed in `NOTICE` as code is brought in.

## License

MIT — see [LICENSE](LICENSE).
