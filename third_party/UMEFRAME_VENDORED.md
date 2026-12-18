# third_party/umeframe

UmeFrame (https://github.com/Minty245/UmeFrame), MIT licence (third_party/umeframe/LICENSE), copied unchanged
at commit 622600e0eaac58442793bc451a52db519e30b9c7. Its own third-party parts keep their licences (third_party/umeframe/third_party/*).
handpeek uses its hand tracking daemon (fht-trackerd) to find and follow the hands. To update: replace this folder
with a newer checkout's tracked files and record the commit here.

## Local changes

- `src/daemon/det_recorder.h`, `src/daemon/trackerd.cpp`: `record_det_scale` (1, 2 or 4, default 4 as upstream) to
  record frames at a larger size, for tuning the hand search on our own recordings.
- `src/backends/mediapipe/mediapipe_backend.cpp`: `mediapipe_search_zones` (default 0 = upstream): the palm search
  walks square zones of each lower camera's image at set quarter turns. 1: one search in three is the whole image,
  the others an order learned on one recording; 2: an order learned on two recordings (the one we use); 3, 4: that
  order learned on one recording only, to check it on the other. Tuned with `tools/ume-replay` (handpeek's own
  replay of Frame recordings through these backends).
- Not-a-hand vote and contrast-equalised check (2026-12-18), found on recordings from a room with a bright window,
  a lit tree and reflections on a low table (the tracker followed objects and light patches as hands, and dropped a
  resting hand next to the bright, busy background):
  - `src/backends/umetrack/skeleton_vote.h`, `umetrack_backend.cpp`: each presence check also compares MediaPipe's
    joints with the tracker's (median distance in the picture, in hand sizes). A track whose joints disagree
    (> `umetrack_skeleton_max` 0.35) in `umetrack_skeleton_votes` (6) of the last `umetrack_skeleton_window` (8)
    checks is dropped as not a hand, and a new find within 10 cm of that spot stays hidden until two checks agree
    (`umetrack_not_a_hand_s` 30 s). Checks that fail presence don't vote. 0 turns each off.
  - `src/backends/mediapipe/crop_equalize.h`, `mp_hands.*`: when the plain check says "no hand", it is run again
    on a contrast-equalised crop (CLAHE 4x4, clip 2; ~0.15 ms a crop). `umetrack_check_equalize = 0` turns it off.
  - Offline on two labelled sessions (318 s of real hands): no real hand dropped; resting right hand's failed checks
    22% -> 8%; a static object 91% and a window-light patch 58% removed. Measured on the Frame: same check time
    (36 ms a check) as before.
