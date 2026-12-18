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
