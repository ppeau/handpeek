# handpeek for Steam Frame

See your real hands — and the keyboard, mouse or HOTAS under them — while you play a PC VR game streamed to the
**Steam Frame**. handpeek cuts a soft round hole around each hand in the game picture, and the headset's own
passthrough (Valve's camera image, in colour, with no distortion or lag of its own) shows through it.

Made for sim rigs (Star Citizen, flight and racing sims): hands at 10–70 cm, seen through two circles that follow
them, and the rest of the view stays the game.

> Unofficial. Not affiliated with or endorsed by Valve.

> [!IMPORTANT]
> **Work in progress.** handpeek is a personal project I built for my own sim rig and share as is, for free. It's
> still being built and changes often, so expect bugs. Test it at your own risk.

> [!CAUTION]
> **Known Steam Frame bug (SteamOS 0.5.11, not handpeek): with the colour camera module attached, the right hand
> is tracked less well than the left.** SteamOS then gives a copy of the upper *left* tracking camera's picture where
> the upper *right* camera's should be, so your right hand is seen by 2 cameras instead of 3. It happens with every
> app that uses the Frame's cameras, and a factory reset doesn't fix it. Without the colour module (after a full
> reboot) all four cameras work. handpeek ignores the copy. Reported to Valve: [SteamOS #3227](https://github.com/ValveSoftware/SteamOS/issues/3227). Details: [Known issue](#known-issue-the-right-hand-is-tracked-less-well-steamos-0511).

> [!WARNING]
> **Steam Frame only.** handpeek works inside the Steam Frame's own SteamVR compositor (SteamOS on the headset),
> uses the Frame's camera passthrough, and tracks your hands with the Frame's own cameras. It does not
> work on any other headset (Quest, Index, Vive, Pimax...).

> [!IMPORTANT]
> **handpeek needs the Steam Frame connected to SteamVR on your PC, streaming to the headset.** The holes are cut
> in the picture that comes from the PC. Without the PC stream (SteamVR not started on the PC, or started but not
> connected to the headset, e.g. after the headset restarts or wakes up, or a game running on the headset itself)
> handpeek does nothing. When the headset is not connected to the PC, handpeek tells you in the headset: a SteamVR
> notification, and a red line in its panel ("NOT CONNECTED TO STEAMVR ON THE PC"). It cannot reconnect them for
> you.

## Requirements

- A **Steam Frame** (SteamOS; no other headset is supported), with SteamVR **streaming from a PC**. The holes
  only appear in the PC stream; games running on the headset itself are not covered.
- The headset's camera turned on in SteamVR's settings (SteamVR lists it as "Arcturus Camera"): the holes show its
  passthrough picture. handpeek's panel warns when it is off.

Nothing else to install: handpeek brings its own hand tracker, which runs only while an app uses it. Handpeek works
together with Zonepeek (passthrough zones you draw in your room): both share one hand tracker and one learned room.

## Install / update

From a terminal on the headset (or over SSH):

```bash
curl -fsSL https://raw.githubusercontent.com/ppeau/handpeek/main/scripts/install.sh | bash
```

Run it again to update. Everything goes in your home folder (`~/.local/share/handpeek`, no root, nothing of
SteamOS is modified), and the parts shared with Zonepeek (the hand tracker and its models, the compositor layer) in
`~/.local/share/peekengine`. **Restart SteamVR once** after the first install, and when the installer says so. The one SteamVR setting handpeek uses is on only while handpeek runs (see
[Power use](#power-use)).

## Use

1. Start SteamVR on the PC, so the headset shows the PC stream.
2. In the headset's menu bar: **+ › Launch a program › Handpeek**.
3. Its panel appears in the bar. Everything you change there applies at once:

   <img src="docs/panel.png" alt="The Handpeek panel in the SteamVR dashboard" width="640">

   - **PC link / Camera / hands** — status at a glance (green: fine, yellow: reconnecting, red: needs you)
   - **Holes** — on / off. Off, the hand tracker and the passthrough setting stop too (unless **Glowing hands** is on), so
     the holes need a few seconds to come back
   - **Left hand / Both hands / Right hand** — which hands get a hole
   - **Size** — hole size at the hand (cm)
   - **Edge fade** — how soft the edge is
   - **Inward** / **Height** — move both holes toward the nose / up, to sit them on your hands
   - **Depth** — how strongly the holes follow your hands in depth
   - **Opacity** — how much of the passthrough shows in the hole
   - **Show after** — how long a hand must be seen before its hole opens (filters out false detections)
   - **Hold when lost** — how long a hole stays where a hand was when the tracker loses it
   - **Start with SteamVR** — off at first. On, Handpeek starts each time SteamVR starts on the headset, and comes
     back after SteamVR restarts; if you close it, it stays off until SteamVR starts again.
   - **Glowing hands** — off at first. On, a glowing violet hand is drawn over each hand the tracker follows, all
     the time, so you see what it sees. (It is always shown during the room calibration's second part.)
   - **Room calibration** — tunes hand tracking to where you play (see below). The card shows how much of the room was
     checked, what it remembers, and how many false hands it stopped today.
   - **SteamVR on the PC** — SteamVR's state on the PC, with **Start** or **Restart**, when
     [vrboot](https://github.com/ppeau/vrboot) is set up (optional, see below)

To quit Handpeek: tap its icon in the dashboard's bar, then **Close**. The version is shown at the bottom right of
the panel.

Handpeek's icon in the dashboard's bar shows its state with a square like SteamVR's own:

<img src="docs/icons.png" alt="Handpeek's icon: green square, orange square, red square, no square" width="600">

- **Green:** the holes are on and the PC stream is there.
- **Orange:** the PC stream is reconnecting (or the headset was just put back on).
- **Red:** no PC stream for 3 s while you wear the headset. The holes only work in it.
- **No square:** the holes are turned off.

Settings are kept in `~/.config/handpeek/` (`handpeek.conf`, `holes.conf`).

## Room calibration (play position)

Do it once where you play, sitting as you play: in your seat, your sim rig or at your desk. Tap **Calibrate** in
Handpeek's panel, then close SteamVR's menu. A card in front of you says what to do. It waits for you: hold **A** on the right
controller for a second to go on.

<img src="docs/calibration.png" alt="The cards: look around with your hands hidden, then show your hands" width="800">

1. **Hide your hands and look around.** Put your hands behind you with the controller, then hold A. Turn your head
   slowly, left and right, up and down. The wheel shows the 15 parts of your room: the outer ring is up, the inner one
   down, and the white dot is where you look. A part turns green once you really looked there and the hand tracker searched
   it; nothing passes by itself. If you can't turn that far, hold A to skip the rest: it stays grey. Anything the tracker
   takes for a hand now is something in your room: its part turns orange, and Handpeek remembers it. It also learns your
   room, unless it knows it already.
2. **Hold your controls.** Put the controller down (or hold A to keep it, if you play with the controllers). Handpeek sees
   that it is down and counts 3, 2, 1. Then hold what you play with: stick, wheel, mouse or keyboard. A glowing hand shows
   you what the tracker sees. The bar fills while your hands are seen (15 seconds in all). Handpeek learns **where your
   hands are when you play**, and how well the tracker recognises them there.

To give up, hold **B** for 2 seconds: nothing is saved, and the calibration you had before stays. Opening SteamVR's menu
pauses it (the panel then has an **Abandon** button); closing the menu goes on.

Then:

- **At the things it remembers** (a crumpled tissue, a lamp), a hole needs a clear, high "this is a hand" score. On
  two recordings of a real desk, the hole a tissue opened by mistake went from 10.5 s to 0, and from 23.4 s to 1.2 s.
- **Where your hands go when you play**, a hole opens more easily: a hand gripping a stick or resting on a mouse is
  harder for the tracker to recognise.
- **Far from those places** (beside your seat, close to your face), a hole needs that high score too, and something that
  just stays still there is no longer enough.
- The tracker also starts from your hand's size.

**It follows your room.** SteamVR's tracking space moves each time SteamVR restarts. Handpeek recognises your room with
the headset's lower cameras and puts the calibration back in place by itself, usually in a few seconds; until then the
holes work with the normal rules. Each room you calibrate is remembered. In a room it doesn't know, the panel says **Room not
calibrated here**. No picture is kept, and nothing leaves the headset: only points to recognise the room by.

The calibration is shared with Zonepeek: do it once, in either app.

Moved your seat? Calibrate again. The calibrations are in `~/.config/peekengine/rooms`, the learned rooms in
`~/.config/peekengine`; delete them to forget them. A calibration made with Handpeek 1.x can't be put back in place:
calibrate once after the update.

## Start or restart SteamVR on the PC from the headset (optional)

When the PC stream doesn't come back, or SteamVR isn't started on the PC, handpeek can start or restart it for you
with [vrboot](https://github.com/ppeau/vrboot), a small free app (also by ppeau) with a part on the PC and a part on
the Frame. handpeek works the same without it.

1. At the bottom of handpeek's panel: **Set up**. handpeek installs vrboot's Frame part (in your user
   folder, no sudo).
2. On the PC: install vrboot (one PowerShell command, see [its README](https://github.com/ppeau/vrboot#install)),
   then in its menu next to the clock, allow it through Windows Firewall and choose **Pair a Steam Frame**.
3. In handpeek's panel: **Pair**, and type the code shown on the PC.

From then on, the card shows SteamVR's state on the PC: **Start** when it is stopped, **Restart** when it runs (tap
twice). Windows PCs only.

## How it works

- SteamVR has a setting, `camera/forceSceneAlphaBlending`, that makes the compositor draw the camera passthrough
  wherever the streamed picture's alpha is below 1 ([openvr#1926](https://github.com/ValveSoftware/openvr/issues/1926)).
  handpeek has it on only while the holes are on, and turns it off when it quits (it takes effect in about 30 s, without
  restarting SteamVR). If something else had turned it on, handpeek leaves it on.
- `libpeek_holes_layer.so` is a Vulkan layer that loads only into `vrcompositor`. When the compositor loads two
  of its shaders (the PC-stream shader and the foveal-sharpening one), the layer uses variants instead that write
  an alpha of 0 in the holes, with the hole positions read from shared memory.
- The variants are generated **on the headset, from its own shader files**, when handpeek starts
  (`engine/tools/holes/gen_holes_spv.py`, with SteamOS's `spirv-dis`/`spirv-as`). No SteamVR file is shipped.
- `peek-tracker` finds and follows the hands in the Frame's cameras (it gets their pictures through a small
  library loaded into SteamVR's camera service, which does nothing while the tracker is stopped). `handpeek-holes`
  starts it if it isn't running, projects each hand into each eye, and feeds the layer. The tracker stops by itself
  once no app uses it.
- False hands: a hole opens only on a hand the tracker's own "is this a hand?" check scores high, or that is found
  again where a hand just was, or that rests still. Lamps, window light or reflections that the tracker keeps
  taking for a hand are learned while you play (no setup): in that direction, only a high check opens a hole. The
  [room calibration](#room-calibration-play-position) adds the spots seen with your hands hidden, and where your
  hands are when you play.
- Glowing hands: `handpeek-handview` (UmeFrame's hand view, with Ultraleap's GenericHand model) draws a glassy hand
  at each tracked hand's real depth, in an overlay; it runs only while it is shown.

**After a SteamOS / SteamVR update** the compositor's shaders may change. If handpeek does not recognise them,
the layer leaves them untouched: you get the normal picture, without holes, until handpeek is updated.

## Power use

These numbers are from Handpeek 1.1. Handpeek 2 has not been measured yet. Measured on a Steam Frame (SteamOS 0.5.11) with its own power sensors (the whole headset), streaming the PC
desktop, sitting still, 30 s per line:

| | Headset power |
|---|---|
| handpeek running, hands out of view | 13.7 W |
| handpeek running, hands in view (holes open) | 14.4 W |
| handpeek closed, SteamVR setting `camera/forceSceneAlphaBlending` still on | 12.5 W |
| handpeek closed, setting off (the headset without handpeek) | 9.3 W |

- The setting that lets the passthrough show through the holes keeps the headset computing the passthrough depth
  mesh all the time: about **3 W**, holes or not.
- The hand tracker adds **1.2 to 1.9 W**, more when hands are in view. It runs only while an app uses it: Handpeek and
  Zonepeek together run one tracker.
- **Holes off** in the panel stops both. Closing Handpeek does too.
- If Handpeek crashes or the battery runs out while the setting is on, a small clean-up service turns it back off, at the
  latest when SteamVR next runs. It ends at once when there is nothing to do.
- So handpeek costs about **4 to 5 W** while it runs, and nothing once you quit it (since v1.1.1; earlier versions
  left the setting on, see [uninstall](#turn-off--uninstall)).

On a sim rig, where the headset is usually plugged in the whole time, that costs nothing in battery life. On
battery, it shortens a session by roughly a third.

## Troubleshooting

- **Handpeek isn't in the menu:** run the installer again, then restart SteamVR.
- **The icon is red, or the panel says "Not connected to SteamVR on the PC":** the PC stream is gone. Reconnect the
  headset to SteamVR on the PC.
- **Everything is green while you stream, or the PC's windows don't show:** check that Windows isn't locked. Unlock the PC, then
  reconnect the headset to SteamVR.
- **The holes stay closed although everything is green:** restart SteamVR once (needed after the first install). After a
  SteamOS or SteamVR update, run the installer again, then restart SteamVR.
- **The panel says the camera is off:** turn the headset's camera on in SteamVR's settings.
- **UmeFrame:** its hand tracker and Handpeek's can't use the cameras at the same time. UmeFrame's is paused while Handpeek
  tracks your hands, and comes back by itself afterwards.
- **SteamVR has a problem and you want to rule Handpeek out:** this turns off everything SteamVR loads for Handpeek and Zonepeek.
  Then restart SteamVR. Run the installer to put it back.

  ```bash
  rm -f ~/.config/systemd/user/steamvr.service.d/peek-camtap.conf ~/.local/share/vulkan/implicit_layer.d/peek_holes.json
  systemctl --user daemon-reload
  ```

## Known issue: the right hand is tracked less well (SteamOS 0.5.11)

The Frame has four tracking cameras: two on the sides (`slam_left`, `slam_right`) and two on top (`upper_left`,
`upper_right`). On SteamOS 0.5.11, **when the colour camera module (Arcturus) is attached**, SteamVR's camera service
(not handpeek) gives **a copy of the upper left camera's picture** where the upper right camera's should be:

- It opens `upper_right` on its own video node (its log says `TrackingCameraInit: index: 3. video device:
  /dev/video7`), but every frame there is byte for byte the same as `upper_left`'s on `/dev/video6`, noise included.
- Covering the upper right lens with a hand changes nothing on `/dev/video7`: it keeps showing the left side of the
  room, the same as `/dev/video6`.
- Others see the same: [QuestLHSync #100](https://github.com/CreoleVR/QuestLHSync/issues/100) (since a SteamVR
  update; a factory reset doesn't help).

**It comes from the colour camera module.** Tested on 2026-12-20 on the same Frame:

| | Colour module attached | Colour module removed, full reboot |
|---|---|---|
| SteamVR's camera service log | `Upper cameras FPGA interleaving support: 1` | `Upper cameras FPGA interleaving support: 0` |
| upper left / upper right frames | byte for byte the same | different (0 of 200 frames the same) |
| Hand over the upper right lens | not seen: the left side of the room is shown | the hand fills the upper right picture |

With the module, the two upper cameras share one link (the "FPGA interleaving") and the upper right one is left out,
probably to leave room for the colour cameras. Removing the module and only restarting SteamVR is not enough: the
headset must reboot. Thanks to Nintyboy245 (UmeFrame) for the hint.

So with the colour module attached, the left hand can be seen by three cameras and the right hand only by two. handpeek's tracker ignores the copy (it
would be the left camera's picture placed as the right camera). When Valve routes the upper right camera again, the
tracker will use it.

Reported to Valve on 2026-12-19: [ValveSoftware/SteamOS #3227](https://github.com/ValveSoftware/SteamOS/issues/3227), with the colour module results
[added on 2026-12-20](https://github.com/ValveSoftware/SteamOS/issues/3227#issuecomment-7891983845). Even if the
limit is real, a camera that is off should be reported as missing, not replaced by a copy of another one. Beware of "fixes" posted in comments that ask you to paste
a command into PowerShell: one going around runs a remote script.

## Turn off / uninstall

- Without uninstalling: close handpeek from its icon's menu in the bar (it then uses no power, see [Power use](#power-use)). To keep
  it from cutting holes at all: `touch ~/.config/handpeek/holes-off`, then restart SteamVR (delete the file to
  re-enable).
- Uninstall, from a terminal on the headset (or over SSH):

  ```bash
  curl -fsSL https://raw.githubusercontent.com/ppeau/handpeek/main/scripts/install.sh | bash -s -- --uninstall
  ```

  It quits handpeek, turns `camera/forceSceneAlphaBlending` back off if handpeek turned it on, removes handpeek
  from SteamVR's apps and deletes all its files, your settings and room calibration included. The parts shared with
  Zonepeek stay as long as Zonepeek is installed, and the learned rooms as long as you have zones. Then restart SteamVR if it says so. If you set up vrboot from handpeek's panel,
  it stays; the uninstall tells you how to remove it too.
- Uninstalled an earlier version by hand? The setting may still be on and cost about 3 W. Turn it off on the
  headset (takes effect in about 30 s, no restart needed):

  ```bash
  /opt/steamvr/bin/linuxarm64/vrcmd --set-settings-bool camera.forceSceneAlphaBlending false
  ```

## Development

- Troubleshooting: `handpeek-capture OUT.mp4 [FPS] [SECONDS]` records what the headset shows (off when not
  recording), and `handpeek-holes --record FILE` records the tracker's packets with the head pose, to replay offline.
- handpeek is built on [peekengine](https://github.com/ppeau/peekengine), in `engine/` (a git submodule: clone
  with `git clone --recurse-submodules`, or run `git submodule update --init --recursive`). The engine has the hand tracker, the
  compositor layer that cuts the holes and the panel drawing; handpeek has the app (`src/holes/holes_main.cpp`), its
  panel and settings.
- Tests of the room calibration, on a PC: `tools/calib_test.sh`. The panel's picture above: `tools/render_panel.sh`.
- Build for the Frame: `scripts/build-arm64.sh` (x86_64 Linux / WSL; needs
  `cmake ninja-build g++-aarch64-linux-gnu patchelf`).
- Build, copy and install on the headset in one step from Windows:
  `.\scripts\deploy.ps1 -Target user@frame-host`
- CI builds on every push; pushing a `v*` tag publishes a release with `SHA256SUMS`, which `install.sh` verifies.

## Credits

- [steam-frame-chroma-key](https://github.com/spyjacob/steam-frame-chroma-key) by spyjacob (MIT): the
  shader-patching method this builds on.
- The hand tracker (in peekengine) is built from [UmeFrame](https://github.com/Minty245/UmeFrame) (MIT), through our fork [ppeau/UmeFrame](https://github.com/ppeau/UmeFrame/tree/handpeek): one commit per change, to send back to UmeFrame.
  Its models: [UmeTrack](https://github.com/facebookresearch/UmeTrack) by Meta (CC BY-NC 4.0: non-commercial
  use; converted for the Frame, see `engine/assets/tracker/models/umetrack/ATTRIBUTION.txt`) and MediaPipe's hand models
  (Apache 2.0). It runs on ONNX Runtime (MIT) and ncnn (BSD 3-Clause). The room is
  recognised with OpenCV (Apache 2.0).
- The glowing hand is Ultraleap's GenericHand model (Apache 2.0), as converted by UmeFrame.

Full notices in [NOTICE](NOTICE).

## License

MIT — see [LICENSE](LICENSE).
