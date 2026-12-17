# Hand detection: tuning on the sim rig

The detector was tuned on 791 frames captured at the desk (hands at 10-70 cm, both hands). The sim rig (hands on
the HOTAS, other lighting, other objects around) needs its own frames: thousands of them, recorded in the rig.

## 1. Record (headset on, in the rig, SteamVR running)

```sh
mkdir -p ~/handpeek-record
~/.local/bin/handpeek-detect --record ~/handpeek-record --record-ms 500 --seconds 900
```

Each colour camera every 500 ms, half size (1232 px, grey, 2x2 averaged), about 1.5 MB a frame: 15 minutes is
about 3600 frames, 5.4 GB (the Frame has room). `record.log` holds what the live detector found on each frame.
During the session: hands on the HOTAS, throttle, keyboard, mouse, reaching for buttons, hands out of view, one
hand only, arm stretched, leaning in; the lights you play with. Then copy the folder to the PC.

## 2. Label (PC, automatic)

The slow exhaustive reference (full models, every region and turn) labels every frame. A contact sheet of its
finds and of the live detector's misses and extras is checked by eye; wrong labels (desk objects) are marked.

## 3. Tune (PC)

- Search order per camera, learned from the rig frames (as for the desk: greedy cover, checked on held-out
  sessions), palm threshold, accept/keep presence.
- Objects of the rig taken for hands become known negatives.
- Score every change with `--replay` against the labels, by hand size (near / far).

## 4. Train (only if tuning is not enough)

Fine-tune the palm detector on the rig frames (reference labels + the hand-checked fixes, negatives included),
convert to ncnn, and check on held-out frames that it beats the stock model before shipping it.
