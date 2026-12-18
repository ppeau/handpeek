# UmeTrack (Meta) — network exported to ONNX

Source: https://github.com/facebookresearch/UmeTrack (commit e263ec0), `pretrained_models/pretrained_weights.torch`.
Licence: **CC BY-NC 4.0** (see `LICENSE`) — non-commercial use only, unlike the rest of this repo (MIT).
The `.onnx` files are git-ignored and never shipped. The release installer builds them on the user's PC with
`tools/umetrack/build_umetrack.py --work DIR --stage DIR`, which fetches UmeTrack (commit e263ec0) and the sample
recording below from Meta's GitHub, checks them (sha256), and runs steps 3-5 (calibrating on 300 frames). By hand:

1. Clone UmeTrack to /tmp/UmeTrack; `pip install -r requirements.txt` (the exact tested versions).
2. Put `tools/umetrack/pytorch3d_shim_transforms.py` at /tmp/umeshim/pytorch3d/transforms.py (plus an empty
   `__init__.py`) — stands in for pytorch3d.
3. `python3 tools/umetrack/export_onnx.py /tmp/ume_onnx` → `umetrack_1view.onnx`, `umetrack_2view.onnx`,
   `umetrack_scale.onnx` (their "unknown skeleton" head: hand size from two views). Batch norms are merged into their
   convolutions in numpy first, so the files come out the same on Windows and Linux.
4. Optional 8-bit: run `onnx_run.py 300` with `DUMP=/tmp/ume_calib.pkl` on a sample recording (calibration crops),
   then `quantize.py /tmp/ume_onnx backbone` → `*_int8.onnx` (image backbone only; the rest stays float).

5. Hand skeleton: `python3 tools/umetrack/export_hand_model.py /tmp/UmeTrack/dataset/generic_hand_model.json umetrack_hand_model.json`
   (the generic hand, sized per user at run time; its own name, so Meta's `hand_model.json` can sit next to it; older
   installs called it `hand_model.json`, which still works).
   Paths: the scripts use /tmp/UmeTrack, /tmp/umeshim and /tmp/ume_calib.pkl unless `FHT_UMETRACK`, `FHT_UMESHIM` and
   `FHT_UME_CALIB` say otherwise. For check data, pass a recording instead plus `check.json`
   (`raw_data/real/separate_hand/testing/user_19/recording_00.json`). With `check.json`, also writes answers
   from their Python (skinning; crops with our head-up roll from `lib_patch.py`) for `fht_umetrack_check`.

The installers put them in `~/.local/share/frame-hand-tracking/models/umetrack` on the Frame (the release installer always,
also next to Meta's models, as the fallback if those don't start; `installer/frame_install.sh` copies any found here).

Crop roll: their dataset uses a fixed angle per camera; we roll each crop so the headset's up points up, which is
what those angles do for their cameras (checked on the sample: 8.5 mm with ours vs ~10 mm with theirs).

Checked on UmeTrack_data separate_hand/testing/user_19/recording_00 (seeded from ground truth, like their eval):

| | joint error | vs PyTorch |
|---|---|---|
| PyTorch (theirs) | 10.3 mm | — |
| ONNX float | 10.3 mm | 0.0001 mm |
| ONNX int8 (backbone) | 10.6 mm | 2.2 mm |

Graph inputs (batch = hands): `images [B,V,96,96]`, `xf_view [B,V,4,4]`, `xf_canon [B,4,4]` (2 views only),
`mem_in [B,18,6,6]`, `xf_mem [B,4,4]`, `skel_axes/skel_rest [B,22,3]`. Outputs: `joint_angles [B,20]`,
`wrist_pts [B,7,3]` (fit to the 7 rigid wrist points for the wrist pose), `sigmas [B,21]`, `mem_out [B,18,6,6]`.
See the header of `tools/umetrack/export_onnx.py` for what each transform means.

sha256 (the versions pinned in requirements.txt; batch norms folded in numpy by export_onnx.py so every PC writes
the same bytes; int8 calibrated on the first 300 frames):
```
5d669c38544f00cf225d154dca94e9a1ad638030220086f9654358c5ccd6aef2  umetrack_1view.onnx
f91d4e2360341af70c7babc2d438b39ba387798a71c6c6147d1a52f4904c7d78  umetrack_1view_int8.onnx
d8eedb84c9443bc142fa4e3902c7ce75e4e453c596e5b1c45e59f14dbe99b740  umetrack_2view.onnx
502fd16ef32c0205a9dc1386daaa5e97879be34c6f1f82eccbac64504899e0b5  umetrack_2view_int8.onnx
7ae85f39eb045b62c929d4f284f6c96108180643cca84194fd4ccf2f52bf74fe  umetrack_scale.onnx
c287b70c02ddfae6a33e44070bc4bc27a308fb78b5b6a6649da48b0d14276b55  umetrack_scale_int8.onnx
```
